// ============================================================================
// KST RequestManager 实现
// ============================================================================
//
// ## 本文件的结构 (按代码行顺序)
//   1. 常量           — 超时扫描间隔
//   2. 构造析构       — 默认 UnifiedProtocol + 超时定时器
//   3. 依赖注入       — setProtocol
//   4. 连接状态       — onConnected / onDisconnected
//   5. 帧处理入口     — onTextLineReceived (按标签 FIFO 匹配 pending → 命中回调 / 未命中转发推送)
//   6. 发送命令       — sendCommand (业务→底层, 所有文本行命令的统一出口)
//   7. 超时检查       — checkTimeouts (定时扫描 pending 中超时项)
//
// ## 数据流关键路径
//
//   [发送路径] 用户命令 → sendCommand(tag, data)
//     → IProtocol::buildCommandPayload(tag, data) 拼 "tag data"
//     → 追加 \r\n → onSendToDevice(bytes) 写 TCP
//
//   [接收路径] TCP 字节到达
//     → L1 DataAccess::feed() 取文本行
//     → onTextLineReceived(line)
//     → m_pending 按标签 FIFO 匹配 → 命中回调 / 未命中 → onDevicePushEvent
//
//   [请求-响应] sendCommand 注册 tag→deque<PendingCmd> 到 m_pending
//     → 收到匹配标签的文本行 → 取最旧项执行 → 从 deque 弹出
//     → checkTimeouts 定时扫超时 → 触发 TIMEOUT 回调
// ============================================================================
#include "request_manager.h"
#include "protocol/unified_protocol.h"
#include "transport/packet_framing.h"

#include <QString>
#include <vector>
#include <cctype>

// ============================================================================
// 常量
// ============================================================================
static constexpr int TIMEOUT_CHECK_MS = 500;  ///< 超时扫描间隔 0.5s

// ---------------------------------------------------------------------------
// 转小写: 设备应答常把命令标签首字母大写 (如 "single" → "Single"), 匹配需大小写不敏感。
// ---------------------------------------------------------------------------
static std::string toLower(const std::string &s)
{
    std::string out;
    out.reserve(s.size());
    for (char c : s) {
        out.push_back(static_cast<char>(std::tolower(static_cast<unsigned char>(c))));
    }
    return out;
}

// ---------------------------------------------------------------------------
// 已知的设备主动推送标签: 这些不是命令应答, 不能当作"收到数据即成功"。
// (self_test_progress / event_notify / error_report / data_complete)
// ---------------------------------------------------------------------------
static bool isKnownPushTag(const std::string &tagLower)
{
    return tagLower == "self_test_progress" ||
           tagLower == "event_notify" ||
           tagLower == "error_report" ||
           tagLower == "data_complete";
}

// ============================================================================
// 构造/析构
// ============================================================================

// ---------------------------------------------------------------------------
// [L4-RM] 构造：初始化默认 UnifiedProtocol、启动超时扫描定时器。
// Flow: QTimer::timeout → checkTimeouts (每 500ms 扫超时)
// ---------------------------------------------------------------------------
RequestManager::RequestManager(QObject *parent)
    : QObject(parent)
{
    m_proto = std::make_shared<UnifiedProtocol>();

    m_timeoutCheck = new QTimer(this);
    m_timeoutCheck->setInterval(TIMEOUT_CHECK_MS);
    connect(m_timeoutCheck, &QTimer::timeout, this, &RequestManager::checkTimeouts);
    m_timeoutCheck->start();
}

// ---------------------------------------------------------------------------
// [L4-RM] 析构：停止超时扫描定时器。
// ---------------------------------------------------------------------------
RequestManager::~RequestManager()
{
    m_timeoutCheck->stop();
}

// ============================================================================
// 依赖注入
// ============================================================================

// ---------------------------------------------------------------------------
// [L4-RM] 注入外部协议实现 (IProtocol)，允许 mock/替换默认的 UnifiedProtocol。
// ---------------------------------------------------------------------------
void RequestManager::setProtocol(std::shared_ptr<IProtocol> proto)
{
    if (proto) m_proto = std::move(proto);
}

// ============================================================================
// 连接状态
// ============================================================================

