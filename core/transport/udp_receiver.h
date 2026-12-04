#ifndef UDP_RECEIVER_H
#define UDP_RECEIVER_H
// ============================================================================
// KST UdpReceiver — UDP 文件接收器 (远程设备文件走 UDP 下发)
//
// 职责: 绑定本地 UDP 端口, 接收设备推来的文件数据报, 直接投递给写盘线程
//       (UdpSaveWorker), 不经过 GUI 事件循环; 校验 CRC 并按 transferId 重组。
//
// 报文协议 (默认端口 8080, 与界面 UDP 端口配置一致):
//   报文类型按首 2 字节分流 —— 0xA5A5 → 二进制数据帧; 否则 → 文本行。
//
//   1) 文件开始 (文本行):
//        file_start <transferId>,<filename>,<totalSize>\r\n
//      - transferId: uint32 十进制, 传输会话 ID
//      - filename:   UTF-8 文件名 (不含路径; 允许含逗号, 取首/末逗号之间)
//      - totalSize:  int64 十进制, 文件总字节数 (-1/缺省表示未知)
//   2) 数据块 (二进制数据帧, 与 TCP 下载帧完全一致):
//        STX(0xA5A5,2B) | transferId(4B) | offset(8B) | length(4B) | data | CRC32C(4B)
//   3) 文件结束 (文本行):
//        file_end <transferId>\r\n
//
// 兼容串口/网络调试工具的「裸数据」报文 (无任何协议封装):
//   凡首 2 字节非 0xA5A5、且首词非 file_start/file_end 的数据报, 一律视为裸数据。
//   若首 2 字节是 0xA5A5 但数据帧校验失败, 同样回落到裸数据 —— 避免真实数据
//   恰好以 A5 A5 开头时被误当作帧丢弃。
//
// 落盘 (由上层注入 WriteSink, 内部直投 UdpSaveWorker, 无 GUI 中转):
//   - 裸数据: 固定缓冲池 (默认 2 块 × 8 GiB, 可配 2~8 块) 显式轮转:
//     接收端装填 → 满块/空闲 200ms/单块驻留 10s → 整块 move 给写线程 →
//     写完后 move 回池中复用; 池空时接收线程等待(背压), 超时才丢报文并计数。
//     内存严格 ≤ 块数×块大小, 不再有 "写时复制偷偷再分配一块" 的问题。
//   - file_start/file_end 会话: 边收边写 —— 每个数据帧按 offset 直接写入
//     <name>.part, 内存中不再缓存整文件。file_end 时计算缺块区间:
//       完整 → 写盘线程把 .part 改名为正常文件名;
//       残缺 → 改名为 .incomplete, 并写 .missing.txt 记录缺块区间。
//     因此正常文件名只会在完整时出现。
//
// 速率/丢弃统计: 每秒统计最近 1 秒的接收字节数 (onReceiveRate), 并输出
//   收包数/字节数/落盘块数/读错误/写盘拒绝/帧校验回落/未知会话/截断计数。
//
// 线程: 本对象运行在独立接收线程 (DeviceController 创建并 moveToThread);
//       WriteSink 在启动前注入, 回调在接收线程同步执行。
// ============================================================================
#include <QObject>
#include <QUdpSocket>
#include <QHostAddress>
#include <QMap>
#include <QByteArray>
#include <QMutex>
#include <QString>
#include <QTimer>
#include <QWaitCondition>
#include <atomic>
#include <cstdint>
#include <deque>
#include <functional>
#include <utility>
#include <vector>

#include "unified_protocol.h"

class UdpCaptureDiag;

class UdpReceiver : public QObject
{
    Q_OBJECT
public:
    static constexpr quint16 DEFAULT_PORT = 8080;

