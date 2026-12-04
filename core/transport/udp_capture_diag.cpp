#include "udp_capture_diag.h"

#include <QDateTime>
#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QStringList>
#include <QTextStream>

#include <algorithm>
#include <chrono>
#include <cstring>

// ==================== 小工具 ====================

namespace {

qint64 steadyMs()
{
    using namespace std::chrono;
    return duration_cast<milliseconds>(steady_clock::now().time_since_epoch()).count();
}

quint64 steadyUs()
{
    using namespace std::chrono;
    return static_cast<quint64>(
        duration_cast<microseconds>(steady_clock::now().time_since_epoch()).count());
}

quint16 be16(const quint8 *p) { return quint16((quint16(p[0]) << 8) | p[1]); }
quint32 be32(const quint8 *p)
{
    return (quint32(p[0]) << 24) | (quint32(p[1]) << 16)
           | (quint32(p[2]) << 8) | quint32(p[3]);
}
quint64 be64(const quint8 *p)
{
    return (quint64(be32(p)) << 32) | quint64(be32(p + 4));
}

int popcount8(quint8 v)
{
    int n = 0;
    while (v) { v &= quint8(v - 1); ++n; }
    return n;
}

quint32 ipv4ToU32(const QHostAddress &addr)
{
    bool ok = false;
    const quint32 v = addr.toIPv4Address(&ok);
    return ok ? v : 0;
}

quint64 displaySeqOf(quint64 frameNumber, quint32 fragmentNumber, quint32 fragmentTotal)
{
    if (frameNumber == 0 || fragmentTotal == 0)
        return 0;
    return (frameNumber - 1) * quint64(fragmentTotal) + fragmentNumber + 1;
}

} // namespace

const char *adcParseErrorName(AdcParseError e)
{
    switch (e) {
    case AdcParseError::None:           return "OK";
    case AdcParseError::TooShort:       return "TOO_SHORT";
    case AdcParseError::Magic:          return "MAGIC";
    case AdcParseError::Version:        return "VERSION";
    case AdcParseError::HeaderSize:     return "HEADER_SIZE";
    case AdcParseError::Format:         return "FORMAT";
    case AdcParseError::MaskZero:       return "MASK_ZERO";
    case AdcParseError::FrameLength:    return "FRAME_LENGTH";
    case AdcParseError::PayloadLength:  return "PAYLOAD_LENGTH";
    case AdcParseError::FragmentTotal:  return "FRAGMENT_TOTAL";
    case AdcParseError::FragmentNumber: return "FRAGMENT_NUMBER";
    case AdcParseError::FrameOffset:    return "FRAME_OFFSET";
    case AdcParseError::PacketCount:    return "PACKET_COUNT";
    case AdcParseError::FirstFlag:      return "FIRST_FLAG";
    case AdcParseError::LastFlag:       return "LAST_FLAG";
    case AdcParseError::FlagBit6:       return "FLAG_BIT6";
    case AdcParseError::Count:          break;
    }
    return "?";
}

const char *udpPacketStatusName(UdpPacketStatus s)
{
    switch (s) {
    case UdpPacketStatus::InOrder:       return "IN_ORDER";
    case UdpPacketStatus::GapPending:    return "GAP_PENDING";
    case UdpPacketStatus::Reordered:     return "REORDERED";
    case UdpPacketStatus::Duplicate:     return "DUPLICATE";
    case UdpPacketStatus::MissingFinal:  return "MISSING_FINAL";
    case UdpPacketStatus::InvalidHeader: return "INVALID_HEADER";
    case UdpPacketStatus::SourceError:   return "SOURCE_ERROR";
    case UdpPacketStatus::TraceOverflow: return "TRACE_OVERFLOW";
    }
    return "?";
}

// ==================== 应用头解析/校验 (文档第三节) ====================

AdcParseError UdpCaptureDiag::parseHeader(const quint8 *data, int len, AdcPacketHeader &h)
{
    if (!data || len < 64)
        return AdcParseError::TooShort;

    h.magic = be16(data);
    if (h.magic != 0x5A5A)
        return AdcParseError::Magic;

    h.version = data[2];
    if (h.version != 5)
        return AdcParseError::Version;

    h.flags = data[3];
    h.headerSize = be16(data + 4);
    if (h.headerSize != 64)
        return AdcParseError::HeaderSize;

    h.channelMask = data[6];
    h.format = data[7];
    if (h.format != 1)
        return AdcParseError::Format;

    const int channels = popcount8(h.channelMask);
    if (channels == 0)
        return AdcParseError::MaskZero;

    h.captureId     = be32(data + 8);
    h.configSeq     = be32(data + 12);
    h.frameNumber   = be64(data + 16);
    h.fragmentNumber= be32(data + 24);
    h.fragmentTotal = be32(data + 28);
    h.frameOffset   = be32(data + 32);
    h.packetCount   = be32(data + 36);
    h.frameLength   = be32(data + 40);
    h.rateKhz       = be32(data + 44);
    h.adcHz         = be64(data + 48);
    h.firstRawIndex = be64(data + 56);

    const quint64 groupBytes = quint64(3) * quint64(channels);
    const quint32 capacity = quint32(8192u / groupBytes);
    if (capacity == 0)
        return AdcParseError::MaskZero;

    if (h.frameLength == 0 || h.frameLength > 10000000u)
        return AdcParseError::FrameLength;
    if (h.packetCount == 0)
        return AdcParseError::PacketCount;

    // 1) UDP 应用载荷长度
    const quint64 expectedPayload = quint64(64) + quint64(h.packetCount) * groupBytes;
    if (quint64(len) != expectedPayload)
        return AdcParseError::PayloadLength;

    // 2) 片总数
    const quint32 total = (h.frameLength + capacity - 1) / capacity;
    if (h.fragmentTotal != total || total == 0 || total > 256)
        return AdcParseError::FragmentTotal;

    // 3) 片号与偏移
    if (h.fragmentNumber != h.frameOffset / capacity)
        return AdcParseError::FragmentNumber;
    if (h.frameOffset != h.fragmentNumber * capacity)
        return AdcParseError::FrameOffset;
    if (h.frameOffset >= h.frameLength)
        return AdcParseError::FrameOffset;

    // 4) 本片采样时刻数
    const quint32 expectedCount = qMin(capacity, h.frameLength - h.frameOffset);
    if (h.packetCount != expectedCount)
        return AdcParseError::PacketCount;

    // 5) flags 首/末片 + bit6 固定为 1
    const bool isFirst = (h.frameOffset == 0);
    const bool isLast  = (h.frameOffset + h.packetCount == h.frameLength);
    if (bool(h.flags & 0x01) != isFirst)
        return AdcParseError::FirstFlag;
    if (bool(h.flags & 0x02) != isLast)
        return AdcParseError::LastFlag;
    if ((h.flags & 0x40) == 0)
        return AdcParseError::FlagBit6;

    return AdcParseError::None;
}

