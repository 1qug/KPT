// ============================================================================
// KST DeviceService 实现 — 设备业务编排层
// ============================================================================
//
// ## 本文件的结构 (按代码行顺序)
//   1. 常量           — 超时配置
//   2. 构造析构       — 组装 RequestManager + TransferEngine, 连线回调
//   3. 依赖注入       — setProtocol / setStorageDir
//   4. 连接状态       — onConnected / onDisconnected
//   5. 帧处理入口     — onTextLineReceived / onDataFrameReceived
//   6. 设备推送处理   — handleDevicePush (data_complete / status / event / error / 自检进度)
//   7. 文件列表       — requestFileList
//   8. 下载           — downloadFile
//   9. 中止           — abortTransfer
//  10. 参数配置       — setDdcParams / getDdcParams / setStoragePolicy / getStoragePolicy
//  11. 波形管理       — uploadWaveformFiles (批量顺序上注)
//  12. 回读控制       — startPlaybackByFiles / handlePlaybackStartResponse
//                        / downloadNextPlaybackFile / stopPlayback / getPlaybackStatus
//  13. 文件检索       — searchFiles
//  14. 自检与状态     — startSelfTest
//  15. 查询与辅助     — isBusy / setMode / log
//
// ## 数据流关键路径
//
//   [发送路径] 用户命令 → m_rm->sendCommand(tag, data)
//     → IProtocol::buildCommandPayload(tag, data) 拼 "tag data"
//     → 追加 \r\n → onSendToDevice(bytes) 写 TCP
//
//   [接收路径] TCP 字节到达
//     → L1 DataAccess::feed() 取文本行 / 二进制数据帧
//     → onTextLineReceived(line) / onDataFrameReceived(frame)
//     → 文本行: m_rm->onTextLineReceived → 标签 FIFO 匹配 → 命中回调 / 未命中 → onDevicePushEvent → handleDevicePush
//     → 数据帧: m_te->processFileData 写磁盘
//
//   [请求-响应] m_rm->sendCommand 注册 tag→deque<PendingCmd> 到 m_pending
//     → 收到匹配标签文本行 → 取出回调执行 → 从 deque 弹出
//     → RequestManager::checkTimeouts 定时扫超时 → 触发 TIMEOUT 回调
//
//   [下载管线] downloadFile → setMode(ReceivingFile) → m_te->startDownload
//     → requestCommand(file_download) → handleDownloadResponse → processFileData
//     → data_complete → handleDevicePush → SHA256 异步校验 → onTransferDone
//     → 回读模式下 → downloadNextPlaybackFile 串联下一个
//
// ## 线格式规范 (标签 数据, 标签与数据以空格分隔)
//   数据内所有字段/日期/时间戳一律以逗号 ',' 顺序分隔 (无 key 名);
//   时间戳统一为 yyyy,MM,dd,HH,mm,ss,zzz (如 single 2026,08,31,09,26,20,532),
//   以保证标签(空格)与字段(逗号)切分均无歧义。
// ============================================================================
#include "device_service.h"
#include "request_manager.h"
#include "transfer_engine.h"
#include "verify/decoder.h"
#include "transport/packet_framing.h"

#include <QCoreApplication>
#include <QDateTime>
#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QHash>
#include <QRegularExpression>
#include <QTimer>
#include <algorithm>
#include <cstdlib>

// ============================================================================
// 常量 — 超时配置
// ============================================================================
static constexpr int DEFAULT_TIMEOUT   = 5000;   ///< 通用命令超时 5s
static constexpr int LIST_TIMEOUT      = 10000;  ///< 文件列表超时 10s (大目录)
static constexpr int CONFIG_TIMEOUT    = 5000;   ///< 配置命令超时 5s
static constexpr int SELFTEST_TIMEOUT  = 120000; ///< 自检超时 120s
static constexpr int UPLOAD_ACK_TIMEOUT = 10000; ///< 数据上注回执超时 10s (波形)
static constexpr int RS232_READBACK_IDLE_MS = 5000; ///< X\X 回读空闲超时 5s (收到数据即重新计时)

// ============================================================================
// 匿名命名空间 — 文件级辅助函数
// ============================================================================
namespace {

/// @brief 检查文件名中是否含路径穿越字符 (.., /, \) — 客户端侧防御
/// @return true = 安全可接受
bool validatePath(const std::string &filename) {
    return !filename.empty()
        && filename.find("..") == std::string::npos
        && filename.find('/')  == std::string::npos
        && filename.find('\\') == std::string::npos;
}

// ---------------------------------------------------------------------------
// 文本行字段解析工具 — 数据部分按 ',' 顺序切分
// ---------------------------------------------------------------------------

/// @brief 全量切分: "a,b,c" → ["a","b","c"]
std::vector<std::string> splitFields(const std::string &s) {
    std::vector<std::string> out;
    size_t start = 0;
    for (;;) {
        size_t pos = s.find(',', start);
        if (pos == std::string::npos) {
            out.push_back(s.substr(start));
            break;
        }
        out.push_back(s.substr(start, pos - start));
        start = pos + 1;
    }
    return out;
}

/// @brief 有界切分: 前 n-1 个字段正常切, 末字段吸收剩余逗号
///        用于「末字段可能是自由文本」的场景.
std::vector<std::string> splitBounded(const std::string &s, size_t n) {
    std::vector<std::string> out;
    if (n == 0) return out;
    size_t start = 0;
    while (out.size() + 1 < n) {
        size_t pos = s.find(',', start);
        if (pos == std::string::npos) break;
        out.push_back(s.substr(start, pos - start));
        start = pos + 1;
    }
    out.push_back(s.substr(start));
    return out;
}

/// @brief 按索引取字段, 越界返回空串
std::string at(const std::vector<std::string> &f, size_t i) {
    return i < f.size() ? f[i] : std::string();
}

int64_t toInt64(const std::string &s) {
    return static_cast<int64_t>(strtoll(s.c_str(), nullptr, 10));
}
int toInt(const std::string &s) {
    return static_cast<int>(strtol(s.c_str(), nullptr, 10));
}
double toDouble(const std::string &s) {
    return strtod(s.c_str(), nullptr);
}
bool toBool(const std::string &s) {
    return s == "1" || s == "true";
}

/// @brief 转小写 (仅 ASCII A-Z, 用于回执文本大小写不敏感匹配)
std::string toLower(const std::string &s) {
    std::string out = s;
    for (char &c : out) {
        if (c >= 'A' && c <= 'Z') c = static_cast<char>(c - 'A' + 'a');
    }
    return out;
}

/// @brief 解析设备网络配置回执行 (CONFig MAC/IP/PORT 的查询/下发应答).
/// 支持的格式 (大小写不敏感, 冒号可为半角 ':' 或全角 '：'):
///   查询: "Current:MAC 1,1,1,1,1,1" / "Current IP:192.168.1.100" / "Current Port:8000"
///   下发: "New ip：192.168.1.100" / "New PORT:8000" / "New MAC:1,1,1,1,1,1"
/// @param[out] isQuery true=查询结果(Current), false=下发成功(New)
/// @param[out] field   "mac" | "ip" | "port"
/// @param[out] value   解析出的值 (已去首尾空白)
/// @return true = 该行确为网络配置回执
bool parseNetworkConfigLine(const std::string &line, bool &isQuery,
                            std::string &field, std::string &value)
{
    const std::string lower = toLower(line);

    // 必须含 "current" 或 "new" 之一 (且不能两者皆无/皆有), 否则非配置回执
    const bool current = lower.find("current") != std::string::npos;
    const bool newAck  = lower.find("new")     != std::string::npos;
    if (current == newAck) return false;
    isQuery = current;

    // 定位最后一个冒号 (半角 ':' 或全角 '：' UTF-8: EF BC 9A)
    const std::string fullWidth = "\xEF\xBC\x9A";
    size_t fullPos = line.rfind(fullWidth);
    size_t halfPos = line.rfind(':');
    size_t colonPos = std::string::npos;
    if (fullPos != std::string::npos) {
        colonPos = fullPos;
        if (halfPos != std::string::npos && halfPos > fullPos) colonPos = halfPos;
    } else if (halfPos != std::string::npos) {
        colonPos = halfPos;
    }

    // 字段关键字只在前缀 (最后一个冒号之前) 匹配, 避免误命中值
    const std::string label = (colonPos == std::string::npos) ? lower
                                                              : lower.substr(0, colonPos);
    if (label.find("mac")  != std::string::npos)      field = "mac";
    else if (label.find("port") != std::string::npos) field = "port";
    else if (label.find("ip")   != std::string::npos) field = "ip";
    else return false;

    // 值 = 最后一个冒号之后
    if (colonPos != std::string::npos) {
        size_t skip = (fullPos == colonPos) ? fullWidth.size() : 1;
        value = line.substr(colonPos + skip);
    } else {
        value.clear();
    }
    // 去首尾空白
    size_t b = value.find_first_not_of(" \t");
    size_t e = value.find_last_not_of(" \t");
    value = (b == std::string::npos) ? std::string() : value.substr(b, e - b + 1);
    return true;
}

/// @brief 解析 C 频段读衰减回执: "C-Band-Read CH1: RF=63.75dB IF=127.50dB"
///        (大小写不敏感, 冒号/等号两侧空格容忍) → 提取通道号 / 射频衰减 RF / 中频衰减 IF。
/// @param[out] channel 通道号 (1~8)
/// @param[out] rfDb    射频衰减 (dB)
/// @param[out] ifDb    中频衰减 (dB)
/// @return true = 该行确为 C 频段读衰减回执
bool parseCattReadLine(const std::string &line, int &channel,
                       double &rfDb, double &ifDb)
{
    const QString s = QString::fromStdString(line).trimmed();
    static const QRegularExpression re(
        QStringLiteral("C-Band-Read\\s+CH(\\d+)\\s*:\\s*RF=(\\d+(?:\\.\\d+)?)\\s*dB\\s+IF=(\\d+(?:\\.\\d+)?)\\s*dB"),
        QRegularExpression::CaseInsensitiveOption);
    const QRegularExpressionMatch m = re.match(s);
    if (!m.hasMatch()) return false;

    bool ok = false;
    channel = m.captured(1).toInt(&ok);
    if (!ok) return false;
    rfDb = m.captured(2).toDouble();
    ifDb = m.captured(3).toDouble();
    return true;
}

/// @brief 解析 ADC 运行状态回执:
///        "ADC rc=0 status=0x00000031 error=0 net=0x1 cfg_seq=4 capture=0
///         F=1000000 N=50000 mode=1 points=0 packets=0"
///        字段顺序不敏感; 数值支持 0x 前缀。
/// @return true = 该行确为 ADC 状态回执 (含 rc 字段)
bool parseAdcStatusLine(const std::string &line, comm::AdcStatusInfo &out)
{
    const QString s = QString::fromStdString(line).trimmed();
    if (!s.startsWith(QStringLiteral("ADC "), Qt::CaseInsensitive))
        return false;
    if (!s.contains(QStringLiteral("rc=")))
        return false;

    QHash<QString, QString> kv;
    const QStringList tokens =
        s.split(QRegularExpression(QStringLiteral("\\s+")), Qt::SkipEmptyParts);
    for (const QString &t : tokens) {
        const int eq = t.indexOf(QLatin1Char('='));
        if (eq <= 0)
            continue;
        kv.insert(t.left(eq).toLower(), t.mid(eq + 1));
    }
    if (!kv.contains(QStringLiteral("rc")))
        return false;

    auto toU64 = [&](const QString &key) -> quint64 {
        const QString v = kv.value(key);
        if (v.isEmpty())
            return 0;
        bool ok = false;
        const quint64 n = v.startsWith(QStringLiteral("0x"), Qt::CaseInsensitive)
            ? v.mid(2).toULongLong(&ok, 16)
            : v.toULongLong(&ok, 10);
        return ok ? n : 0;
    };

    out.rc      = int(toU64(QStringLiteral("rc")));
    out.status  = quint32(toU64(QStringLiteral("status")));
    out.error   = quint32(toU64(QStringLiteral("error")));
    out.net     = quint32(toU64(QStringLiteral("net")));
    out.cfgSeq  = quint32(toU64(QStringLiteral("cfg_seq")));
    out.capture = quint32(toU64(QStringLiteral("capture")));
    out.F       = toU64(QStringLiteral("f"));
    out.N       = toU64(QStringLiteral("n"));
    out.mode    = int(toU64(QStringLiteral("mode")));
    out.points  = toU64(QStringLiteral("points"));
    out.packets = toU64(QStringLiteral("packets"));
    out.valid   = true;
    return true;
}

/// @brief 时间戳归一化: 将日期/时间中的所有分隔符 (- : . 空格 /) 统一为逗号,
///       并统一补足毫秒段, 输出 "yyyy,MM,dd,HH,mm,ss,zzz"。
///       输入形如 "yyyy-MM-dd HH:mm:ss.zzz" 或 "yyyy-MM-dd HH.mm.ss" 均可;
///       缺毫秒时自动补 ",000"。
std::string normalizeTimestamp(std::string s) {
    for (char &c : s) {
        if (c == '-' || c == ':' || c == '.' || c == ' ' || c == '/') c = ',';
    }
    // 统一为 7 段 (yyyy,MM,dd,HH,mm,ss,zzz):
    //   5 个逗号 = 6 段缺毫秒 → 补 ",000";  6 个逗号 = 已有毫秒段 → 补足 3 位
    int commas = 0;
    for (char c : s) if (c == ',') ++commas;
    if (commas == 5) {
        s += ",000";
    } else if (commas == 6) {
        size_t last = s.find_last_of(',');
        std::string ms = s.substr(last + 1);
        while (ms.size() < 3) ms += '0';
        s = s.substr(0, last + 1) + ms;
    }
    return s;
}

/// @brief 单字段命令时间戳 (发射控制) — 全部用逗号分隔
std::string txTimestamp() {
    return QDateTime::currentDateTime().toString("yyyy,MM,dd,HH,mm,ss,zzz").toStdString();
}

} // anonymous namespace

