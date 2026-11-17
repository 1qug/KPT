#include "tcp_channel.h"

#include <QNetworkProxy>

// ==================== 构造/析构 ====================

// ---------------------------------------------------------------------------
// [L0 数据流] 构造 TCP socket，设置 8MB 缓冲区以适配千兆吞吐，连接所有 Qt
// 信号到对应槽位。
// Flow: caller → setupSocket() → connect()
// ---------------------------------------------------------------------------
TcpChannel::TcpChannel(QObject *parent) : QObject(parent) {
    // 主 socket
    m_sock = new QTcpSocket(this);
    setupSocket(m_sock, 8 * 1024 * 1024);  // 千兆 8MB 缓冲
    connect(m_sock, &QTcpSocket::connected,    this, &TcpChannel::onConnected);
    connect(m_sock, &QTcpSocket::disconnected, this, &TcpChannel::onDisconnected);
    connect(m_sock, &QTcpSocket::readyRead,    this, &TcpChannel::onReadyRead);
    connect(m_sock, &QTcpSocket::bytesWritten, this, &TcpChannel::onBytesWritten);
    connect(m_sock, &QTcpSocket::errorOccurred,this, &TcpChannel::OnError);

    // 主动探测包 (sendHeartbeat) 保持关闭 —— 设备侧无 PING/PONG 应答, 探测无益且会向设备写入垃圾字节。
    // 空闲超时断连亦已移除: 连接建立后保持连接, 除非服务端主动断开 (disconnected)
    // 或 OS 层 SO_KEEPALIVE 探测到对端不可达 (半开连接) 才关闭。
    //connect(&m_hbTimer,   &QTimer::timeout, this, &TcpChannel::sendHeartbeat);
}

// ---------------------------------------------------------------------------
// [L0 数据流] 析构时调用 disconnectAll 确保定时器停止、发送队列清空、socket
// 断开，防止资源泄漏和悬空回调。
// Flow: ~TcpChannel → disconnectAll()
// ---------------------------------------------------------------------------
TcpChannel::~TcpChannel() { disconnectAll(); }

// ---------------------------------------------------------------------------
// [L0 数据流] 设置 socket 的收发缓冲区大小，为高吞吐场景预留内核缓冲空间。
// Flow: caller → setSocketOption(Send/Receive)
// ---------------------------------------------------------------------------
void TcpChannel::setupSocket(QTcpSocket *sock, int bufSize) {
    // 直连局域网设备: 禁用系统代理, 否则 Qt 会走系统代理导致
    // "The proxy type is invalid for this operation" 错误
    sock->setProxy(QNetworkProxy::NoProxy);
    sock->setSocketOption(QAbstractSocket::SendBufferSizeSocketOption, bufSize);
    sock->setSocketOption(QAbstractSocket::ReceiveBufferSizeSocketOption, bufSize);
    // TCP KeepAlive: 由 OS 层探测对端存活, 半开连接 (网线拔除/设备死机) 最终触发 disconnected
    sock->setSocketOption(QAbstractSocket::KeepAliveOption, 1);
}

// ==================== 连接管理 ====================

// ---------------------------------------------------------------------------
// [L0 数据流] 重置连接状态，对外通知 Connecting，发起异步 TCP 握手请求。
// Flow: caller → onState(Connecting) → connectToHost()
// ---------------------------------------------------------------------------
void TcpChannel::connectToHost(const QString &host, quint16 port) {
    m_connected = false;   // 重置, 防止旧连接延迟信号污染状态
    if (onState) onState(comm::LinkState::Connecting);
    m_sock->connectToHost(host, port);
}

// ---------------------------------------------------------------------------
// [L0 数据流] 停止所有心跳定时器，清空待发送队列，若 socket 未断开则主动
// 断开。
// Flow: caller → stop timers → clear queue → disconnectFromHost()
// ---------------------------------------------------------------------------
void TcpChannel::disconnectAll() {
    m_hbTimer.stop();
    m_sendPending.clear();

    if (m_sock->state() != QAbstractSocket::UnconnectedState)
        m_sock->disconnectFromHost();
}

