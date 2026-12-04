#ifndef DEVICE_SERVICE_V14_H
#define DEVICE_SERVICE_V14_H
// ============================================================================
// KST DeviceService — 设备业务编排层
// ============================================================================
//
// ## 在五层架构中的位置
//   DeviceService 是唯一知道"业务语义"的层。它组装 RequestManager (命令收发)
//   和 TransferEngine (文件传输), 对外提供所有设备命令方法。
//
//   内部角色:
//     - RequestManager: 发控制帧、匹配响应、超时管理
//     - TransferEngine: 下载管线、分块读写、SHA256 校验
//
// ## 状态机 (单工锁)
//   保证同一时间只有一个传输操作在进行:
//
//     Idle ──listFiles()──→ ReceivingList ──响应到达──→ Idle
//     Idle ──downloadFile()──→ ReceivingFile ──DATA_COMPLETE──→ Idle
//     Idle ──setDdcParams/setStoragePolicy──→ Configuring ──响应──→ Idle
//     Idle ──startPlaybackByFiles()──→ Playback ──全部完成/中止──→ Idle
//
//   文件管理/检索/自检不走状态机, 允许多个并发。
// ============================================================================
#include <QObject>
#include <memory>
#include <atomic>
#include <functional>
#include <string>
#include <vector>

#include "public/comm_types.h"
#include "protocol/protocol_interface.h"

class QTimer;
class RequestManager;
class TransferEngine;

class DeviceService : public QObject {
    Q_OBJECT
public:
    explicit DeviceService(QObject *parent = nullptr);
    ~DeviceService() override;

    // ========================================================================
    // 一、依赖注入 — 由 ClientModule::Impl 在装配管道时调用
    // ========================================================================

    void setProtocol(std::shared_ptr<IProtocol> proto);
    void setStorageDir(const QString &dir);

    // ========================================================================
    // 二、帧处理入口 — 由 L1 DataAccess 层的回调驱动
    // ========================================================================

    void onTextLineReceived(const QByteArray &line);
    void onDataFrameReceived(const comm::DataFrame &frame);

    // ========================================================================
    // 三、连接状态 — 由 TcpChannel 的 onState 回调驱动
    // ========================================================================

    void onConnected();
    void onDisconnected();

    // ========================================================================
    // 四、用户命令 — 由 ClientModule 的公开方法 1:1 透传调用
    // ========================================================================

    // --- 文件传输 ---
    void requestFileList();
    void downloadFile(const std::string &filename);
    void abortTransfer();

    // --- 参数配置 ---
    void setDdcParams(const comm::DdcParams &p);
    void getDdcParams();
    void setStoragePolicy(const comm::StoragePolicy &p);
    void getStoragePolicy();
    /// 批量上注波形: 按顺序逐个发送, 每个文件收到 success 后才发下一个;
    /// 收到 error 重试一次, 仍失败则回调 onWaveformFileFailed 并继续下一个。
    /// @param fileNumbers 与 files 一一对应的波形文件固定序号 (波形文件1 → 1)
    void uploadWaveformFiles(const std::vector<std::vector<uint8_t>> &files,
                             const std::vector<int> &fileNumbers);
    void sendTxCommand(const std::string &mode);   ///< 发射控制 (continuous/stop/single, 附本地时间戳)
    void sendRawCommand(const std::string &line);  ///< 通用文本命令 (已含「标签:数据」格式, 支持多行)

    /// @brief 发送但不等回执、不写 TX 日志 (高频轮询如 ADC:STATUS? 使用)
    void sendRawCommandNoWait(const std::string &line);
    /// 启动 X\X RS-232 回读窗口: 收到任意文本行即重新计时, 连续 5 秒无新数据后结束
    void beginRs232Readback();

    // --- 设备网络配置 (CONFig MAC/IP/PORT, 走 TCP 命令通道) ---
    void queryNetworkConfig();                          ///< 查询 MAC/IP/端口 (发 CONFig:MAC?/IP?/PORT?)
    void setNetworkConfig(const std::string &ip,        ///< 下发 MAC/IP/端口 (发 CONFig:IP/PORT/MAC)
                          int port, const std::string &mac);

