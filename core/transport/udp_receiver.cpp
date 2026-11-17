#include "udp_receiver.h"

#include <QDateTime>
#include <QDebug>
#include <cstring>

// ---------------------------------------------------------------------------
// [UDP 接收] 将二进制数据格式化为十六进制串 (每字节两位大写, 空格分隔)。
// 超过 maxBytes 时截断并追加总字节数, 用于把收到的文件内容回显到日志。
// ---------------------------------------------------------------------------
static QString hexDump(const QByteArray &data, int maxBytes = 256)
{
    static const char hex[] = "0123456789ABCDEF";
    int n = int(data.size());
    if (n > maxBytes) n = maxBytes;

    QString out;
    out.reserve(n * 3 + 32);
    for (int i = 0; i < n; ++i) {
        unsigned char c = static_cast<unsigned char>(data.at(i));
        out += QLatin1Char(hex[c >> 4]);
        out += QLatin1Char(hex[c & 0x0F]);
        out += QLatin1Char(' ');
    }
    if (data.size() > maxBytes)
        out += QString("... (共 %1 bytes)").arg(data.size());
    return out.trimmed();
}

// ==================== 构造/析构 ====================

// ---------------------------------------------------------------------------
// [UDP 接收] 创建 QUdpSocket, 连接 readyRead 到接收槽, 启动会话清理定时器。
// Flow: caller → UdpReceiver() → connect(readyRead) → m_pruneTimer.start
// ---------------------------------------------------------------------------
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

    // 裸数据批量落盘: 空闲 200ms 输出剩余数据
    m_rawFlushTimer = new QTimer(this);
    m_rawFlushTimer->setSingleShot(true);
    m_rawFlushTimer->setInterval(RAW_FLUSH_MS);
    connect(m_rawFlushTimer, &QTimer::timeout, this, &UdpReceiver::flushRawBuffer);

    m_rawBuffer.reserve(RAW_FLUSH_BYTES + 65536);
    m_dgBuffer.resize(65536);   // UDP 数据报上限, 复用以避免逐包分配
}

UdpReceiver::~UdpReceiver()
{
    close();
}

// ==================== 生命周期 ====================

// ---------------------------------------------------------------------------
// [UDP 接收] 绑定本地端口。先关闭旧连接, 再 bind; 失败/成功均经 onLog 上报。
// Flow: caller → bind → close() → socket::bind → onLog
// ---------------------------------------------------------------------------
bool UdpReceiver::bind(quint16 port, const QHostAddress &addr)
{
    close();

    if (!m_sock->bind(addr, port)) {
        if (onLog) onLog(QString("UDP 绑定端口 %1 失败: %2")
                             .arg(port).arg(m_sock->errorString()));
        return false;
    }

    // 高速接收必须加大内核接收缓冲区, 否则 readyRead 处理稍慢就会丢包。
    // NOTE: 必须在 bind 之后设置 (bind 前没有底层 socket 描述符)。
    constexpr int kRcvBuf = 32 * 1024 * 1024;   // 32 MiB
    m_sock->setSocketOption(
        QAbstractSocket::ReceiveBufferSizeSocketOption, kRcvBuf);
    const int applied = m_sock->socketOption(
        QAbstractSocket::ReceiveBufferSizeSocketOption).toInt();

    m_pruneTimer->start();
    m_rateWindowMs = QDateTime::currentMSecsSinceEpoch();
    m_rateBytes    = 0;
    m_rateTimer->start();

    if (onLog) {
        onLog(QString("UDP 监听端口 %1 (接收缓冲 %2 MiB)")
                  .arg(m_sock->localPort())
                  .arg(applied / (1024 * 1024)));
    }
    return true;
}

