#include "client_module.h"
#include "transport/tcp_channel.h"
#include "framing/data_access.h"
#include "protocol/unified_protocol.h"
#include "dev_business/device_service.h"
#include <QString>

// ============================================================================
// 端口
// ============================================================================
static constexpr quint16 DEFAULT_PORT = 6001;

// ============================================================================
// Pimpl 实现 — 五层管道装配 (L0→L1→L2→L4)
// ============================================================================
//
// L2 协议层不直接出现在回调链中, 而是通过依赖注入 (biz.setProtocol) 注入到 L4。
// L4 发送时调 IProtocol::buildCommandPayload, 接收时 L1 已完成文本行/数据帧定界,
// L4 直接得到文本行或 DataFrame。
//
//   [文本行路径]                          [数据帧路径]
//   TCP 字节到达                         TCP 字节到达
//     ↓ onData                            ↓ onData
//   L1 DataAccess::feed()               L1 DataAccess::feed()
//     ↓ 检测 0xA5A5                        ↓ 检测 0xA5A5
//   L1 onTextLine (去 \r\n)             L1 onDataFrame (CRC32C 校验)
//     ↓                                   ↓
//   L4 onTextLineReceived               L4 onDataFrameReceived
//     ↓ 标签 FIFO 匹配                     ↓ 仅 ReceivingFile 模式
//   L4 触发回调 (onFileList/onXxx)      L4 processFileData (写磁盘)
//
//   [发送路径]
//   L4 sendCommand(tag, data)
//     → L2 buildCommandPayload(tag, data)  [拼 "tag data"]
//     → 追加 \r\n                          [文本行编码]
//     → L4 onSendToDevice → L0 channel.send()    [写 TCP]
// ============================================================================

struct ClientModule::Impl {
    TcpChannel                  channel;  ///< L0: TCP 收发 + 心跳保活 (文件/波形/数据帧)
    DataAccess                  access;   ///< L1: STX 帧定界 (BinarySTX 模式)
    std::shared_ptr<UnifiedProtocol> proto; ///< L2: 「标签 数据」文本 + 数据帧协议
    DeviceService               biz;      ///< L4: 设备业务编排 (RM + TE + 命令分发)

    // ---------------------------------------------------------------------------
    // [管道装配] 通过 lambda 回调将 L0→L1→L2→L4 五层串联为两条数据路径
    //
    //  接收路径 (上行):
    //    L0 TcpChannel::onData  →  L1 DataAccess::feed()
    //      → L1 onControlFrame  →  L4 DeviceService::onControlFrameReceived
    //      → L1 onDataFrame     →  L4 DeviceService::onDataFrameReceived
    //
    //  发送路径 (下行):
    //    L4 DeviceService::onSendToDevice  →  L0 TcpChannel::send()
    //
    //  错误路径:
    //    L1 onError  →  biz.onLog          (帧解析失败, 仅记录日志, 不中断)
    //    L0 onError  →  biz.onLog + biz.onError  (TCP 层异常, 向上报告)
    //
    //  连接状态:
    //    L0 onState  →  biz.onConnected / biz.onDisconnected
    //
    //  依赖注入:
    //    L2 UnifiedProtocol 注入 L4: biz.setProtocol(proto)
    //    L1 配置 BinarySTX 帧定界: access.setFraming(BinarySTX)
    // ---------------------------------------------------------------------------
    Impl() : proto(std::make_shared<UnifiedProtocol>()) {

        // ===== 装配五层管道 (通过回调函数连接各层) =====

        // L0 → L1: TCP 原始字节 → DataAccess 帧定界引擎
        channel.onData = [this](const char *d, size_t n) {
            access.feed(d, n);
        };

        // L1 → L4: 解码成功的文本行 → 业务层分发
        access.onTextLine = [this](const QByteArray &line) {
            biz.onTextLineReceived(line);
        };

        // L1 → L4: 解码成功的数据帧 → 文件写入
        access.onDataFrame = [this](const comm::DataFrame &f) {
            biz.onDataFrameReceived(f);
        };

        // L1 错误: 帧解析失败 (CRC/STX), 仅记录日志不中断
        access.onError = [this](comm::ErrorCode /*code*/, const std::string &msg) {
            if (biz.onLog) biz.onLog("[DataAccess] " + msg);
        };

        // L0 错误: TCP 层异常 (如发送缓冲满)
        channel.onError = [this](comm::ErrorCode code, const std::string &msg) {
            if (biz.onLog) biz.onLog("[TcpChannel] " + msg);
            if (biz.onError) biz.onError(code, msg);
        };

        // L4 → L0: 业务层编码好的帧字节 → TCP 发送 (返回是否成功)
        // 仅用于波形上注 + 数据传输帧 (文件下载); 命令不在此通道
        biz.onSendToDevice = [this](const QByteArray &data) {
            return channel.send(data);
        };

        // L0 → L4: TCP 连接状态变化 → 业务状态机
        channel.onState = [this](comm::LinkState s) {
            switch (s) {
            case comm::LinkState::Connected:
                biz.onConnected();   // 重置 seq + pending
                break;
            case comm::LinkState::Disconnected:
            case comm::LinkState::Timeout:
                biz.onDisconnected(); // 清理 pending + 中止传输
                break;
            case comm::LinkState::Connecting:
                break;
            }
        };

        // L2 注入 L4: 协议实现 (UnifiedProtocol) → DeviceService
        biz.setProtocol(proto);

        // L1 配置: 使用混合文本 + 二进制数据帧定界模式
        access.setFraming(DataAccess::Framing::HybridText);
    }
};

