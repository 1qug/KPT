#ifndef CLIENT_MODULE_V14_H
#define CLIENT_MODULE_V14_H
// ============================================================================
// KST ClientModule — 公开 API 门面 (GUI 层的唯一入口)
// ============================================================================
//
// ## 职责
// 这是 KPT GUI 与下位机通信的**唯一入口类**。内部装配了五层管道:
//   L0 TcpChannel → L1 DataAccess(STX) → L2 UnifiedProtocol → L4 DeviceService
// GUI 层不感知任何协议细节, 只调用命名方法和注册回调。
//
// ## 使用模式
//   1. 创建 ClientModule 实例 (一个实例管理一条设备连接)
//   2. 注册回调 (onLog / onProgress / onFileList / ...)
//   3. 调用 connectToDevice() 连接设备
//   4. 调用命令方法 (全部异步, 结果通过注册的回调返回)
//   5. 调用 disconnectFromDevice() 断开
//
// ## 线程注意事项
//   - 所有回调在 DeviceService 的内部线程触发 (目前为 Qt 事件循环线程)
//   - GUI 控件更新需通过 QMetaObject::invokeMethod 或信号槽切回 UI 线程
//   - ClientModule 自身不是 QObject, 不发射 Qt 信号
//
// ## 设计原则
//   - Pimpl: 对外头文件零 Qt 依赖 (实现文件内部使用 Qt 类型)
//   - 全异步: 所有命令方法立即返回, 结果通过回调投递
//   - 命令式: 方法名就是业务语义 (listFiles / downloadFile / ...)
//   - 单工: 同一时间只能有一个传输在进行 (isBusy() 状态机保证)
// ============================================================================
#include "comm_types.h"
#include <memory>
#include <string>
#include <vector>

class ClientModule {
public:
    ClientModule();
    ~ClientModule();

    // ========================================================================
    // 一、配置 — 连接前设置, 连接后也可动态调整
    // ========================================================================

    /// @brief 设置文件读写根目录
    /// 下载的文件保存到此目录
    /// @param path  本地绝对路径, 如 "D:/KST_Data"
    void setStorageDir(const std::string &path);

    /// @brief 设置心跳保活参数, 传给 TcpChannel
    /// @param intervalMs  心跳发送间隔 (毫秒)
    /// @param timeoutMs   心跳应答超时 (毫秒), 超时视为断线
    void setHeartbeat(int intervalMs = 5000, int timeoutMs = 15000);

    // ========================================================================
    // 二、连接管理
    // ========================================================================

    /// @brief 连接到设备 (异步, 结果通过 onConnectionChange 通知)
    /// @param host  设备 IP, 默认 "192.168.1.100"
    /// @param port  TCP 端口, 默认 6001
    void connectToDevice(const std::string &host = "192.168.1.100",
                         int port = 6001);

    /// @brief 主动断开设备连接
    void disconnectFromDevice();

    /// @brief 查询当前连接状态 (同步, 不阻塞)
    /// @return true = 已连接且心跳正常
    bool isConnected() const;

    // ========================================================================
    // 三、文件传输 (需求3: 数据访问)
    // ========================================================================

    /// @brief 获取设备文件列表
    /// → 结果通过 onFileList 回调 (vector<FileEntry>)
    void listFiles();

    /// @brief 下载单个文件 (设备→PC)
    /// → 进度通过 onProgress, 完成后通过 onTransferDone
    /// @param filename  设备上的文件名 (不含路径), 从 onFileList 返回的列表中获取
    void downloadFile(const std::string &filename);

    /// @brief 中止当前传输
    void abortTransfer();

    // ========================================================================
    // 四、参数配置 (需求1: DDC参数 / 需求5: 波形管理)
    // ========================================================================

    /// @brief 下发 DDC 参数到设备 (写操作)
    /// @param p  DdcParams 结构体: bandwidth(MHz), pulse_width(μs), sample_rate(MSPS), center_freq(MHz), pulse_period(μs)
    void setDdcParams(const comm::DdcParams &p);