// isConnected——返回当前连接标志位，无副作用。
bool TcpChannel::isConnected() const { return m_connected; }

// ==================== 发送 ====================

// ---------------------------------------------------------------------------
// [L0 数据流] 将待发送队列 pending 中的数据尽可能写入 socket，处理部分写入
// (partial write) 场景：成功则清空，部分成功则移除已写入部分，失败则保留
// 数据待下次重试。
// Flow: onBytesWritten/send → flushSendQueue → socket::write()
// ---------------------------------------------------------------------------
void TcpChannel::flushSendQueue(QTcpSocket *sock, QByteArray &pending) {
    if (pending.isEmpty()) return;
    qint64 written = sock->write(pending);
    if (written >= pending.size()) {
        pending.clear();
    } else if (written > 0) {
        pending.remove(0, static_cast<int>(written));
    }
    // written == -1 (error) → 保留数据, 等下次 bytesWritten 重试
}

static constexpr int MAX_PENDING_BYTES = 128 * 1024 * 1024;  // 128MB 发送缓冲上限

// ---------------------------------------------------------------------------
// [L0 数据流] 发送数据到对端。先检查连接状态和背压上限 (128MB)，然后尝试
// 清空积压队列，最后写入新数据；若仍有积压则追加到队列尾部。
// Flow: caller → send → flushSendQueue → socket::write()
// NOTE: 背压检查在 flush 之前执行——若队列刚好在 128MB 边界且 flush 可以
//       腾出空间，数据仍会被丢弃。可考虑先 flush 再检查上限。
// ---------------------------------------------------------------------------
bool TcpChannel::send(const QByteArray &data) {
    if (!m_connected) return false;

    // ★ 发送缓冲防爆: 设备接收变慢时防止 PC 端内存无限增长
    if (m_sendPending.size() > MAX_PENDING_BYTES) {
        if (onError) onError(comm::ErrorCode::BUSY,
                             "发送缓冲已满(" + std::to_string(MAX_PENDING_BYTES) + " bytes), 丢弃数据");
        return false;
    }

    // 先尝试清掉之前积压的
    if (!m_sendPending.isEmpty())
        flushSendQueue(m_sock, m_sendPending);

    if (m_sendPending.isEmpty()) {
        qint64 written = m_sock->write(data);
        if (written < data.size()) {
            if (written > 0) {
                m_sendPending = data.mid(static_cast<int>(written));
            } else {
                m_sendPending = data;
            }
        }
    } else {
        // 还有积压 → 新数据追加到待发队列
        m_sendPending.append(data);
    }
    return true;
}

// ==================== 发送完成通知 ====================

// ---------------------------------------------------------------------------
// [L0 数据流] Qt 槽位：socket 发送缓冲区排空时触发，尝试将待发送队列中剩余
// 数据继续写入 socket。
// Flow: socket::bytesWritten → onBytesWritten → flushSendQueue
// ---------------------------------------------------------------------------
void TcpChannel::onBytesWritten(qint64 /*bytes*/) {
    if (!m_sendPending.isEmpty())
        flushSendQueue(m_sock, m_sendPending);
}

// ==================== 主连接事件 ====================

// ---------------------------------------------------------------------------
// [L0 数据流] Qt 槽位：TCP 握手成功后标记已连接，对外通知 Connected 状态。
// 连接保持持久: 不启动空闲超时定时器, 服务端不断开则连接一直保持。
// Flow: socket::connected → onConnected → onState(Connected)
// ---------------------------------------------------------------------------
void TcpChannel::onConnected() {
    m_connected = true;
    // 连接建立后保持连接: 不启动任何空闲超时定时器, 仅在服务端主动断开 (disconnected)
    // 或 SO_KEEPALIVE 探测到对端不可达时才会关闭底层 socket。
    if (onState) onState(comm::LinkState::Connected);
}