// ============================================================================
// 公开 API
// ============================================================================

// ClientModule —— 构造 Pimpl, 初始化五层管道
ClientModule::ClientModule() : m(std::make_unique<Impl>()) {}
// ~ClientModule —— 析构 Pimpl (unique_ptr 自动释放管道资源)
ClientModule::~ClientModule() = default;

// ---- 配置 ----

// setStorageDir —— 设置文件存储根目录，[L4 → DeviceService]
void ClientModule::setStorageDir(const std::string &path) {
    m->biz.setStorageDir(QString::fromStdString(path));
}

// ---------------------------------------------------------------------------
// [API 门面] 配置心跳保活参数
// Flow: ClientModule → L0 TcpChannel::setHeartbeat
// ---------------------------------------------------------------------------
void ClientModule::setHeartbeat(int intervalMs, int timeoutMs) {
    comm::HeartbeatConfig cfg{intervalMs, timeoutMs, 3};
    m->channel.setHeartbeat(cfg);
}

// ---- 连接 ----

// ---------------------------------------------------------------------------
// [API 门面] 建立设备 TCP 连接
// Flow: ClientModule → L0 TcpChannel::connectToHost
// ---------------------------------------------------------------------------
void ClientModule::connectToDevice(const std::string &host, int port) {
    m->channel.connectToHost(QString::fromStdString(host),
                             static_cast<quint16>(port > 0 ? port : DEFAULT_PORT));
}

// disconnectFromDevice —— 断开所有设备 TCP 连接，[L0 → TcpChannel]
void ClientModule::disconnectFromDevice() {
    m->channel.disconnectAll();
}

// isConnected —— 查询 TCP 连接是否存活，[L0 → TcpChannel]
bool ClientModule::isConnected() const {
    return m->channel.isConnected();
}

// ---- 文件传输 ----

// listFiles —— 请求设备文件列表，[L4 → 控制帧路径]
void ClientModule::listFiles()       { m->biz.requestFileList(); }
// downloadFile —— 下载指定文件，[L4 → 控制帧路径 → 数据帧路径]
void ClientModule::downloadFile(const std::string &f)  { m->biz.downloadFile(f); }
// abortTransfer —— 中止当前文件传输任务，[L4 → DeviceService]
void ClientModule::abortTransfer()   { m->biz.abortTransfer(); }

// ---- 参数配置 ----