    /// @brief 落盘接口 (由 DeviceController 注入, 内部转交 UdpSaveWorker)
    ///        全部在接收线程同步调用; 返回 false 表示队列满/磁盘不可用而丢弃。
    struct WriteSink {
        /// 裸数据整块落盘 (文件名, 数据, 块号, 本块 ADC 包数)
        /// data 为输入/输出: 返回 true 表示写盘线程已接管 (会 move 走该缓冲),
        /// 返回 false 表示拒绝且 data 保持不变。所有权显式转移, 不依赖隐式共享。
        std::function<bool(const QString &fileName, QByteArray &data,
                           quint64 blockId, qint64 adcPackets)> writeBlock;
        /// 会话文件打开: 收到 file_start (totalSize < 0 表示未知大小)
        std::function<bool(uint32_t transferId, const QString &fileName,
                           qint64 totalSize)> openFile;
        /// 会话数据块: 按 offset 直接写入 (返回 false 表示该区间未写出)
        std::function<bool(uint32_t transferId, qint64 offset,
                           const QByteArray &data)> writeAt;
        /// 会话收尾: complete=false 时写盘线程会标记 .incomplete
        /// missingInfo 为缺块区间文本 (空表示无缺块)
        std::function<void(uint32_t transferId, const QString &fileName,
                           bool complete, const QString &missingInfo)> closeFile;
    };

    explicit UdpReceiver(QObject *parent = nullptr);
    ~UdpReceiver() override;

    // ---- 生命周期 ----
    /// @brief 绑定本地端口开始监听 (失败返回 false 并回调 onLog)
    bool bind(quint16 port = DEFAULT_PORT,
              const QHostAddress &addr = QHostAddress::AnyIPv4);
    void close();

    /// @brief 立即把裸数据缓冲中的残余数据交付上层 (须在接收器所属线程调用)
    ///        用于停止采集时确保不足一块的尾部数据也落盘
    void flushPending();

    /// @brief 设置裸数据块大小 (64 MiB~8 GiB, 超出范围会钳制)
    ///        须在 bind 前或接收线程内调用
    void setRawBlockSize(qint64 bytes);
    /// @brief 设置缓冲池缓冲个数 (2~8, 默认 2); 内存上界 = 个数×块大小
    void setRawBufferCount(int count);

    /// @brief 写盘线程写完/失败后归还缓冲 (线程安全; 由 DeviceController 转交)
    ///        data 为所有权转移回来的缓冲 (写线程 move 出来), 内容会被清空复用
    void onBlockReturned(quint64 blockId, QByteArray data);

    /// @brief 缓冲池饥饿丢弃计数 (接收线程写; 供诊断采样读取)
    quint64 bufferStarvedPackets() const { return m_bufferStarved; }
    quint64 bufferStarvedBytes() const { return m_bufferStarvedBytes; }

    bool isListening() const;
    quint16 localPort() const;

    /// @brief 逐包诊断组件 (在 bind 前注入; 生命周期由 DeviceController 管理)
    void setCaptureDiag(UdpCaptureDiag *diag) { m_diag = diag; }
    /// @brief ADC 采集开始/结束 (须在接收线程执行, 由 DeviceController 投递)
    void diagBegin(const QString &saveDir);
    void diagEnd();

    /// @brief 释放乒乓缓冲占用的内存 (须在写盘排空后、接收线程内调用)
    ///        STOP 后空闲时不再占 2×块大小 (默认 16 GiB); 下次 START 重新预分配
    void releaseRawBuffers();
    /// @brief 按当前块大小预分配乒乓缓冲 (START 前调用, 可重复)
    void prepareRawBuffers();

    /// @brief 落盘接口 (在 bind 前注入; 之后不再修改)
    WriteSink fileSink;

    // ---- 回调 (在 Qt 事件循环线程触发, 尽快返回) ----
    std::function<void(const QString &msg)> onLog;  ///< 日志/错误

    /// @brief 当前文件接收进度 (约 200ms 一次)
    /// @param totalBytes 已知总大小时为字节数; -1 表示未知
    std::function<void(const QString &fileName, qint64 received,
                       qint64 totalBytes)> onReceiveProgress;

