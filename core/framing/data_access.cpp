#include "data_access.h"
#include <cstdint>
#include "protocol/unified_protocol.h"
#include <QDebug>

// 帧解析安全上限 — 防止畸形数据无限缓存
static constexpr int MAX_DELIMITER_FRAME   = 4 * 1024 * 1024;     // 4MB
static constexpr int MAX_LENGTH_PREFIX_FRAME = 128 * 1024 * 1024;  // 128MB

// 缓冲区压缩阈值 — 读偏移超过此值时将未消费数据前移, 释放已处理空间
static constexpr int COMPACT_THRESHOLD = 256 * 1024;  // 256KB

// ---------------------------------------------------------------------------
// [L1 数据流] Constructor — initialize the framing data access object to
// default HybridText framing mode, and pre-allocate a 256KB internal buffer.
// ---------------------------------------------------------------------------
DataAccess::DataAccess() {
    m_buf.reserve(256 * 1024);  // 256KB初始缓冲
}

// ---------------------------------------------------------------------------
// [L1 数据流] Switch the active framing mode and delimiter character.
// Flow: caller (protocol negotiator) → setFraming
// NOTE: This does NOT call reset().  If the caller switches framing modes
// mid-stream with data still in m_buf, stale bytes from the old mode may be
// misinterpreted by the new extractor.  Callers should invoke reset()
// explicitly after setFraming() when changing modes on an active connection.
// ---------------------------------------------------------------------------
void DataAccess::setFraming(Framing mode, char delimiter) {
    m_mode  = mode;
    m_delim = delimiter;
}

// ---------------------------------------------------------------------------
// [L1 数据流] Discard all buffered bytes without emitting any callbacks.
// ---------------------------------------------------------------------------
void DataAccess::reset() {
    m_buf.clear();
    m_readOff = 0;
}

// ---------------------------------------------------------------------------
// [L1 数据流] Main ingestion point — append raw TCP bytes into the internal
// buffer, then dispatch to the active framing-mode extractor.
// Flow: TCP socket → feed → extractDelimiterFrames / extractLengthPrefixFrames / extractHybridTextFrames
// ---------------------------------------------------------------------------
void DataAccess::feed(const char *data, size_t len) {
    if (len == 0) return;
    m_buf.append(data, static_cast<int>(len));

    switch (m_mode) {
    case Framing::Delimiter:    extractDelimiterFrames();    break;
    case Framing::LengthPrefix: extractLengthPrefixFrames(); break;
    case Framing::HybridText:   extractHybridTextFrames();   break;
    }
}

// ============================================================================
// 分隔符模式 (旧文本协议，保留兼容)
// ============================================================================

// ---------------------------------------------------------------------------
// [L1 解析] Scan the internal buffer for the configured delimiter ('\n'),
// emit each complete line via onLine, and discard consumed bytes.
// Flow: feed → extractDelimiterFrames → onLine / onError
// ---------------------------------------------------------------------------
void DataAccess::extractDelimiterFrames() {
    while (true) {
        int idx = m_buf.indexOf(m_delim);
        if (idx < 0) break;

        QByteArray frame = m_buf.left(idx);
        m_buf.remove(0, idx + 1);

        if (onLine && !frame.isEmpty()) {
            onLine(frame.constData(), frame.size());
        }
    }
    if (m_buf.size() > MAX_DELIMITER_FRAME) {
        if (onError) onError(comm::ErrorCode::FRAME_INVALID,
                             "Delimiter: buffer overflow, no delimiter found");
        m_buf.clear();
    }
}

// ============================================================================
// 长度前缀模式 (保留兼容)
// ============================================================================

// ---------------------------------------------------------------------------
// [L1 解析] Read a 4-byte big-endian length prefix, extract the complete
// payload, and emit it as a text line via onLine.
// Flow: feed → extractLengthPrefixFrames → onLine / onError
// NOTE: Calls onLine() which implies the payload is text.  Binary payloads
// with embedded NUL bytes will be truncated by constData().
// ---------------------------------------------------------------------------
void DataAccess::extractLengthPrefixFrames() {
    if (m_buf.size() > MAX_LENGTH_PREFIX_FRAME) {
        if (onError) onError(comm::ErrorCode::FRAME_INVALID,
                             "LengthPrefix: buffer overflow");
        m_buf.clear();
        return;
    }
    while (m_buf.size() >= 4) {
        uint32_t frameLen = (static_cast<uint8_t>(m_buf[0]) << 24)
                          | (static_cast<uint8_t>(m_buf[1]) << 16)
                          | (static_cast<uint8_t>(m_buf[2]) << 8)
                          | (static_cast<uint8_t>(m_buf[3]));
        if (frameLen == 0 || frameLen > static_cast<uint32_t>(MAX_LENGTH_PREFIX_FRAME)) {
            if (onError) onError(comm::ErrorCode::FRAME_INVALID,
                                 "LengthPrefix: invalid frame length " +
                                 std::to_string(frameLen));
            m_buf.clear();
            return;
        }
        if (m_buf.size() < 4 + static_cast<int>(frameLen)) return;

        QByteArray frame = m_buf.mid(4, frameLen);
        m_buf.remove(0, 4 + frameLen);

        // 长度前缀模式统一按文本行处理
        if (onLine) onLine(frame.constData(), frame.size());
    }
}