// ============================================================================
// 构造/析构
// ============================================================================

// ---------------------------------------------------------------------------
// [L4-DS] 构造：创建 RequestManager 和 TransferEngine 子模块，
// 将所有回调钩子彼此连线，形成完整的命令收发→文件传输→结果通知管线。
// Flow: 构造 → m_rm + m_te 创建 → 回调连线 (RM→DS, TE→DS, TE→RM, TE→Proto)
// ---------------------------------------------------------------------------
DeviceService::DeviceService(QObject *parent)
    : QObject(parent)
{
    m_alive = std::make_shared<std::atomic<bool>>(true);

    // 创建子模块
    m_rm = std::make_unique<RequestManager>();
    m_te = std::make_unique<TransferEngine>();

    // 注入生命周期 (异步 SHA256 防悬空)
    m_te->setAlive(m_alive);

    // 数据上注回执超时定时器 (单次, 10s 内未收到 "success" 视为失败)
    m_uploadAckTimer = new QTimer(this);
    m_uploadAckTimer->setSingleShot(true);
    connect(m_uploadAckTimer, &QTimer::timeout, this, [this]() {
        if (!m_waitingUploadAck) return;
        log("上注失败: 等待回执超时: " + m_uploadName);
        failCurrentWaveformUpload();
    });

    // X\X RS-232 回读窗口空闲定时器: 收到数据即重新计时, 连续 5s 无新数据才结束
    m_rs232ReadbackTimer = new QTimer(this);
    m_rs232ReadbackTimer->setSingleShot(true);
    connect(m_rs232ReadbackTimer, &QTimer::timeout, this, [this]() {
        if (!m_rs232ReadbackActive) return;
        m_rs232ReadbackActive = false;
        commandLog("[X\\X 回读] 结束: 连续 5 秒无新数据 (共收到 " +
                   std::to_string(m_rs232ReadbackLines) + " 行)");
    });

    // ---------------------------------------------------------------------------
    // 连线 RequestManager 回调
    // ---------------------------------------------------------------------------

    // RM 编码文本行后需要写入 TCP 命令通道 → 透传到上层
    m_rm->onSendToDevice = [this](const QByteArray &data) {
        if (this->onSendToDevice) this->onSendToDevice(data);
    };

    // RM 日志 (TX/RX/超时, 命令通道) → 经命令日志出口
    m_rm->onLog = [this](const std::string &msg) {
        this->commandLog(msg);
    };

    // RM 收到的非匹配文本行 (设备主动推送) → DS 业务分发
    m_rm->onDevicePushEvent = [this](const std::string &tag, comm::ErrorCode code,
                                     const std::string &data) {
        this->handleDevicePush(tag, code, data);
    };

    // ---------------------------------------------------------------------------
    // 连线 TransferEngine 回调
    // ---------------------------------------------------------------------------

    // TE 需要发送文本行命令 → 委托给 RM
    m_te->requestCommand = [this](const std::string &tag,
                                   const std::string &data,
                                   std::function<void(comm::ErrorCode, const std::string &)> cb,
                                   int timeoutMs) {
        m_rm->sendCommand(tag, data, std::move(cb), timeoutMs);
    };

    // TE 需要编码数据帧 → 委托给 IProtocol
    m_te->encodeDataFrame = [this](uint32_t tid, int64_t offset, const QByteArray &data) -> QByteArray {
        if (!m_proto) return {};
        return m_proto->encodeDataFrame(tid, offset, data);
    };

    // TE 编码帧后需要写入 TCP → 透传到上层
    m_te->onSendToDevice = [this](const QByteArray &data) {
        if (this->onSendToDevice) this->onSendToDevice(data);
    };

    // TE 日志 → 经 DS 统一出口
    m_te->onLog = [this](const std::string &msg) {
        this->log(msg);
    };

    // TE 传输进度 → 透传到上层
    m_te->onProgress = [this](const comm::Progress &p) {
        if (this->onProgress) this->onProgress(p);
    };

    // TE 传输完成 (非回读下载) → 复位模式 + 透传到上层
    m_te->onTransferDone = [this](const std::string &f, bool ok) {
        // 复位 DS 模式 (下载异常 / 直接完成)
        if (m_mode == Mode::ReceivingFile) {
            setMode(Mode::Idle);
        }
        // 透传到上层
        if (this->onTransferDone) this->onTransferDone(f, ok);
        // 回读管线串联
        if (m_inPlayback) {
            if (ok) {
                m_playbackDoneSize += m_te->dlFileSize();
            } else {
                m_playbackFailedCount++;
            }
            downloadNextPlaybackFile();
        }
    };

    // TE 错误通知 → 复位模式 + 透传到上层
    m_te->onError = [this](comm::ErrorCode code, const std::string &msg) {
        // 复位 DS 模式 (传输中出现错误)
        if (m_mode == Mode::ReceivingFile) {
            setMode(Mode::Idle);
        }
        if (this->onError) this->onError(code, msg);
    };
}