// ---------------------------------------------------------------------------
// [L0 数据流] Qt 槽位：socket 断开时标记未连接，停止心跳定时器，对外通知
// Disconnected 状态。
// Flow: socket::disconnected → onDisconnected → stop timers → onState(Disconnected)
// ---------------------------------------------------------------------------
void TcpChannel::onDisconnected() {
    m_connected = false;
    m_hbTimer.stop();
    if (onState) onState(comm::LinkState::Disconnected);
}

// ---------------------------------------------------------------------------
// [L0 数据流] Qt 槽位：有新数据到达时循环读取全部可用数据并通过 onData 回调
// 逐批交付给上层。
// Flow: socket::readyRead → onReadyRead → onData()
// ---------------------------------------------------------------------------
void TcpChannel::onReadyRead() {
    while (m_sock->bytesAvailable() > 0) {
        QByteArray data = m_sock->readAll();
        if (onData) onData(data.constData(), data.size());
    }
}

// ---------------------------------------------------------------------------
// [L0 数据流] Qt 槽位：socket 发生错误时标记未连接，停止心跳，对外通知。
// 将 Qt 的 SocketError 映射为 comm::ErrorCode，并通过 onError 回调上报具体
// 错误原因（含 Qt 的错误描述字符串），便于工业现场排查连接失败原因。
// Flow: socket::errorOccurred → OnError → onError(code, msg) → onState(Disconnected)
// ---------------------------------------------------------------------------
void TcpChannel::OnError(QAbstractSocket::SocketError e) {
    // 将 Qt socket 错误映射为通信库错误码
    comm::ErrorCode code;
    switch (e) {
    case QAbstractSocket::ConnectionRefusedError:
        code = comm::ErrorCode::NOT_CONNECTED;
        break;
    case QAbstractSocket::HostNotFoundError:
        code = comm::ErrorCode::NOT_CONNECTED;
        break;
    case QAbstractSocket::SocketTimeoutError:
        code = comm::ErrorCode::TIMEOUT;
        break;
    case QAbstractSocket::NetworkError:
        code = comm::ErrorCode::NOT_CONNECTED;
        break;
    case QAbstractSocket::RemoteHostClosedError:
        code = comm::ErrorCode::NOT_CONNECTED;
        break;
    default:
        code = comm::ErrorCode::INTERNAL;
        break;
    }

    // 向上层报告: 错误码 + Qt 原生错误描述 + socket 状态信息
    std::string msg = m_sock->errorString().toStdString()
                    + " (state=" + std::to_string(m_sock->state()) + ")";

    if (onError) onError(code, msg);

    m_connected = false;
    m_hbTimer.stop();
    if (onState) onState(comm::LinkState::Disconnected);
}

// ==================== 心跳 ====================

// ---------------------------------------------------------------------------
// [L0 配置] 更新心跳参数 (间隔、超时、最大重试次数)。保留接口: 当前连接建立后
// 保持连接、不因空闲断开, 该配置暂不参与断开判定。
// ---------------------------------------------------------------------------
void TcpChannel::setHeartbeat(const comm::HeartbeatConfig &cfg) { m_hb = cfg; }

// 注意: sendHeartbeat 主动探测包当前未启用 (设备侧无 PING/PONG 应答, 探测无益
//       且会向设备写入垃圾字节)。连接建立后保持连接, 空闲超时断连已移除,
//       对端存活检测由 SO_KEEPALIVE (setupSocket 已启用) 兜底。
// ---------------------------------------------------------------------------
// [L0 数据流] 心跳定时器到期时，若连接存活且无排队数据，向对端写入 4 字节
// 保活探测包 (0xFF 0x00 0x00 0x00)。
// Flow: m_hbTimer::timeout → sendHeartbeat → socket::write()
// ---------------------------------------------------------------------------
void TcpChannel::sendHeartbeat() {
    if (!m_connected) return;
    if (!m_sendPending.isEmpty()) return;  // 有数据排队说明连接存活, 跳过
    static const char HB[] = { '\xFF', '\x00', '\x00', '\x00' };
    m_sock->write(HB, 4);
}
