#include "udp_receiver.h"

#include "udp_capture_diag.h"

#include <QDateTime>
#include <QDebug>
#include <cstring>
#include <new>

// ==================== 构造/析构 ====================

UdpReceiver::UdpReceiver(QObject *parent) : QObject(parent)
{
    m_sock = new QUdpSocket(this);
    connect(m_sock, &QUdpSocket::readyRead, this, &UdpReceiver::onReadyRead);

    m_pruneTimer = new QTimer(this);
    m_pruneTimer->setInterval(SESSION_TIMEOUT_MS);
    connect(m_pruneTimer, &QTimer::timeout, this, &UdpReceiver::pruneStaleSessions);

    // 每秒统计一次最近 1 秒的接收速率
    m_rateTimer = new QTimer(this);
    m_rateTimer->setInterval(RATE_WINDOW_MS);
    m_rateTimer->setTimerType(Qt::PreciseTimer);
    connect(m_rateTimer, &QTimer::timeout, this, &UdpReceiver::onRateTick);

    // 裸数据落盘时机: 块攒满随时触发; 数据流空闲 200ms 或单块驻留 10s 时由
    // 本定时器触发的空闲检查落盘 (不能用"每 200ms 强制落盘", 否则 4 GiB 块永远攒不满)
    m_rawFlushTimer = new QTimer(this);
    m_rawFlushTimer->setSingleShot(false);
    m_rawFlushTimer->setInterval(RAW_FLUSH_CHECK_MS);
    connect(m_rawFlushTimer, &QTimer::timeout, this, &UdpReceiver::onRawIdleCheck);

    // 乒乓双缓冲不在此预分配: 在 ADC:START 前按块大小准备, STOP 排空后释放,
    // 空闲时不占用 2×块大小内存。首包路径有兜底预分配 (见 handleRawDatagram)。
    m_dgBuffer.resize(65536);   // UDP 数据报上限, 复用以避免逐包分配
}

UdpReceiver::~UdpReceiver()
{
    close();
}

// ==================== 生命周期 ====================

void UdpReceiver::setRawBlockSize(qint64 bytes)
{
    // 只记录块大小; 实际预分配在 ADC:START (prepareRawBuffers) 或首包兜底处完成
    m_rawBlockBytes = qBound<qint64>(RAW_BLOCK_MIN, bytes, RAW_BLOCK_MAX);
}

void UdpReceiver::setRawBufferCount(int count)
{
    m_bufferCount = qBound(2, count, 8);
}

bool UdpReceiver::bind(quint16 port, const QHostAddress &addr)
{
    close();
    m_rawPackets = m_rawBytes = m_rawFiles = m_readErrors = 0;
    m_sinkDropped = m_sinkDroppedBytes = 0;
    m_bufferStarved = m_bufferStarvedBytes = 0;
    m_frameFallbacks = m_unknownFrames = m_outOfRange = m_truncated = 0;

    if (!m_sock->bind(addr, port)) {
        if (onLog) onLog(QString("UDP 绑定端口 %1 失败: %2")
                             .arg(port).arg(m_sock->errorString()));
        return false;
    }

    // 高速接收必须加大内核接收缓冲区, 否则 readyRead 处理稍慢就会丢包。
    // 3 GB/s 时 256 MiB 约 85ms 缓冲; 实际生效值以日志打印为准。
    // NOTE: 必须在 bind 之后设置 (bind 前没有底层 socket 描述符)。
    constexpr int kRcvBuf = 256 * 1024 * 1024;  // 256 MiB
    m_sock->setSocketOption(
        QAbstractSocket::ReceiveBufferSizeSocketOption, kRcvBuf);
    const int applied = m_sock->socketOption(
        QAbstractSocket::ReceiveBufferSizeSocketOption).toInt();

    m_pruneTimer->start();
    m_rateWindowMs = QDateTime::currentMSecsSinceEpoch();
    m_rateBytes    = 0;
    m_rateTimer->start();

    if (onLog) {
        onLog(QString("UDP 监听端口 %1 (接收缓冲 %2 MiB, 落盘块 %3 MiB)")
                  .arg(m_sock->localPort())
                  .arg(applied / (1024 * 1024))
                  .arg(m_rawBlockBytes / (1024 * 1024)));
    }
    return true;
}