    /// @brief 接收速率 (按最近 1 秒窗口统计, 类似资源管理器的接收速率)
    std::function<void(qint64 bytesPerSec)> onReceiveRate;

private slots:
    void onReadyRead();
    void pruneStaleSessions();
    void onRateTick();
    /// @brief 裸数据空闲检查 (50ms 一次): 空闲 200ms 或单块攒满 10s 即落盘
    void onRawIdleCheck();

private:
    void dispatchDatagram(const QByteArray &dg);
    void handleTextLine(const QString &line);

    /// @brief 解析并写入一个数据帧
    /// @return true=本数据报已被协议消费 (含丢弃); false=CRC/长度校验失败, 调用方回落裸数据
    bool handleDataFrame(const uint8_t *data, int len);

    void handleRawDatagram(const QByteArray &dg);

    /// @brief 结束会话: 计算缺块并交出文件收尾
    /// @param gotEnd true=收到 file_end; false=超时/关闭/重复开始
    void finalizeSession(uint32_t id, bool gotEnd, const QString &reason);

    /// @brief 裸数据批量落盘 (累积到块大小或空闲后触发)
    void flushRawBuffer();

    /// @brief 累加一个接收数据报, 供 1 秒速率统计
    void noteRxPacket(qint64 bytes);

    /// @brief 限流日志 (同类告警每秒最多一条, 避免高速时刷爆日志控件)
    void logThrottled(const QString &msg);

    struct Range { qint64 begin; qint64 end; };

    struct Session {
        QString fileName;
        qint64  totalSize = -1;   ///< -1 = 未知 (未收到 file_start 的 size)

        qint64  covered   = 0;    ///< 已成功写盘的唯一字节数
        qint64  maxEnd    = 0;    ///< 已写出的最大偏移
        bool    sinkOpen  = false;///< 写盘线程是否已接受该文件

        /// 已成功写盘的区间 [begin,end), 按 begin 升序且互不重叠
        std::vector<Range> ranges;

        qint64  lastActive = 0;   ///< 最近活跃时间 (毫秒时间戳)
        qint64  lastProgressMs = 0;///< 上次进度回调时间
    };

    void addRange(Session &s, qint64 begin, qint64 end);
    QString missingRanges(const Session &s) const;

    QUdpSocket               *m_sock = nullptr;
    UnifiedProtocol           m_proto;            ///< 复用 decodeDataFrame / CRC 校验
    QMap<uint32_t, Session>   m_sessions;
    QByteArray                m_dgBuffer;         ///< 复用接收缓冲, 避免每包堆分配
    QHostAddress              m_sender;           ///< 最近一个数据报的源地址
    UdpCaptureDiag           *m_diag = nullptr;   ///< 逐包诊断 (非拥有)
    quint64                   m_blockSeq = 0;     ///< 落盘块号 (诊断用)
    quint64                   m_curBlockId = 0;
    qint64                    m_curBlockAdcPackets = 0; ///< 当前块内合法 ADC 包数

    QTimer                   *m_pruneTimer = nullptr;
    QTimer                   *m_rateTimer  = nullptr;  ///< 1 秒速率统计定时器

    // 裸数据缓冲池 (替代 QByteArray 隐式共享乒乓):
    //   - 固定 N 块预分配缓冲, 显式所有权: 接收端装填 → 整块 move 给写线程 →
    //     写线程写完后 move 回来 → 接收端清空复用;
    //   - 池空时接收线程等待 (背压), 超时才丢当前报文并计数, 内存严格 ≤ N×块大小;
    //   - 不再发生 "写线程未写完时 resize(0) 触发写时复制再分配一块" 的内存失控。
    QByteArray                m_fillBuf;          ///< 当前装填缓冲 (未持有则空)
    bool                      m_haveFill = false; ///< 是否已从池中取到装填缓冲
    std::deque<QByteArray>    m_freeBuffers;      ///< 空闲缓冲 (m_freeMutex 保护)
    QMutex                    m_freeMutex;
    QWaitCondition            m_freeCv;
    bool                      m_starved = false;  ///< 池空饥饿中 (后续报文立即丢, 不逐包等待)
    std::atomic<int>          m_inFlight{0};      ///< 已交给写线程但尚未归还的缓冲数
    int                       m_bufferCount = RAW_BUFFER_COUNT; ///< 池容量
    qint64                    m_rawBlockBytes = RAW_BLOCK_DEFAULT;
    QTimer                   *m_rawFlushTimer = nullptr;  ///< 50ms 空闲检查定时器
    qint64                    m_lastRawDataMs = 0;        ///< 最近一次收到裸数据的时间
    qint64                    m_rawBlockStartMs = 0;      ///< 当前块开始接收的时间
    quint32                   m_rawFileSeq = 0;   ///< 裸数据文件序号 (保证文件名唯一)