    // --- C 频段读写衰减 (catt / catt_read 文本命令, 经 TCP 命令通道) ---
    void sendCattRead(int channel);   ///< 读衰减: 下发 "catt_read <通道>" 并解析 C-Band 回执

    // --- 射频模块控制 (风扇/灯/温度, 经 TCP 命令通道 + 8 字节帧头) ---
    void sendSpiFan(bool on);                ///< 风扇开关: 下发 "spi_fan <1|0>"
    void sendSpiLed(int ledIndex, bool on);  ///< 灯开关: 下发 "spi_led <1|2>,<1|0>"
    void sendSpiTemperature();               ///< 读取温度: 下发 "spi_ds18b20"

    // --- 回读控制 ---
    void startPlaybackByFiles(const std::vector<std::string> &files,
                              const std::string &savePath);
    void stopPlayback();
    void getPlaybackStatus();

    // --- 文件检索 ---
    void searchFiles(const comm::FileSearchFilter &filter);

    // --- 自检与状态 ---
    //void startSelfTest(const std::string &level);
    void startSelfTest();
    // ========================================================================
    // 五、查询方法
    // ========================================================================

    bool isBusy() const;
    comm::LinkState linkState() const { return m_linkState; }

    // ========================================================================
    // 六、回调字段 — 由 ClientModule::Impl 在装配管道时注册
    // ========================================================================

    std::function<bool(const QByteArray &)>              onSendToDevice; ///< TCP 发送通道 (命令 + 文件/波形)
    std::function<void(const std::string &)>             onLog;
    std::function<void(const std::string &)>             onCommandLog;   ///< 命令通道日志
    std::function<void(const std::vector<comm::FileEntry>&)> onFileList;
    std::function<void(const comm::Progress &)>             onProgress;
    std::function<void(const std::string &filename, bool ok)> onTransferDone;
    std::function<void(int fileIndex)>                      onWaveformFileFailed; ///< 波形文件重试后仍失败 (0-based)
    std::function<void()>                                   onWaveformBatchDone;  ///< 波形批次全部处理完成
    std::function<void(comm::LinkState)>                    onStateChange;
    std::function<void(const comm::SelfTestResult &)>       onSelfTestResult;
    std::function<void(const comm::SelfTestItem &)>         onSelfTestProgress;
    std::function<void(const std::string &eventType,
                       const std::string &data)>            onEvent;
    std::function<void(const comm::DdcParams &)>            onDdcParams;
    std::function<void(const comm::StoragePolicy &)>        onStoragePolicy;
    std::function<void(const std::string &status, int progressPct,
                       int64_t doneBytes, int64_t totalBytes)> onPlaybackStatus;
    std::function<void(bool success, const std::string &summary)> onPlaybackComplete;
    std::function<void(comm::ErrorCode, const std::string &msg)>  onError;
    comm::EventCallback         onDeviceEvent;
    std::function<void(bool isQuery, const std::string &field,
                       const std::string &value)>  onNetworkConfig; ///< 网络配置回执 (CONFig 查询/下发)
    std::function<void(int channel, double rfDb, double ifDb)> onCattRead; ///< C 频段读衰减回执 (通道/射频衰减/中频衰减)
    std::function<void(const comm::AdcStatusInfo &)> onAdcStatus; ///< ADC 运行状态回执 (points/packets 累计计数)

private:
    // ========================================================================
    // 状态机
    // ========================================================================
    enum class Mode {
        Idle,
        ReceivingList,
        ReceivingFile,
        Configuring,
        Playback
    };
    Mode m_mode = Mode::Idle;
    void setMode(Mode m);

    // ========================================================================
    // 设备推送处理 — 从 RequestManager 接收的未匹配文本行
    // ========================================================================
    void handleDevicePush(const std::string &tag, comm::ErrorCode code,
                          const std::string &data);