void UdpReceiver::flushPending()
{
    flushRawBuffer();
}

void UdpReceiver::close()
{
    // 端口关闭前把裸数据缓冲区剩余内容交付出去
    flushRawBuffer();

    // 未完成的会话按残缺文件收尾 (写 .incomplete + 缺块清单), 不再静默丢弃
    if (!m_sessions.isEmpty()) {
        const QList<uint32_t> ids = m_sessions.keys();
        for (uint32_t id : ids)
            finalizeSession(id, false, QString::fromUtf8("接收器关闭"));
    }

    if (m_rawPackets && onLog) {
        onLog(QString("UDP FINAL packets=%1 bytes=%2 files=%3 read_errors=%4 "
                      "drop=%5 fallback=%6 unknown=%7 truncated=%8")
                  .arg(m_rawPackets).arg(m_rawBytes).arg(m_rawFiles)
                  .arg(m_readErrors).arg(m_sinkDropped).arg(m_frameFallbacks)
                  .arg(m_unknownFrames).arg(m_truncated));
    }

    if (m_pruneTimer) m_pruneTimer->stop();
    if (m_rateTimer)  m_rateTimer->stop();
    if (m_rawFlushTimer) m_rawFlushTimer->stop();
    if (m_sock)
        m_sock->close();
    m_sessions.clear();

    m_rateBytes    = 0;
    m_rateWindowMs = 0;
}

bool UdpReceiver::isListening() const
{
    return m_sock && m_sock->state() == QAbstractSocket::BoundState;
}

quint16 UdpReceiver::localPort() const
{
    return m_sock ? m_sock->localPort() : 0;
}

// ==================== 接收 ====================

void UdpReceiver::onReadyRead()
{
    // 限制单批处理量, 避免长时间占用接收线程事件循环。
    // 复用 m_dgBuffer, 避免每秒数万次 QByteArray 堆分配。
    int processed = 0;
    while (m_sock->hasPendingDatagrams()
           && processed < MAX_DATAGRAMS_PER_READ) {
        const qint64 n = m_sock->readDatagram(m_dgBuffer.data(),
                                              m_dgBuffer.size(),
                                              &m_sender, nullptr);
        if (n < 0) {
            ++m_readErrors;
            if (m_diag)
                m_diag->onReadError();
            break;
        }
        if (n == m_dgBuffer.size())
            ++m_truncated;   // IPv4 UDP 最大 65507, 达到缓冲上限说明被截断

        // 零拷贝视图, 仅在本次 dispatch 调用期间有效
        const QByteArray dg = QByteArray::fromRawData(
            m_dgBuffer.constData(), static_cast<int>(n));
        dispatchDatagram(dg);
        ++processed;
    }

    // 还有积压 → 让出事件循环, 下一轮继续
    if (m_sock->hasPendingDatagrams())
        QTimer::singleShot(0, this, &UdpReceiver::onReadyRead);
}

void UdpReceiver::dispatchDatagram(const QByteArray &dg)
{
    if (dg.size() < 2)
        return;

    const auto *raw = reinterpret_cast<const uint8_t *>(dg.constData());
    const uint16_t stx = (uint16_t(raw[0]) << 8) | raw[1];

    if (stx == comm::STX_DATA) {
        if (handleDataFrame(raw, static_cast<int>(dg.size())))
            return;
        // 帧校验失败 → 回落到裸数据, 避免真实数据恰好以 A5 A5 开头时被吞掉
    }

    // 文本控制行: 直接按字节前缀判断, 避免对每个大数据报做 UTF-8 解码
    if (dg.startsWith("file_start") || dg.startsWith("file_end")) {
        handleTextLine(QString::fromUtf8(dg));
        return;
    }

    // 其余 (含串口工具裸发) 按裸数据处理
    handleRawDatagram(dg);
}

// ==================== 文本行 (file_start / file_end) ====================