// ---------------------------------------------------------------------------
// [L4-DS] 析构：标记对象已死 (防止异步 SHA256 回调在销毁后访问)、中止当前传输。
// NOTE: m_alive 是 shared_ptr<atomic<bool>>，由 handleDevicePush 中
//       verifyFileAsync 的 lambda 捕获，用于在后台线程回调排队到主线程后
//       检查 this 是否已被析构。
// ---------------------------------------------------------------------------
DeviceService::~DeviceService()
{
    m_alive->store(false, std::memory_order_release);
    abortTransfer();
}

// ============================================================================
// 依赖注入
// ============================================================================

// ---------------------------------------------------------------------------
// [L4-DS] 注入协议实现 (IProtocol) — 同时注入到 RequestManager 和本地保存.
// ---------------------------------------------------------------------------
void DeviceService::setProtocol(std::shared_ptr<IProtocol> proto)
{
    if (proto) {
        m_proto = std::move(proto);
        m_rm->setProtocol(m_proto);
    }
}

// ---------------------------------------------------------------------------
// [L4-DS] 设置文件存储根目录 (下载/回读文件写入位置)，目录不存在则自动创建。
// 同时同步到 TransferEngine。
// ---------------------------------------------------------------------------
void DeviceService::setStorageDir(const QString &dir)
{
    m_storageDir = dir;
    QDir().mkpath(m_storageDir);
    m_te->setStorageDir(dir);
}

// ============================================================================
// 连接状态
// ============================================================================

// ---------------------------------------------------------------------------
// [L4-DS] 连接建立回调。
// Flow: L1 DataAccess 检测到 TCP 连接成功 → onConnected()
//
// 状态机转换: Disconnected → Connected
//   - 委托 RequestManager 清空 pending 表
//   - 模式置为 Idle
//   - 通知上层状态变更
// ---------------------------------------------------------------------------
void DeviceService::onConnected()
{
    m_linkState = comm::LinkState::Connected;

    m_rm->onConnected();  // 清空 pending

    setMode(Mode::Idle);

    if (onStateChange) onStateChange(m_linkState);

    log("连接已建立, 协议: " + (m_proto ? m_proto->name() : std::string("(nil)")));
}

// ---------------------------------------------------------------------------
// [L4-DS] 连接断开回调。
// Flow: L1 DataAccess 检测到 TCP 断开 / 读写错误 → onDisconnected()
//
// 状态机转换: Connected → Disconnected
//   - 先中止当前传输 (abortTransfer 内部检查 linkState 决定是否发 STOP)
//   - 委托 RequestManager 通知所有 pending 回调 NOT_CONNECTED
//   - 模式置为 Idle
//   - 通知上层状态变更
// NOTE: abortTransfer 必须在 m_linkState 改为 Disconnected 之前调用，
//       因为它依赖 m_linkState==Connected 来决定是否需要发送 STOP 命令。
// ---------------------------------------------------------------------------
void DeviceService::onDisconnected()
{
    // 先中止当前传输 (abortTransfer 内部检查 m_linkState==Connected 才发 STOP)
    abortTransfer();

    m_rm->onDisconnected();  // 通知所有 pending 回调 NOT_CONNECTED + 清空 pending

    // 数据上注等待回执中因断连而失败
    if (m_waitingUploadAck) {
        m_waitingUploadAck = false;
        m_uploadPayload.clear();
        if (m_uploadAckTimer) m_uploadAckTimer->stop();
        const std::string name = m_uploadName;
        if (onTransferDone) onTransferDone(name, false);
    }

    // 波形批次因断连中止: 清理队列并通知 UI 恢复按钮状态
    if (m_uploadBatchActive) {
        m_uploadBatchActive = false;
        m_uploadRetried = false;
        m_uploadIndex = 0;
        m_uploadQueue.clear();
        m_uploadPayload.clear();
        m_waitingUploadAck = false;
        if (m_uploadAckTimer) m_uploadAckTimer->stop();
        if (onWaveformBatchDone) onWaveformBatchDone();
    }

    m_linkState = comm::LinkState::Disconnected;

    setMode(Mode::Idle);

    if (onStateChange) onStateChange(m_linkState);

    log("连接已断开");
}

// ============================================================================
// 帧处理入口
// ============================================================================

// ---------------------------------------------------------------------------
// [L4-DS] 文本行入口：L1 层解出的完整文本行 (已去 \r\n) 在此分发。
// Flow: L1 DataAccess → onTextLineReceived(line)
//
// 全权委托给 RequestManager 进行标签 FIFO 匹配：
//   1. 命中 pending 表 → RM 内部执行回调
//   2. 未命中 → RM 通过 onDevicePushEvent 回调回到 DS::handleDevicePush
// ---------------------------------------------------------------------------
void DeviceService::onTextLineReceived(const QByteArray &line)
{
    // X\X RS-232 回读窗口: 每收到一行数据即重新计时, 连续 5 秒无新数据才停止读取
    if (m_rs232ReadbackActive) {
        ++m_rs232ReadbackLines;
        if (m_rs232ReadbackTimer) m_rs232ReadbackTimer->start(RS232_READBACK_IDLE_MS);
    }

    // 网络配置回执拦截 (CONFig MAC/IP/PORT 查询/下发), 不进入 RequestManager 标签匹配
    {
        bool isQuery = false;
        std::string field, value;
        if (parseNetworkConfigLine(line.toStdString(), isQuery, field, value)) {
            // 设备对每条下发命令会先回一条空值回执 (如 "New ip："), 再回一条带值回执
            // (如 "New ip：192.168.1.101")。空值回执无意义, 直接吞掉, 避免重复记录
            // "下发成功" (否则 ip/port/mac 每个字段都会各出现两次)。
            if (value.empty()) return;
            commandLog(std::string(isQuery ? "网络配置查询回执: " : "网络配置下发成功: ") +
                       field + "=" + value);
            if (onNetworkConfig) onNetworkConfig(isQuery, field, value);
            return;
        }
    }

    // C 频段读衰减回执拦截: "C-Band CH<n>: RF=<rf>dB IF=<if>dB" → 解析后回调 onCattRead
    {
        int channel = 0;
        double rfDb = 0.0, ifDb = 0.0;
        if (parseCattReadLine(line.toStdString(), channel, rfDb, ifDb)) {
            commandLog("C频段读衰减: CH" + std::to_string(channel) +
                       " RF=" + QString::number(rfDb, 'f', 2).toStdString() +
                       "dB IF=" + QString::number(ifDb, 'f', 2).toStdString() + "dB");
            if (onCattRead) onCattRead(channel, rfDb, ifDb);
            return;
        }
    }

    // ADC 运行状态回执拦截 (1Hz 轮询): 不进入 RequestManager, 直接回调给界面画板端曲线
    {
        comm::AdcStatusInfo st;
        if (parseAdcStatusLine(line.toStdString(), st)) {
            commandLog(QString("ADC状态: rc=%1 status=0x%2 error=%3 capture=%4 cfg=%5 "
                               "F=%6 N=%7 points=%8 packets=%9")
                           .arg(st.rc)
                           .arg(st.status, 8, 16, QLatin1Char('0'))
                           .arg(st.error).arg(st.capture).arg(st.cfgSeq)
                           .arg(qulonglong(st.F)).arg(qulonglong(st.N))
                           .arg(qulonglong(st.points)).arg(qulonglong(st.packets))
                           .toStdString());
            if (onAdcStatus) onAdcStatus(st);
            return;
        }
    }

    // 数据上注回执拦截: 已发送波形数据且正在等待回执时, 识别 "success" / "error"
    if (m_waitingUploadAck) {
        std::string lower = toLower(line.toStdString());
        if (lower.find("success") != std::string::npos) {
            m_waitingUploadAck = false;
            m_uploadPayload.clear();
            if (m_uploadAckTimer) m_uploadAckTimer->stop();
            const std::string name = m_uploadName;
            log("上注成功 (success): " + name);
            if (onTransferDone) onTransferDone(name, true);
            // 当前文件成功 → 继续发送下一个
            ++m_uploadIndex;
            startNextWaveformUpload();
            return;
        }
        if (lower.find("error") != std::string::npos) {
            // 收到 error → 未重试过则重发一次, 重试后仍 error 则判定失败并继续下一个
            retryOrFailCurrentWaveformUpload("error");
            return;
        }
        // 其它文本行: 不阻断, 继续交给 RM 正常处理
    }
    m_rm->onTextLineReceived(line);
}

// ---------------------------------------------------------------------------
// [L4-DS] 数据帧入口：L1 层解码后的数据帧在此分发。
// Flow: L1 DataAccess → IProtocol::decodeDataFrame → onDataFrameReceived(frame)
//
// 仅当当前模式为 ReceivingFile 时才路由到 TransferEngine 写磁盘。
// 其他模式下数据帧被静默丢弃。
// ---------------------------------------------------------------------------
void DeviceService::onDataFrameReceived(const comm::DataFrame &frame)
{
    if (!frame.valid) return;

    // 记录从 TCP 收到的数据帧 (每个传输 ID 仅记录首块，避免 1MB/块 刷屏)
    if (frame.transfer_id != m_lastDataLogTid) {
        m_lastDataLogTid = frame.transfer_id;
        log("RX DATA: tid=" + std::to_string(frame.transfer_id) +
            " offset=" + std::to_string(frame.offset) +
            " len=" + std::to_string(frame.data.size()));
    }

    if (m_mode == Mode::ReceivingFile) {
        m_te->processFileData(frame);
    }
    // 其他模式忽略数据帧
}

