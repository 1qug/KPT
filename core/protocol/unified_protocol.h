#ifndef UNIFIED_PROTOCOL_V14_H
#define UNIFIED_PROTOCOL_V14_H
// ============================================================================
// KST UnifiedProtocol — 「标签 数据」文本协议 + 文件传输数据帧
//
// 控制消息 (文本行):
//   <标签> <数据>\r\n          (data 为空时仅 "<标签>\r\n")
//   例: single 2026,08,31,09,26,20,532\r\n
//   数据内字段一律以逗号 ',' 顺序分隔 (含日期/时间戳)。
//
// 文件传输数据帧 (二进制, 与控制文本行共存于同一 TCP 流):
//   ┌──────┬──────┬──────┬──────┬─────────────────┬────────┐
//   │ STX  │ TID  │OFFSET│ LEN  │     DATA        │ CRC32C │
//   │ 2B   │ 4B   │ 8B   │ 4B   │     变长         │  4B    │
//   │0xA5A5│      │      │      │                 │        │
//   └──────┴──────┴──────┴──────┴─────────────────┴────────┘
// ============================================================================
#include "protocol_interface.h"
#include <QByteArray>
#include <vector>

class UnifiedProtocol : public IProtocol {
public:
    explicit UnifiedProtocol();

    // ---- IProtocol 内容层实现 (标签 数据 文本) ----
    std::string buildCommandPayload(const std::string &tag,
                                    const std::string &data) override;

    std::string extractCommandName(const std::string &line) const override;
    comm::ErrorCode extractErrorCode(const std::string &line) const override;
    std::string extractData(const std::string &line) const override;

    // ---- IProtocol 帧层实现 (文件传输数据帧) ----
    QByteArray encodeDataFrame(uint32_t transferId, int64_t offset,
                                const QByteArray &data) override;

    comm::DataFrame decodeDataFrame(const uint8_t *data,
                                      size_t len) const override;

    // ---- IProtocol 辅助 ----
    std::string name()    const override { return "KST-Text-v3"; }
    int         version() const override { return 3; }

    // ---- CRC 工具 (公开, 供 DataAccess 层校验使用) ----
    static uint16_t crc16(const uint8_t *data, size_t len);
    static uint32_t crc32c(const uint8_t *data, size_t len);

private:
    void writeBigEndian16(uint8_t *dst, uint16_t val) const;
    void writeBigEndian32(uint8_t *dst, uint32_t val) const;
    void writeBigEndian64(uint8_t *dst, int64_t val) const;
    uint16_t readBigEndian16(const uint8_t *src, size_t available) const;
    uint32_t readBigEndian32(const uint8_t *src, size_t available) const;
    int64_t  readBigEndian64(const uint8_t *src, size_t available) const;

    // CRC 查找表
    static const uint16_t CRC16_TABLE[256];
    static const uint32_t CRC32C_TABLE[256];
    static bool s_tablesInitialized;
};

#endif // UNIFIED_PROTOCOL_V14_H