void UdpReceiver::handleTextLine(const QString &rawLine)
{
    QString line = rawLine;
    while (line.endsWith('\r') || line.endsWith('\n'))
        line.chop(1);

    const int sp = line.indexOf(' ');
    const QString tag  = (sp < 0) ? line : line.left(sp);
    const QString data = (sp < 0) ? QString() : line.mid(sp + 1);

    if (tag == "file_start") {
        // file_start <transferId>,<filename>,<totalSize>
        const int c1 = data.indexOf(',');
        const int c2 = data.lastIndexOf(',');
        if (c1 < 0 || c2 <= c1) {
            if (onLog) onLog(QString("UDP: file_start 参数非法: %1").arg(line));
            return;
        }

        const uint32_t id   = data.left(c1).toUInt();
        const QString  name = data.mid(c1 + 1, c2 - c1 - 1);
        qint64         size = data.mid(c2 + 1).toLongLong();
        if (size < 0)
            size = -1;

        // 同一 transferId 重复 file_start: 先把旧会话按残缺收尾, 避免覆盖丢数据
        if (m_sessions.contains(id))
            finalizeSession(id, false, QString::fromUtf8("重复 file_start"));

        const qint64 nowMs = QDateTime::currentMSecsSinceEpoch();

        Session s;
        s.fileName       = name;
        s.totalSize      = size;
        s.lastActive     = nowMs;
        s.lastProgressMs = nowMs;

        // 边收边写: 立即在写盘线程建立 <name>.part, 内存中不再缓存整文件
        if (fileSink.openFile) {
            s.sinkOpen = fileSink.openFile(id, name, size);
            if (!s.sinkOpen) {
                ++m_sinkDropped;
                logThrottled(QString::fromUtf8(
                    "UDP: 文件 %1 无法落盘 (队列/磁盘不可用), 本次接收将标记为残缺")
                    .arg(name));
            }
        }
        m_sessions[id] = s;

        if (onLog) onLog(QString("UDP: 开始接收文件 [%1] %2 (%3 bytes)")
                             .arg(id).arg(name).arg(size));
        if (onReceiveProgress)
            onReceiveProgress(name, 0, size);

    } else if (tag == "file_end") {
        finalizeSession(data.toUInt(), true, QString());
    }
}

// ==================== 裸数据 (串口/网络调试工具直接发送) ====================

void UdpReceiver::handleRawDatagram(const QByteArray &dg)
{
    noteRxPacket(dg.size());
    ++m_rawPackets;
    m_rawBytes += static_cast<quint64>(dg.size());

    // 从定长缓冲池取一块来装填; 池空说明写盘还没归还, 等待(背压)或超时丢弃
    if (!m_haveFill) {
        if (!acquireFillBuffer()) {
            ++m_bufferStarved;
            m_bufferStarvedBytes += static_cast<quint64>(dg.size());
            logThrottled(QString::fromUtf8(
                "UDP: 缓冲池无空闲块 (写盘跟不上), 丢弃报文 %1 bytes (累计 %2)")
                .arg(dg.size()).arg(m_bufferStarved));
            return;
        }
        m_haveFill = true;
        m_curBlockId = ++m_blockSeq;
        m_curBlockAdcPackets = 0;
        m_rawBlockStartMs = QDateTime::currentMSecsSinceEpoch();
    }

    // 逐包诊断: 在任何拷贝/落盘之前记下唯一键、块号与块内偏移
    if (m_diag) {
        const bool adc = m_diag->onRawDatagram(
            reinterpret_cast<const quint8 *>(dg.constData()),
            static_cast<int>(dg.size()), m_sender,
            m_curBlockId, static_cast<qint64>(m_fillBuf.size()));
        if (adc)
            ++m_curBlockAdcPackets;
    }

    m_fillBuf.append(dg);
    m_lastRawDataMs = QDateTime::currentMSecsSinceEpoch();

    if (m_fillBuf.size() >= m_rawBlockBytes) {
        flushRawBuffer();          // 满一块立即交付
    } else if (m_rawFlushTimer && !m_rawFlushTimer->isActive()) {
        m_rawFlushTimer->start();  // 空闲/超龄检查
    }
}