// ============================================================================
// 设备推送处理 — 从 RequestManager 接收的未匹配文本行
// ============================================================================

// ---------------------------------------------------------------------------
// [L4-DS] 接收路径的兜底分发：处理所有非匹配标签的文本行 (设备主动推送)。
// Flow: RequestManager::onTextLineReceived (未命中 pending)
//       → onDevicePushEvent(tag, code, data) → handleDevicePush(tag, code, data)
//
// 支持的事件类型 (按标签匹配):
//   1. self_test_progress  → 填充 SelfTestItem → onSelfTestProgress
//   2. event_notify        → 提取 type + payload → onEvent / onDeviceEvent
//   3. error_report        → 提取错误码 + message → onError
//   4. data_complete       → 下载完成确认 (含 SHA256 校验、partial 坏块、回读管线串联)
//   5. 其余未识别 → 记录日志 (便于工业现场调试)
// ---------------------------------------------------------------------------
void DeviceService::handleDevicePush(const std::string &tag, comm::ErrorCode /*code*/,
                                     const std::string &data)
{
    // -----------------------------------------------------------------------
    // 自检进度 (设备主动推送)
    // -----------------------------------------------------------------------
    if (tag == "self_test_progress") {
        if (onSelfTestProgress) {
            auto f = splitBounded(data, 3);  // name,status,detail (detail 吸收剩余逗号)
            comm::SelfTestItem item;
            item.name   = at(f, 0);
            item.status = at(f, 1);
            item.detail = at(f, 2);
            onSelfTestProgress(item);
        }
        return;
    }

    // -----------------------------------------------------------------------
    // 通用事件 (设备主动推送: 告警/状态变化/记录开始结束等)
    // -----------------------------------------------------------------------
    if (tag == "event_notify") {
        auto f = splitBounded(data, 2);  // type,payload (payload 吸收剩余逗号)
        std::string type    = at(f, 0);
        std::string payload = at(f, 1);
        if (onEvent)       onEvent(type, payload);
        if (onDeviceEvent) onDeviceEvent(type, payload);
        return;
    }

    // -----------------------------------------------------------------------
    // 错误上报 (设备推送)
    // -----------------------------------------------------------------------
    if (tag == "error_report") {
        auto f = splitBounded(data, 2);  // code,message (message 吸收剩余逗号)
        int code = toInt(at(f, 0));
        std::string msg = at(f, 1);
        commandLog("[设备错误] code=" + std::to_string(code) + " msg=" + msg);
        if (onError) onError(static_cast<comm::ErrorCode>(code), msg);
        return;
    }

    // -----------------------------------------------------------------------
    // 传输完成确认 (设备推送: 方案B — SHA256校验, 不重传)
    // -----------------------------------------------------------------------
    if (tag == "data_complete") {
        // 格式: data_complete <status>,<sha256>[,<bad_offset>,<bad_len>...]
        auto f = splitFields(data);
        std::string status = at(f, 0);
        std::string sha256 = at(f, 1);

        // 确保文件句柄已关闭 (设备可能在数据帧未发完时提前发 data_complete)
        m_te->closeDownloadFile();

        // 从 TransferEngine 获取当前下载文件信息
        std::string filename   = m_te->currentDlFilename();
        QString     filePath   = m_te->currentDlFilePath();
        int64_t     dlFileSize = m_te->dlFileSize();

        if (status == "ok") {
            // 异步 SHA256: 后台线程计算, 不阻塞事件循环
            std::string filePathStd = filePath.toStdString();
            auto        alive       = m_alive;

            Decoder::verifyFileAsync(filePathStd, sha256,
                [this, alive, filename, filePath, dlFileSize](bool shaOk) {
                    // Worker thread → marshal 到主线程 (通过 qApp 上下文, 避免 this 悬空)
                    QMetaObject::invokeMethod(QCoreApplication::instance(),
                        [this, alive, filename, filePath, dlFileSize, shaOk]() {
                            if (!alive->load(std::memory_order_acquire)) return;

                            if (shaOk) {
                                log("传输完成: " + filename + " (SHA256 OK)");
                                setMode(Mode::Idle);
                                if (onTransferDone) onTransferDone(filename, true);
                                if (m_inPlayback) {
                                    m_playbackDoneSize += dlFileSize;
                                    downloadNextPlaybackFile();
                                }
                            } else {
                                log("SHA256校验失败: " + filename);
                                QFile::remove(filePath);
                                setMode(Mode::Idle);
                                if (onTransferDone) onTransferDone(filename, false);
                                if (m_inPlayback) {
                                    m_playbackFailedCount++;
                                    downloadNextPlaybackFile();
                                }
                            }
                        }, Qt::QueuedConnection);
                });
            return;  // 提前返回, 异步回调处理后续逻辑
        }
        else if (status == "partial") {
            // 部分完成 — 记录坏块但保留文件 (含有效数据)
            // bad_ranges 从 f[2] 起, 每两个字段一组: offset, length
            for (size_t i = 2; i + 1 < f.size(); i += 2) {
                log("  坏块: offset=" + std::to_string(toInt64(f[i])) +
                    " len=" + std::to_string(toInt64(f[i + 1])));
            }
            setMode(Mode::Idle);
            if (onTransferDone) onTransferDone(filename, false);
        }
        else {  // truncated / user_abort / 未知
            log("传输异常结束: " + filename + " status=" + status);
            QFile::remove(filePath);
            setMode(Mode::Idle);
            if (onTransferDone) onTransferDone(filename, false);
        }

        // 回读管线串联: (partial / error 同步路径)
        if (m_inPlayback) {
            m_playbackFailedCount++;
            downloadNextPlaybackFile();
        }
        return;
    }

    // -----------------------------------------------------------------------
    // 未识别的推送文本行 → 记录日志, 便于工业调试
    // -----------------------------------------------------------------------
    commandLog("[未识别推送] tag=" + tag + " data=" + data);
}

// ============================================================================
// 用户命令: 文件列表
// ============================================================================

// ---------------------------------------------------------------------------
// [L4-DS] 请求设备文件列表。
// Flow: requestFileList() → m_rm->sendCommand("file_list", "", callback, LIST_TIMEOUT)
//       → 收到响应 → 解析条目 → m_fileListCache + onFileList 回调通知上层
//
// 响应格式: file_list <count>,<name>,<size>,<modified>,<type> (逐项 4 字段)
//   modified 为逗号分隔时间戳 (yyyy,MM,dd,HH,mm,ss)
// ---------------------------------------------------------------------------
void DeviceService::requestFileList()
{
    if (isBusy()) { commandLog("忙, 拒绝 LIST"); return; }

    setMode(Mode::ReceivingList);
    m_fileListCache.clear();

    m_rm->sendCommand("file_list", "",
        [this](comm::ErrorCode code, const std::string &data) {
            if (code != comm::ErrorCode::OK) {
                setMode(Mode::Idle);
                commandLog("FILE_LIST 失败: code=" + std::to_string(static_cast<int>(code)));
                return;
            }
            auto f = splitFields(data);
            int count = toInt(at(f, 0));
            std::vector<comm::FileEntry> out;
            size_t idx = 1;
            for (int i = 0; i < count && idx + 3 < f.size(); ++i, idx += 4) {
                comm::FileEntry e;
                e.name      = f[idx];
                e.size      = toInt64(f[idx + 1]);
                e.modified  = f[idx + 2];
                e.file_type = f[idx + 3];
                out.push_back(e);
            }
            m_fileListCache = out;
            // 同步到 TransferEngine (供下载时查询文件大小)
            m_te->fileListCache = out;
            setMode(Mode::Idle);
            if (onFileList) onFileList(out);
            commandLog("FILE_LIST: " + std::to_string(out.size()) + " 个文件");
        }, LIST_TIMEOUT);
}

// ============================================================================
// 用户命令: 下载
// ============================================================================

// ---------------------------------------------------------------------------
// [L4-DS] 校验路径、查找文件大小、委托 TransferEngine 启动下载管线。
// Flow: caller → validatePath → 查 m_fileListCache 获取文件大小
//       → setMode(ReceivingFile) → m_te->startDownload(filename, fileSize)
//       → TE 内部发 file_download → handleDownloadResponse → processFileData
// ---------------------------------------------------------------------------
void DeviceService::downloadFile(const std::string &filename)
{
    if (isBusy()) { commandLog("忙, 拒绝 DOWNLOAD"); return; }

    if (!validatePath(filename)) {
        commandLog("拒绝下载: 路径非法 '" + filename + "'");
        if (onError) onError(comm::ErrorCode::PATH_INVALID, "下载路径非法: " + filename);
        return;
    }

    // 从缓存查文件大小 (预估值, TE 内部会用设备应答覆盖)
    int64_t fileSize = 0;
    for (auto &f : m_fileListCache) {
        if (f.name == filename) {
            fileSize = f.size;
            break;
        }
    }

    // 在 TE 操作之前设 mode, 防止 isBusy() 并发窗口
    setMode(Mode::ReceivingFile);

    m_te->startDownload(filename, fileSize);
}

// ============================================================================
// 中止
// ============================================================================

