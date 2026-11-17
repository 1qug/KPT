#ifndef TCP_CHANNEL_H
#define TCP_CHANNEL_H
// L0 物理通信层 — TCP 收发 + 心跳保活
#include <QObject>
#include <QTcpSocket>
#include <QTimer>
#include "comm_types.h"

class TcpChannel : public QObject {
    Q_OBJECT
public:
    explicit TcpChannel(QObject *parent = nullptr);
    ~TcpChannel();

    // ---- 连接 ----
    void connectToHost(const QString &host, quint16 port);
    void disconnectAll();
    bool isConnected() const;

    // ---- 发送 ----
    bool send(const QByteArray &data);

    // ---- 回调 (I/O 线程中调用, 尽快返回) ----
    std::function<void(const char *data, size_t len)> onData;   // 接收数据
    std::function<void(comm::LinkState)>              onState;  // 连接状态变化
    std::function<void(comm::ErrorCode, const std::string&)> onError; ///< 底层错误 (如发送缓冲满)

    // ---- 心跳 ----
    void setHeartbeat(const comm::HeartbeatConfig &cfg);

private slots:
    void onConnected();
    void onDisconnected();
    void onReadyRead();
    void onBytesWritten(qint64 bytes);
    void OnError(QAbstractSocket::SocketError e);
    void sendHeartbeat();

private:
    void setupSocket(QTcpSocket *sock, int bufSize);
    void flushSendQueue(QTcpSocket *sock, QByteArray &pending);

    QTcpSocket *m_sock = nullptr;
    QByteArray  m_sendPending;   // 未发完的数据

    // 心跳 (主动探测与空闲超时断连均已停用; 存活检测由 SO_KEEPALIVE 兜底)
    comm::HeartbeatConfig m_hb;   // 保留 setHeartbeat() 接口的配置存储 (当前不参与断开判定)
    QTimer m_hbTimer;             // 主动探测定时器 (未启用, 见 tcp_channel.cpp 注释)
    bool   m_connected = false;
};

#endif // TCP_CHANNEL_H
