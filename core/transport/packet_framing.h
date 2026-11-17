#pragma once
// ============================================================================
// packet_framing.h — TCP 发送统一 8 字节包头 (大端)
//
// 包头格式 (8 字节, 网络字节序/大端):
//   [0..1] uint16 总长度 (含本 8 字节头)
//   [2..3] uint16 类型     (0x0001 = 命令, 0x0000 = 波形/数据)
//   [4..7] uint32 序号     (命令恒 0; 波形按分包顺序从 1 递增)
//   之后   载荷数据
// ============================================================================
#include <QByteArray>
#include <cstdint>

namespace pkt {

/// 类型字段取值
constexpr uint16_t TYPE_WAVEFORM = 0x0000;   ///< 波形文件 / 数据
constexpr uint16_t TYPE_COMMAND  = 0x0001;   ///< 命令

/// 波形文件分包大小 (字节)
constexpr int WAVEFORM_PACKET_SIZE = 4096;

/// 组装一个完整包: 8 字节大端头 + 载荷
inline QByteArray wrap(uint16_t type, uint32_t seq, const QByteArray &payload)
{
    QByteArray out;
    out.reserve(payload.size() + 8);

    const uint16_t totalLen = static_cast<uint16_t>(payload.size() + 8);
    out.append(static_cast<char>((totalLen >> 8) & 0xFF));
    out.append(static_cast<char>(totalLen & 0xFF));

    out.append(static_cast<char>((type >> 8) & 0xFF));
    out.append(static_cast<char>(type & 0xFF));

    out.append(static_cast<char>((seq >> 24) & 0xFF));
    out.append(static_cast<char>((seq >> 16) & 0xFF));
    out.append(static_cast<char>((seq >> 8) & 0xFF));
    out.append(static_cast<char>(seq & 0xFF));

    out.append(payload);
    return out;
}

} // namespace pkt