// ---------------------------------------------------------------------------
// [L4-DS] 紧急停止：委托 TransferEngine 清理文件句柄和上传状态、
// 处理回读管线清理、按模式向设备发送对应的 STOP 命令 (fire-and-forget)、
// 切换到 Idle。
// Flow: caller → m_te->abortTransfer (清理文件/Ticker/Bucket)
//       → 若 m_inPlayback 则恢复 storageDir → 发 STOP (不等待响应)
//       → setMode(Idle)
// ---------------------------------------------------------------------------
void DeviceService::abortTransfer()
{
    // 委托 TransferEngine 清理文件句柄 + 发送 TE 内部的 STOP 命令
    m_te->abortTransfer();

    // 清理数据上注回执等待 (波形), 避免中止后残留回执被误判
    if (m_waitingUploadAck) {
        m_waitingUploadAck = false;
        m_uploadPayload.clear();
        if (m_uploadAckTimer) m_uploadAckTimer->stop();
    }

    // 清理回读管线
    if (m_inPlayback) {
        m_inPlayback = false;
        m_storageDir = m_savedStorageDir;
        m_te->setStorageDir(m_savedStorageDir);
        if (onPlaybackComplete) onPlaybackComplete(false, "用户中止");
    }

    // 通知设备中止 (根据当前模式发对应的 STOP 命令, 不等待响应)
    if (m_linkState == comm::LinkState::Connected) {
        if (m_mode == Mode::ReceivingFile) {
            m_rm->sendCommand("file_download_stop", "", nullptr, 1000);
        } else if (m_mode == Mode::Playback) {
            m_rm->sendCommand("playback_stop", std::to_string(m_playbackId), nullptr, 1000);
        }
    }

    setMode(Mode::Idle);
    log("传输已中止");
}

// ============================================================================
// 用户命令: 参数配置
// ============================================================================

// ---------------------------------------------------------------------------
// [L4-DS] 发送 set_ddc_param (带宽/脉宽/采样率/载频/重复周期) → Configuring 模式。
// Flow: caller → m_rm->sendCommand("set_ddc_param", ...) → 收到响应 → setMode(Idle)
// ---------------------------------------------------------------------------
void DeviceService::setDdcParams(const comm::DdcParams &p)
{
    // bandwidth,pulse_width,sample_rate,center_freq,pulse_period
    std::string data = std::to_string(p.bandwidth) + "," +
                       std::to_string(p.pulse_width) + "," +
                       std::to_string(p.sample_rate) + "," +
                       std::to_string(p.center_freq) + "," +
                       std::to_string(p.pulse_period);

    setMode(Mode::Configuring);
    m_rm->sendCommand("set_ddc_param", data,
        [this](comm::ErrorCode code, const std::string &)
        {
            setMode(Mode::Idle);
            if (code == comm::ErrorCode::OK) {
                commandLog("DDC参数已应用");
            } else {
                commandLog("DDC参数设置失败: code=" + std::to_string(static_cast<int>(code)));
            }
        }, CONFIG_TIMEOUT);
}

// ---------------------------------------------------------------------------
// [L4-DS] 发送 get_ddc_param 查询，解析响应为 DdcParams 结构体，触发 onDdcParams 回调。
// Flow: caller → m_rm->sendCommand("get_ddc_param") → 解析字段 → onDdcParams
// ---------------------------------------------------------------------------
void DeviceService::getDdcParams()
{
    m_rm->sendCommand("get_ddc_param", "",
        [this](comm::ErrorCode code, const std::string &data) {
            if (code == comm::ErrorCode::OK) {
                auto f = splitFields(data);
                comm::DdcParams p;
                p.bandwidth    = toDouble(at(f, 0));
                p.pulse_width  = toDouble(at(f, 1));
                p.sample_rate  = toDouble(at(f, 2));
                p.center_freq  = toDouble(at(f, 3));
                p.pulse_period = toDouble(at(f, 4));
                commandLog("DDC: BW=" + std::to_string(p.bandwidth) + "MHz PW=" + std::to_string(p.pulse_width)
                    + "us SR=" + std::to_string(p.sample_rate) + "MSPS CF=" + std::to_string(p.center_freq)
                    + "MHz PRI=" + std::to_string(p.pulse_period) + "us");
                if (onDdcParams) onDdcParams(p);
            }
        }, CONFIG_TIMEOUT);
}

// ---------------------------------------------------------------------------
// [L4-DS] 发射控制: 连续发射/停止/单次发射 → 标签直接取 mode → 附本地时间戳发送。
// Flow: caller → mode (single/continuous/stop) → 数据=时间戳 → sendCommand → 复位模式
// ---------------------------------------------------------------------------
void DeviceService::sendTxCommand(const std::string &mode)
{
    if (mode != "single" && mode != "continuous" && mode != "stop") {
        commandLog("未知发射模式: " + mode);
        return;
    }

    // 标签 = mode 串, 数据 = 本地时间戳 (单字段, 逗号分隔)
    std::string ts = txTimestamp();

    setMode(Mode::Configuring);
    m_rm->sendCommand(mode, ts,
        [this, mode](comm::ErrorCode code, const std::string &) {
            setMode(Mode::Idle);
            if (code == comm::ErrorCode::OK) {
                commandLog(mode + " 已发送");
            } else {
                commandLog(mode + " 发送失败: code=" + std::to_string(static_cast<int>(code)));
            }
        }, CONFIG_TIMEOUT);
}

// ---------------------------------------------------------------------------
// [L4-DS] 通用文本命令发送 — 用于射频参数等已含「标签 数据」格式的命令。
// Flow: caller → sendRawCommand(line) → 按行拆分 → 首空格取标签
//       → m_rm->sendCommand(tag, data, 回调) → 收到响应后写入日志
// 支持多行 (以 \n 分隔, 行尾 \r 忽略), 每行形如 "标签 数据"。
// 响应经 RequestManager 按标签 FIFO 匹配, 命中后在此记录到日志。
// ---------------------------------------------------------------------------
void DeviceService::sendRawCommandNoWait(const std::string &text)
{
    size_t pos = text.find(' ');
    const std::string tag  = (pos == std::string::npos) ? text : text.substr(0, pos);
    const std::string data = (pos == std::string::npos) ? std::string() : text.substr(pos + 1);
    if (tag.empty())
        return;
    // nullptr=不注册 pending; logTx=false=不刷命令日志
    m_rm->sendCommand(tag, data, nullptr, 0, false);
}

void DeviceService::sendRawCommand(const std::string &text)
{
    size_t start = 0;
    while (start < text.size()) {
        size_t nl = text.find('\n', start);
        std::string line = text.substr(start,
            (nl == std::string::npos) ? std::string::npos : nl - start);
        if (!line.empty() && line.back() == '\r') line.pop_back();

        if (!line.empty()) {
            size_t pos = line.find(' ');
            std::string tag  = (pos == std::string::npos) ? line : line.substr(0, pos);
            std::string data = (pos == std::string::npos) ? std::string() : line.substr(pos + 1);

            m_rm->sendCommand(tag, data,
                [this, tag](comm::ErrorCode code, const std::string &respData) {
                    if (code == comm::ErrorCode::OK) {
                        commandLog("响应[" + tag + "]: " +
                            (respData.empty() ? std::string("ok") : respData));
                    } else if (code == comm::ErrorCode::TIMEOUT) {
                        commandLog("响应[" + tag + "]: 超时");
                    } else {
                        commandLog("响应[" + tag + "]: 错误 code=" +
                            std::to_string(static_cast<int>(code)) +
                            (respData.empty() ? std::string() : " (" + respData + ")"));
                    }
                }, CONFIG_TIMEOUT);
        }

        if (nl == std::string::npos) break;
        start = nl + 1;
    }
}

// ---------------------------------------------------------------------------
// [L4-DS] 启动 X\X RS-232 回读窗口。
// Flow: X\X 页签发送/查询指令后调用 → 打开窗口并启动 5s 空闲定时器
//       → onTextLineReceived 每收到一行数据就重新计时
//       → 连续 5s 无新数据 → 关闭窗口并记录日志 (仅记日志, 不解析回读值)
// ---------------------------------------------------------------------------
void DeviceService::beginRs232Readback()
{
    m_rs232ReadbackActive = true;
    m_rs232ReadbackLines  = 0;
    if (m_rs232ReadbackTimer) m_rs232ReadbackTimer->start(RS232_READBACK_IDLE_MS);
    commandLog("[X\\X 回读] 开始接收: 收到数据即续期, 连续 5 秒无新数据后停止");
}

// ---------------------------------------------------------------------------
// [L4-DS] 查询设备网络配置: 依次下发 CONFig:MAC? / CONFig:IP? / CONFig:PORT?
// (走 TCP 命令通道, 不注册到 RequestManager; 回执由 onTextLineReceived 拦截解析).
// Flow: caller → onSendToDevice("CONFig:MAC?\r\n") → 设备应答 "Current:MAC ..." → onNetworkConfig
// ---------------------------------------------------------------------------
void DeviceService::queryNetworkConfig()
{
    if (!onSendToDevice) {
        commandLog("网络配置查询失败: 未配置命令发送通道");
        return;
    }

    sendCommandBytes(QByteArray("CONFig:MAC?\r\n"));
    sendCommandBytes(QByteArray("CONFig:IP?\r\n"));
    sendCommandBytes(QByteArray("CONFig:PORT?\r\n"));

    commandLog("已发送网络配置查询 (CONFig:MAC?/IP?/PORT?)");
}

