#ifndef SPI_FRAME_H
#define SPI_FRAME_H
// ============================================================================
// spi_frame — 收发模块 SPI 帧组装 (底层)
// ============================================================================
//
// ## 依据
//   《收发模块控制协议20260521(1).docx》第2章「寄存器定义」+ 第3章「SPI通信协议」。
//
// ## 命令字 = 寄存器地址 (写 0x01/0x02/0x03)
//   - 0x01 信号开关   1字节  0/1
//   - 0x02 增益控制   1字节  20~80 dB (仅接收模块)
//   - 0x03 射频频率   8字节  10.7~12.75 GHz (小端)
//   帧中「命令字」字段直接填入寄存器地址本身, 数据段只装数值, 不再单独携带地址。
//
// ## 帧头 (区分模块)
//   - 接收模块      帧头 0xBB  (对应文档 3.3 接收格式)
//   - 发送变频模块  帧头 0xAA  (对应文档 3.2 发送格式)
//
// ## 写帧结构
//   帧头 | 命令字(寄存器地址) | 长度N | 数据段(N字节=数值) | 累加和 | 00×5(填充)
//   - 帧头              = 0xAA (发送变频模块) / 0xBB (接收模块)
//   - 命令字            = 寄存器写地址 (0x01/0x02/0x03)
//   - 长度 N            = 「数据段」字节数 (= 数值长度, 不含地址)
//   - 数据段            = 寄存器数值 (字节序: 小端 / 低字节在前)
//   - 累加和            = 帧头+命令字+长度+数据段 全部字节累加, 取低8位
//   - 填充              = 5字节 0x00 (解决 SPI 接收同步)
//
// ## 设计说明
//   本模块只负责「可读参数 → SPI 帧字节」的转换, 不感知 TCP 细节;
//   发送动作由上层 (DeviceService::onSendToDevice → TcpChannel::send) 完成。
//   上位机仅下发写指令, 不实现接收/回读逻辑。
// ============================================================================
#include <QByteArray>
#include <QtGlobal>

namespace spi {

// ---- 寄存器写地址 (= 帧内「命令字」字段) ----
inline constexpr quint8 REG_SWITCH = 0x01;  // 信号开关
inline constexpr quint8 REG_GAIN   = 0x02;  // 增益控制 (仅接收模块)
inline constexpr quint8 REG_FREQ   = 0x03;  // 射频频率 (8字节)

// ---- 帧头 (按模块区分) ----
inline constexpr quint8 FRAME_HEAD_TX = 0xAA;  // 发送变频模块
inline constexpr quint8 FRAME_HEAD_RX = 0xBB;  // 接收模块

// ---- 帧常量 ----
inline constexpr int    PADDING = 5;  // 主机额外填充字节数

// 组装一条 SPI 写帧: 帧头 | 寄存器地址 | 长度N | 数值(N字节) | 累加和 | 00×5
inline QByteArray buildWriteFrame(quint8 frameHead, quint8 regAddr, const QByteArray &value)
{
    QByteArray frame;
    frame.reserve(3 + value.size() + PADDING);
    frame.append(static_cast<char>(frameHead));         // 帧头 0xAA/0xBB
    frame.append(static_cast<char>(regAddr));           // 命令字 = 寄存器写地址
    frame.append(static_cast<char>(value.size()));      // 长度 N = 数值字节数
    frame.append(value);                                // 数据段 = 数值

    quint8 sum = 0;
    for (int i = 0; i < frame.size(); ++i)
        sum = static_cast<quint8>(sum + static_cast<quint8>(frame[i]));
    frame.append(static_cast<char>(sum));               // 累加和 (帧头+命令字+长度+数据段, 低8位)
    frame.append(PADDING, '\0');                        // 5字节填充

    return frame;
}

// 信号开关写帧 (0/1)
inline QByteArray buildSwitchWrite(quint8 frameHead, bool on)
{
    QByteArray v(1, static_cast<char>(on ? 1 : 0));
    return buildWriteFrame(frameHead, REG_SWITCH, v);
}

// 增益写帧 (20~80 dB, 单字节, 仅接收模块)
inline QByteArray buildGainWrite(quint8 frameHead, int gainDb)
{
    if (gainDb < 20) gainDb = 20;
    if (gainDb > 80) gainDb = 80;
    QByteArray v(1, static_cast<char>(gainDb));
    return buildWriteFrame(frameHead, REG_GAIN, v);
}

// 频率写帧: GHz → Hz → 8字节小端 (低字节在前)
inline QByteArray buildFreqWrite(quint8 frameHead, double freqGHz)
{
    const quint64 freqHz = static_cast<quint64>(freqGHz * 1000000000.0);
    QByteArray v(8, 0);
    for (int i = 0; i < 8; ++i)
        v[i] = static_cast<char>((freqHz >> (i * 8)) & 0xFF);
    return buildWriteFrame(frameHead, REG_FREQ, v);
}

} // namespace spi

#endif // SPI_FRAME_H
