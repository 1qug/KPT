#ifndef UDP_CAPTURE_DIAG_H
#define UDP_CAPTURE_DIAG_H
// ============================================================================
// UdpCaptureDiag — ADC UDP 逐包追踪与丢失定位 (DSP40 应用头 version=5)
//
// 只做诊断, 不改接收/缓冲/写盘架构:
//   1) 解析 64 B 应用头 (magic 0x5A5A), 按文档校验长度/片号/偏移/flags;
//   2) 以 (capture_id, config_seq, frame_number, fragment_number) 为唯一键
//      做去重/乱序/缺片判定; 缺口先记 GAP_PENDING, 乱序窗口过后仍缺才记
//      MISSING_FINAL (并生成合成行, 不虚构到达时刻);
//   3) 维护各阶段计数: socket → valid/invalid → buffered → emitted →
//      queued/rejected → written; 每秒输出一行 ADC TRACE 摘要;
//   4) 逐包写二进制 sidecar (预分配环形队列 + 独立写线程, 热路径不做磁盘 IO),
//      并在同目录写 blocks.csv (块号→文件名/字节/包数/是否写成功) 与 summary.txt;
//      tools/udp_trace_to_csv.py 可把 sidecar 转成文档要求的 CSV。
//
// 线程模型:
//   - beginRun/endRun/onRawDatagram/tick 只能在接收线程调用;
//   - onBlockFlushed/onBlockWritten/onBlockFailed 可从写盘线程调用 (内部加锁);
//   - onSummary/onLog 在调用方线程触发, 上层自行切回 GUI。
//
// 注意:
//   - 追踪必须在 ADC:START 打开、ADC:STOP 且写盘排空后关闭, 才能得到同起止边界;
//   - trace_overflow>0 表示诊断队列溢出, 该轮逐包追踪不可信 (计数仍可用)。
// ============================================================================

#include <QHostAddress>
#include <QMutex>
#include <QString>
#include <QWaitCondition>

#include <array>
#include <atomic>
#include <bitset>
#include <cstdint>
#include <functional>
#include <map>
#include <set>
#include <thread>
#include <vector>

/// @brief DSP40 ADC 应用头 (大端, 偏移见文档第二节)
struct AdcPacketHeader {
    quint16 magic        = 0;   ///< 0  : 0x5A5A
    quint8  version      = 0;   ///< 2  : 5
    quint8  flags        = 0;   ///< 3  : bit0 首片 / bit1 末片 / bit4 源端错误 / bit6 必须为 1
    quint16 headerSize   = 0;   ///< 4  : 64
    quint8  channelMask  = 0;   ///< 6  : ADC0~7
    quint8  format       = 0;   ///< 7  : 1 = I12+Q12
    quint32 captureId    = 0;   ///< 8
    quint32 configSeq    = 0;   ///< 12
    quint64 frameNumber  = 0;   ///< 16
    quint32 fragmentNumber = 0; ///< 24
    quint32 fragmentTotal  = 0; ///< 28
    quint32 frameOffset  = 0;   ///< 32 (采样时刻序号)
    quint32 packetCount  = 0;   ///< 36 (本片采样时刻数, 不是字节数)
    quint32 frameLength  = 0;   ///< 40
    quint32 rateKhz      = 0;   ///< 44
    quint64 adcHz        = 0;   ///< 48
    quint64 firstRawIndex= 0;   ///< 56 (全局原始索引, 不是包号)
};

enum class AdcParseError : quint32 {
    None = 0,
    TooShort,
    Magic,
    Version,
    HeaderSize,
    Format,
    MaskZero,
    FrameLength,
    PayloadLength,
    FragmentTotal,
    FragmentNumber,
    FrameOffset,
    PacketCount,
    FirstFlag,
    LastFlag,
    FlagBit6,
    Count
};

enum class UdpPacketStatus : quint32 {
    InOrder = 1,
    GapPending,
    Reordered,
    Duplicate,
    MissingFinal,
    InvalidHeader,
    SourceError,
    TraceOverflow
};

const char *adcParseErrorName(AdcParseError e);
const char *udpPacketStatusName(UdpPacketStatus s);

class UdpCaptureDiag
{
public:
    static constexpr int kRecordSize = 128;
    static constexpr quint32 kTraceMagic = 0x3152544B;   // 'KPT1' (LE)
    static constexpr int kFrameHoleTrackMax = 4096;      ///< 首个缺号跟踪上限

    UdpCaptureDiag();
    ~UdpCaptureDiag();

    // ---- 配置 (ADC:START 前设置) ----
    void setTraceEnabled(bool on)          { m_traceEnabled.store(on); }
    void setReorderWindowMs(int ms)        { m_reorderWindowMs.store(qMax(100, ms)); }
    void setTraceRingBytes(qint64 bytes);

    // ---- 一轮采集 (接收线程) ----
    void beginRun(const QString &saveDir);
    void endRun();

    // ---- 接收线程: 每个原始数据报 ----
    /// @return true = 合法 ADC 包 (调用方应把它计入当前落盘块的 ADC 包数)
    bool onRawDatagram(const quint8 *data, int len, const QHostAddress &src,
                       quint64 blockId, qint64 blockOffsetInBlock);
    void onReadError();