// ---------------------------------------------------------------------------
// [L4-DS] 下发设备网络配置: 依次发送 CONFig:IP <ip> / CONFig:PORT <port> /
// CONFig:MAC <mac>. IP 由点分转逗号 (协议要求 "192,168,1,100").
// 设备应答 "New ..." 由 onTextLineReceived 拦截并回调 onNetworkConfig(isQuery=false).
// ---------------------------------------------------------------------------
void DeviceService::setNetworkConfig(const std::string &ip, int port,
                                     const std::string &mac)
{
    if (!onSendToDevice) {
        commandLog("网络配置下发失败: 未配置命令发送通道");
        return;
    }

    // IP: 点分 → 逗号 (CONFig:IP 192,168,1,100)
    std::string ipComma = ip;
    for (char &c : ipComma) {
        if (c == '.') c = ',';
    }
	std::string macComma = mac;
	for (char& c : macComma) {
		if (c == '.') c = ',';
	}
    if (!ipComma.empty()) {
        QByteArray cmd("CONFig:IP ");
        cmd += QByteArray::fromStdString(ipComma);
        cmd += "\r\n";
        sendCommandBytes(cmd);
    }
    if (port > 0) {
        QByteArray cmd("CONFig:PORT ");
        cmd += QByteArray::number(port);
        cmd += "\r\n";
        sendCommandBytes(cmd);
    }
    if (!macComma.empty()) {
        QByteArray cmd("CONFig:MAC ");
        cmd += QByteArray::fromStdString(macComma);
        cmd += "\r\n";
        sendCommandBytes(cmd);
    }

    commandLog("已下发网络配置 (IP/PORT/MAC)");
}

// ---------------------------------------------------------------------------
// [L4-DS] C 频段读衰减: 下发 "catt_read <通道>" 命令 (fire-and-forget, 经 TCP 命令通道)。
// Flow: caller → sendCattRead(channel) → sendCommandBytes("catt_read <ch>\r\n")
//       设备回执 "C-Band CH<n>: RF=<rf>dB IF=<if>dB" 由 onTextLineReceived 拦截解析
//       → onCattRead(channel, rfDb, ifDb) 回调上层更新控件。
// ---------------------------------------------------------------------------
void DeviceService::sendCattRead(int channel)
{
    if (!onSendToDevice) {
        commandLog("C频段读衰减失败: 未配置命令发送通道");
        return;
    }

    QByteArray cmd("catt_read ");
    cmd += QByteArray::number(channel);
    cmd += "\r\n";
    sendCommandBytes(cmd);
    commandLog("已下发 C频段读衰减: catt_read " + std::to_string(channel));
}

// ---------------------------------------------------------------------------
// [L4-DS] 射频模块控制 (风扇/灯/温度) — 经 TCP 命令通道下发, 每条指令前置 8 字节帧头
// (sendCommandBytes → pkt::wrap(TYPE_COMMAND, 0, payload))。
// Flow: caller → sendCommandBytes("spi_fan 1\r\n" / "spi_led n m\r\n" / "spi_ds18b20\r\n")
// ---------------------------------------------------------------------------
void DeviceService::sendSpiFan(bool on)
{
    if (!onSendToDevice) {
        commandLog("SPI 风扇控制失败: 未配置命令发送通道");
        return;
    }

    QByteArray cmd("spi_fan ");
    cmd += (on ? "1" : "0");
    cmd += "\r\n";

    const bool ok = sendCommandBytes(cmd);
    if (ok) {
        commandLog("SPI 风扇控制已下发: spi_fan " + std::string(on ? "1" : "0"));
    } else {
        commandLog("SPI 风扇控制下发失败: TCP 发送失败");
    }
}

void DeviceService::sendSpiLed(int ledIndex, bool on)
{
    if (ledIndex < 1 || ledIndex > 2) ledIndex = 1;

    if (!onSendToDevice) {
        commandLog("SPI 灯控制失败: 未配置命令发送通道");
        return;
    }

    QByteArray cmd("spi_led ");
    cmd += QByteArray::number(ledIndex);
    cmd += ',';
    cmd += (on ? "1" : "0");
    cmd += "\r\n";

    const bool ok = sendCommandBytes(cmd);
    if (ok) {
        commandLog("SPI 灯控制已下发: spi_led " + std::to_string(ledIndex) + "," +
                   std::string(on ? "1" : "0"));
    } else {
        commandLog("SPI 灯控制下发失败: TCP 发送失败");
    }
}

void DeviceService::sendSpiTemperature()
{
    if (!onSendToDevice) {
        commandLog("SPI 温度读取失败: 未配置命令发送通道");
        return;
    }

    const bool ok = sendCommandBytes(QByteArray("spi_ds18b20\r\n"));
    if (ok) {
        commandLog("SPI 温度读取已下发: spi_ds18b20");
    } else {
        commandLog("SPI 温度读取下发失败: TCP 发送失败");
    }
}

// ---------------------------------------------------------------------------
// [L4-DS] 发送 set_storage_policy (循环覆盖、文件大小上限) → Configuring 模式。
// Flow: caller → m_rm->sendCommand("set_storage_policy") → 收到响应 → setMode(Idle)
// ---------------------------------------------------------------------------
void DeviceService::setStoragePolicy(const comm::StoragePolicy &p)
{
    // circular(0/1),file_size_mb
    std::string data = std::string(p.circular ? "1" : "0") + "," +
                       std::to_string(p.file_size_mb);

    setMode(Mode::Configuring);
    m_rm->sendCommand("set_storage_policy", data,
        [this](comm::ErrorCode code, const std::string &) {
            setMode(Mode::Idle);
            commandLog(code == comm::ErrorCode::OK ? "存储策略已下发" : "存储策略下发失败");
        }, CONFIG_TIMEOUT);
}

// ---------------------------------------------------------------------------
// [L4-DS] 发送 get_storage_policy 查询，解析响应为 StoragePolicy 结构体，触发 onStoragePolicy 回调。
// Flow: caller → m_rm->sendCommand("get_storage_policy") → 解析字段 → onStoragePolicy
// ---------------------------------------------------------------------------
void DeviceService::getStoragePolicy()
{
    m_rm->sendCommand("get_storage_policy", "",
        [this](comm::ErrorCode code, const std::string &data) {
            if (code == comm::ErrorCode::OK) {
                auto f = splitFields(data);  // circular,file_size_mb
                comm::StoragePolicy sp;
                sp.circular     = toBool(at(f, 0));
                sp.file_size_mb = toInt(at(f, 1));
                commandLog("存储策略: circular=" + std::to_string(sp.circular) +
                    " size=" + std::to_string(sp.file_size_mb) + "MB");
                if (onStoragePolicy) onStoragePolicy(sp);
            }
        }, CONFIG_TIMEOUT);
}

// ============================================================================
// 用户命令: 波形管理
// ============================================================================

// ---------------------------------------------------------------------------
// [L4-DS] 批量上注波形文件: 按队列顺序逐个发送, 当前文件收到 "success" 后才
// 发送下一个; 收到 "error" 重试一次, 仍失败则回调 onWaveformFileFailed,
// 然后继续下一个文件, 队列耗尽后回调 onWaveformBatchDone。
// Flow: caller → m_uploadQueue → startNextWaveformUpload
//       → 按 4096 分包 + finish → 等待回执 → success / error / 超时
// NOTE: 数据已在上层完成"删除前两行 + 删除逗号 + 前4位长度头"的处理，
//       这里分包后原样写入 TCP，设备端按序号重组为原始 payload 数据。
// ---------------------------------------------------------------------------
void DeviceService::uploadWaveformFiles(const std::vector<std::vector<uint8_t>> &files,
                                        const std::vector<int> &fileNumbers)
{
    if (files.empty()) {
        log("波形上注失败: 未选择波形文件");
        if (onWaveformBatchDone) onWaveformBatchDone();
        return;
    }

    if (!onSendToDevice) {
        log("波形上注失败: 未配置 TCP 发送通道");
        if (onWaveformBatchDone) onWaveformBatchDone();
        return;
    }

    if (m_uploadBatchActive) {
        log("波形上注正在进行中, 忽略本次请求");
        return;
    }

    m_uploadQueue = files;
    m_uploadNumbers = fileNumbers;
    m_uploadIndex = 0;
    m_uploadRetried = false;
    m_uploadBatchActive = true;
    log("开始批量上注波形, 共 " + std::to_string(m_uploadQueue.size()) + " 个文件");
    startNextWaveformUpload();
}