// ---------------------------------------------------------------------------
// 裸数据空闲检查 (50ms 一次):
//   - 数据流空闲超过 200ms → 落盘 (低速/间歇流及时落盘);
//   - 当前块已连续接收 10s 仍未攒满 → 落盘 (避免低速连续流把块长期留在内存);
//   - 攒满块大小由 handleRawDatagram 直接触发, 不依赖本定时器。
// ---------------------------------------------------------------------------
void UdpReceiver::onRawIdleCheck()
{
    if (!m_haveFill || m_fillBuf.isEmpty()) {
        if (m_rawFlushTimer)
            m_rawFlushTimer->stop();
        return;
    }

    const qint64 now = QDateTime::currentMSecsSinceEpoch();
    if (now - m_lastRawDataMs >= RAW_FLUSH_MS
        || now - m_rawBlockStartMs >= RAW_MAX_BLOCK_AGE_MS) {
        flushRawBuffer();
    }
}

void UdpReceiver::flushRawBuffer()
{
    if (m_rawFlushTimer)
        m_rawFlushTimer->stop();

    if (!m_haveFill || m_fillBuf.isEmpty()) {
        // 空块直接归还池
        if (m_haveFill) {
            returnBufferToFree(std::move(m_fillBuf));
            m_haveFill = false;
        }
        return;
    }

    const QString name = QString("udp_%1_%2.dat")
        .arg(QDateTime::currentDateTime().toString("yyyyMMdd_HHmmss_zzz"))
        .arg(++m_rawFileSeq);

    const quint64 blockId = m_curBlockId;
    const qint64 adcPackets = m_curBlockAdcPackets;
    const qint64 bytes = m_fillBuf.size();
    m_curBlockAdcPackets = 0;

    // 显式所有权转移: 写盘线程接受时 move 走 m_fillBuf (池中少一块),
    // 写完/失败后通过 onBlockReturned 归还; 拒绝时数据仍在这里, 直接丢弃并归还。
    ++m_inFlight;
    bool ok = false;
    if (fileSink.writeBlock)
        ok = fileSink.writeBlock(name, m_fillBuf, blockId, adcPackets);

    if (ok) {
        ++m_rawFiles;
        // m_fillBuf 已被 move, 保持空; 缓冲在写线程手里, 等回调归还
    } else {
        --m_inFlight;
        ++m_sinkDropped;
        m_sinkDroppedBytes += static_cast<quint64>(bytes);
        logThrottled(QString::fromUtf8(
            "UDP: 写盘队列/磁盘不可用, 丢弃数据块 %1 (%2 bytes)")
            .arg(name).arg(bytes));
        m_fillBuf.clear();
    }
    m_haveFill = false;

    if (!ok)
        returnBufferToFree(std::move(m_fillBuf));

    // 交给诊断: 记录 块号→文件名/字节/包数/是否入队 (写成功后再由写盘线程回调)
    if (m_diag)
        m_diag->onBlockFlushed(blockId, name, bytes, adcPackets, ok);
}

void UdpReceiver::diagBegin(const QString &saveDir)
{
    prepareRawBuffers();   // 上一轮 STOP 后可能已释放, 先按块大小重新预分配
    if (m_diag)
        m_diag->beginRun(saveDir);
}

void UdpReceiver::ensureFreeBuffersLocked()
{
    const qint64 want = m_rawBlockBytes + 65536;

    // 块大小可能被改大: 对空闲缓冲补容量 (池中缓冲无数据, 安全)
    for (QByteArray &b : m_freeBuffers) {
        if (b.capacity() >= want)
            continue;
        try {
            b.reserve(want);
        } catch (const std::bad_alloc &) {
            if (onLog)
                onLog(QString::fromUtf8(
                    "UDP: 预分配 %1 MiB 缓冲失败 (内存不足)")
                    .arg(want / (1024 * 1024)));
        }
    }

    while (int(m_freeBuffers.size()) + m_inFlight.load() < m_bufferCount) {
        QByteArray b;
        try {
            b.reserve(want);
        } catch (const std::bad_alloc &) {
            if (onLog)
                onLog(QString::fromUtf8(
                    "UDP: 预分配 %1 MiB 缓冲失败 (内存不足), 缓冲池保持 %2 块")
                    .arg(want / (1024 * 1024))
                    .arg(int(m_freeBuffers.size()) + m_inFlight.load()));
            break;
        }
        m_freeBuffers.push_back(std::move(b));
    }
}

