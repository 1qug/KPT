#ifndef REQUEST_MANAGER_V14_H
#define REQUEST_MANAGER_V14_H
// ============================================================================
// KST RequestManager — 命令收发 + 请求-响应匹配 + 超时管理
// ============================================================================
//
// ## 职责
//   - 发送文本行命令 (sendCommand)
//   - 管理按「标签 FIFO」组织的 pending 回调表
//   - 收到文本行时按标签匹配回调 (onTextLineReceived)
//   - 未匹配文本行作为设备推送事件转发 (→ onDevicePushEvent)
//   - 定时扫描超时的 pending 命令 (checkTimeouts)
//
// ## 注意
//   本类不感知任何业务语义 — 不解析数据字段内容, 不处理文件传输。
//   设备推送的文本行原样转发给上层 (DeviceService) 处理。
// ============================================================================
#include <QObject>
#include <QElapsedTimer>
#include <QTimer>
#include <QByteArray>
#include <memory>
#include <unordered_map>
#include <deque>
#include <functional>
#include <cstdint>
#include <string>

#include "public/comm_types.h"
#include "protocol/protocol_interface.h"

class RequestManager : public QObject {
    Q_OBJECT
public:
    explicit RequestManager(QObject *parent = nullptr);
    ~RequestManager() override;

    // ========================================================================
    // 依赖注入
    // ========================================================================

    /// @brief 注入协议实现 (默认: UnifiedProtocol)
    void setProtocol(std::shared_ptr<IProtocol> proto);

    // ========================================================================
    // 连接状态
    // ========================================================================

    /// @brief 连接建立: 清空 pending 表
    void onConnected();

    /// @brief 连接断开: 通知所有 pending 回调 NOT_CONNECTED, 清空 pending
    void onDisconnected();

    // ========================================================================
    // 帧处理入口
    // ========================================================================

    /// @brief 收到文本行: 按标签匹配 pending → 命中则调回调, 未命中则转发推送
    void onTextLineReceived(const QByteArray &line);

    // ========================================================================
    // 发送命令 — 所有文本行命令的统一出口
    // ========================================================================

    /// @brief 发送文本行命令
    /// @param tag       命令标签 (如 "single", "file_list")
    /// @param data      数据部分 (逗号分隔位置字段, 可为空)
    /// @param callback  响应回调 (ErrorCode + data 字符串), nullptr=fire-and-forget
    /// @param timeoutMs 超时时间 (ms)
    /// @param logTx     是否把 "TX: ..." 写入命令日志 (高频轮询命令可关闭)
    void sendCommand(const std::string &tag, const std::string &data,
                     std::function<void(comm::ErrorCode, const std::string &)> callback = nullptr,
                     int timeoutMs = 5000, bool logTx = true);

    // ========================================================================
    // 回调钩子 — 由 DeviceService 在装配时设置
    // ========================================================================

    std::function<void(const QByteArray &)> onSendToDevice;   ///< 将编码好的文本行写入 TCP
    std::function<void(const std::string &)> onLog;           ///< 日志输出
    std::function<void(const std::string &tag, comm::ErrorCode code,
                       const std::string &data)> onDevicePushEvent; ///< 设备主动推送的文本行

private slots:
    void checkTimeouts();  ///< 扫描 m_pending 中超时命令, 500ms 周期

private:
    // --- 协议 ---
    std::shared_ptr<IProtocol>  m_proto;

    // --- 请求-响应匹配 (按标签 FIFO) ---
    struct PendingCmd {
        std::function<void(comm::ErrorCode, const std::string &)> callback;
        int  timeoutMs;
        QElapsedTimer timer;
    };
    std::unordered_map<std::string, std::deque<PendingCmd>> m_pending;
    QTimer *m_timeoutCheck = nullptr;

    // --- 辅助 ---
    /// @brief 跨标签弹出最旧的 pending 命令 (通用成功应答按 FIFO 匹配用)
    /// @return 弹出的命令; 无 pending 时返回 callback 为空的默认值
    PendingCmd popOldestPending();
};

#endif // REQUEST_MANAGER_V14_H