// ============================================================================
// 混合文本模式 ★ — 文本行 + 二进制数据帧
// ============================================================================

// ---------------------------------------------------------------------------
// [L1 解析] 使用读偏移避免 O(n²) remove(0,n) 搬移。
// 按帧边界分流: 首 2 字节 0xA5A5 → 二进制数据帧; 否则 → 文本行 (至 \r\n)。
// Flow: feed → extractHybridTextFrames → onDataFrame / onTextLine / onError
// ---------------------------------------------------------------------------
void DataAccess::extractHybridTextFrames() {
    UnifiedProtocol proto;  // 只用 decode (无状态)

    while (true) {
        int avail = m_buf.size() - m_readOff;
        if (avail < 2) break;

        const auto *raw = reinterpret_cast<const uint8_t*>(m_buf.constData()) + m_readOff;
        uint16_t stx = (static_cast<uint16_t>(raw[0]) << 8) | raw[1];

        // ---- 1. 二进制数据帧分支 (STX=0xA5A5) ----
        if (stx == comm::STX_DATA) {
            if (avail < comm::DATA_FRAME_HEADER) break;       // 帧头未收满, 等待
            if (avail < 14 + 4) break;                        // 不够读 LENGTH

            uint32_t payloadLen = (static_cast<uint32_t>(raw[14]) << 24)
                                | (static_cast<uint32_t>(raw[15]) << 16)
                                | (static_cast<uint32_t>(raw[16]) << 8)
                                |  static_cast<uint32_t>(raw[17]);

            if (payloadLen > comm::MAX_DATA_CHUNK) {
                if (onError) onError(comm::ErrorCode::FRAME_INVALID,
                    "HybridText: data frame length " + std::to_string(payloadLen) +
                    " exceeds max " + std::to_string(comm::MAX_DATA_CHUNK));
                ++m_readOff;  // 跳过当前字节, 重新同步
                continue;
            }

            int totalLen = comm::DATA_FRAME_HEADER
                         + static_cast<int>(payloadLen)
                         + comm::DATA_FRAME_FOOTER;
            if (avail < totalLen) break;  // 帧不完整, 等待更多 TCP 数据

            comm::DataFrame f = proto.decodeDataFrame(raw, totalLen);
            if (!f.valid) {
                if (onError) onError(comm::ErrorCode::FRAME_INVALID,
                    "HybridText: data frame decode/CRC failed");
            } else {
                if (onDataFrame) onDataFrame(f);
            }
            m_readOff += totalLen;
        }
        // ---- 2. 文本行分支 ----
        else {
            int idx = m_buf.indexOf(QByteArrayLiteral("\r\n"), m_readOff);
            if (idx < 0) {
                // 未遇到行结束符。某些设备回执 (如波形上注的 "success" / "error")
                // 后面不带 \r\n, 无法按行定界; 此时按关键字识别: 缓冲尾只要包含这些
                // 字母即视为收到一条完整回执, 整段作为文本行上抛。
                const QByteArray tail  = m_buf.mid(m_readOff);
                const QByteArray lower = tail.toLower();
                if (lower.contains("success") || lower.contains("error")) {
                    m_readOff = m_buf.size();  // 消费整段回执
                    if (onTextLine && !tail.isEmpty()) {
                        onTextLine(tail);
                    }
                    continue;
                }

                // 检查缓冲膨胀
                if (avail > MAX_DELIMITER_FRAME) {
                    if (onError) onError(comm::ErrorCode::FRAME_INVALID,
                        "HybridText: line buffer overflow, no CRLF found");
                    m_buf.clear();
                    m_readOff = 0;
                }
                break;
            }

            QByteArray line = m_buf.mid(m_readOff, idx - m_readOff);
            m_readOff = idx + 2;  // 跳过 \r\n

            if (onTextLine && !line.isEmpty()) {
                onTextLine(line);
            }
        }

        // ---- 3. 压缩: 读偏移过大时合并, 释放已消费空间 ----
        if (m_readOff > COMPACT_THRESHOLD) {
            m_buf.remove(0, m_readOff);
            m_readOff = 0;
        }
    }
}