// ---------------------------------------------------------------------------
// [L4-RM] 连接建立回调。
// Flow: L1 DataAccess 检测到 TCP 连接成功 → onConnected()
//
//   - 清空所有残留的 pending 命令 (防止重连后旧回调被误触发)
// ---------------------------------------------------------------------------
void RequestManager::onConnected()
{
    m_pending.clear();

    if (onLog) onLog("连接已建立, 协议: " + m_proto->name());
}

// ---------------------------------------------------------------------------
// [L4-RM] 连接断开回调。
// Flow: L1 DataAccess 检测到 TCP 断开 / 读写错误 → onDisconnected()
//
//   - 遍历所有 pending 命令，向每个回调发送 NOT_CONNECTED 错误
//   - 清空 pending map，防止悬空回调
// ---------------------------------------------------------------------------
void RequestManager::onDisconnected()
{
    // 清理所有待响应命令
    for (auto &kv : m_pending) {
        for (auto &cmd : kv.second) {
            if (cmd.callback) {
                cmd.callback(comm::ErrorCode::NOT_CONNECTED, std::string());
            }
        }
    }
    m_pending.clear();

    if (onLog) onLog("连接已断开");
}

// ============================================================================
// 帧处理入口
// ============================================================================

// ---------------------------------------------------------------------------
// [L4-RM] 文本行入口：L1 层解出的完整文本行 (已去 \r\n) 在此分发。
// Flow: L1 DataAccess → onTextLineReceived(line)
//
// 分发策略 (请求-响应匹配, 按标签 FIFO):
//   1. 提取标签 tag
//   2. 查 m_pending[tag] 的 deque, 非空则取最旧项执行回调并弹出
//   3. 未命中 → 作为设备推送事件转发 (tag, code, data)
// ---------------------------------------------------------------------------
void RequestManager::onTextLineReceived(const QByteArray &line)
{
    std::string text = line.toStdString();

    // 记录从 TCP 收到的文本行 (RX)
    if (onLog) onLog("RX: " + text);

    std::string tag = m_proto->extractCommandName(text);

    // 检查是否是待响应命令的回包 (标签大小写不敏感: 设备常首字母大写回显)
    auto it = m_pending.find(toLower(tag));
    if (it != m_pending.end() && !it->second.empty()) {
        PendingCmd cmd = std::move(it->second.front());
        it->second.pop_front();
        if (it->second.empty()) {
            m_pending.erase(it);
        }

        comm::ErrorCode code = m_proto->extractErrorCode(text);
        std::string data = m_proto->extractData(text);

        if (cmd.callback) cmd.callback(code, data);
        return;
    }

    // 通用应答兜底: 收到任何返回数据即视为 pending 命令发送成功。
    // 设备应答常不回显命令标签 (如 "Single shot triggered at ..."), 故不再依赖标签匹配;
    // 只要有 pending 请求且回包不是已知的设备主动推送 (自检进度/事件/错误/传输完成),
    // 就按 FIFO 弹出最旧 pending 并回调成功, 从而彻底消除超时。
    if (!m_pending.empty() && !isKnownPushTag(toLower(tag))) {
        PendingCmd cmd = popOldestPending();
        if (cmd.callback) {
            std::string data = m_proto->extractData(text);
            cmd.callback(comm::ErrorCode::OK, data);
        }
        return;
    }

    // 非匹配回包 → 转发为设备主动推送事件
    comm::ErrorCode code = m_proto->extractErrorCode(text);
    std::string data = m_proto->extractData(text);
    if (onDevicePushEvent) onDevicePushEvent(tag, code, data);
}

// ============================================================================
// 发送命令 (内部)
// ============================================================================