bool UdpReceiver::acquireFillBuffer()
{
    QMutexLocker lock(&m_freeMutex);
    ensureFreeBuffersLocked();

    if (!m_freeBuffers.empty()) {
        m_starved = false;
        m_fillBuf = std::move(m_freeBuffers.front());
        m_freeBuffers.pop_front();
        return true;
    }

    // 已处于饥饿状态: 不再逐包等待, 立即丢弃当前报文 (避免接收线程被拖死)
    if (m_starved)
        return false;

    // 首次耗尽: 只等一小段时间, 给写线程一次归还机会; 之后进入饥饿快速丢弃
    m_starved = true;
    if (!m_freeCv.wait(&m_freeMutex, ACQUIRE_WAIT_MS))
        return false;
    ensureFreeBuffersLocked();
    if (m_freeBuffers.empty())
        return false;

    m_starved = false;
    m_fillBuf = std::move(m_freeBuffers.front());
    m_freeBuffers.pop_front();
    return true;
}

void UdpReceiver::returnBufferToFree(QByteArray &&buf)
{
    buf.clear();   // 内容丢弃, 保留容量
    QMutexLocker lock(&m_freeMutex);
    m_freeBuffers.push_back(std::move(buf));
    m_starved = false;
    m_freeCv.wakeOne();
}

void UdpReceiver::onBlockReturned(quint64 blockId, QByteArray data)
{
    Q_UNUSED(blockId)
    --m_inFlight;
    data.clear();  // 只保留容量供下次装填
    QMutexLocker lock(&m_freeMutex);
    m_freeBuffers.push_back(std::move(data));
    m_starved = false;
    m_freeCv.wakeOne();
}

void UdpReceiver::prepareRawBuffers()
{
    QMutexLocker lock(&m_freeMutex);
    ensureFreeBuffersLocked();
}

void UdpReceiver::releaseRawBuffers()
{
    // 先把尾部残余交付写盘 (正常在 STOP 的空闲落盘时已交付, 这里兜底)
    flushRawBuffer();
    if (m_rawFlushTimer)
        m_rawFlushTimer->stop();

    // 只释放已回到池中的缓冲; 仍在写线程手里的会在 onBlockReturned 归还
    QMutexLocker lock(&m_freeMutex);
    for (QByteArray &b : m_freeBuffers) {
        b.clear();
        b.squeeze();
    }
    m_freeBuffers.clear();

    m_curBlockId = 0;
    m_curBlockAdcPackets = 0;
    m_lastRawDataMs = 0;
    m_rawBlockStartMs = 0;

    if (onLog)
        onLog(QString::fromUtf8(
            "UDP: 接收缓冲池已释放, 空闲内存归还 (下次 ADC:START 重新预分配)"));
}

void UdpReceiver::diagEnd()
{
    if (m_diag)
        m_diag->endRun();
}

// ==================== 接收速率统计 ====================

void UdpReceiver::noteRxPacket(qint64 bytes)
{
    if (m_rateWindowMs == 0)
        m_rateWindowMs = QDateTime::currentMSecsSinceEpoch();

    m_rateBytes += bytes;
}

void UdpReceiver::onRateTick()
{
    const qint64 nowMs = QDateTime::currentMSecsSinceEpoch();
    if (m_rateWindowMs == 0) {
        m_rateWindowMs = nowMs;
        return;
    }

    const qint64 dt = nowMs - m_rateWindowMs;
    if (dt <= 0)
        return;

    const bool hadPackets = m_rateBytes > 0;
    const qint64 bytesPerSec = m_rateBytes * 1000 / dt;

    m_rateBytes    = 0;
    m_rateWindowMs = nowMs;

    if (m_diag)
        m_diag->tick();

    if (onReceiveRate)
        onReceiveRate(bytesPerSec);
    if (hadPackets && onLog) {
        // 丢弃/回落/越界计数随每秒日志输出, 作为"是否丢包"的观测口径
        onLog(QString("UDP RX packets=%1 bytes=%2 files=%3 read_errors=%4 "
                      "drop=%5 drop_bytes=%6 fallback=%7 unknown=%8 oor=%9 trunc=%10 "
                      "starv=%11 starv_bytes=%12")
                  .arg(m_rawPackets).arg(m_rawBytes).arg(m_rawFiles)
                  .arg(m_readErrors).arg(m_sinkDropped).arg(m_sinkDroppedBytes)
                  .arg(m_frameFallbacks).arg(m_unknownFrames)
                  .arg(m_outOfRange).arg(m_truncated)
                  .arg(m_bufferStarved).arg(m_bufferStarvedBytes));
    }
}

