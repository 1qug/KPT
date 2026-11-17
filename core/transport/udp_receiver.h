#ifndef UDP_RECEIVER_H
#define UDP_RECEIVER_H
// ============================================================================
// KST UdpReceiver — UDP 文件接收器 (远程设备文件走 UDP 下发)
//
// 职责: 绑定本地 UDP 端口, 接收设备推来的文件数据报, 校验 CRC 并按 transferId
//       重组为完整文件, 通过 onFile 回调逐文件交付上层 (如 FileManagerPage)。
//
// 报文协议 (默认端口 8080, 与界面 UDP 端口配置一致):
//   报文类型按首 2 字节分流 —— 0xA5A5 → 二进制数据帧; 否则 → 文本行。
//
//   1) 文件开始 (文本行):
//        file_start <transferId>,<filename>,<totalSize>\r\n
//      - transferId: uint32 十进制, 传输会话 ID
//      - filename:   UTF-8 文件名 (不含路径; 允许含逗号, 取首/末逗号之间)
//      - totalSize:  int64 十进制, 文件总字节数
//   2) 数据块 (二进制数据帧, 与 TCP 下载帧完全一致):
//        STX(0xA5A5,2B) | transferId(4B) | offset(8B) | length(4B) | data | CRC32C(4B)
//   3) 文件结束 (文本行):
//        file_end <transferId>\r\n
//
// 兼容串口/网络调试工具的「裸数据」报文 (无任何协议封装):
//   凡首 2 字节非 0xA5A5、且首词非 file_start/file_end 的数据报, 一律视为一个
//   完整数据/文件: 自动判定文本/二进制, 生成 udp_<时间戳>.txt/.dat 文件名,
//   解析回显到日志, 并经 onFile 交付上层 (保存并列入远程设备文件表)。
//
// 速率: 每秒统计一次最近 1 秒内收到的数据字节数 (onReceiveRate),
//       不区分文件, 多个文件连续接收时得到的是整条接收流的总速率。
//
// 重组: 按 transferId 建立会话, 数据块以 offset 为键存入 map (天然去重/容忍乱序),
//       收到 file_end 后按 offset 升序拼接并回调 onFile(fileName, data)。
//       会话空闲超过 SESSION_TIMEOUT_MS 自动清理, 防止设备中途死机导致内存泄漏。
//
// 注意: 本类在内存中完成整文件重组后再回调 (适配 onRawDataReceived 整块语义),
//       超大文件 (>GB) 建议后续改为边收边写临时文件。
// ============================================================================
#include <QObject>
#include <QUdpSocket>
#include <QHostAddress>
#include <QMap>
#include <QByteArray>
#include <QString>
#include <QTimer>
#include <functional>
#include <cstdint>

#include "unified_protocol.h"

class UdpReceiver : public QObject
{
    Q_OBJECT
public:
    static constexpr quint16 DEFAULT_PORT = 8080;

    explicit UdpReceiver(QObject *parent = nullptr);
    ~UdpReceiver() override;

    // ---- 生命周期 ----
    /// @brief 绑定本地端口开始监听 (失败返回 false 并回调 onLog)
    bool bind(quint16 port = DEFAULT_PORT,
              const QHostAddress &addr = QHostAddress::AnyIPv4);
    void close();
    bool isListening() const;
    quint16 localPort() const;

    // ---- 回调 (在 Qt 事件循环线程触发, 尽快返回) ----
    std::function<void(const QString &fileName, const QByteArray &data)> onFile; ///< 一个文件重组完成
    std::function<void(const QString &msg)>                              onLog;  ///< 日志/错误

    /// @brief 当前文件接收进度 (约 200ms 一次)
    /// @param totalBytes 已知总大小时为字节数; -1 表示未知
    std::function<void(const QString &fileName, qint64 received,
                       qint64 totalBytes)> onReceiveProgress;

    /// @brief 接收速率 (按最近 1 秒窗口统计, 类似资源监视器的接收速率)
    /// @param bytesPerSec 每秒字节数
    std::function<void(qint64 bytesPerSec)> onReceiveRate;

private slots:
    void onReadyRead();
    void pruneStaleSessions();
    void onRateTick();

private:
    void dispatchDatagram(const QByteArray &dg);
    void handleTextLine(const QString &line);
    void handleDataFrame(const uint8_t *data, int len);
    void handleRawDatagram(const QByteArray &dg);
    void finishSession(uint32_t id);

    /// @brief 裸数据批量落盘 (累积到阈值或空闲后触发)
    void flushRawBuffer();

    /// @brief 累加一个接收数据报, 供 1 秒速率统计
    void noteRxPacket(qint64 bytes);

    struct Session {
        QString fileName;
        qint64  totalSize  = -1;   ///< -1 = 未知 (未收到 file_start 的 size)

        // 已知总大小时预分配连续缓冲区, 数据帧按 offset 直接 memcpy,
        // 避免每个小数据块都创建 QMap 节点 (高速接收的关键)
        QByteArray buffer;
        bool       contiguous = false;

        // 总大小未知时的兜底重组
        QMap<qint64, QByteArray> chunks;

        qint64  lastActive = 0;    ///< 最近活跃时间 (毫秒时间戳)
        qint64  received   = 0;    ///< 累计到达的数据字节 (含重复块)
        qint64  lastProgressMs = 0;///< 上次进度回调时间
    };

    QUdpSocket               *m_sock = nullptr;
    UnifiedProtocol           m_proto;            ///< 复用 decodeDataFrame / CRC 校验
    QMap<uint32_t, Session>   m_sessions;
    QByteArray                m_dgBuffer;         ///< 复用接收缓冲, 避免每包堆分配
    QTimer                   *m_pruneTimer = nullptr;
    QTimer                   *m_rateTimer  = nullptr;  ///< 1 秒速率统计定时器

    // 裸数据批量缓冲 (高速流不能一包一个文件)
    QByteArray                m_rawBuffer;
    QTimer                   *m_rawFlushTimer = nullptr;
    quint32                   m_rawFileSeq = 0;   ///< 裸数据文件序号 (保证文件名唯一)

    // 最近 1 秒窗口内的接收统计
    qint64                    m_rateBytes    = 0;  ///< 窗口内收到的字节数
    qint64                    m_rateWindowMs = 0;  ///< 窗口起点

    static constexpr int SESSION_TIMEOUT_MS   = 30000;  ///< 结构化会话空闲超时 30s
    static constexpr int PROGRESS_INTERVAL_MS = 200;    ///< 文件进度上报间隔
    static constexpr int RATE_WINDOW_MS       = 1000;   ///< 速率统计窗口 1s
    static constexpr int MAX_DATAGRAMS_PER_READ = 1024; ///< 单次 readyRead 最多处理报文数
    static constexpr int RAW_FLUSH_BYTES      = 4 * 1024 * 1024; ///< 裸数据每 4MB 落盘一次
    static constexpr int RAW_FLUSH_MS         = 200;    ///< 裸数据空闲 200ms 落盘
    static constexpr qint64 MAX_CONTIGUOUS_SIZE = 1024LL * 1024 * 1024; ///< 预分配上限 1GiB
};

#endif // UDP_RECEIVER_H