// ==================== 构造/析构 ====================

UdpCaptureDiag::UdpCaptureDiag()
    : m_traceFile(new QFile())
{
    setTraceRingBytes(64LL * 1024 * 1024);   // 64 MiB ≈ 52 万条记录
    m_runStartUtcMs = QDateTime::currentMSecsSinceEpoch();
    m_writerThread = std::thread([this]() { traceWriterLoop(); });
}

UdpCaptureDiag::~UdpCaptureDiag()
{
    if (m_runActive)
        endRun();

    m_stop.store(true);
    m_waitCv.wakeAll();
    if (m_writerThread.joinable())
        m_writerThread.join();

    closeTraceFile();
    delete m_traceFile;
    m_traceFile = nullptr;
}

void UdpCaptureDiag::setTraceRingBytes(qint64 bytes)
{
    qint64 cap = bytes / kRecordSize;
    quint64 power = 1024;
    while (power * 2 <= quint64(qMax<qint64>(cap, 1024)))
        power *= 2;
    m_ringCapacity = power;
    m_ring.assign(size_t(m_ringCapacity), std::array<quint8, kRecordSize>{});
    m_ringWrite.store(0);
    m_ringRead.store(0);
}

// ==================== 一轮采集 ====================

void UdpCaptureDiag::beginRun(const QString &saveDir)
{
    // 双 START 兜底: 先把上一轮收尾, 避免 sidecar 文件保持打开导致本轮追踪失效
    if (m_runActive)
        endRun();

    m_runActive = true;
    m_arrivalOrder = 0;
    m_traceOverflow = 0;
    m_traceFileFailed.store(false);
    m_runStartUtcMs = QDateTime::currentMSecsSinceEpoch();
    m_runStartMs = steadyMs();

    resetSessionState();
    {
        QMutexLocker lock(&m_mutex);
        m_blocks.clear();
    }

    // 清空上一轮可能残留的记录 (上一轮 endRun 已排空, 这里只做兜底)
    m_ringRead.store(m_ringWrite.load());

    m_traceActive = m_traceEnabled.load() && openTraceFile(saveDir);

    if (onLog) {
        onLog(QString::fromUtf8(
                  "ADC TRACE begin dir=%1 trace=%2 reorder_window=%3ms "
                  "ring_records=%4 (overflow 则本轮逐包追踪不可信)")
                  .arg(QDir::toNativeSeparators(m_traceDir))
                  .arg(m_traceActive ? QStringLiteral("on") : QStringLiteral("off"))
                  .arg(m_reorderWindowMs.load())
                  .arg(m_ringCapacity), false);
    }
}

void UdpCaptureDiag::endRun()
{
    if (!m_runActive)
        return;

    // 先按最终状态收尾未完整帧 (ADC:STOP + 排空后仍缺 → MISSING_FINAL)
    if (m_sessionActive) {
        finalizeFrames(true, QString::fromUtf8("ADC:STOP 排空后仍缺片"));
        const QString finalSummary = buildSummary();
        if (onSummary)
            onSummary(finalSummary);
        m_sessionActive = false;
    }

    // 收尾采样: 此时 written/pending 已是最终值, 界面据此给出"落盘一致"判定
    emitLinkSample();

    m_traceActive = false;

    // 等待后台线程把剩余记录写完 (最多 3 秒)
    for (int i = 0; i < 600 && m_ringRead.load() != m_ringWrite.load(); ++i) {
        m_waitCv.wakeAll();
        std::this_thread::sleep_for(std::chrono::milliseconds(5));
    }

    writeBlocksCsv();
    writeSummaryFile(QString::fromUtf8("ADC:STOP"));
    closeTraceFile();

    if (onLog) {
        onLog(QString::fromUtf8(
                  "ADC TRACE end dir=%1 trace_bytes=%2 trace_overflow=%3")
                  .arg(QDir::toNativeSeparators(m_traceDir))
                  .arg(m_traceFileBytes.load())
                  .arg(m_traceOverflow), m_traceOverflow > 0);
    }

    m_runActive = false;
}

void UdpCaptureDiag::resetSessionState()
{
    m_sessionActive = false;
    m_frames.clear();
    m_haveMaxKey = false;
    m_maxFrame = 0;
    m_maxFrag = 0;
    m_maxCompleteFrame = 0;
    m_completeFrames = 0;
    m_firstFrameSeen = 0;
    m_lastFrameSeen = 0;
    m_framesSeen = 0;
    m_lastFragmentTotal = 0;
    m_frameHoles = 0;
    m_framesMissingFinal = 0;
    m_frameHoleSet.clear();
    m_haveLastKey = false;
    m_lastFrame = 0;
    m_lastFrag = 0;
    m_captureId = 0;
    m_configSeq = 0;
    m_lastMask = 0;
    m_lastRateKhz = 0;
    m_lastSourceIp = 0;

    QMutexLocker lock(&m_mutex);
    m_counters = Counters();
}

void UdpCaptureDiag::startSession(const AdcPacketHeader &h, const QString &reason)
{
    if (m_sessionActive)
        endSession(reason, true);

    resetSessionState();
    m_sessionActive = true;
    m_captureId = h.captureId;
    m_configSeq = h.configSeq;
    m_lastMask = h.channelMask;
    m_lastRateKhz = h.rateKhz;

    if (onLog) {
        onLog(QString::fromUtf8(
                  "ADC TRACE session capture=%1 cfg=%2 mask=0x%3 rate=%4kHz "
                  "frag_total=%5 frame_len=%6 reason=%7")
                  .arg(h.captureId).arg(h.configSeq)
                  .arg(h.channelMask, 2, 16, QLatin1Char('0'))
                  .arg(h.rateKhz).arg(h.fragmentTotal).arg(h.frameLength)
                  .arg(reason), false);
    }
}

void UdpCaptureDiag::endSession(const QString &reason, bool emitSummary)
{
    if (!m_sessionActive)
        return;

    finalizeFrames(true, reason);
    if (emitSummary) {
        const QString s = buildSummary();
        if (onSummary)
            onSummary(s);
    }
    m_sessionActive = false;
}

// ==================== 逐包入口 (接收线程) ====================