// setDdcParams —— 下发 DDC 参数到设备，[L4 → 控制帧路径]
void ClientModule::setDdcParams(const comm::DdcParams &p)   { m->biz.setDdcParams(p); }
// getDdcParams —— 查询设备当前 DDC 参数，[L4 → 控制帧路径]
void ClientModule::getDdcParams()                            { m->biz.getDdcParams(); }
// setStoragePolicy —— 下发存储策略到设备，[L4 → 控制帧路径]
void ClientModule::setStoragePolicy(const comm::StoragePolicy &p) { m->biz.setStoragePolicy(p); }
// getStoragePolicy —— 查询设备当前存储策略，[L4 → 控制帧路径]
void ClientModule::getStoragePolicy()                        { m->biz.getStoragePolicy(); }
// uploadWaveformFiles —— 批量上注波形 (按顺序逐个发送)，[L4 → TCP 发送]
void ClientModule::uploadWaveformFiles(const std::vector<std::vector<uint8_t>> &files,
                                       const std::vector<int> &fileNumbers) {
    m->biz.uploadWaveformFiles(files, fileNumbers);
}
// sendTransmitControl —— 发射控制 (连续/停止/单次)，[L4 → 控制帧路径]
void ClientModule::sendTransmitControl(const std::string &mode) { m->biz.sendTxCommand(mode); }
// sendRawCommand —— 发送任意「标签:数据」文本命令 (射频参数等)，[L4 → 文本行路径]
void ClientModule::sendRawCommand(const std::string &line) { m->biz.sendRawCommand(line); }
void ClientModule::sendRawCommandNoWait(const std::string &line) { m->biz.sendRawCommandNoWait(line); }
// beginRs232Readback —— 启动 X\X RS-232 回读窗口 (收到数据即续期, 空闲 5s 结束)
void ClientModule::beginRs232Readback() { m->biz.beginRs232Readback(); }
// queryNetworkConfig —— 查询设备网络配置，[L4 → TCP 命令通道]
void ClientModule::queryNetworkConfig() { m->biz.queryNetworkConfig(); }
// setNetworkConfig —— 下发设备网络配置，[L4 → TCP 命令通道]
void ClientModule::setNetworkConfig(const std::string &ip, int port, const std::string &mac) {
    m->biz.setNetworkConfig(ip, port, mac);
}
// sendCattRead —— C 频段读衰减 (下发 catt_read <通道>)，[L4 → TCP 命令通道]
void ClientModule::sendCattRead(int channel) { m->biz.sendCattRead(channel); }
// sendSpiFan —— 风扇开关 (下发 spi_fan <1|0>)，[L4 → TCP 命令通道]
void ClientModule::sendSpiFan(bool on) { m->biz.sendSpiFan(on); }
// sendSpiLed —— 灯开关 (下发 spi_led <1|2> <1|0>)，[L4 → TCP 命令通道]
void ClientModule::sendSpiLed(int ledIndex, bool on) { m->biz.sendSpiLed(ledIndex, on); }
// sendSpiTemperature —— 读取温度 (下发 spi_ds18b20)，[L4 → TCP 命令通道]
void ClientModule::sendSpiTemperature() { m->biz.sendSpiTemperature(); }
// ---- 回读控制 ----

// startPlaybackByFiles —— 按文件列表启动回读，[L4 → 控制帧路径]
void ClientModule::startPlaybackByFiles(const std::vector<std::string> &files,
                                         const std::string &savePath) {
    m->biz.startPlaybackByFiles(files, savePath);
}
// stopPlayback —— 停止当前回读任务，[L4 → 控制帧路径]
void ClientModule::stopPlayback() { m->biz.stopPlayback(); }

// ---- 文件检索 ----

// searchFiles —— 按条件检索设备文件，[L4 → 控制帧路径]
void ClientModule::searchFiles(const comm::FileSearchFilter &filter) { m->biz.searchFiles(filter); }

// ---- 自检与状态 ----

// startSelfTest —— 启动设备自检流程，[L4 → 控制帧路径]
//void ClientModule::startSelfTest(const std::string &level) { m->biz.startSelfTest(level); }
void ClientModule::startSelfTest() { m->biz.startSelfTest(); }
// ---- 回调注册 ----