// ---------------------------------------------------------------------------
// [L4-DS] 开始发送队列中的下一个波形文件; 队列耗尽时结束批次。
// ---------------------------------------------------------------------------
void DeviceService::startNextWaveformUpload()
{
    if (!m_uploadBatchActive)
        return;

    if (m_uploadIndex >= m_uploadQueue.size()) {
        log("波形批量上注完成, 共 " + std::to_string(m_uploadQueue.size()) + " 个文件");
        m_uploadQueue.clear();
        m_uploadNumbers.clear();
        m_uploadIndex = 0;
        m_uploadRetried = false;
        m_uploadBatchActive = false;
        m_uploadPayload.clear();
        m_waitingUploadAck = false;
        if (m_uploadAckTimer) m_uploadAckTimer->stop();
        if (onWaveformBatchDone) onWaveformBatchDone();
        return;
    }

    const auto &data = m_uploadQueue[m_uploadIndex];
    // 日志名使用波形文件固定序号 (与 finish_N 一致)
    const int waveformNumber = (m_uploadIndex < m_uploadNumbers.size())
                                   ? m_uploadNumbers[m_uploadIndex]
                                   : static_cast<int>(m_uploadIndex) + 1;
    m_uploadName = "waveform #" + std::to_string(waveformNumber);
    m_uploadRetried = false;
    if (!data.empty()) {
        m_uploadPayload = QByteArray(reinterpret_cast<const char *>(data.data()),
                                     static_cast<int>(data.size()));
    } else {
        m_uploadPayload.clear();
    }

    if (m_uploadPayload.isEmpty()) {
        log("波形上注失败: 数据为空: " + m_uploadName);
        failCurrentWaveformUpload();
        return;
    }

    sendUploadPacketsAndFinish();
}

// ---------------------------------------------------------------------------
// [L4-DS] 当前波形文件判定失败: 通知失败/UI 后继续发送下一个文件。
// ---------------------------------------------------------------------------
void DeviceService::failCurrentWaveformUpload()
{
    const int failedIndex = static_cast<int>(m_uploadIndex);
    m_waitingUploadAck = false;
    m_uploadPayload.clear();
    if (m_uploadAckTimer) m_uploadAckTimer->stop();

    if (onTransferDone) onTransferDone(m_uploadName, false);
    if (onWaveformFileFailed) onWaveformFileFailed(failedIndex);

    if (!m_uploadBatchActive)
        return;
    ++m_uploadIndex;
    startNextWaveformUpload();
}

// ---------------------------------------------------------------------------
// [L4-DS] 收到 error: 未重试则用缓存数据重发一次; 已重试则判定当前文件失败。
// ---------------------------------------------------------------------------
void DeviceService::retryOrFailCurrentWaveformUpload(const std::string &reason)
{
    if (m_uploadAckTimer) m_uploadAckTimer->stop();
    m_waitingUploadAck = false;

    if (!m_uploadRetried) {
        m_uploadRetried = true;
        log("上注收到 " + reason + ", 重试一次: " + m_uploadName);
        sendUploadPacketsAndFinish();
        return;
    }

    log("上注重试后仍 " + reason + ", 判定失败: " + m_uploadName);
    failCurrentWaveformUpload();
}

// ---------------------------------------------------------------------------
// [L4-DS] 发送波形数据的所有 4096 字节分包 (不含 finish)。
// Flow: m_uploadPayload → 分包 wrap(数据头) → onSendToDevice
// 返回 true=全部分包发送成功; false=TCP 发送失败 (已判定当前文件失败)。
// ---------------------------------------------------------------------------
bool DeviceService::sendUploadPackets()
{
    uint32_t seq = 1;  // 序号从 1 开始, 按分包数量递增
    for (int off = 0; off < m_uploadPayload.size(); off += pkt::WAVEFORM_PACKET_SIZE) {
        const QByteArray chunk  = m_uploadPayload.mid(off, pkt::WAVEFORM_PACKET_SIZE);
        const QByteArray packet = pkt::wrap(pkt::TYPE_WAVEFORM, seq, chunk);

        if (!onSendToDevice(packet)) {
            log("上注失败: TCP 发送失败: " + m_uploadName);
            failCurrentWaveformUpload();
            return false;
        }
        ++seq;
    }

    log("上注已发送 (" + std::to_string(m_uploadPayload.size()) + " bytes, " +
        std::to_string(seq - 1) + " 包): " + m_uploadName);
    return true;
}

// ---------------------------------------------------------------------------
// [L4-DS] 发送 "finish" 命令并进入等待回执状态。
// Flow: sleep 1s → sendCommandBytes("finish_<N>") → m_waitingUploadAck=true
//       → onTextLineReceived 识别 "success" (完成) / "error" (重发)
// 返回 true=finish 已发送; false=发送失败 (已清理并回调 onTransferDone)。
// NOTE: 批量上注时 finish 带上波形文件的固定序号 (波形文件1 → "finish_1\r\n"
//       ... 波形文件8 → "finish_8\r\n"), 与界面上文件所在行一一对应,
//       而不是按本次实际发送顺序从 1 开始编号。
// ---------------------------------------------------------------------------
bool DeviceService::sendUploadFinish()
{
    std::this_thread::sleep_for(std::chrono::seconds(1));

    // 固定序号: 只选部分文件上注时仍保持 波形文件N → finish_N
    const int waveformNumber = (m_uploadIndex < m_uploadNumbers.size())
                                   ? m_uploadNumbers[m_uploadIndex]
                                   : static_cast<int>(m_uploadIndex) + 1;
    const std::string waveformNo = std::to_string(waveformNumber);
    // 发送 finish 命令 (8 字节命令头 + "finish <N>\r\n" 载荷, 经 TCP 下发)
    QByteArray finishCmd("finish ");
    finishCmd += QByteArray::number(waveformNumber);
    finishCmd += "\r\n";

    if (!sendCommandBytes(finishCmd)) {
        log("上注失败: finish " + waveformNo + " 命令发送失败: " + m_uploadName);
        failCurrentWaveformUpload();
        return false;
    }

    // 发送成功 → 进入等待回执状态, 由 onTextLineReceived 识别 "success"/"error"
    m_waitingUploadAck = true;
    if (m_uploadAckTimer) m_uploadAckTimer->start(UPLOAD_ACK_TIMEOUT);
    log("波形文件" + waveformNo + ": finish " + waveformNo +
        ", 等待设备回执: " + m_uploadName);
    return true;
}

// ---------------------------------------------------------------------------
// [L4-DS] 发送波形数据的所有分包 + 末尾 finish 命令。
// Flow: sendUploadPackets → sendUploadFinish
// 收到 error 后的重发复用此函数。
// ---------------------------------------------------------------------------
void DeviceService::sendUploadPacketsAndFinish()
{
    if (!sendUploadPackets()) return;
    sendUploadFinish();
}

// ============================================================================
// 用户命令: 回读控制
// ============================================================================

// ---------------------------------------------------------------------------
// [L4-DS] 启动文件列表回读：预装文件名队列，发送 playback_start (mode="filelist") → Playback 模式。
// Flow: caller → m_playbackQueue = files → m_rm->sendCommand("playback_start", ...)
//       → handlePlaybackStartResponse → downloadNextPlaybackFile
//
// 请求格式: playback_start filelist,<playback_id>,<count>,<f1>,<f2>,...
// ---------------------------------------------------------------------------
void DeviceService::startPlaybackByFiles(const std::vector<std::string> &files,
                                          const std::string &savePath)
{
    if (isBusy()) { log("忙, 拒绝回读"); return; }

    m_playbackSavePath = savePath;
    m_playbackQueue = files;
    m_playbackIndex = 0;

    std::string data = "filelist," + std::to_string(++m_playbackId) + "," +
                       std::to_string(files.size());
    for (auto &f : files) data += ",\"" + f + "\"";

    setMode(Mode::Playback);
    m_rm->sendCommand("playback_start", data,
        [this](comm::ErrorCode code, const std::string &data) {
            handlePlaybackStartResponse(code, data);
        }, DEFAULT_TIMEOUT * 3);
}

// ---------------------------------------------------------------------------
// [L4-DS] 解析回读应答：时间模式下从设备响应填充文件队列；然后启动顺序下载。
// Flow: handlePlaybackStartResponse → 填充 m_playbackQueue (若为空)
//       → 保存 storageDir → downloadNextPlaybackFile
//
// 响应格式: playback_start <total_size>,<count>,<name1>,<name2>,...
// ---------------------------------------------------------------------------
void DeviceService::handlePlaybackStartResponse(comm::ErrorCode code,
                                                  const std::string &data)
{
    if (code != comm::ErrorCode::OK) {
        setMode(Mode::Idle);
        log("回读启动失败");
        if (onPlaybackComplete) onPlaybackComplete(false, "设备拒绝回读请求");
        return;
    }

    auto f = splitFields(data);
    int64_t totalSize = toInt64(at(f, 0));
    int count = toInt(at(f, 1));

    // 时间模式: 从设备响应中提取文件列表
    if (m_playbackQueue.empty()) {
        for (int i = 0; i < count && 2 + i < static_cast<int>(f.size()); ++i) {
            m_playbackQueue.push_back(f[2 + i]);
        }
    }

    if (m_playbackQueue.empty()) {
        setMode(Mode::Idle);
        log("回读失败: 无匹配文件");
        if (onPlaybackComplete) onPlaybackComplete(false, "时间范围内无文件");
        return;
    }

    m_playbackIndex       = 0;
    m_playbackFailedCount = 0;
    m_playbackTotalSize   = totalSize;
    m_playbackDoneSize    = 0;
    m_inPlayback          = true;
    m_savedStorageDir     = m_storageDir;

    log("回读开始: " + std::to_string(m_playbackQueue.size()) + " 个文件, " +
        std::to_string(m_playbackTotalSize) + " bytes");

    downloadNextPlaybackFile();
}