bool UdpCaptureDiag::onRawDatagram(const quint8 *data, int len,
                                   const QHostAddress &src,
                                   quint64 blockId, qint64 blockOffsetInBlock)
{
    if (!m_runActive)
        return false;

    const quint64 arrivalOrder = ++m_arrivalOrder;
    const quint32 srcIp = ipv4ToU32(src);

    // 非 ADC 流量 (不做长度/头校验, 避免把其它报文计成 invalid)
    if (len < 2 || data[0] != 0x5A || data[1] != 0x5A) {
        QMutexLocker lock(&m_mutex);
        ++m_counters.socketPackets;
        m_counters.socketBytes += quint64(len);
        ++m_counters.nonAdc;
        return false;
    }

    AdcPacketHeader h;
    const AdcParseError err = parseHeader(data, len, h);

    if (err == AdcParseError::None
        && (!m_sessionActive || h.captureId != m_captureId
            || h.configSeq != m_configSeq)) {
        startSession(h, QString::fromUtf8("capture/config 变化或首包"));
    }

    {
        QMutexLocker lock(&m_mutex);
        ++m_counters.socketPackets;
        m_counters.socketBytes += quint64(len);

        if (err != AdcParseError::None) {
            ++m_counters.invalid;
            const int idx = int(err);
            if (idx >= 0 && idx < int(AdcParseError::Count))
                ++m_counters.invalidByReason[idx];
        }
    }

    if (err != AdcParseError::None) {
        // 落到这里的都是 0x5A5A 开头但校验失败的数据报, 记录前 64 B 供定位
        TraceRecord r;
        r.type = 3;
        r.status = quint8(UdpPacketStatus::InvalidHeader);
        r.stageBits = 0x01;             // socket ok, header 校验失败
        r.channelMask = h.channelMask;
        r.captureId = h.captureId;
        r.configSeq = h.configSeq;
        r.frameNumber = h.frameNumber;
        r.fragmentNumber = h.fragmentNumber;
        r.fragmentTotal = h.fragmentTotal;
        r.frameOffset = h.frameOffset;
        r.packetCount = h.packetCount;
        r.datagramBytes = quint32(len);
        r.firstRawIndex = h.firstRawIndex;
        r.sourceIp = srcIp;
        r.arrivalOrder = quint32(arrivalOrder);
        r.rxUs = steadyUs();
        r.flags = h.flags;
        r.errorCode = quint32(err);
        r.rateKhz = h.rateKhz;
        pushRecord(r);

        QString head;
        const int n = qMin(len, 64);
        for (int i = 0; i < n; ++i)
            head += QString("%1 ").arg(data[i], 2, 16, QLatin1Char('0'));
        logThrottled(QString::fromUtf8(
            "ADC TRACE invalid header reason=%1 len=%2 capture=%3 cfg=%4 "
            "frame=%5 frag=%6/%7 first64=[%8]")
            .arg(QString::fromLatin1(adcParseErrorName(err)))
            .arg(len).arg(h.captureId).arg(h.configSeq)
            .arg(h.frameNumber).arg(h.fragmentNumber).arg(h.fragmentTotal)
            .arg(head.trimmed()), true);
        return false;
    }

    // ---- 合法 ADC 包 ----
    m_lastMask = h.channelMask;
    m_lastRateKhz = h.rateKhz;
    m_lastSourceIp = srcIp;
    m_lastFragmentTotal = h.fragmentTotal;

    const qint64 now = steadyMs();
    const quint64 rxUs = steadyUs();

    FrameState &fs = m_frames[h.frameNumber];
    if (fs.total == 0) {
        noteFrameSeen(h.frameNumber);   // 第一个片到达 → 该帧号出现
        fs.total = h.fragmentTotal;
        fs.length = h.frameLength;
        fs.rateKhz = h.rateKhz;
        fs.mask = h.channelMask;
        fs.firstSeenMs = now;
    } else if (fs.total != h.fragmentTotal || fs.length != h.frameLength) {
        logThrottled(QString::fromUtf8(
            "ADC TRACE 帧头不一致 frame=%1 total %2->%3 length %4->%5")
            .arg(h.frameNumber).arg(fs.total).arg(h.fragmentTotal)
            .arg(fs.length).arg(h.frameLength), true);
    }
    fs.lastSeenMs = now;

    // first_raw_index - frame_offset 在同一帧应恒定
    const quint64 rawBase = h.firstRawIndex - quint64(h.frameOffset);
    if (!fs.rawBaseSet) {
        fs.rawBase = rawBase;
        fs.rawBaseSet = true;
    } else if (rawBase != fs.rawBase) {
        QMutexLocker lock(&m_mutex);
        ++m_counters.rawIndexMismatch;
    }

    UdpPacketStatus st = UdpPacketStatus::InOrder;

    if (h.fragmentNumber < 256 && fs.got.test(h.fragmentNumber)) {
        st = UdpPacketStatus::Duplicate;
        QMutexLocker lock(&m_mutex);
        ++m_counters.duplicate;
    } else {
        if (h.fragmentNumber < 256) {
            fs.got.set(h.fragmentNumber);
            ++fs.gotCount;
            if (fs.gotCount >= fs.total) {
                ++m_completeFrames;
                if (h.frameNumber > m_maxCompleteFrame)
                    m_maxCompleteFrame = h.frameNumber;
            }
        }

        if (!m_haveMaxKey) {
            st = UdpPacketStatus::InOrder;
        } else if (h.frameNumber < m_maxFrame) {
            st = UdpPacketStatus::Reordered;
        } else if (h.frameNumber == m_maxFrame) {
            if (h.fragmentNumber == m_maxFrag + 1)
                st = UdpPacketStatus::InOrder;
            else if (h.fragmentNumber <= m_maxFrag)
                st = UdpPacketStatus::Reordered;
            else
                st = UdpPacketStatus::GapPending;
        } else if (h.frameNumber == m_maxFrame + 1 && h.fragmentNumber == 0) {
            st = UdpPacketStatus::InOrder;
        } else {
            st = UdpPacketStatus::GapPending;
        }

        QString firstGapLog;
        if (st == UdpPacketStatus::Reordered) {
            QMutexLocker lock(&m_mutex);
            ++m_counters.reordered;
        } else if (st == UdpPacketStatus::GapPending) {
            QMutexLocker lock(&m_mutex);
            if (!m_counters.haveFirstGap) {
                m_counters.haveFirstGap = true;
                m_counters.firstGapFrame = h.frameNumber;
                m_counters.firstGapFrag = h.fragmentNumber;
                m_counters.firstGapSourceIp = srcIp;

                const qint64 pendingNow = pendingBytesProvider
                                              ? pendingBytesProvider() : 0;
                m_counters.firstGapText = QString::fromUtf8(
                    "prev=(frame=%1 frag=%2 rx_us=%3) "
                    "next=(frame=%4 frag=%5 display=%6 arrival=%7 rx_us=%8) "
                    "socket=%9 valid=%10 pending_bytes=%11")
                    .arg(m_haveLastKey ? m_lastFrame : 0)
                    .arg(m_haveLastKey ? m_lastFrag : 0)
                    .arg(m_haveLastKey ? m_lastRxUs : 0)
                    .arg(h.frameNumber)
                    .arg(h.fragmentNumber)
                    .arg(displaySeqOf(h.frameNumber, h.fragmentNumber,
                                      h.fragmentTotal))
                    .arg(arrivalOrder)
                    .arg(rxUs)
                    .arg(m_counters.socketPackets)
                    .arg(m_counters.valid)
                    .arg(pendingNow);

                firstGapLog = QString::fromUtf8("ADC TRACE FIRST GAP ")
                              + m_counters.firstGapText;
            }
        }
        if (!firstGapLog.isEmpty() && onLog)
            onLog(firstGapLog, false);

        if (!m_haveMaxKey || h.frameNumber > m_maxFrame
            || (h.frameNumber == m_maxFrame && h.fragmentNumber > m_maxFrag)) {
            m_maxFrame = h.frameNumber;
            m_maxFrag = h.fragmentNumber;
            m_haveMaxKey = true;
        }
    }

    if (h.flags & 0x10) {
        st = UdpPacketStatus::SourceError;
        QMutexLocker lock(&m_mutex);
        ++m_counters.sourceError;
    }

    m_haveLastKey = true;
    m_lastFrame = h.frameNumber;
    m_lastFrag = h.fragmentNumber;
    m_lastRxUs = rxUs;

    {
        QMutexLocker lock(&m_mutex);
        ++m_counters.valid;
        ++m_counters.bufferedPackets;
        m_counters.bufferedBytes += quint64(len);
    }

    // 逐包追踪行 (只在接收线程入环形队列, 不做磁盘 IO)
    TraceRecord r;
    r.type = 1;
    r.status = quint8(st);
    r.stageBits = 0x07;                 // socket | header | buffered
    r.channelMask = h.channelMask;
    r.captureId = h.captureId;
    r.configSeq = h.configSeq;
    r.fragmentNumber = h.fragmentNumber;
    r.fragmentTotal = h.fragmentTotal;
    r.frameNumber = h.frameNumber;
    r.displaySeq = displaySeqOf(h.frameNumber, h.fragmentNumber, h.fragmentTotal);
    r.frameOffset = h.frameOffset;
    r.packetCount = h.packetCount;
    r.datagramBytes = quint32(len);
    r.firstRawIndex = h.firstRawIndex;
    r.sourceIp = srcIp;
    r.arrivalOrder = quint32(arrivalOrder);
    r.rxUs = rxUs;
    r.blockId = blockId;
    r.blockOffset = quint64(blockOffsetInBlock);
    r.flags = h.flags;
    r.errorCode = 0;
    r.rateKhz = h.rateKhz;
    pushRecord(r);

    return true;
}