    bool acquireFillBuffer();                     ///< 取一个空闲缓冲 (池空则等待)
    void ensureFreeBuffersLocked();               ///< 补足池容量 (持 m_freeMutex 调用)
    void returnBufferToFree(QByteArray &&buf);    ///< 拒绝/丢弃后归还缓冲

    // 最近 1 秒窗口内的接收统计
    qint64                    m_rateBytes    = 0;  ///< 窗口内收到的字节数
    qint64                    m_rateWindowMs = 0;  ///< 窗口起点

    // 累计接收/丢弃计数 (每秒随速率日志输出一次, 关闭时输出 FINAL 汇总)
    quint64                   m_rawPackets   = 0;  ///< 原始数据报数
    quint64                   m_rawBytes     = 0;  ///< 原始数据报字节数
    quint64                   m_rawFiles     = 0;  ///< 落盘成功的块数
    quint64                   m_readErrors   = 0;  ///< readDatagram 失败次数
    quint64                   m_sinkDropped  = 0;  ///< 写盘队列/磁盘拒绝丢弃次数
    quint64                   m_sinkDroppedBytes = 0; ///< 被拒绝的数据字节数
    quint64                   m_frameFallbacks = 0;///< 帧校验失败回落为裸数据的次数
    quint64                   m_unknownFrames = 0; ///< 合法帧但无对应会话的次数
    quint64                   m_outOfRange    = 0; ///< offset/长度越界的帧数
    quint64                   m_truncated     = 0; ///< readDatagram 缓冲截断次数
    quint64                   m_bufferStarved = 0; ///< 池空等待超时导致丢弃的报文数
    quint64                   m_bufferStarvedBytes = 0;
    qint64                    m_lastWarnMs    = 0; ///< 限流日志时间

    static constexpr int SESSION_TIMEOUT_MS   = 30000;  ///< 结构化会话空闲超时 30s
    static constexpr int PROGRESS_INTERVAL_MS = 200;    ///< 文件进度上报间隔
    static constexpr int RATE_WINDOW_MS       = 1000;   ///< 速率统计窗口 1s
    static constexpr int MAX_DATAGRAMS_PER_READ = 1024; ///< 单次 readyRead 最多处理报文数
    static constexpr int RAW_FLUSH_MS         = 200;    ///< 数据流空闲 200ms 落盘
    static constexpr int RAW_FLUSH_CHECK_MS   = 50;     ///< 空闲检查周期
    static constexpr int RAW_MAX_BLOCK_AGE_MS = 10000;  ///< 单块最长驻留 10s (低速连续流保护)

    static constexpr qint64 RAW_BLOCK_DEFAULT = 8LL * 1024 * 1024 * 1024; ///< 默认块 8 GiB
    static constexpr qint64 RAW_BLOCK_MIN     = 64LL * 1024 * 1024;       ///< 最小 64 MiB
    static constexpr qint64 RAW_BLOCK_MAX     = 8LL * 1024 * 1024 * 1024; ///< 最大 8 GiB
    static constexpr int    RAW_BUFFER_COUNT  = 2;    ///< 默认缓冲池块数 (2~8)
    static constexpr int    ACQUIRE_WAIT_MS   = 1500; ///< 池空时每报文最长等待
};

#endif // UDP_RECEIVER_H