// ---------------------------------------------------------------------------
// [L4-RM] 所有文本行命令的统一发送出口。
// Flow: 用户命令 → sendCommand(tag, data, callback, timeoutMs)
//       → IProtocol::buildCommandPayload(tag, data) 拼 "tag data"
//       → 追加 \r\n → onSendToDevice(bytes) 写 TCP
//
// 请求-响应匹配机制:
//   - 每个发送的命令按标签注册到 m_pending[tag] 的 deque 尾部
//   - checkTimeouts() 定时器 (500ms) 扫描 deque 队首超时项
//   - 收到匹配标签的文本行时，在 onTextLineReceived 中取出队首回调并执行
//
// 参数:
//   tag       — 命令标签 (如 "single", "file_list", "file_download")
//   data      — 数据部分 (逗号分隔位置字段, 可为空)
//   callback  — 响应回调 (可选), 签名为 void(ErrorCode, string)
//   timeoutMs — 超时时间 (ms), 超时后触发 ErrorCode::TIMEOUT
// NOTE: 若 callback 为空则发送 fire-and-forget 命令 (不注册 pending, 不等待响应)
// ---------------------------------------------------------------------------
void RequestManager::sendCommand(
        const std::string &tag,
        const std::string &data,
        std::function<void(comm::ErrorCode, const std::string &)> callback,
        int timeoutMs,
        bool logTx)
{
    std::string line = m_proto->buildCommandPayload(tag, data) + "\r\n";
    QByteArray bytes(line.data(), static_cast<int>(line.size()));

    // 注册回调
    if (callback) {
        PendingCmd pc;
        pc.callback   = std::move(callback);
        pc.timeoutMs  = timeoutMs;
        pc.timer.start();
        m_pending[toLower(tag)].push_back(std::move(pc));
    }

    // 发送 (统一 8 字节头: type=命令, seq=0)
    if (onSendToDevice) onSendToDevice(pkt::wrap(pkt::TYPE_COMMAND, 0, bytes));

    // 日志不打印完整载荷 (命令内容可能很长), 超长时截断
    if (logTx && onLog) {
        std::string body = line.substr(0, line.size() - 2);  // 去掉末尾 \r\n
        constexpr size_t MAX_LOG = 200;
        if (body.size() > MAX_LOG) {
            const size_t total = body.size();
            body = body.substr(0, MAX_LOG) + "... (共 " + std::to_string(total) + " 字符)";
        }
        onLog("TX: " + body);
    }
}

// ============================================================================
// 超时检查
// ============================================================================

// ---------------------------------------------------------------------------
// [L4-RM] Qt 定时器槽位：遍历 m_pending 中各 deque 队首，对已过期者触发 TIMEOUT 回调。
// Flow: m_timeoutCheck timeout → checkTimeouts → 逐 deque 弹超时队首
//       → 超时项 callback(ErrorCode::TIMEOUT) → 记录日志
// NOTE: FIFO 语义下只需检查队首 (最旧项); 队首未超时则其后各项必未超时。
// ---------------------------------------------------------------------------
void RequestManager::checkTimeouts()
{
    for (auto &kv : m_pending) {
        auto &dq = kv.second;
        while (!dq.empty() && dq.front().timer.elapsed() > dq.front().timeoutMs) {
            auto cb = dq.front().callback;
            dq.pop_front();
            if (cb) cb(comm::ErrorCode::TIMEOUT, std::string());
            if (onLog) onLog("超时: tag=" + kv.first);
        }
    }

    // 清理已空的 deque
    for (auto it = m_pending.begin(); it != m_pending.end(); ) {
        if (it->second.empty()) {
            it = m_pending.erase(it);
        } else {
            ++it;
        }
    }
}

// ---------------------------------------------------------------------------
// [L4-RM] 跨标签弹出最旧的 pending 命令。
// Flow: onTextLineReceived (通用成功应答) → popOldestPending → 弹出队首
// NOTE: 设备通用成功应答不回显标签, 故需在所有标签的队首中找最旧者 (FIFO)。
//       无 pending 时返回 callback 为空的默认 PendingCmd, 调用方据此判断。
// ---------------------------------------------------------------------------
RequestManager::PendingCmd RequestManager::popOldestPending()
{
    std::string oldestTag;
    qint64      oldestElapsed = 0;
    bool        found = false;

    for (const auto &kv : m_pending) {
        if (kv.second.empty()) continue;
        qint64 e = kv.second.front().timer.elapsed();
        if (!found || e > oldestElapsed) {
            found = true;
            oldestElapsed = e;
            oldestTag = kv.first;
        }
    }

    if (!found) {
        return PendingCmd{};  // callback 为空 → 调用方视为无 pending
    }

    auto it = m_pending.find(oldestTag);
    PendingCmd cmd = std::move(it->second.front());
    it->second.pop_front();
    if (it->second.empty()) {
        m_pending.erase(it);
    }
    return cmd;
}
