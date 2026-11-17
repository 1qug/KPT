#ifndef DATA_ACCESS_V14_H
#define DATA_ACCESS_V14_H
// ============================================================================
// KST L1 数据接入层 — 从 TCP 字节流中检测帧边界
//
// 帧模式:
//   Delimiter    — 换行分隔 (\n) — 旧文本协议兼容
//   LengthPrefix — 4字节长度前缀 — 二进制协议
//   HybridText   — 文本行 + 二进制数据帧 混合 ★ (默认)
//
// HybridText 核心逻辑:
//   缓冲首 2 字节为 0xA5A5 → 二进制数据帧 → decodeDataFrame → onDataFrame
//   否则按文本行读取, 遇 \r\n 取行 (去 \r) → onTextLine
// ============================================================================
#include <QByteArray>
#include <functional>

#include "public/comm_types.h"

class DataAccess {
public:
    enum class Framing {
        Delimiter,      // 分隔符 (如 \n)
        LengthPrefix,   // 长度前缀 (前4字节=帧长)
        HybridText      // 文本行 + 二进制数据帧 混合 (0xA5A5 / \r\n)
    };

    DataAccess();

    // ---- 配置 ----
    void setFraming(Framing mode, char delimiter = '\n');
    Framing currentFraming() const { return m_mode; }

    // ---- 数据输入 ----
    void feed(const char *data, size_t len);

    // ---- 缓冲区管理 ----
    void reset();
    int  bufferedBytes() const { return m_buf.size() - m_readOff; }

    // ---- 回调 ----
    // 数据帧 (STX=0xA5A5): 文件数据块 → 上层写入文件
    std::function<void(const comm::DataFrame &frame)>    onDataFrame;
    // 文本行 (HybridText 模式, 含完整标签:数据, 已去 \r\n)
    std::function<void(const QByteArray &line)>          onTextLine;
    // 文本行 (仅 Delimiter/LengthPrefix 兼容模式)
    std::function<void(const char *line, size_t len)>    onLine;
    // 错误
    std::function<void(comm::ErrorCode, const std::string&)> onError;

private:
    void extractDelimiterFrames();
    void extractLengthPrefixFrames();
    void extractHybridTextFrames();

    Framing    m_mode  = Framing::HybridText;  // 默认混合文本模式
    char       m_delim = '\n';
    QByteArray m_buf;
    int        m_readOff = 0;   // 读偏移: 避免 O(n) remove(0,n), 仅在膨胀时合并压缩
};

#endif // DATA_ACCESS_V14_H
