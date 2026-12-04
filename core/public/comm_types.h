#ifndef COMM_TYPES_V14_H
#define COMM_TYPES_V14_H
// ============================================================================
// KST  公共类型定义
// 零 Qt 依赖 — 供外部调用方和通信库内部共用
// ============================================================================
#include <cstdint>
#include <string>
#include <vector>
#include <functional>

namespace comm {

// ============================================================================
// 一、帧协议常量 — 定义了 KST 私有二进制帧的线格式
// ============================================================================
// 两种帧共用 STX 同步头区分类型, 所有多字节字段均为大端序 (网络序)
// ============================================================================

/// 帧同步头 — L1 DataAccess 层用这两个魔数在 TCP 字节流中定位帧边界
constexpr uint16_t STX_CONTROL = 0xA55A;   ///< 控制帧: 命令/响应/事件 (走 JSON 载荷)
constexpr uint16_t STX_DATA    = 0xA5A5;   ///< 数据帧: 文件传输数据块 (走原始字节)

/// 帧头/帧尾字节数 — 用于帧边界计算和缓冲区分配
constexpr int CONTROL_FRAME_HEADER = 14;    ///< STX(2)+SEQ(4)+CMD(2)+FLAGS(2)+LEN(4)
constexpr int CONTROL_FRAME_FOOTER = 2;     ///< CRC16 (2B)
constexpr int DATA_FRAME_HEADER    = 18;    ///< STX(2)+transferId(4)+offset(8)+length(4)
constexpr int DATA_FRAME_FOOTER    = 4;     ///< CRC32C (4B)

/// 帧大小限制 — 由千兆网口带宽(125MB/s)和嵌入式设备内存预算决定
constexpr uint32_t MAX_CONTROL_PAYLOAD = 65535;    ///< JSON 载荷上限 64KB (超过需分片)
constexpr uint32_t MAX_DATA_CHUNK      = 1048576;  ///< 数据帧默认块 1MB (千兆线速 ~8.4ms/块)
constexpr uint32_t MAX_FRAME_SCAN      = 1048576;  ///< STX 扫描窗口, 超时未找到则重置

// ============================================================================
// 二、命令码 — 帧头 CMD 字段的二进制值 (大端序)
// ============================================================================
// 命名规则: 前缀为命令组, 后缀 01 起顺序编号
// 上位机通过 IProtocol::resolveCmdCode() 将字符串命令名映射到这些值
// 业务层(DeviceService)不直接引用此枚举, 只使用字符串命令名
// ============================================================================

enum class CmdCode : uint16_t {
    // --- 系统通信 0x00xx ---
    HEARTBEAT          = 0x0001,  ///< 心跳: 双方保活, TcpChannel 自动管理
    DISCONNECT         = 0x0003,  ///< 主动断开: 通知对方准备下线
    SYNC_TIME          = 0x0004,  ///< 时间同步: PC 时间→设备

    // --- 参数配置 0x01xx (需求1 DDC参数 / 需求5 波形管理) ---
    SET_DDC_PARAM      = 0x0101,  ///< 写 DDC 参数 (带宽/脉宽/采样频率/载频中频/脉冲重复周期)
    GET_DDC_PARAM      = 0x0102,  ///< 读 DDC 参数 → 响应由 onDdcParams 回调
    SET_STORAGE_POLICY = 0x0103,  ///< 写存储策略 (循环覆盖/单文件大小)
    GET_STORAGE_POLICY = 0x0104,  ///< 读存储策略 → 响应由 onStoragePolicy 回调
    WAVEFORM_UPLOAD    = 0x0105,  ///< 上注波形文件到设备 (走数据帧管道)
    SET_TX_ENABLE      = 0x0108,  ///< 发射使能开关
    TX_CONTINUOUS      = 0x0109,  ///< 连续发射 (附本地时间戳)
    TX_STOP            = 0x010A,  ///< 停止发射 (附本地时间戳)
    TX_SINGLE          = 0x010B,  ///< 单次发射 (附本地时间戳)