    /// @brief 查询设备当前的 DDC 参数 (读操作)
    /// → 结果通过 onDdcParams 回调 (DdcParams)
    void getDdcParams();

    /// @brief 下发存储策略到设备
    /// @param p  StoragePolicy: circular(循环覆盖), file_size_mb(单文件大小 MiB)
    void setStoragePolicy(const comm::StoragePolicy &p);

    /// @brief 查询设备当前的存储策略
    /// → 结果通过 onStoragePolicy 回调 (StoragePolicy)
    void getStoragePolicy();

    /// @brief 批量上注波形到设备 (按顺序逐个发送, 收到 success 后再发下一个)
    /// @param files        已处理好的波形数据列表 (每个元素为原始 payload 字节)
    /// @param fileNumbers  与 files 一一对应的波形文件固定序号 (波形文件1 → 1)
    void uploadWaveformFiles(const std::vector<std::vector<uint8_t>> &files,
                             const std::vector<int> &fileNumbers);

    /// @brief 发射控制: 连续发射 / 停止 / 单次发射 (命令附本地时间戳)
    /// @param mode  "continuous" | "stop" | "single"
    void sendTransmitControl(const std::string &mode);

    /// @brief 发送任意「标签:数据」格式的文本命令 (射频参数等通用命令)
    /// @param line  已格式化命令行, 形如 "标签:数据"; 支持多行 (\n 分隔)
    void sendRawCommand(const std::string &line);

    /// @brief 发送但不等待回执、不写 TX 日志 (高频轮询命令)
    void sendRawCommandNoWait(const std::string &line);

    /// @brief 启动 X\X RS-232 回读窗口: 收到任意文本行即重新计时, 连续 5 秒无新数据后结束
    void beginRs232Readback();

    /// @brief 查询设备网络配置 (MAC/IP/端口) — 经 TCP 发 CONFig:MAC?/IP?/PORT?
    /// → 结果通过 onNetworkConfig 回调 (isQuery=true, field=mac/ip/port, value=值)
    void queryNetworkConfig();

    /// @brief 下发设备网络配置 — 经 TCP 发 CONFig:IP <ip>/CONFig:PORT <port>/CONFig:MAC <mac>
    /// → 设备应答 "New ..." 后通过 onNetworkConfig 回调 (isQuery=false)
    void setNetworkConfig(const std::string &ip, int port, const std::string &mac);

    /// @brief C 频段读衰减: 下发 "catt_read <通道>" 读取指定通道的衰减值
    /// @param channel  通道号 (1~8)
    /// → 结果通过 onCattRead 回调 (channel, rfDb, ifDb)
    void sendCattRead(int channel);

    /// @brief 风扇开关: 下发 "spi_fan <1|0>" (经 TCP 命令通道 + 8 字节帧头)
    /// @param on  true=开(spi_fan 1), false=关(spi_fan 0)
    void sendSpiFan(bool on);

    /// @brief 灯开关: 下发 "spi_led <1|2> <1|0>" (经 TCP 命令通道 + 8 字节帧头)
    /// @param ledIndex  灯序号 (1 或 2)
    /// @param on        true=开, false=关
    void sendSpiLed(int ledIndex, bool on);

    /// @brief 读取温度: 下发 "spi_ds18b20" (经 TCP 命令通道 + 8 字节帧头)
    void sendSpiTemperature();

    // ========================================================================
    // 五、回读控制 (需求2: 记录回读)
    // ========================================================================

    /// @brief 按指定文件列表启动回读
    /// 直接使用提供的文件列表逐个下载
    /// → 完成通过 onPlaybackComplete 回调
    /// @param files     设备上的文件名列表
    /// @param savePath  文件保存目录 (绝对路径)
    void startPlaybackByFiles(const std::vector<std::string> &files,
                              const std::string &savePath);