void UdpCaptureDiag::onReadError()
{
    QMutexLocker lock(&m_mutex);
    ++m_counters.readErrors;
}

// ==================== 写盘线程回调 ====================

void UdpCaptureDiag::onBlockFlushed(quint64 blockId, const QString &fileName,
                                    qint64 bytes, qint64 adcPackets, bool queued)
{
    QMutexLocker lock(&m_mutex);
    BlockInfo &b = m_blocks[blockId];
    b.fileName = fileName;
    b.bytes = bytes;
    b.adcPackets = adcPackets;
    b.queued = queued;

    m_counters.emittedPackets += quint64(qMax<qint64>(0, adcPackets));
    m_counters.emittedBytes += quint64(qMax<qint64>(0, bytes));
    ++m_counters.emittedFiles;

    if (queued) {
        m_counters.queuedPackets += quint64(qMax<qint64>(0, adcPackets));
        m_counters.queuedBytes += quint64(qMax<qint64>(0, bytes));
    } else {
        m_counters.rejectedPackets += quint64(qMax<qint64>(0, adcPackets));
        m_counters.rejectedBytes += quint64(qMax<qint64>(0, bytes));
    }
}

void UdpCaptureDiag::onBlockWritten(quint64 blockId, qint64 bytes, qint64 adcPackets)
{
    QMutexLocker lock(&m_mutex);
    auto it = m_blocks.find(blockId);
    if (it != m_blocks.end())
        it->second.written = true;
    m_counters.writtenPackets += quint64(qMax<qint64>(0, adcPackets));
    m_counters.writtenBytes += quint64(qMax<qint64>(0, bytes));
}

void UdpCaptureDiag::onBlockFailed(quint64 blockId, const QString &reason)
{
    QMutexLocker lock(&m_mutex);
    auto it = m_blocks.find(blockId);
    if (it != m_blocks.end()) {
        it->second.written = false;
        it->second.error = reason;
    }
    ++m_counters.writeErrors;
}

// ==================== 缺口收尾 ====================

void UdpCaptureDiag::emitMissingRow(quint64 frameNumber, const FrameState &fs,
                                    quint32 frag)
{
    if (fs.total == 0 || fs.length == 0)
        return;

    const quint32 channels = quint32(popcount8(fs.mask));
    if (channels == 0)
        return;
    const quint32 capacity = quint32(8192u / (3u * channels));
    if (capacity == 0 || frag >= fs.total)
        return;

    const quint32 offset = frag * capacity;
    if (offset >= fs.length)
        return;
    const quint32 count = qMin(capacity, fs.length - offset);

    TraceRecord r;
    r.type = 2;
    r.status = quint8(UdpPacketStatus::MissingFinal);
    r.stageBits = 0;                    // 该包从未到达 KPT
    r.channelMask = fs.mask;
    r.captureId = m_captureId;
    r.configSeq = m_configSeq;
    r.fragmentNumber = frag;
    r.fragmentTotal = fs.total;
    r.frameNumber = frameNumber;
    r.displaySeq = displaySeqOf(frameNumber, frag, fs.total);
    r.frameOffset = offset;
    r.packetCount = count;
    r.datagramBytes = 0;
    r.firstRawIndex = fs.rawBaseSet ? (fs.rawBase + offset) : 0;
    r.sourceIp = 0;
    r.arrivalOrder = 0;
    r.rxUs = 0;
    r.blockId = 0;
    r.blockOffset = 0;
    r.flags = (offset == 0 ? 0x01 : 0) | 0x40;
    if (offset + count == fs.length)
        r.flags |= 0x02;
    r.errorCode = 0;
    r.rateKhz = fs.rateKhz;
    pushRecord(r);
}