    // --- 文件传输 0x02xx (需求3 数据访问) ---
    FILE_LIST          = 0x0201,  ///< 列出设备文件 → 响应由 onFileList 回调
    FILE_DOWNLOAD      = 0x0202,  ///< 下载文件: 设备→PC (走数据帧管道, 完成后设备发 DATA_COMPLETE)
    FILE_UPLOAD        = 0x0203,  ///< 上传文件: PC→设备 (走数据帧管道+TokenBucket限速)
    FILE_DOWNLOAD_STOP = 0x0204,  ///< 中止下载
    FILE_UPLOAD_STOP   = 0x0205,  ///< 中止上传

    // --- 文件管理 0x03xx (需求4) ---
    FILE_DELETE        = 0x0301,  ///< 删除文件 (支持批量路径)
    FILE_RENAME        = 0x0302,  ///< 重命名文件
    FILE_FORMAT        = 0x0303,  ///< 格式化存储卷
    FILE_MKDIR         = 0x0304,  ///< 创建目录
    FILE_INFO          = 0x0305,  ///< 查询单个文件元信息

    // --- 文件检索 0x04xx (需求6) ---
    FILE_SEARCH        = 0x0401,  ///< 按时间/名称/类型条件搜索 → 响应由 onFileList 回调
    FILE_EXPORT        = 0x0402,  ///< 按条件导出文件包

    // --- 回读控制 0x05xx (需求2) ---
    PLAYBACK_START     = 0x0501,  ///< 启动回读 (时间模式/文件列表模式)
    PLAYBACK_STOP      = 0x0502,  ///< 停止回读
    PLAYBACK_STATUS    = 0x0503,  ///< 查询回读进度 → 响应由 onPlaybackStatus 回调

    // --- 自检与状态 0x06xx (需求7) ---
    SELF_TEST          = 0x0601,  ///< 启动自检 → 进度由 SELF_TEST_PROGRESS 推送, 结果由 onSelfTestResult 回调
    SELF_TEST_PROGRESS = 0x0602,  ///< 自检进度 (设备主动推送, 逐项)

    // --- 数据传输控制 0xF0xx ---
    DATA_COMPLETE      = 0xF001,  ///< 设备推送: 传输完成 (携带 sha256+status+bad_ranges)
    DATA_NACK          = 0xF002,  ///< 未确认数据 (请求重发指定区间)

    // --- 错误与事件 0xFFxx ---
    ERROR_REPORT       = 0xFFFE,  ///< 设备错误上报
    EVENT_NOTIFY       = 0xFFFF,  ///< 设备通用事件通知
};

// ============================================================================
// 三、FLAGS 位定义
// ============================================================================

enum class FrameFlags : uint16_t {
    REQUEST  = 0x0000,  // Bit0=0: 请求
    RESPONSE = 0x0001,  // Bit0=1: 响应
    MORE     = 0x0002,  // Bit1=1: 还有后续帧
    ERROR    = 0x0004,  // Bit2=1: 错误帧
};

// ============================================================================
// 四、响应码
// ============================================================================

enum class ErrorCode : uint16_t {
    // 成功
    OK       = 0x0000,
    ACCEPTED = 0x0001,  // 请求已接受, 异步处理中

    // 客户端错误 0x10xx
    PARAM_INVALID     = 0x1001,
    BUSY              = 0x1002,
    NOT_CONNECTED     = 0x1003,
    CMD_UNKNOWN       = 0x1004,
    SEQ_DUPLICATE     = 0x1005,
    FRAME_INVALID     = 0x1006,
    AUTH_REQUIRED     = 0x1007,
    PERMISSION_DENIED = 0x1008,
    TIMEOUT           = 0x1009,

    // 文件/存储错误 0x20xx
    FILE_NOT_FOUND = 0x2001,
    FILE_EXISTS    = 0x2002,
    PATH_INVALID   = 0x2003,
    DISK_FULL      = 0x2004,
    DISK_IO        = 0x2005,
    FILE_LOCKED    = 0x2006,
    NAME_TOO_LONG  = 0x2007,

