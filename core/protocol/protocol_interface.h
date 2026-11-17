#ifndef PROTOCOL_INTERFACE_V14_H
#define PROTOCOL_INTERFACE_V14_H
// ============================================================================
// KST IProtocol — 协议抽象接口 (架构隔离墙)
// ============================================================================
//
// ## 设计意图
//   这是 L2 协议层与 L4 业务层之间的**唯一接触面**。
//   DeviceService 只通过这些方法使用协议, 不接触任何线格式细节。
//
//   协议从「二进制帧 + JSON 载荷」迁移到「标签 数据」文本行后:
//   - 控制类消息走文本行 (buildCommandPayload / extract*)
//   - 文件传输数据块仍走二进制帧 (encodeDataFrame / decodeDataFrame)
//
// ## 方法分组
//   内容层 (文本): buildCommandPayload / extractCommandName / extractErrorCode / extractData
//   帧层   (二进制): encodeDataFrame / decodeDataFrame — 文件传输专用
//   辅助: name / version
// ============================================================================
#include "public/comm_types.h"
#include <QByteArray>
#include <string>
#include <vector>

class IProtocol {
public:
    virtual ~IProtocol() = default;

    // ========================================================================
    // 一、内容层 — 标签 数据 文本行 (标签与数据以空格分隔, 数据内字段以逗号分隔)
    // ========================================================================

    /// @brief 构造请求/推送文本行内容 (不含 \r\n 结尾)
    /// 输出: data 为空时 "tag", 否则 "tag data" (单个空格分隔)
    /// @param tag   命令标签 (如 "single", "file_list")
    /// @param data  数据部分 (逗号分隔的位置字段, 可为空)
    virtual std::string buildCommandPayload(const std::string &tag,
                                            const std::string &data) = 0;

    /// @brief 从文本行提取命令标签 (首个空格之前; 无空格则整行)
    virtual std::string extractCommandName(const std::string &line) const = 0;

    /// @brief 从文本行提取响应码
    /// 数据以 "error," 开头 → 返回通用错误码 (ErrorCode::UNKNOWN); 否则 OK
    virtual comm::ErrorCode extractErrorCode(const std::string &line) const = 0;

    /// @brief 从文本行提取数据部分 (首个空格之后; 错误时去掉 "error," 前缀)
    virtual std::string extractData(const std::string &line) const = 0;

    // ========================================================================
    // 二、帧层 — 文件传输数据帧 (二进制, 与文本行共存于同一 TCP 流)
    // ========================================================================

    /// @brief 将数据块编码为数据帧 (STX 0xA5A5 + TID + OFFSET + LEN + DATA + CRC32C)
    virtual QByteArray encodeDataFrame(uint32_t transferId, int64_t offset,
                                        const QByteArray &data) = 0;

    /// @brief 从字节流解码数据帧
    /// @return DataFrame, .valid 表示解码成功 (STX正确+CRC通过+长度合法)
    virtual comm::DataFrame decodeDataFrame(const uint8_t *data,
                                             size_t len) const = 0;

    // ========================================================================
    // 三、辅助
    // ========================================================================

    /// @brief 协议名称 (用于日志和版本协商)
    virtual std::string name() const = 0;

    /// @brief 协议版本号
    virtual int version() const = 0;
};

#endif // PROTOCOL_INTERFACE_V14_H