void UdpCaptureDiag::finalizeFrames(bool all, const QString &reason)
{
    Q_UNUSED(reason)
    const qint64 now = steadyMs();
    const int window = m_reorderWindowMs.load();

    quint64 missing = 0;
    for (auto it = m_frames.begin(); it != m_frames.end(); ) {
        FrameState &fs = it->second;
        const bool complete = (fs.gotCount >= fs.total);
        const qint64 age = now - fs.lastSeenMs;

        if (complete) {
            if (all || age > qint64(window) * 2)
                it = m_frames.erase(it);
            else
                ++it;
            continue;
        }

        if (!all && age <= window) {
            ++it;
            continue;
        }

        // 该帧的乱序等待已结束, 逐片生成 MISSING_FINAL
        ++m_framesMissingFinal;
        for (quint32 f = 0; f < fs.total; ++f) {
            if (!fs.got.test(f)) {
                emitMissingRow(it->first, fs, f);
                ++missing;
            }
        }
        it = m_frames.erase(it);
    }

    if (missing) {
        QMutexLocker lock(&m_mutex);
        m_counters.missingFinal += missing;
    }
}

void UdpCaptureDiag::noteFrameSeen(quint64 frameNumber)
{
    if (m_framesSeen == 0) {
        m_firstFrameSeen = m_lastFrameSeen = frameNumber;
        ++m_framesSeen;
        return;
    }

    ++m_framesSeen;

    if (frameNumber > m_lastFrameSeen) {
        // 帧号向前跳: 中间没出现的帧号就是整帧缺失
        const quint64 gap = frameNumber - m_lastFrameSeen - 1;
        if (gap) {
            m_frameHoles += gap;
            for (quint64 f = m_lastFrameSeen + 1;
                 f < frameNumber && int(m_frameHoleSet.size()) < kFrameHoleTrackMax;
                 ++f) {
                m_frameHoleSet.insert(f);
            }
        }
        m_lastFrameSeen = frameNumber;
        return;
    }

    if (frameNumber < m_firstFrameSeen) {
        m_firstFrameSeen = frameNumber;
        return;
    }

    // 之前跳过的帧号现在到了: 填洞
    auto it = m_frameHoleSet.find(frameNumber);
    if (it != m_frameHoleSet.end()) {
        m_frameHoleSet.erase(it);
        if (m_frameHoles)
            --m_frameHoles;
    }
}

quint64 UdpCaptureDiag::framesPendingCount() const
{
    quint64 n = 0;
    for (const auto &kv : m_frames) {
        const FrameState &fs = kv.second;
        if (fs.gotCount < fs.total)
            ++n;
    }
    return n;
}

quint64 UdpCaptureDiag::pendingFragmentCount() const
{
    quint64 n = 0;
    for (const auto &kv : m_frames) {
        const FrameState &fs = kv.second;
        if (fs.gotCount < fs.total)
            n += quint64(fs.total - fs.gotCount);
    }
    return n;
}

void UdpCaptureDiag::computeCurrentGap(quint64 &frame, quint32 &frag, bool &has) const
{
    has = false;
    frame = 0;
    frag = 0;
    for (const auto &kv : m_frames) {
        const FrameState &fs = kv.second;
        if (fs.gotCount >= fs.total)
            continue;
        for (quint32 f = 0; f < fs.total; ++f) {
            if (!fs.got.test(f)) {
                has = true;
                frame = kv.first;
                frag = f;
                return;
            }
        }
    }
}

// ==================== 1 秒摘要 ====================

void UdpCaptureDiag::tick()
{
    if (!m_runActive)
        return;

    finalizeFrames(false, QString::fromUtf8("乱序等待窗口结束"));
    const QString s = buildSummary();
    if (onSummary)
        onSummary(s);

    // 界面链路曲线采样 (1Hz): 板端帧号由界面用 ADC:STATUS 的 points/N 推算
    emitLinkSample();

    // 非法包按原因分组, 有数据时单独提示一次
    QString reasons;
    {
        QMutexLocker lock(&m_mutex);
        for (int i = 1; i < int(AdcParseError::Count); ++i) {
            if (m_counters.invalidByReason[i]) {
                if (!reasons.isEmpty())
                    reasons += ", ";
                reasons += QString("%1=%2")
                               .arg(QString::fromLatin1(
                                        adcParseErrorName(AdcParseError(i))))
                               .arg(m_counters.invalidByReason[i]);
            }
        }
    }
    if (!reasons.isEmpty() && onLog)
        onLog(QString("ADC TRACE invalid_by_reason: ") + reasons, true);
}

void UdpCaptureDiag::emitLinkSample()
{
    if (!onLinkSample)
        return;

    LinkSample ls;
    ls.utcMs            = QDateTime::currentMSecsSinceEpoch();
    ls.captureId        = m_captureId;
    ls.configSeq        = m_configSeq;
    ls.mask             = m_lastMask;
    ls.maxFrame         = m_haveMaxKey ? m_maxFrame : 0;
    ls.maxCompleteFrame = m_maxCompleteFrame;
    ls.completeFrames   = m_completeFrames;
    ls.pendingFragments = pendingFragmentCount();
    ls.pendingBytes     = pendingBytesProvider ? pendingBytesProvider() : 0;
    ls.traceOverflow    = m_traceOverflow;
    ls.firstFrame       = m_firstFrameSeen;
    ls.lastFrame        = m_lastFrameSeen;
    ls.framesSeen       = m_framesSeen;
    ls.frameHoles       = m_frameHoles;
    ls.firstHole        = m_frameHoleSet.empty() ? 0 : *m_frameHoleSet.begin();
    ls.framesMissingFinal = m_framesMissingFinal;
    ls.framesPending    = framesPendingCount();
    {
        QMutexLocker lock(&m_mutex);
        ls.missingFinal  = m_counters.missingFinal;
        ls.socketPackets = m_counters.socketPackets;
        ls.validPackets  = m_counters.valid;
        ls.duplicate     = m_counters.duplicate;
        ls.emittedPackets = m_counters.emittedPackets;
        ls.queuedPackets  = m_counters.queuedPackets;
        ls.writtenPackets = m_counters.writtenPackets;
        ls.rejectedPackets= m_counters.rejectedPackets;
        ls.writeErrors    = m_counters.writeErrors;
        ls.invalid        = m_counters.invalid;
        ls.readErrors     = m_counters.readErrors;
    }
    ls.fragmentTotal = m_lastFragmentTotal;
    onLinkSample(ls);
}