// ==================== 数据帧 ====================

bool UdpReceiver::handleDataFrame(const uint8_t *data, int len)
{
    comm::DataFrame f = m_proto.decodeDataFrame(data, size_t(len));
    if (!f.valid) {
        // 校验失败: 不消费, 由调用方回落为裸数据
        ++m_frameFallbacks;
        logThrottled(QString::fromUtf8(
            "UDP: 数据帧校验失败 (len=%1), 按裸数据接收 (累计 %2)")
            .arg(len).arg(m_frameFallbacks));
        return false;
    }

    auto it = m_sessions.find(f.transfer_id);
    if (it == m_sessions.end()) {
        ++m_unknownFrames;
        logThrottled(QString::fromUtf8(
            "UDP: 收到未知会话 %1 的数据块 (offset=%2), 忽略 (累计 %3)")
            .arg(f.transfer_id).arg(f.offset).arg(m_unknownFrames));
        return true;   // 合法帧: 已消费 (丢弃), 不能让二进制帧混入裸数据
    }

    Session &s = it.value();
    const qint64 nowMs = QDateTime::currentMSecsSinceEpoch();
    s.lastActive = nowMs;

    const qint64 offset    = f.offset;
    const int    chunkSize = static_cast<int>(f.data.size());
    if (chunkSize <= 0)
        return true;

    if (offset < 0 || (s.totalSize >= 0 && offset + chunkSize > s.totalSize)) {
        ++m_outOfRange;
        logThrottled(QString::fromUtf8(
            "UDP: 数据块越界 tid=%1 offset=%2 len=%3 (累计 %4)")
            .arg(f.transfer_id).arg(offset).arg(chunkSize).arg(m_outOfRange));
        return true;
    }

    bool written = false;
    if (s.sinkOpen && fileSink.writeAt) {
        // decodeDataFrame 已把数据拷进 vector; 这里构造有序 QByteArray 交给写盘线程
        const QByteArray chunk(reinterpret_cast<const char *>(f.data.data()), chunkSize);
        written = fileSink.writeAt(f.transfer_id, offset, chunk);
    }

    if (written) {
        // 只有真正进入写盘队列的区间才记为"已收到", 用于缺块统计
        addRange(s, offset, offset + chunkSize);
        s.maxEnd = qMax(s.maxEnd, offset + chunkSize);
    } else {
        ++m_sinkDropped;
        m_sinkDroppedBytes += static_cast<quint64>(chunkSize);
    }

    noteRxPacket(chunkSize);

    // 文件进度约 200ms 上报一次 (速率由 m_rateTimer 每秒单独上报)
    if (onReceiveProgress && nowMs - s.lastProgressMs >= PROGRESS_INTERVAL_MS) {
        s.lastProgressMs = nowMs;
        onReceiveProgress(s.fileName, s.covered, s.totalSize);
    }
    return true;
}

// ==================== 区间/缺块统计 ====================

void UdpReceiver::addRange(Session &s, qint64 begin, qint64 end)
{
    if (end <= begin)
        return;

    auto &v = s.ranges;

    // 快路径: 顺序到达 (绝大多数情况) —— 直接追加或与最后一段合并
    if (v.empty() || begin > v.back().end) {
        v.push_back(Range{begin, end});
        s.covered += end - begin;
        return;
    }
    if (begin >= v.back().begin) {
        if (end > v.back().end) {
            s.covered += end - v.back().end;
            v.back().end = end;
        }
        return;   // 与最后一段重叠/相接 (含重复包)
    }

    // 乱序到达: 插入并合并
    std::vector<Range> merged;
    merged.reserve(v.size() + 1);
    Range cur{begin, end};
    bool inserted = false;
    for (const Range &r : v) {
        if (r.end < cur.begin) {
            merged.push_back(r);
        } else if (r.begin > cur.end) {
            if (!inserted) {
                merged.push_back(cur);
                inserted = true;
            }
            merged.push_back(r);
        } else {
            cur.begin = qMin(cur.begin, r.begin);
            cur.end   = qMax(cur.end, r.end);
        }
    }
    if (!inserted)
        merged.push_back(cur);

    qint64 covered = 0;
    for (const Range &r : merged)
        covered += r.end - r.begin;
    s.covered = covered;
    v.swap(merged);
}