    /// @brief 停止当前回读任务
    void stopPlayback();

    // ========================================================================
    // 六、文件检索 (需求6)
    // ========================================================================

    /// @brief 按条件搜索设备上的文件
    /// → 结果通过 onFileList 回调 (与 listFiles 共用同一个回调)
    /// @param filter  FileSearchFilter: 时间范围/文件名/类型/大小过滤
    void searchFiles(const comm::FileSearchFilter &filter);

    // ========================================================================
    // 七、自检与状态 (需求7)
    // ========================================================================

    /// @brief 启动设备自检
    /// → 逐项进度通过 onSelfTestProgress, 总结果通过 onSelfTestResult
    /// @param level  自检级别: "quick"|"full" (默认 full)
    /*void startSelfTest(const std::string &level = "full");*/
    void startSelfTest();

    // ========================================================================
    // 八、回调注册 — 在调用命令方法之前注册
    // ========================================================================

    void onLog(comm::LogCallback cb);                          ///< 日志输出 (TCP 文件/波形通道)
    void onCommandLog(comm::LogCallback cb);                   ///< 命令通道日志输出
    void onFileList(comm::FileListCallback cb);                ///< 文件列表 (listFiles/searchFiles 共用)
    void onProgress(comm::ProgressCallback cb);                ///< 传输进度 (downloadFile)
    void onTransferDone(comm::DoneCallback cb);                ///< 单文件传输完成
    void onWaveformFileFailed(comm::WaveformFileFailedCallback cb); ///< 波形文件重试后仍失败
    void onWaveformBatchDone(comm::WaveformBatchDoneCallback cb);   ///< 波形批次全部处理完成
    void onConnectionChange(comm::StateCallback cb);           ///< 连接状态变化
    void onSelfTestResult(comm::SelfTestCallback cb);          ///< 自检总结果
    void onSelfTestProgress(comm::SelfTestProgressCallback cb);///< 自检逐项进度
    void onError(comm::ErrorCallback cb);                      ///< 通用错误通知

    // 查询类命令专用回调
    void onDdcParams(comm::DdcParamsCallback cb);              ///< getDdcParams 响应
    void onStoragePolicy(comm::StoragePolicyCallback cb);      ///< getStoragePolicy 响应
    void onPlaybackStatus(comm::PlaybackStatusCallback cb);    ///< getPlaybackStatus 响应
    void onPlaybackComplete(comm::PlaybackCompleteCallback cb);///< 回读管线全部完成

    // 设备事件
    void onDeviceEvent(comm::EventCallback cb);                ///< EVENT_NOTIFY 设备主动推送

    /// @brief 设备网络配置回执 (查询结果/下发成功) — 见 queryNetworkConfig/setNetworkConfig
    /// @param isQuery true=查询结果(Current ...), false=下发成功(New ...)
    /// @param field   "mac" | "ip" | "port"
    /// @param value   回读的值 (ip 点分 / mac 逗号 / port 数字)
    void onNetworkConfig(std::function<void(bool isQuery, const std::string &field,
                                            const std::string &value)> cb);

    /// @brief C 频段读衰减回执 (设备应答 "C-Band CH<n>: RF=..dB IF=..dB")
    /// @param channel 通道号 (1~8)
    /// @param rfDb    射频衰减 (dB)
    /// @param ifDb    中频衰减 (dB)
    void onCattRead(std::function<void(int channel, double rfDb, double ifDb)> cb);

    /// @brief 注册 ADC 运行状态回执回调 (ADC:STATUS? / ADC:STOP 的 "ADC rc=..." 行)
    void onAdcStatus(std::function<void(const comm::AdcStatusInfo &)> cb);

private:
    struct Impl;
    std::unique_ptr<Impl> m;  ///< Pimpl: 隐藏五层管道的装配细节
};

#endif // CLIENT_MODULE_V14_H