QString UdpCaptureDiag::buildSummary() const
{
    Counters c;
    {
        QMutexLocker lock(&m_mutex);
        c = m_counters;
    }

    const qint64 pending = pendingBytesProvider ? pendingBytesProvider() : 0;

    quint64 gapFrame = 0;
    quint32 gapFrag = 0;
    bool hasGap = false;
    computeCurrentGap(gapFrame, gapFrag, hasGap);

    return QString::fromUtf8(
               "ADC TRACE capture=%1 cfg=%2 mask=0x%3 socket=%4 bytes=%5 "
               "read_errors=%6 valid=%7 invalid=%8 non_adc=%9 buffered=%10 "
               "emitted=%11/%12 queued=%13 rejected=%14 written=%15/%16 "
               "pending_bytes=%17 trace_overflow=%18 gap_pending=%19 "
               "missing_final=%20 duplicate=%21 reordered=%22 source_error=%23 "
               "raw_idx_mismatch=%24 first_gap=(%25,%26) first_gap_src=%27 "
               "frames=[%28..%29] seen=%30 holes=%31 first_hole=%32 "
               "frames_missing=%33 frames_pending=%34")
        .arg(m_captureId)
        .arg(m_configSeq)
        .arg(m_lastMask, 2, 16, QLatin1Char('0'))
        .arg(c.socketPackets).arg(c.socketBytes).arg(c.readErrors)
        .arg(c.valid).arg(c.invalid).arg(c.nonAdc)
        .arg(c.bufferedPackets)
        .arg(c.emittedPackets).arg(c.emittedFiles)
        .arg(c.queuedPackets).arg(c.rejectedPackets)
        .arg(c.writtenPackets).arg(c.writtenBytes)
        .arg(pending)
        .arg(m_traceOverflow)
        .arg(hasGap ? 1 : 0)
        .arg(c.missingFinal)
        .arg(c.duplicate).arg(c.reordered).arg(c.sourceError)
        .arg(c.rawIndexMismatch)
        .arg(hasGap ? gapFrame : 0)
        .arg(hasGap ? gapFrag : 0)
        .arg(!c.haveFirstGap ? 0 : c.firstGapSourceIp, 8, 16, QLatin1Char('0'))
        .arg(m_firstFrameSeen)
        .arg(m_lastFrameSeen)
        .arg(m_framesSeen)
        .arg(m_frameHoles)
        .arg(m_frameHoleSet.empty() ? 0 : *m_frameHoleSet.begin())
        .arg(m_framesMissingFinal)
        .arg(framesPendingCount());
}

void UdpCaptureDiag::logThrottled(const QString &msg, bool isError)
{
    const qint64 now = steadyMs();
    if (!isError && now - m_lastWarnMs < 1000)
        return;
    m_lastWarnMs = now;
    if (onLog)
        onLog(msg, isError);
}

// ==================== 追踪环形队列/写线程 ====================

void UdpCaptureDiag::encodeRecord(const TraceRecord &r,
                                  std::array<quint8, kRecordSize> &out)
{
    std::memset(out.data(), 0, kRecordSize);
    quint8 *p = out.data();

    auto put16 = [](quint8 *d, quint16 v) {
        d[0] = quint8(v & 0xFF); d[1] = quint8((v >> 8) & 0xFF);
    };
    auto put32 = [](quint8 *d, quint32 v) {
        d[0] = quint8(v); d[1] = quint8(v >> 8);
        d[2] = quint8(v >> 16); d[3] = quint8(v >> 24);
    };
    auto put64 = [](quint8 *d, quint64 v) {
        for (int i = 0; i < 8; ++i)
            d[i] = quint8((v >> (8 * i)) & 0xFF);
    };

    put32(p + 0,  kTraceMagic);         // magic
    put16(p + 4,  1);                   // version
    p[6] = r.type;
    p[7] = r.status;
    put16(p + 8,  r.stageBits);
    put16(p + 10, r.channelMask);
    put32(p + 12, r.captureId);
    put32(p + 16, r.configSeq);
    put32(p + 20, r.fragmentNumber);
    put32(p + 24, r.fragmentTotal);
    put64(p + 28, r.frameNumber);
    put64(p + 36, r.displaySeq);
    put32(p + 44, r.frameOffset);
    put32(p + 48, r.packetCount);
    put32(p + 52, r.datagramBytes);
    put64(p + 56, r.firstRawIndex);
    put32(p + 64, r.sourceIp);
    put32(p + 68, r.arrivalOrder);
    put64(p + 72, r.rxUs);
    put64(p + 80, r.blockId);
    put64(p + 88, r.blockOffset);
    put32(p + 96, r.flags);
    put32(p + 100, r.errorCode);
    put32(p + 120, r.rateKhz);
}

void UdpCaptureDiag::pushRecord(const TraceRecord &rec)
{
    if (!m_traceActive || m_traceFileFailed.load())
        return;

    const quint64 w = m_ringWrite.load(std::memory_order_relaxed);
    const quint64 r = m_ringRead.load(std::memory_order_acquire);
    if (w - r >= m_ringCapacity) {
        ++m_traceOverflow;
        return;
    }
    encodeRecord(rec, m_ring[size_t(w & (m_ringCapacity - 1))]);
    m_ringWrite.store(w + 1, std::memory_order_release);
}

void UdpCaptureDiag::traceWriterLoop()
{
    std::vector<std::array<quint8, kRecordSize>> batch;
    batch.reserve(4096);

    while (!m_stop.load()) {
        const quint64 r = m_ringRead.load(std::memory_order_acquire);
        const quint64 w = m_ringWrite.load(std::memory_order_acquire);
        if (r == w) {
            QMutexLocker lock(&m_waitMutex);
            m_waitCv.wait(&m_waitMutex, 20);
            continue;
        }

        const quint64 n = qMin<quint64>(w - r, 4096);
        batch.clear();
        for (quint64 i = 0; i < n; ++i)
            batch.push_back(m_ring[size_t((r + i) & (m_ringCapacity - 1))]);

        {
            QMutexLocker lock(&m_fileMutex);
            if (m_traceFileOpen && m_traceFile) {
                const qint64 want = qint64(n) * kRecordSize;
                const qint64 got = m_traceFile->write(
                    reinterpret_cast<const char *>(batch.data()), want);
                if (got != want) {
                    m_traceFileFailed.store(true);
                    m_traceFileOpen = false;
                    if (onLog)
                        onLog(QString::fromUtf8(
                                  "ADC TRACE sidecar 写入失败: %1")
                                  .arg(m_traceFile->errorString()), true);
                } else {
                    m_traceFileBytes.fetch_add(quint64(got));
                }
            }
        }
        m_ringRead.store(r + n, std::memory_order_release);
    }

    // 线程退出前把剩余记录清空 (文件已关闭则仅推进读指针)
    const quint64 w = m_ringWrite.load(std::memory_order_acquire);
    m_ringRead.store(w, std::memory_order_release);
}

// ==================== 文件输出 ====================