// ---------------------------------------------------------------------------
// [L4-DS] 从回读队列中弹出下一个文件，切换 storageDir 为保存路径，启动下载。
// Flow: downloadNextPlaybackFile → downloadFile(next)
//       → (data_complete 时) → downloadNextPlaybackFile (递归串联)
//       → 队列耗尽 → 恢复状态 → onPlaybackComplete
// ---------------------------------------------------------------------------
void DeviceService::downloadNextPlaybackFile()
{
    if (m_playbackIndex >= m_playbackQueue.size()) {
        // 全部下载完成
        m_inPlayback = false;
        m_storageDir = m_savedStorageDir;
        m_te->setStorageDir(m_savedStorageDir);
        setMode(Mode::Idle);

        std::string summary = std::to_string(m_playbackQueue.size()) + " 个文件, " +
                              std::to_string(m_playbackDoneSize) + " bytes";
        bool ok = (m_playbackFailedCount == 0);
        log(ok ? ("回读完成: " + summary) :
                 ("回读部分完成(失败" + std::to_string(m_playbackFailedCount) + "): " + summary));
        if (onPlaybackComplete) onPlaybackComplete(ok, summary);
        return;
    }

    std::string nextFile = m_playbackQueue[m_playbackIndex++];
    log("回读下载[" + std::to_string(m_playbackIndex) + "/" +
        std::to_string(m_playbackQueue.size()) + "]: " + nextFile);

    // 每个回读文件下载到 playbackSavePath
    m_storageDir = QString::fromStdString(m_playbackSavePath);
    m_te->setStorageDir(m_storageDir);

    downloadFile(nextFile);
}

// ---------------------------------------------------------------------------
// [L4-DS] 中止回读：清除 m_inPlayback 标志，发送 playback_stop，恢复存储目录。
// Flow: caller → m_inPlayback=false → m_rm->sendCommand("playback_stop", playback_id)
//       → 回调中恢复 storageDir → onPlaybackComplete
// ---------------------------------------------------------------------------
void DeviceService::stopPlayback()
{
    // 立即停止回读管线, 防止 data_complete 竞态触发下一个下载
    bool wasInPlayback = m_inPlayback;
    m_inPlayback = false;
    std::string savedDir = m_savedStorageDir.toStdString();
    int64_t doneSize = m_playbackDoneSize;

    m_rm->sendCommand("playback_stop", std::to_string(m_playbackId),
        [this, wasInPlayback, savedDir, doneSize](comm::ErrorCode code, const std::string &) {
            if (code == comm::ErrorCode::OK) {
                log("回读已停止");
            }
            // 恢复存储目录
            if (wasInPlayback) {
                m_storageDir = QString::fromStdString(savedDir);
                m_te->setStorageDir(m_storageDir);
            }
            setMode(Mode::Idle);
            if (onPlaybackComplete) {
                onPlaybackComplete(code == comm::ErrorCode::OK,
                                   "用户中止 (" + std::to_string(doneSize) + " bytes 已完成)");
            }
        });
}

// ---------------------------------------------------------------------------
// [L4-DS] 查询当前回读进度：发送 playback_status，解析 status/pct/done_bytes/total_bytes。
// Flow: caller → m_rm->sendCommand("playback_status") → 解析字段 → onPlaybackStatus
// ---------------------------------------------------------------------------
void DeviceService::getPlaybackStatus()
{
    m_rm->sendCommand("playback_status", std::to_string(m_playbackId),
        [this](comm::ErrorCode code, const std::string &data) {
            if (code == comm::ErrorCode::OK && onPlaybackStatus) {
                auto f = splitFields(data);  // status,progress_pct,done_bytes,total_bytes
                std::string status = at(f, 0);
                int pct       = toInt(at(f, 1));
                int64_t done  = toInt64(at(f, 2));
                int64_t total = toInt64(at(f, 3));
                onPlaybackStatus(status, pct, done, total);
            }
        });
}

// ============================================================================
// 用户命令: 文件检索
// ============================================================================

// ---------------------------------------------------------------------------
// [L4-DS] 发送 file_search，携带可选过滤参数 (时间范围、名称/类型过滤、大小范围)。
// Flow: caller → m_rm->sendCommand("file_search") → 解析字段 → onFileList
//
// 请求格式: file_search <start_time>,<end_time>,<name_filter>,<type_filter>,<min_size>,<max_size>
//   时间戳为逗号分隔; 空筛选字段留空; 大小为 0 表示不限制
// ---------------------------------------------------------------------------
void DeviceService::searchFiles(const comm::FileSearchFilter &filter)
{
    std::string s = normalizeTimestamp(filter.start_time);
    std::string e = normalizeTimestamp(filter.end_time);

	std::string data = "\"" + s + "\",\"" + e + "\",\"" + filter.name_filter + "\",\"" +
		filter.type_filter + "\"," +
		std::to_string(filter.min_size) + "," +
		std::to_string(filter.max_size);
    m_rm->sendCommand("file_search", data,
        [this](comm::ErrorCode code, const std::string &data) {
            if (code == comm::ErrorCode::OK && onFileList) {
                auto f = splitFields(data);
                int count = toInt(at(f, 0));
                std::vector<comm::FileEntry> out;
                size_t idx = 1;
                for (int i = 0; i < count && idx + 3 < f.size(); ++i, idx += 4) {
                    comm::FileEntry e;
                    e.name     = f[idx];
                    e.size     = toInt64(f[idx + 1]);
                    e.modified = f[idx + 2];
                    out.push_back(e);
                }
                onFileList(out);
            }
        });
}

// ============================================================================
// 用户命令: 自检与状态
// ============================================================================

// ---------------------------------------------------------------------------
// [L4-DS] 发送 self_test (按级别)，解析逐项结果为 SelfTestResult，触发 onSelfTestResult。
// Flow: caller → m_rm->sendCommand("self_test", level) → 解析 items → onSelfTestResult
//
// 响应格式: self_test <overall>,<count>,<name>,<status>,<detail> (逐项 3 字段)
// ---------------------------------------------------------------------------
//void DeviceService::startSelfTest(const std::string &level)
//{
//    m_rm->sendCommand("self_test", level,
//        [this](comm::ErrorCode code, const std::string &data) {
//            if (code == comm::ErrorCode::OK && onSelfTestResult) {
//                auto f = splitFields(data);
//                comm::SelfTestResult r;
//                r.overall = at(f, 0);
//                int count = toInt(at(f, 1));
//                size_t idx = 2;
//                for (int i = 0; i < count && idx + 2 < f.size(); ++i, idx += 3) {
//                    comm::SelfTestItem item;
//                    item.name   = f[idx];
//                    item.status = f[idx + 1];
//                    item.detail = f[idx + 2];
//                    r.items.push_back(item);
//                }
//                onSelfTestResult(r);
//                log("自检完成: " + r.overall);
//            }
//        }, SELFTEST_TIMEOUT);
//}
void DeviceService::startSelfTest()
{
	m_rm->sendCommand("self_test", "",   // 第二个参数传空串，表示无级别或默认级别
		[this](comm::ErrorCode code, const std::string& data) {
			if (code == comm::ErrorCode::OK && onSelfTestResult) {
				auto f = splitFields(data);
				comm::SelfTestResult r;
				r.overall = at(f, 0);
				int count = toInt(at(f, 1));
				size_t idx = 2;
				for (int i = 0; i < count && idx + 2 < f.size(); ++i, idx += 3) {
					comm::SelfTestItem item;
					item.name = f[idx];
					item.status = f[idx + 1];
					item.detail = f[idx + 2];
					r.items.push_back(item);
				}
				onSelfTestResult(r);
				commandLog("自检完成: " + r.overall);
			}
		}, SELFTEST_TIMEOUT);
}

// ============================================================================
// 查询与辅助方法
// ============================================================================

// ---------------------------------------------------------------------------
// [L4-DS] 忙状态查询：仅在 Idle 模式下可接受新传输请求。
// Flow: caller → isBusy() → return m_mode != Mode::Idle
// ---------------------------------------------------------------------------
bool DeviceService::isBusy() const
{
    return m_mode != Mode::Idle;
}

// ---------------------------------------------------------------------------
// [L4-DS] 状态机模式转换：原子更新 m_mode，如已在目标模式则无操作。
// Flow: caller → setMode(new) → m_mode = new
// ---------------------------------------------------------------------------
void DeviceService::setMode(Mode m)
{
    if (m_mode != m) {
        m_mode = m;
    }
}

// ---------------------------------------------------------------------------
// [L4-DS] 通过 onLog 回调输出日志消息 (若已注册)。
// Flow: caller → log(msg) → onLog(msg)
// ---------------------------------------------------------------------------
void DeviceService::log(const std::string &msg)
{
    if (onLog) onLog(msg);
}

// ---------------------------------------------------------------------------
// [L4-DS] 命令通道日志出口 (TX/RX/应答/推送等命令相关消息)。
// Flow: caller → commandLog(msg) → onCommandLog(msg)
// ---------------------------------------------------------------------------
void DeviceService::commandLog(const std::string &msg)
{
    if (onCommandLog) onCommandLog(msg);
}

// ---------------------------------------------------------------------------
// [L4-DS] 发送命令: 统一 8 字节头 (type=命令, seq=0) + 载荷, 经 TCP 发送。
// 用于绕过 RequestManager 的直接命令发送 (网络配置 / SPI 配置)。
// Flow: caller → sendCommandBytes(cmd) → pkt::wrap(命令头) → onSendToDevice → TCP
// ---------------------------------------------------------------------------
bool DeviceService::sendCommandBytes(const QByteArray &cmd)
{
    if (!onSendToDevice) return false;
    return onSendToDevice(pkt::wrap(pkt::TYPE_COMMAND, 0, cmd));
}