// ---------------------------------------------------------------------------
// [UDP 接收] 停止监听并清空所有重组会话 (数据丢失, 不可恢复)。
// Flow: caller → close → socket::close → sessions.clear
// ---------------------------------------------------------------------------
void UdpReceiver::close()
{
    // 端口关闭前把裸数据缓冲区剩余内容交付出去
    flushRawBuffer();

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

// ---------------------------------------------------------------------------
// [UDP 接收] Qt 槽位: 有新数据报到达时循环读取全部待处理报文并逐条分发。
// Flow: socket::readyRead → onReadyRead → dispatchDatagram
// ---------------------------------------------------------------------------
void UdpReceiver::onReadyRead()
{
    // 限制单批处理量, 避免长时间占用接收线程事件循环。
    // 复用 m_dgBuffer, 避免每秒数万次 QByteArray 堆分配。
    int processed = 0;
    while (m_sock->hasPendingDatagrams()
           && processed < MAX_DATAGRAMS_PER_READ) {
        const qint64 n = m_sock->readDatagram(m_dgBuffer.data(),
                                              m_dgBuffer.size());
        if (n < 0)
            break;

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

// ---------------------------------------------------------------------------
// [UDP 接收] 按首 2 字节分流报文类型: 0xA5A5 → 数据帧; 否则 → 文本行。
// Flow: onReadyRead → dispatchDatagram → handleDataFrame / handleTextLine
// ---------------------------------------------------------------------------
void UdpReceiver::dispatchDatagram(const QByteArray &dg)
{
    if (dg.size() < 2)
        return;  // 空/过短报文, 忽略

    const auto *raw = reinterpret_cast<const uint8_t *>(dg.constData());
    uint16_t stx = (uint16_t(raw[0]) << 8) | raw[1];

    if (stx == comm::STX_DATA) {
        handleDataFrame(raw, static_cast<int>(dg.size()));
        return;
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

// ---------------------------------------------------------------------------
// [UDP 接收] 解析控制文本行 (标签 数据)。当前仅处理 file_start / file_end。
// Flow: dispatchDatagram → handleTextLine → 建会话 / finishSession
// ---------------------------------------------------------------------------
void UdpReceiver::handleTextLine(const QString &rawLine)
{
    QString line = rawLine;
    while (line.endsWith('\r') || line.endsWith('\n'))
        line.chop(1);

    int sp = line.indexOf(' ');
    QString tag  = (sp < 0) ? line : line.left(sp);
    QString data = (sp < 0) ? QString() : line.mid(sp + 1);

    if (tag == "file_start") {
        // file_start <transferId>,<filename>,<totalSize>
        int c1 = data.indexOf(',');
        int c2 = data.lastIndexOf(',');
        if (c1 < 0 || c2 <= c1) {
            if (onLog) onLog(QString("UDP: file_start 参数非法: %1").arg(line));
            return;
        }

        uint32_t id   = data.left(c1).toUInt();
        QString  name = data.mid(c1 + 1, c2 - c1 - 1);
        qint64   size = data.mid(c2 + 1).toLongLong();

        const qint64 nowMs = QDateTime::currentMSecsSinceEpoch();

        Session s;
        s.fileName       = name;
        s.totalSize      = size;
        s.lastActive     = nowMs;
        s.received       = 0;
        s.lastProgressMs = nowMs;

        // 已知总大小 → 预分配连续缓冲区, 后续按 offset 直接 memcpy
        if (size > 0 && size <= MAX_CONTIGUOUS_SIZE) {
            s.buffer     = QByteArray(static_cast<int>(size), Qt::Uninitialized);
            s.contiguous = true;
        }
        m_sessions[id] = s;

        if (onLog) onLog(QString("UDP: 开始接收文件 [%1] %2 (%3 bytes)")
                             .arg(id).arg(name).arg(size));
        if (onReceiveProgress)
            onReceiveProgress(name, 0, size);
    } else if (tag == "file_end") {
        finishSession(data.toUInt());
    }
}

// ==================== 裸数据 (串口/网络调试工具直接发送) ====================

// ---------------------------------------------------------------------------
// [UDP 接收] 处理无协议封装的裸数据报: 自动命名后经 onFile 交付上层。
// NOTE: 不在接收路径上做日志/内容回显, 避免高速接收时刷日志导致界面卡顿。
// Flow: dispatchDatagram → handleRawDatagram → onFile
// ---------------------------------------------------------------------------
void UdpReceiver::handleRawDatagram(const QByteArray &dg)
{
    noteRxPacket(dg.size());
    m_rawBuffer.append(dg);

    if (m_rawBuffer.size() >= RAW_FLUSH_BYTES) {
        flushRawBuffer();          // 高速流: 满 4 MiB 立即交付
    } else if (m_rawFlushTimer && !m_rawFlushTimer->isActive()) {
        m_rawFlushTimer->start();  // 低速/包间隔大: 空闲后交付剩余数据
    }
}

void UdpReceiver::flushRawBuffer()
{
    if (m_rawFlushTimer)
        m_rawFlushTimer->stop();
    if (m_rawBuffer.isEmpty())
        return;

    const QString name = QString("udp_%1_%2.dat")
        .arg(QDateTime::currentDateTime().toString("yyyyMMdd_HHmmss_zzz"))
        .arg(++m_rawFileSeq);

    QByteArray out;
    out.swap(m_rawBuffer);   // 转移所有权, 避免大块数据复制
    m_rawBuffer.reserve(RAW_FLUSH_BYTES + 65536);

    if (onFile)
        onFile(name, out);
}

// ==================== 接收速率统计 ====================

// ---------------------------------------------------------------------------
// [UDP 接收] 累加一个接收数据报 (字节数 + 包数), 供 1 秒速率统计。
// ---------------------------------------------------------------------------
void UdpReceiver::noteRxPacket(qint64 bytes)
{
    if (m_rateWindowMs == 0)
        m_rateWindowMs = QDateTime::currentMSecsSinceEpoch();

    m_rateBytes += bytes;
}

// ---------------------------------------------------------------------------
// [UDP 接收] 每 1 秒计算一次速率并上报:
//   bytesPerSec = 窗口内字节数 / 窗口实际时长
// 多个文件连续接收时, 速率是整条接收流的总速率。
// ---------------------------------------------------------------------------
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

    const qint64 bytesPerSec = m_rateBytes * 1000 / dt;

    m_rateBytes    = 0;
    m_rateWindowMs = nowMs;

    if (onReceiveRate)
        onReceiveRate(bytesPerSec);
}

// ==================== 数据帧 ====================

// ---------------------------------------------------------------------------
// [UDP 接收] 复用 UnifiedProtocol 解码数据帧并校验 CRC, 按 transferId 存入
// 对应会话的 offset 槽位。未知会话的块丢弃并告警。
// Flow: dispatchDatagram → handleDataFrame → decodeDataFrame → sessions[].chunks
// ---------------------------------------------------------------------------
void UdpReceiver::handleDataFrame(const uint8_t *data, int len)
{
    comm::DataFrame f = m_proto.decodeDataFrame(data, size_t(len));
    if (!f.valid) {
        if (onLog) onLog(QString("UDP: 数据帧校验失败 (len=%1)").arg(len));
        return;
    }

    auto it = m_sessions.find(f.transfer_id);
    if (it == m_sessions.end()) {
        if (onLog) onLog(QString("UDP: 收到未知会话 %1 的数据块 (offset=%2), 忽略")
                             .arg(f.transfer_id).arg(f.offset));
        return;
    }

    Session &s = it.value();
    const qint64 nowMs = QDateTime::currentMSecsSinceEpoch();
    s.lastActive = nowMs;

    const int chunkSize = static_cast<int>(f.data.size());

    if (s.contiguous) {
        // 预分配缓冲区: 按 offset 直接写入, 无内存分配、无 QMap 查找
        if (chunkSize > 0 && f.offset >= 0
            && f.offset + chunkSize <= s.buffer.size()) {
            std::memcpy(s.buffer.data() + f.offset, f.data.data(),
                        static_cast<size_t>(chunkSize));
        } else if (chunkSize > 0) {
            if (onLog) onLog(QString("UDP: 数据块越界 tid=%1 offset=%2 len=%3")
                                 .arg(f.transfer_id).arg(f.offset).arg(chunkSize));
        }
    } else if (chunkSize > 0) {
        // 总大小未知时的兜底: 按 offset 存块
        s.chunks[f.offset] = QByteArray(
            reinterpret_cast<const char *>(f.data.data()), chunkSize);
    }

    s.received += chunkSize;
    noteRxPacket(chunkSize);

    // 文件进度约 200ms 上报一次 (速率由 m_rateTimer 每秒单独上报)
    if (onReceiveProgress && nowMs - s.lastProgressMs >= PROGRESS_INTERVAL_MS) {
        s.lastProgressMs = nowMs;
        onReceiveProgress(s.fileName, s.received, s.totalSize);
    }
}

// ==================== 完成 ====================

// ---------------------------------------------------------------------------
// [UDP 接收] 收到 file_end 后按 offset 升序拼接所有数据块, 校验总长度, 回调
// onFile 交付完整文件。长度不符仅告警 (可能丢块), 仍交付现有数据。
// Flow: handleTextLine → finishSession → onFile(fileName, data)
// ---------------------------------------------------------------------------
void UdpReceiver::finishSession(uint32_t id)
{
    auto it = m_sessions.find(id);
    if (it == m_sessions.end()) {
        if (onLog) onLog(QString("UDP: file_end 收到未知会话 %1").arg(id));
        return;
    }

    Session s = it.value();
    m_sessions.erase(it);

    QByteArray out;
    if (s.contiguous) {
        out = s.buffer;   // 隐式共享, 不再整文件拷贝
    } else {
        for (auto cit = s.chunks.constBegin(); cit != s.chunks.constEnd(); ++cit)
            out.append(cit.value());
    }

    if (s.totalSize >= 0 && out.size() != s.totalSize) {
        if (onLog) onLog(QString("UDP: 文件 %1 长度不符 (收到 %2 / 期望 %3), 可能丢块")
                             .arg(s.fileName).arg(out.size()).arg(s.totalSize));
    }

    if (onLog) onLog(QString("UDP: 收到文件 %1 (%2 bytes)").arg(s.fileName).arg(out.size()));

    if (onReceiveProgress)
        onReceiveProgress(s.fileName, s.received, s.totalSize);

    if (onLog) onLog(QString("UDP: 数据: %1").arg(hexDump(out)));
    if (onFile) onFile(s.fileName, out);
}

// ==================== 会话清理 ====================

// ---------------------------------------------------------------------------
// [UDP 接收] 定时清理超过空闲超时仍未收到 file_end 的会话, 防止内存泄漏。
// Flow: m_pruneTimer::timeout → pruneStaleSessions → sessions.erase
// ---------------------------------------------------------------------------
void UdpReceiver::pruneStaleSessions()
{
    qint64 now = QDateTime::currentMSecsSinceEpoch();
    for (auto it = m_sessions.begin(); it != m_sessions.end(); ) {
        if (now - it.value().lastActive > SESSION_TIMEOUT_MS) {
            if (onLog) onLog(QString("UDP: 会话 %1 超时, 丢弃 (文件 %2)")
                                 .arg(it.key()).arg(it.value().fileName));
            it = m_sessions.erase(it);
        } else {
            ++it;
        }
    }
}