bool UdpCaptureDiag::openTraceFile(const QString &saveDir)
{
    if (saveDir.trimmed().isEmpty()) {
        if (onLog)
            onLog(QString::fromUtf8("ADC TRACE 未设置保存目录, 逐包 sidecar 关闭"), true);
        return false;
    }

    const QString stamp =
        QDateTime::currentDateTime().toString("yyyyMMdd_HHmmss_zzz");
    m_traceDir = QDir(saveDir).absoluteFilePath(
        QString("kpt_trace/run_%1_capture%2_cfg%3").arg(stamp));

    if (!QDir().mkpath(m_traceDir)) {
        if (onLog)
            onLog(QString::fromUtf8("ADC TRACE 无法创建目录 %1").arg(m_traceDir), true);
        return false;
    }

    QMutexLocker lock(&m_fileMutex);
    if (!m_traceFile)
        m_traceFile = new QFile();
    m_traceFile->setFileName(QDir(m_traceDir).absoluteFilePath("packets.bin"));
    if (!m_traceFile->open(QIODevice::WriteOnly | QIODevice::Truncate)) {
        if (onLog)
            onLog(QString::fromUtf8("ADC TRACE 无法创建 %1: %2")
                      .arg(m_traceFile->fileName(), m_traceFile->errorString()), true);
        return false;
    }

    // 64 B 文件头
    quint8 header[64];
    std::memset(header, 0, sizeof(header));
    std::memcpy(header, "KPTTRC1\0", 8);
    auto put32 = [](quint8 *d, quint32 v) {
        d[0] = quint8(v); d[1] = quint8(v >> 8);
        d[2] = quint8(v >> 16); d[3] = quint8(v >> 24);
    };
    auto put64 = [](quint8 *d, quint64 v) {
        for (int i = 0; i < 8; ++i)
            d[i] = quint8((v >> (8 * i)) & 0xFF);
    };
    put32(header + 8,  kRecordSize);
    put32(header + 12, 1);                       // version
    put64(header + 16, quint64(QDateTime::currentMSecsSinceEpoch()) * 1000ull);
    put32(header + 24, quint32(m_reorderWindowMs.load()));
    put32(header + 28, quint32(m_ringCapacity));
    put64(header + 32, steadyUs());              // 记录 rxUs 的同一时钟起点

    if (m_traceFile->write(reinterpret_cast<const char *>(header),
                           sizeof(header)) != qint64(sizeof(header))) {
        m_traceFile->close();
        if (onLog)
            onLog(QString::fromUtf8("ADC TRACE 写文件头失败: %1")
                      .arg(m_traceFile->errorString()), true);
        return false;
    }

    m_traceFileBytes.store(0);
    m_traceFileOpen = true;
    return true;
}

void UdpCaptureDiag::closeTraceFile()
{
    QMutexLocker lock(&m_fileMutex);
    if (m_traceFile && m_traceFileOpen) {
        m_traceFile->flush();
        m_traceFile->close();
    }
    m_traceFileOpen = false;
}

void UdpCaptureDiag::writeBlocksCsv()
{
    if (m_traceDir.isEmpty())
        return;

    QFile f(QDir(m_traceDir).absoluteFilePath("blocks.csv"));
    if (!f.open(QIODevice::WriteOnly | QIODevice::Text | QIODevice::Truncate))
        return;

    QTextStream ts(&f);
    ts << "block_id,file_name,bytes,adc_packets,emitted,queued,written,error\n";

    QMutexLocker lock(&m_mutex);
    for (const auto &kv : m_blocks) {
        const BlockInfo &b = kv.second;
        ts << kv.first << ','
           << b.fileName << ','
           << b.bytes << ','
           << b.adcPackets << ','
           << 1 << ','
           << (b.queued ? 1 : 0) << ','
           << (b.written ? 1 : 0) << ','
           << b.error << '\n';
    }
}

// ==================== 合成包自测 ====================

namespace {

void putBe16(QByteArray &b, int off, quint16 v)
{
    b[off] = char((v >> 8) & 0xFF); b[off + 1] = char(v & 0xFF);
}
void putBe32(QByteArray &b, int off, quint32 v)
{
    b[off] = char((v >> 24) & 0xFF); b[off + 1] = char((v >> 16) & 0xFF);
    b[off + 2] = char((v >> 8) & 0xFF); b[off + 3] = char(v & 0xFF);
}
void putBe64(QByteArray &b, int off, quint64 v)
{
    putBe32(b, off, quint32(v >> 32));
    putBe32(b, off + 4, quint32(v & 0xFFFFFFFFu));
}

/// 按文档构造一个合法 ADC 应用报文 (样本填 0)
QByteArray makeAdcPacket(quint8 mask, quint32 captureId, quint32 configSeq,
                         quint64 frame, quint32 frag, quint32 frameLength,
                         quint8 extraFlags, quint64 firstRaw, quint32 rateKhz)
{
    const int channels = popcount8(mask);
    if (channels == 0)
        return QByteArray();
    const quint32 capacity = 8192u / (3u * quint32(channels));
    const quint32 total = (frameLength + capacity - 1) / capacity;
    const quint32 offset = frag * capacity;
    const quint32 count = qMin(capacity, frameLength - offset);
    const quint32 payload = 64u + quint32(3 * channels) * count;

    quint8 flags = quint8(0x40 | extraFlags);
    if (offset == 0) flags |= 0x01;
    if (offset + count == frameLength) flags |= 0x02;

    QByteArray b(int(payload), '\0');
    putBe16(b, 0, 0x5A5A);
    b[2] = 5;
    b[3] = char(flags);
    putBe16(b, 4, 64);
    b[6] = char(mask);
    b[7] = 1;
    putBe32(b, 8, captureId);
    putBe32(b, 12, configSeq);
    putBe64(b, 16, frame);
    putBe32(b, 24, frag);
    putBe32(b, 28, total);
    putBe32(b, 32, offset);
    putBe32(b, 36, count);
    putBe32(b, 40, frameLength);
    putBe32(b, 44, rateKhz);
    putBe64(b, 48, 5000000000ull);
    putBe64(b, 56, firstRaw);
    return b;
}

} // namespace