    // 传输错误 0x30xx
    TRANSFER_TIMEOUT     = 0x3001,
    CHECKSUM_MISMATCH    = 0x3002,
    TRANSFER_ID_INVALID  = 0x3003,
    CHUNK_RANGE          = 0x3004,
    CHUNK_SIZE           = 0x3005,

    // 硬件错误 0x40xx
    HW_FAULT         = 0x4001,
    OVER_TEMP        = 0x4002,
    SELF_TEST_FAILED = 0x4003,
    POWER_FAULT      = 0x4004,
    CLOCK_FAULT      = 0x4005,

    // 系统错误 0xF0xx
    INTERNAL       = 0xF001,
    NOT_IMPLEMENTED = 0xF002,
    UNKNOWN        = 0xFFFF,
};

// ============================================================================
// 五、数据结构 — API 参数和回调中使用的值对象 (零 Qt 依赖)
// ============================================================================

/// 文件条目 — FILE_LIST / FILE_SEARCH 响应解包后通过 onFileList 回调传给 GUI
struct FileEntry {
    std::string name;             ///< 文件名 (不含路径)
    int64_t     size     = 0;     ///< 字节数
    std::string modified;         ///< 修改时间, 格式 "yyyy-MM-dd HH:mm:ss"
    std::string file_type;        ///< 类型标签: "data"|"waveform"|"config"|"log"
    int64_t     id        = 0;    ///< 文件 ID (设备侧内部编号)
    std::string checksum;         ///< 文件校验和 (HEX, 设备侧计算)
};

/// 传输进度 — 下载/上传过程中通过 onProgress 回调定时推送给 GUI
struct Progress {
    std::string filename;         ///< 正在传输的文件名
    int         pct         = 0;  ///< 进度百分比 0-100
    double      speed_mbps  = 0.0;///< 瞬时速率 (MByte/s, 非 Mbps)
    int64_t     remain_sec  = 0;  ///< 预估剩余秒数
    int64_t     transferred = 0;  ///< 已传输字节数
    int64_t     total       = 0;  ///< 总字节数
};

/// 自检单项 — SELF_TEST_PROGRESS 推送中每条项目
struct SelfTestItem {
    std::string name;             ///< 检测项名称, 如 "内存检测"
    std::string status;           ///< "OK"|"WARN"|"FAIL"|"running"|"pending"
    std::string detail;           ///< 详情, 如 "DDR4 8GB OK"
};

/// 自检总结果 — SELF_TEST 响应解包后给 onSelfTestResult
struct SelfTestResult {
    std::string overall;          ///< 总评: "passed"|"degraded"|"failed"
    std::vector<SelfTestItem> items; ///< 各分项结果
};

/// 缺失区间 — DATA_NACK 帧中请求重发的数据区间
struct MissingRange {
    int64_t offset = 0;
    int64_t length = 0;
};

/// 坏块区间 — DATA_COMPLETE (status=partial) 中设备报告的不可读区间
struct BadRange {
    int64_t     offset = 0;       ///< 坏块起始字节偏移
    int64_t     length = 0;       ///< 坏块长度 (字节)
    std::string reason;           ///< 原因, 如 "BAD_BLOCK"
};

/// 心跳配置 — 传给 TcpChannel::setHeartbeat(), 由 ClientModule::setHeartbeat() 暴露
struct HeartbeatConfig {
    int intervalMs = 5000;        ///< 心跳间隔 (毫秒)
    int timeoutMs  = 15000;       ///< 心跳超时 (毫秒), 超时无应答视为断连
    int maxRetry   = 3;           ///< 最大重试次数, 耗尽后切换到 Timeout 状态
};

/// 存储策略 — setStoragePolicy() 下发 / getStoragePolicy() 读取
struct StoragePolicy {
    bool        circular      = false;  ///< 是否循环覆盖 (最老文件被新数据覆盖)
    int         file_size_mb  = 512;    ///< 单文件最大 (MiB), 超限自动分割
};

/// DDC 参数 — setDdcParams() 下发 / getDdcParams() 读取
struct DdcParams {
    double      bandwidth    = 20.0;    ///< 带宽 (MHz)
    double      pulse_width  = 10.0;    ///< 脉宽 (μs)
    double      sample_rate  = 100.0;   ///< 采样频率 (MSPS)
    double      center_freq  = 900.0;   ///< 载频/中频 (MHz)
    double      pulse_period = 1000.0;  ///< 脉冲重复周期 (μs)
};

/// 文件检索条件 — searchFiles() 的输入参数
struct FileSearchFilter {
    std::string start_time;       ///< 起始时间 "yyyy-MM-dd HH:mm:ss" (含)
    std::string end_time;         ///< 结束时间 "yyyy-MM-dd HH:mm:ss" (含)
    std::string name_filter;      ///< 文件名模糊匹配 (空=不筛选)
    std::string type_filter;      ///< 类型筛选 (空=不筛选)
    int64_t     min_size = 0;     ///< 最小字节数 (0=不限制)
    int64_t     max_size = 0;     ///< 最大字节数 (0=不限制)
};

/// 传输完成信息 — 由设备的 DATA_COMPLETE 帧携带, DeviceService 解包后处理
struct TransferComplete {
    uint32_t    transfer_id = 0;     ///< 传输会话 ID (用于区分并发传输)
    int64_t     total_bytes = 0;     ///< 实际传输字节数
    std::string sha256;              ///< 设备端对源文件计算的 SHA256 (HEX 小写)
    std::string status;              ///< "ok"|"partial"(有坏块)|"truncated"|"user_abort"
    std::vector<BadRange> bad_ranges;///< 仅 status=partial 时有内容
};

// ============================================================================
// 六、连接状态枚举 — TcpChannel 状态机输出, 经 ClientModule 透传给 GUI
// ============================================================================

enum class LinkState {
    Disconnected,  ///< 未连接 (初始态 / 主动断开后)
    Connecting,    ///< TCP 三次握手中
    Connected,     ///< 已连接, 心跳正常
    Timeout        ///< 心跳超时, TCP 可能已断开但未检测到
};

// ============================================================================
// 六.5 ADC 运行状态 — "ADC rc=... status=... points=... packets=..." 回执
// ============================================================================

/// ADC:STATUS? / ADC:STOP 回执解析结果 (板端累计计数器, 用于与上位机接收进度对比)
struct AdcStatusInfo {
    int      rc        = 0;
    uint32_t status    = 0;
    uint32_t error     = 0;
    uint32_t net       = 0;
    uint32_t cfgSeq    = 0;   ///< 配置序号 (不是帧号)
    uint32_t capture   = 0;   ///< 采集记录号 (不是帧号)
    uint64_t F         = 0;   ///< 保存率 Hz
    uint64_t N         = 0;   ///< 每逻辑帧每通道点数
    uint64_t points    = 0;   ///< 每路已上传样点组数 (累计)
    uint64_t packets   = 0;   ///< UDP 包计数 (累计)
    int      mode      = 0;
    bool     valid     = false;
};

// ============================================================================
// 七、帧编解码结构 — 仅 L2 协议层内部使用, 不暴露给上层
// ============================================================================

/// 控制帧中间表示 — UnifiedProtocol::decodeControlFrame() 的输出
struct ControlFrame {
    uint16_t    stx    = 0;          ///< STX 同步头, 应为 0xA55A
    uint32_t    seq    = 0;          ///< 序列号, 用于匹配请求-响应
    uint16_t    cmd    = 0;          ///< 命令码 (CmdCode 枚举值)
    uint16_t    flags  = 0;          ///< 帧标志 (REQUEST/RESPONSE/MORE/ERROR)
    uint32_t    length = 0;          ///< PAYLOAD 字节数
    std::vector<uint8_t> payload;    ///< JSON 载荷字节 (不含帧头帧尾)
    bool        valid  = false;      ///< 解码成功标志 (STX/CRC 校验通过)
};

/// 数据帧中间表示 — UnifiedProtocol::decodeDataFrame() 的输出
struct DataFrame {
    uint16_t    stx         = 0;     ///< STX 同步头, 应为 0xA5A5
    uint32_t    transfer_id = 0;     ///< 传输会话 ID
    int64_t     offset      = 0;     ///< 数据块在文件中的起始偏移 (字节)
    uint32_t    length      = 0;     ///< DATA 字节数
    std::vector<uint8_t> data;       ///< 原始数据块
    bool        valid       = false; ///< 解码成功标志
};

// ============================================================================
// 八、回调函数签名 — 零 Qt 依赖, GUI 通过 std::function/lambda 注册
// ============================================================================
// 所有回调在 DeviceService 的 IO 线程中触发
// GUI 调用方需自行通过 QMetaObject::invokeMethod 或信号槽切回 UI 线程
// ============================================================================

/// 日志回调 — 所有操作过程中的日志输出
using LogCallback      = std::function<void(const std::string&)>;

/// 文件列表回调 — FILE_LIST / FILE_SEARCH 结果
using FileListCallback = std::function<void(const std::vector<FileEntry>&)>;

/// 传输进度回调 — 下载/上传过程中定时触发 (~每收到/发送一个 chunk)
using ProgressCallback = std::function<void(const Progress&)>;

/// 传输完成回调 — 单个文件下载/上传结束 (DATA_COMPLETE 处理后触发)
using DoneCallback     = std::function<void(const std::string& filename, bool success)>;

/// 波形文件上注失败回调 — 批次内某个文件重试后仍失败 (fileIndex 从 0 开始)
using WaveformFileFailedCallback = std::function<void(int fileIndex)>;

/// 波形批次上注完成回调 — 所选波形文件已全部处理完毕 (无论成功/失败)
using WaveformBatchDoneCallback  = std::function<void()>;

/// 连接状态变更回调 — TCP 连接/断开/超时时触发
using StateCallback    = std::function<void(LinkState)>;

/// 自检结果回调 — SELF_TEST 完成后触发
using SelfTestCallback = std::function<void(const SelfTestResult&)>;

/// 自检进度回调 — 设备逐项推送进度时触发 (SELF_TEST_PROGRESS)
using SelfTestProgressCallback = std::function<void(const SelfTestItem&)>;

/// 错误回调 — 协议错误/设备错误上报
using ErrorCallback    = std::function<void(ErrorCode, const std::string& msg)>;

// 查询类命令专用回调 — 各自对应一个 GET_* 命令的异步响应

/// DDC 参数回调 — GET_DDC_PARAM 响应
using DdcParamsCallback     = std::function<void(const DdcParams&)>;

/// 存储策略回调 — GET_STORAGE_POLICY 响应
using StoragePolicyCallback = std::function<void(const StoragePolicy&)>;

/// 回读进度回调 — PLAYBACK_STATUS 响应
/// @param status   当前状态字符串
/// @param progressPct 进度 0-100
/// @param doneBytes   已完成字节数
/// @param totalBytes  总字节数
using PlaybackStatusCallback = std::function<void(const std::string& status, int progressPct,
                                                   int64_t doneBytes, int64_t totalBytes)>;

/// 回读完成回调 — 回读管线中全部文件下载完毕后触发
/// @param success 是否全部成功
/// @param summary 摘要 (如 "3 个文件, 2048576 bytes")
using PlaybackCompleteCallback = std::function<void(bool success, const std::string& summary)>;

// 设备事件回调

/// 设备事件回调 — EVENT_NOTIFY 推送 (告警/状态变化等)
/// @param eventType 事件类型标签, 如 "alarm"|"state_change"|"record_started"
/// @param data      JSON 格式的事件数据
using EventCallback = std::function<void(const std::string& eventType, const std::string& data)>;

} // namespace comm

#endif // COMM_TYPES_V14_H