    // ========================================================================
    // 回读管线
    // ========================================================================
    void handlePlaybackStartResponse(comm::ErrorCode code, const std::string &data);
    void downloadNextPlaybackFile();

    // ========================================================================
    // 日志
    // ========================================================================
    void log(const std::string &msg);
    void commandLog(const std::string &msg);  ///< 命令通道日志出口

    // ========================================================================
    // 发送
    // ========================================================================
    /// 发送命令 (统一 8 字节头: type=命令, seq=0), 供绕过 RequestManager 的直接命令发送使用
    bool sendCommandBytes(const QByteArray &cmd);
    /// 发送数据(波形/文件)所有分包 (不含 finish)
    bool sendUploadPackets();
    /// 发送 finish 命令并进入等待回执状态 (收到 "success" 即完成)
    bool sendUploadFinish();
    /// 发送所有分包 + 末尾 finish 命令 (收到 error 后重发复用)
    void sendUploadPacketsAndFinish();
    /// 开始发送批次中的下一个波形文件 (队列耗尽时回调 onWaveformBatchDone)
    void startNextWaveformUpload();
    /// 当前波形文件上报失败: 回调失败通知后继续下一个文件
    void failCurrentWaveformUpload();
    /// 收到 error: 尚未重试则重发一次, 已重试则判定失败
    void retryOrFailCurrentWaveformUpload(const std::string &reason);

    // ========================================================================
    // 成员
    // ========================================================================

    // 子模块
    std::unique_ptr<RequestManager> m_rm;
    std::unique_ptr<TransferEngine> m_te;

    // 协议
    std::shared_ptr<IProtocol> m_proto;

    // 配置
    QString  m_storageDir;

    // 连接
    comm::LinkState m_linkState = comm::LinkState::Disconnected;

    // 文件列表缓存 (传给 TransferEngine)
    std::vector<comm::FileEntry> m_fileListCache;

    // 回读状态
    uint32_t    m_playbackId = 0;
    uint32_t    m_lastDataLogTid = 0;  ///< 上一次记录 RX DATA 日志的传输 ID (避免逐块刷屏)
    std::string m_playbackSavePath;
    std::vector<std::string> m_playbackQueue;
    size_t      m_playbackIndex = 0;
    int64_t     m_playbackTotalSize = 0;
    int64_t     m_playbackDoneSize  = 0;
    bool        m_inPlayback  = false;
    QString     m_savedStorageDir;
    int         m_playbackFailedCount = 0;

    // 生命周期
    std::shared_ptr<std::atomic<bool>> m_alive;

    // X\X 页签 RS-232 回读窗口 (收到文本行即续期, 连续 5s 无新数据后结束, 仅记日志)
    QTimer     *m_rs232ReadbackTimer  = nullptr; ///< 回读空闲结束定时器 (单次)
    bool        m_rs232ReadbackActive = false;   ///< 回读窗口是否打开
    int         m_rs232ReadbackLines  = 0;       ///< 窗口内收到的文本行数

    // 数据上注回执等待 (发送分包 + finish 后等待 "success", 收到 "error" 则重发; 波形与文件共用)
    bool        m_waitingUploadAck = false; ///< 已发送数据, 等待设备回执
    QTimer     *m_uploadAckTimer   = nullptr; ///< 数据上注回执超时定时器 (单次)
    QByteArray  m_uploadPayload;           ///< 待发送数据缓存 (波形, 收到 error 后重发)
    std::string m_uploadName;              ///< 完成回调名 ("waveform #N")
    // 波形批量上注 (按顺序逐文件发送)
    std::vector<std::vector<uint8_t>> m_uploadQueue; ///< 待上注波形文件队列
    std::vector<int> m_uploadNumbers;      ///< 队列中各文件对应的固定波形序号 (1~8)
    size_t      m_uploadIndex    = 0;      ///< 当前文件在队列中的序号 (0-based)
    bool        m_uploadRetried  = false;  ///< 当前文件是否已因 error 重试过
    bool        m_uploadBatchActive = false; ///< 批次上注是否进行中
};

#endif // DEVICE_SERVICE_V14_H