bool UdpCaptureDiag::runSelfTest(QString &report)
{
    int pass = 0;
    int fail = 0;
    QStringList failures;

    auto check = [&](bool cond, const QString &name) {
        if (cond) {
            ++pass;
        } else {
            ++fail;
            failures << name;
        }
    };
    auto counters = [&]() -> Counters {
        QMutexLocker lock(&m_mutex);
        return m_counters;
    };

    const bool savedRun = m_runActive;
    const bool savedTrace = m_traceActive;
    m_runActive = true;
    m_traceActive = false;      // 自测不落 sidecar
    resetSessionState();

    const QHostAddress src(QStringLiteral("169.254.77.120"));
    auto feed = [&](const QByteArray &p) {
        return onRawDatagram(reinterpret_cast<const quint8 *>(p.constData()),
                             p.size(), src, 1, 0);
    };

    QByteArray p0 = makeAdcPacket(0x01, 1, 7, 1, 0, 30000, 0, 1000ull, 125000);
    QByteArray p1 = makeAdcPacket(0x01, 1, 7, 1, 1, 30000, 0, 1000ull, 125000);

    // 1) 顺序
    check(feed(p0), "in-order p0 accepted");
    check(feed(p1), "in-order p1 accepted");
    check(counters().valid == 2, "valid==2 after p0,p1");
    check(!counters().haveFirstGap, "no gap after p0,p1");

    // 2) 跳号 → GAP_PENDING
    QByteArray p3 = makeAdcPacket(0x01, 1, 7, 1, 3, 30000, 0, 1000ull, 125000);
    check(feed(p3), "gap p3 accepted");
    check(counters().haveFirstGap, "first gap recorded");

    // 3) 迟到补齐 → REORDERED
    QByteArray p2 = makeAdcPacket(0x01, 1, 7, 1, 2, 30000, 0, 1000ull, 125000);
    check(feed(p2), "late p2 accepted");
    check(counters().reordered == 1, "reordered==1");

    // 4) 重复
    check(feed(p2), "duplicate p2 accepted");
    check(counters().duplicate == 1, "duplicate==1");

    // 5) 乱序窗口结束 → MISSING_FINAL (缺 frag 4..10 共 7 片)
    finalizeFrames(true, QStringLiteral("selftest"));
    check(counters().missingFinal == 7, "missing_final==7");
    check(m_framesMissingFinal == 1, "frames_missing_final==1");

    // 6) config 变化 → 新会话, 计数清零
    QByteArray q0 = makeAdcPacket(0x01, 1, 8, 1, 0, 30000, 0, 5000ull, 125000);
    check(feed(q0), "new config accepted");
    check(counters().valid == 1, "counters reset on config change");
    check(m_configSeq == 8, "session config==8");

    // 7) 源端错误位
    QByteArray se = makeAdcPacket(0x01, 1, 8, 1, 1, 30000, 0x10, 5000ull, 125000);
    check(feed(se), "source-error packet accepted");
    check(counters().sourceError == 1, "source_error==1");

    // 8) 长度非法 (截掉 1 字节) → INVALID_HEADER / PAYLOAD_LENGTH
    QByteArray bad = makeAdcPacket(0x01, 1, 8, 1, 2, 30000, 0, 5000ull, 125000);
    bad.chop(1);
    check(!feed(bad), "bad length rejected");
    check(counters().invalid == 1, "invalid==1");
    check(counters().invalidByReason[int(AdcParseError::PayloadLength)] == 1,
          "invalid reason PAYLOAD_LENGTH");

    // 9) 尾短帧: frame_length=27000 → total=10, 末片 packet_count=2430
    AdcPacketHeader h;
    QByteArray tail = makeAdcPacket(0x01, 1, 8, 2, 9, 27000, 0, 9000ull, 125000);
    check(parseHeader(reinterpret_cast<const quint8 *>(tail.constData()),
                      tail.size(), h) == AdcParseError::None, "tail frame parses");
    check(h.fragmentTotal == 10, "tail fragment_total==10");
    check(h.packetCount == 2430, "tail packet_count==2430");
    check((h.flags & 0x02) != 0, "tail last flag set");
    check(feed(tail), "tail frame accepted");

    // 10) mask 变化 + config 变化 → 新会话
    QByteArray m3 = makeAdcPacket(0x03, 1, 9, 1, 0, 30000, 0, 1ull, 125000);
    check(feed(m3), "mask=0x03 packet accepted");
    check(m_lastMask == 0x03, "session mask==0x03");
    check(h.fragmentTotal != 0, "sanity");

    // 10b) 帧号跳号(整帧缺失)统计: 帧1→帧2→帧4(跳过3)→帧3补齐
    QByteArray g2 = makeAdcPacket(0x03, 1, 9, 2, 0, 30000, 0, 1ull, 125000);
    QByteArray g4 = makeAdcPacket(0x03, 1, 9, 4, 0, 30000, 0, 1ull, 125000);
    QByteArray g3 = makeAdcPacket(0x03, 1, 9, 3, 0, 30000, 0, 1ull, 125000);
    check(feed(g2), "frame2 accepted");
    check(feed(g4), "frame4 accepted");
    check(m_frameHoles == 1, "frame hole detected");
    check(!m_frameHoleSet.empty() && *m_frameHoleSet.begin() == 3, "first hole==3");
    check(feed(g3), "frame3 accepted (fills hole)");
    check(m_frameHoles == 0, "frame hole filled");

    // 11) flags bit6 必须为 1
    QByteArray f6 = makeAdcPacket(0x01, 1, 9, 1, 0, 30000, 0, 1ull, 125000);
    f6[3] = char(quint8(f6[3]) & ~0x40);
    check(parseHeader(reinterpret_cast<const quint8 *>(f6.constData()),
                      f6.size(), h) == AdcParseError::FlagBit6, "flag bit6 enforced");

    m_runActive = false;
    m_traceActive = false;
    resetSessionState();
    m_runActive = savedRun;
    m_traceActive = savedTrace;

    report = QString::fromUtf8("ADC DIAG SELFTEST pass=%1 fail=%2 %3")
                 .arg(pass).arg(fail)
                 .arg(fail == 0 ? QStringLiteral("OK")
                                : QStringLiteral("FAILED: ") + failures.join(", "));
    return fail == 0;
}

void UdpCaptureDiag::writeSummaryFile(const QString &reason)
{
    if (m_traceDir.isEmpty())
        return;

    QFile f(QDir(m_traceDir).absoluteFilePath("summary.txt"));
    if (!f.open(QIODevice::WriteOnly | QIODevice::Text | QIODevice::Truncate))
        return;

    bool haveFirstGap = false;
    QString firstGapText;
    {
        QMutexLocker lock(&m_mutex);
        haveFirstGap = m_counters.haveFirstGap;
        firstGapText = m_counters.firstGapText;
    }

    QTextStream ts(&f);
    ts << "reason: " << reason << "\n";
    ts << "start_utc_ms: " << m_runStartUtcMs << "\n";
    ts << "end_utc_ms: " << QDateTime::currentMSecsSinceEpoch() << "\n";
    ts << "reorder_window_ms: " << m_reorderWindowMs.load() << "\n";
    ts << "trace_bytes: " << m_traceFileBytes.load() << "\n";
    ts << "trace_overflow: " << m_traceOverflow << "\n";
    ts << "first_gap: " << (haveFirstGap ? firstGapText
                                         : QStringLiteral("none")) << "\n";
    ts << "summary: " << buildSummary() << "\n";
}