QString UdpReceiver::missingRanges(const Session &s) const
{
    const qint64 refEnd = (s.totalSize >= 0) ? s.totalSize : s.maxEnd;
    if (refEnd <= 0)
        return QString();

    qint64 cursor = 0;
    qint64 missingBytes = 0;
    int    gapCount = 0;
    QString sample;
    int    shown = 0;

    auto appendGap = [&](qint64 b, qint64 e) {
        if (e <= b)
            return;
        ++gapCount;
        missingBytes += (e - b);
        if (shown < 16) {
            if (!sample.isEmpty())
                sample += ", ";
            sample += QString("%1-%2").arg(b).arg(e - 1);
            ++shown;
        }
    };

    for (const Range &r : s.ranges) {
        if (r.begin > cursor)
            appendGap(cursor, r.begin);
        cursor = qMax(cursor, r.end);
    }
    if (cursor < refEnd)
        appendGap(cursor, refEnd);

    if (gapCount == 0)
        return QString();

    QString text = QString("%1 段 %2 字节: %3")
                       .arg(gapCount).arg(missingBytes).arg(sample);
    if (gapCount > shown)
        text += QString(" ...");
    return text;
}

// ==================== 会话收尾 ====================

void UdpReceiver::finalizeSession(uint32_t id, bool gotEnd, const QString &reason)
{
    auto it = m_sessions.find(id);
    if (it == m_sessions.end()) {
        if (gotEnd)
            logThrottled(QString("UDP: file_end 收到未知会话 %1").arg(id));
        return;
    }

    const Session s = it.value();
    m_sessions.erase(it);

    const QString missing = missingRanges(s);
    const bool complete = gotEnd && missing.isEmpty()
                          && (s.totalSize < 0 || s.maxEnd >= s.totalSize);

    if (s.sinkOpen && fileSink.closeFile)
        fileSink.closeFile(id, s.fileName, complete, missing);

    if (complete) {
        if (onLog) onLog(QString("UDP: 文件完成 %1 (%2 bytes)")
                             .arg(s.fileName).arg(s.covered));
    } else {
        const QString why = !gotEnd && !reason.isEmpty()
                                ? reason
                                : (missing.isEmpty() ? QString::fromUtf8("数据不完整")
                                                     : QString::fromUtf8("丢块"));
        if (onLog) {
            onLog(QString("UDP: 文件残缺 %1 (收到 %2 / 期望 %3, 原因: %4, 缺块: %5)")
                      .arg(s.fileName).arg(s.covered).arg(s.totalSize)
                      .arg(why)
                      .arg(missing.isEmpty() ? QString::fromUtf8("无") : missing));
        }
    }

    if (onReceiveProgress)
        onReceiveProgress(s.fileName, s.covered, s.totalSize);
}

// ==================== 会话清理 ====================

void UdpReceiver::pruneStaleSessions()
{
    const qint64 now = QDateTime::currentMSecsSinceEpoch();
    QList<uint32_t> stale;
    for (auto it = m_sessions.constBegin(); it != m_sessions.constEnd(); ++it) {
        if (now - it.value().lastActive > SESSION_TIMEOUT_MS)
            stale.append(it.key());
    }
    for (uint32_t id : stale) {
        if (onLog)
            onLog(QString("UDP: 会话 %1 超时, 按残缺文件收尾 (文件 %2)")
                      .arg(id).arg(m_sessions.value(id).fileName));
        finalizeSession(id, false, QString::fromUtf8("会话空闲超时"));
    }
}

void UdpReceiver::logThrottled(const QString &msg)
{
    const qint64 now = QDateTime::currentMSecsSinceEpoch();
    if (now - m_lastWarnMs < 1000)
        return;
    m_lastWarnMs = now;
    if (onLog)
        onLog(msg);
}