    // ---- 写盘线程回调 ----
    void onBlockFlushed(quint64 blockId, const QString &fileName, qint64 bytes,
                        qint64 adcPackets, bool queued);
    void onBlockWritten(quint64 blockId, qint64 bytes, qint64 adcPackets);
    void onBlockFailed(quint64 blockId, const QString &reason);

    // ---- 1 秒一次 (接收线程) ----
    void tick();

    /// @brief 用合成包头自测解析/乱序/缺片/重复/换 mask 等逻辑
    ///        仅在没有采集运行时调用 (启动阶段), 结束后恢复空闲状态。
    bool runSelfTest(QString &report);

    /// @brief 每秒链路采样 (供界面画"板端 vs 上位机"两条帧号曲线)
    struct LinkSample {
        qint64  utcMs           = 0;
        quint32 captureId       = 0;
        quint32 configSeq       = 0;
        quint8  mask            = 0;
        quint64 maxFrame        = 0;   ///< 已接收最高逻辑帧号 (socket)
        quint64 maxCompleteFrame= 0;   ///< 已完整收齐的最高逻辑帧号
        quint64 completeFrames  = 0;   ///< 累计完整收齐的帧数 (与板端已发帧数对比)
        quint64 missingFinal    = 0;
        quint64 pendingFragments= 0;   ///< 当前尚未收齐的片数
        quint64 socketPackets   = 0;
        quint64 validPackets    = 0;
        quint64 duplicate       = 0;
        quint64 traceOverflow   = 0;
        qint64  pendingBytes    = 0;

        // ---- 帧号连续性 (整帧缺失) ----
        quint64 firstFrame      = 0;   ///< 本轮见到的第一个帧号
        quint64 lastFrame       = 0;   ///< 本轮见到的最大帧号
        quint64 framesSeen      = 0;   ///< 见到过（至少收到一片）的不同帧数
        quint64 frameHoles      = 0;   ///< 帧号跳号数 = 应到 - 见到 (整帧未出现)
        quint64 firstHole       = 0;   ///< 首个跳号帧号 (0=无)
        quint64 framesMissingFinal = 0;///< 窗口结束后仍不完整、已判残缺的帧数
        quint64 framesPending   = 0;   ///< 当前仍在乱序窗口内、尚未收齐的帧数

        // ---- 缓存→写盘一致性 ----
        quint64 emittedPackets  = 0;
        quint64 queuedPackets   = 0;
        quint64 writtenPackets  = 0;
        quint64 rejectedPackets = 0;
        quint64 writeErrors     = 0;
        quint64 invalid         = 0;
        quint64 readErrors      = 0;
        quint32 fragmentTotal   = 0;   ///< 当前会话每帧片数 (板端帧号=Δ包数/片数)
    };
    std::function<void(const LinkSample &)> onLinkSample;

    // ---- 回调 ----
    std::function<qint64()> pendingBytesProvider;       ///< 写盘队列积压字节 (任意线程可调)
    std::function<void(const QString &)> onSummary;     ///< 每秒摘要
    std::function<void(const QString &, bool)> onLog;   ///< 日志 (第二参数 = error)

    static AdcParseError parseHeader(const quint8 *data, int len, AdcPacketHeader &h);

private:
    /// @brief 逐包追踪记录 (固定 128 B, 显式小端编码, 见 encodeRecord/CSV 工具)
    struct TraceRecord {
        quint8  type         = 0;   ///< 1=packet 2=missing_final 3=invalid_header
        quint8  status       = 0;
        quint16 stageBits    = 0;   ///< bit0 socket bit1 header bit2 buffered bit3 emitted bit4 queued
        quint16 channelMask  = 0;
        quint32 captureId    = 0;
        quint32 configSeq    = 0;
        quint32 fragmentNumber = 0;
        quint32 fragmentTotal  = 0;
        quint64 frameNumber  = 0;
        quint64 displaySeq   = 0;
        quint32 frameOffset  = 0;
        quint32 packetCount  = 0;
        quint32 datagramBytes= 0;
        quint64 firstRawIndex= 0;
        quint32 sourceIp     = 0;
        quint32 arrivalOrder = 0;
        quint64 rxUs         = 0;
        quint64 blockId      = 0;
        quint64 blockOffset  = 0;
        quint32 flags        = 0;
        quint32 errorCode    = 0;
        quint32 rateKhz      = 0;
    };

    struct FrameState {
        quint32 total    = 0;
        quint32 length   = 0;
        quint32 rateKhz  = 0;
        quint8  mask     = 0;
        quint64 rawBase  = 0;      ///< first_raw_index - frame_offset (帧内应恒定)
        bool    rawBaseSet = false;
        std::bitset<256> got;      ///< 已收到的片号
        quint32 gotCount = 0;
        qint64  firstSeenMs = 0;
        qint64  lastSeenMs  = 0;
    };

    struct BlockInfo {
        QString fileName;
        qint64  bytes = 0;
        qint64  adcPackets = 0;
        bool    queued = false;
        bool    written = false;
        QString error;
    };