// onLog —— 注册日志回调，[L4 → DeviceService 日志出口]
void ClientModule::onLog(comm::LogCallback cb)                     { m->biz.onLog = std::move(cb); }
// onCommandLog —— 注册命令通道日志回调，[L4 → DeviceService 命令日志出口]
void ClientModule::onCommandLog(comm::LogCallback cb)              { m->biz.onCommandLog = std::move(cb); }
// onFileList —— 注册文件列表回调，[L4 → listFiles 响应回调]
void ClientModule::onFileList(comm::FileListCallback cb)           { m->biz.onFileList = std::move(cb); }
// onProgress —— 注册传输进度回调，[L4 → 数据传输进度出口]
void ClientModule::onProgress(comm::ProgressCallback cb)           { m->biz.onProgress = std::move(cb); }
// onTransferDone —— 注册传输完成回调，[L4 → 数据传输完成出口]
void ClientModule::onTransferDone(comm::DoneCallback cb)           { m->biz.onTransferDone = std::move(cb); }
// onWaveformFileFailed —— 注册波形文件上注失败回调 (重试后仍失败)
void ClientModule::onWaveformFileFailed(comm::WaveformFileFailedCallback cb) { m->biz.onWaveformFileFailed = std::move(cb); }
// onWaveformBatchDone —— 注册波形批次上注完成回调
void ClientModule::onWaveformBatchDone(comm::WaveformBatchDoneCallback cb) { m->biz.onWaveformBatchDone = std::move(cb); }
// onConnectionChange —— 注册连接状态变化回调，[L4 → 连接事件出口]
void ClientModule::onConnectionChange(comm::StateCallback cb)      { m->biz.onStateChange = std::move(cb); }
// onSelfTestResult —— 注册自检结果回调，[L4 → 自检结果出口]
void ClientModule::onSelfTestResult(comm::SelfTestCallback cb)     { m->biz.onSelfTestResult = std::move(cb); }
// onSelfTestProgress —— 注册自检进度回调，[L4 → 自检进度出口]
void ClientModule::onSelfTestProgress(comm::SelfTestProgressCallback cb) { m->biz.onSelfTestProgress = std::move(cb); }
// onError —— 注册全局错误回调，[L4 → 错误事件出口]
void ClientModule::onError(comm::ErrorCallback cb)                 { m->biz.onError = std::move(cb); }
// onDdcParams —— 注册 DDC 参数响应回调，[L4 → getDdcParams 响应出口]
void ClientModule::onDdcParams(comm::DdcParamsCallback cb)         { m->biz.onDdcParams = std::move(cb); }
// onStoragePolicy —— 注册存储策略响应回调，[L4 → getStoragePolicy 响应出口]
void ClientModule::onStoragePolicy(comm::StoragePolicyCallback cb) { m->biz.onStoragePolicy = std::move(cb); }
// onPlaybackStatus —— 注册回读状态回调，[L4 → 回读状态推送出口]
void ClientModule::onPlaybackStatus(comm::PlaybackStatusCallback cb) { m->biz.onPlaybackStatus = std::move(cb); }
// onPlaybackComplete —— 注册回读完成回调，[L4 → 回读完成事件出口]
void ClientModule::onPlaybackComplete(comm::PlaybackCompleteCallback cb) { m->biz.onPlaybackComplete = std::move(cb); }
// onDeviceEvent —— 注册设备事件回调，[L4 → 设备主动推送事件出口]
void ClientModule::onDeviceEvent(comm::EventCallback cb)             { m->biz.onDeviceEvent = std::move(cb); }
// onNetworkConfig —— 注册设备网络配置回执回调，[L4 → 网络配置回执出口]
void ClientModule::onNetworkConfig(std::function<void(bool, const std::string&, const std::string&)> cb) {
    m->biz.onNetworkConfig = std::move(cb);
}
// onAdcStatus —— 注册 ADC 运行状态回执回调，[L4 → 板端 points/packets 累计计数出口]
void ClientModule::onAdcStatus(std::function<void(const comm::AdcStatusInfo &)> cb) {
    m->biz.onAdcStatus = std::move(cb);
}

// onCattRead —— 注册 C 频段读衰减回执回调，[L4 → C 频段读衰减回执出口]
void ClientModule::onCattRead(std::function<void(int, double, double)> cb) {
    m->biz.onCattRead = std::move(cb);
}