    struct Counters {
        quint64 socketPackets = 0, socketBytes = 0, readErrors = 0;
        quint64 valid = 0, invalid = 0, nonAdc = 0;
        quint64 bufferedPackets = 0, bufferedBytes = 0;
        quint64 emittedPackets = 0, emittedBytes = 0, emittedFiles = 0;
        quint64 queuedPackets = 0, queuedBytes = 0;
        quint64 rejectedPackets = 0, rejectedBytes = 0;
        quint64 writtenPackets = 0, writtenBytes = 0, writeErrors = 0;
        quint64 duplicate = 0, reordered = 0, missingFinal = 0, sourceError = 0;
        quint64 rawIndexMismatch = 0;
        quint64 invalidByReason[static_cast<int>(AdcParseError::Count)] = {};
        bool    haveFirstGap = false;
        quint64 firstGapFrame = 0, firstGapFrag = 0;
        quint32 firstGapSourceIp = 0;
        QString firstGapText;
    };

    // ---- 会话/缺口 (仅接收线程) ----
    void startSession(const AdcPacketHeader &h, const QString &reason);
    void endSession(const QString &reason, bool emitSummary);
    void resetSessionState();
    void finalizeFrames(bool all, const QString &reason);
    void emitMissingRow(quint64 frameNumber, const FrameState &fs, quint32 frag);
    void computeCurrentGap(quint64 &frame, quint32 &frag, bool &has) const;
    quint64 pendingFragmentCount() const;
    /// @brief 记录新出现的逻辑帧号, 维护帧号跳号(整帧缺失)统计
    void noteFrameSeen(quint64 frameNumber);
    quint64 framesPendingCount() const;
    /// @brief 产出一次链路/落盘采样 (每秒及 STOP 收尾各一次)
    void emitLinkSample();

    // ---- 追踪环形队列 ----
    void pushRecord(const TraceRecord &rec);
    static void encodeRecord(const TraceRecord &rec,
                             std::array<quint8, kRecordSize> &out);
    void traceWriterLoop();
    bool openTraceFile(const QString &saveDir);
    void closeTraceFile();
    void writeBlocksCsv();
    void writeSummaryFile(const QString &reason);

    // ---- 摘要 ----
    QString buildSummary() const;
    void logThrottled(const QString &msg, bool isError);

    // ---- 配置 ----
    std::atomic<bool>  m_traceEnabled{true};
    std::atomic<int>   m_reorderWindowMs{2000};
    std::atomic<bool>  m_stop{false};

    // ---- 仅接收线程 ----
    bool    m_runActive = false;
    bool    m_traceActive = false;
    quint64 m_arrivalOrder = 0;
    quint64 m_traceOverflow = 0;

    bool    m_sessionActive = false;
    quint32 m_captureId = 0;
    quint32 m_configSeq = 0;
    quint8  m_lastMask = 0;
    quint32 m_lastRateKhz = 0;
    quint32 m_lastSourceIp = 0;
    quint64 m_lastFrame = 0;
    quint32 m_lastFrag = 0;
    quint64 m_lastRxUs = 0;
    bool    m_haveLastKey = false;
    quint64 m_maxFrame = 0;
    quint32 m_maxFrag = 0;
    quint64 m_maxCompleteFrame = 0;
    quint64 m_completeFrames = 0;
    quint64 m_firstFrameSeen = 0;
    quint64 m_lastFrameSeen = 0;
    quint64 m_framesSeen = 0;
    quint32 m_lastFragmentTotal = 0;
    quint64 m_frameHoles = 0;
    quint64 m_framesMissingFinal = 0;
    std::set<quint64> m_frameHoleSet;   ///< 用于显示首个缺号 (最多跟踪若干项)
    bool    m_haveMaxKey = false;
    qint64  m_lastWarnMs = 0;
    qint64  m_runStartMs = 0;

    std::map<quint64, FrameState> m_frames;   ///< 仅接收线程
    Counters m_counters;                       ///< 受 m_mutex 保护

    // ---- 跨线程 ----
    mutable QMutex m_mutex;                    ///< counters + blocks + summary
    std::map<quint64, BlockInfo> m_blocks;     ///< 受 m_mutex 保护

    // ---- 环形队列 (单生产者=接收线程, 单消费者=写线程) ----
    std::vector<std::array<quint8, kRecordSize>> m_ring;
    quint64 m_ringCapacity = 0;
    std::atomic<quint64> m_ringWrite{0};
    std::atomic<quint64> m_ringRead{0};

    // ---- 写线程 ----
    std::thread m_writerThread;
    QMutex m_waitMutex;
    QWaitCondition m_waitCv;
    QMutex m_fileMutex;
    class QFile *m_traceFile = nullptr;        ///< 仅写线程/beginRun/endRun 访问 (m_fileMutex)
    bool   m_traceFileOpen = false;
    std::atomic<bool> m_traceFileFailed{false};
    QString m_traceDir;
    std::atomic<quint64> m_traceFileBytes{0};
    qint64  m_traceStartUtcUs = 0;
    qint64  m_runStartUtcMs = 0;
};

#endif // UDP_CAPTURE_DIAG_H
