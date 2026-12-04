#pragma once
// ============================================================================
// DeviceController — 封装 ClientModule，将 std::function 回调转为 Qt 信号
// 这是 UI 层与 core 传输层之间的唯一桥梁
// ============================================================================
#include <QObject>
#include <QVariantMap>
#include <QList>
#include <QString>
#include <QByteArray>
#include <memory>

// core 公开头文件 (零 Qt 依赖)
#include "client_module.h"
#include "comm_types.h"

class UdpReceiver;
class UdpSaveWorker;
class UdpCaptureDiag;
class QThread;

class DeviceController : public QObject
{
    Q_OBJECT

public:
    explicit DeviceController(QObject *parent = nullptr);
    ~DeviceController() override;

    /// @brief 初始化传输引擎, 设置文件存储目录
    bool initialize(const QString &storageDir);

    /// @brief 运行时更新文件存储目录 (用户在文件管理页选择保存文件夹后调用)
    void setStorageDir(const QString &dir);

    /// @brief 同步查询状态
    bool isConnected() const;
    bool isBusy() const;

    /// @brief 启动 UDP 文件接收 (绑定端口, 默认 8080; 幂等)
    void startUdpReceiver(quint16 port = 8080);

    /// @brief 立即冲刷 UDP 接收器中不足一个块大小的残余数据 (停止采集时调用)
    ///        冲刷完成后自动请求写盘队列排空通知 (udpWriteDrained)
    void flushUdpReceiver();

    // ---- UDP 落盘配置 ----

    /// @brief 设置 UDP 落盘目录 (接收线程直接写入该目录, 不经过 GUI 线程)
    void setUdpSaveDir(const QString &dir);

    /// @brief 设置裸数据落盘块大小 (64 MiB~8 GiB, 默认 8 GiB)
    void setUdpBlockSize(qint64 bytes);

    /// @brief 设置接收缓冲池块数 (2~8, 默认 2); 内存上界 = 块数×块大小
    void setUdpBufferCount(int count);

    /// @brief 写盘队列积压上限 (字节, 默认 2 GiB); 超过后丢弃并计入 rejected
    void setUdpQueueLimit(qint64 bytes);

    /// @brief 磁盘剩余空间下限 (字节, 默认 10 GiB); 低于该值时暂停落盘
    void setUdpMinFreeBytes(qint64 bytes);

    /// @brief 请求写盘队列排空后发出 udpWriteDrained (停止采集时使用)
    void requestUdpWriteDrain();

    /// @brief 释放接收乒乓缓冲占用的内存 (写盘排空后调用; 下次 START 重新预分配)
    void releaseUdpBuffers();

    // ---- 逐包诊断 (ADC:START / ADC:STOP 边界) ----

    /// @brief 配置逐包诊断
    /// @param traceEnabled    是否生成逐包二进制 sidecar
    /// @param reorderWindowMs 乱序等待窗口 (缺口在此之后才判 MISSING_FINAL)
    /// @param ringBytes       追踪环形队列字节数 (0=保持默认)
    void setUdpDiagConfig(bool traceEnabled, int reorderWindowMs, qint64 ringBytes);

    /// @brief 开始一轮 ADC 采集诊断 (在 ADC:START 下发前调用)
    void beginUdpDiagnostics();

    /// @brief 结束诊断 (写盘排空后调用, 生成最终摘要/sidecar 收尾)
    void endUdpDiagnostics();

    /// @brief 启动时合成包自测结果 (装配完成后写入日志)
    const QString &udpDiagSelfTestReport() const { return m_diagSelfTestReport; }
    bool udpDiagSelfTestOk() const { return m_diagSelfTestOk; }

public slots:
    // ========================================================================
    // 一、连接管理
    // ========================================================================

    /// @brief 连接到设备 (点击连接按钮 → 校验 IP→ClientModule)
    void connectToDevice(const QString &ip, int port);

    /// @brief 断开设备连接
    void disconnectFromDevice();

    // ========================================================================
    // 二、文件传输
    // ========================================================================

    void listFiles();
    void downloadFile(const QString &filename);
    void abortTransfer();

    // ========================================================================
    // 三、参数配置
    // ========================================================================

    void setDdcParams(double bandwidth, double pulseWidth,
                      double sampleRate, double centerFreq, double pulsePeriod);
    void getDdcParams();
    void setStoragePolicy(bool circular, int fileSizeMb);
    void getStoragePolicy();
    /// @brief 批量上注波形 (按顺序逐个发送, 收到 success 后再发下一个)
    /// @param fileNumbers 与 dataList 一一对应, 为波形文件固定序号 (1~8)
    void uploadWaveformFiles(const QList<QByteArray> &dataList,
                             const QList<int> &fileNumbers);
    void sendTransmitControl(const QString &mode);
    void sendRawCommand(const QString &line);   ///< 发送任意「标签:数据」文本命令 (射频参数等)

    /// @brief 1Hz 轮询板端 ADC 运行状态 (points/packets), 不等待回执/不刷 TX 日志
    void sendAdcStatusQuery();

    /// @brief 启动 X\X RS-232 回读窗口 (发送/查询后调用; 收到数据即续期, 空闲 5 秒结束)
    void beginRs232Readback();

    /// @brief 查询设备网络配置 (MAC/IP/端口)
    void queryNetworkConfig();
    /// @brief 下发设备网络配置 (连接时随 TCP 连接一起发送)
    void setNetworkConfig(const QString &ip, int port, const QString &mac);

    /// @brief C 频段读衰减 (下发 catt_read <通道>, 回执经 cattReadResult 信号)
    void sendCattRead(int channel);

    /// @brief 射频模块控制: 风扇/灯/温度 (经 TCP 命令通道 + 8 字节帧头)
    void sendSpiFan(bool on);
    void sendSpiLed(int ledIndex, bool on);
    void sendSpiTemperature();

    // ========================================================================
    // 四、回读控制
    // ========================================================================

    void startPlaybackByFiles(const QStringList &files, const QString &savePath);
    void stopPlayback();

    // ========================================================================
    // 五、文件检索
    // ========================================================================

    void searchFiles(const QString &startTime, const QString &endTime,
                     const QString &nameFilter = QString(),
                     const QString &typeFilter = QString());

    // ========================================================================
    // 六、自检与状态
    // ========================================================================

    //void startSelfTest(const QString &level = "full");
    void startSelfTest();

signals:
    // ========================================================================
    // 连接
    // ========================================================================
    void connected();
    void disconnected();

    // ========================================================================
    // 文件传输
    // ========================================================================
    void fileListReady(const QList<QVariantMap> &files);
    void transferProgress(const QString &filename, int pct, double speedMbps,
                          qint64 remainSec, qint64 transferred, qint64 total);
    void transferDone(const QString &filename, bool success);

    /// @brief 波形文件重试后仍上注失败 (fileIndex 从 0 开始, 对应所选文件顺序)
    void waveformFileUploadFailed(int fileIndex);
    /// @brief 波形批次上注全部处理完成 (成功/失败均触发, 用于恢复 UI)
    void waveformUploadAllDone();

    // ========================================================================
    // 参数
    // ========================================================================
    void ddcParamsReceived(double bandwidth, double pulseWidth,
                           double sampleRate, double centerFreq, double pulsePeriod);
    void storagePolicyReceived(bool circular, int fileSizeMb);

    // ========================================================================
    // 网络配置
    // ========================================================================
    void networkConfigReceived(bool isQuery, const QString &field, const QString &value);

    // ========================================================================
    // C 频段读写衰减
    // ========================================================================
    /// @brief C 频段读衰减回执 (通道号 / 射频衰减 / 中频衰减)
    void cattReadResult(int channel, double rfDb, double ifDb);

    // ========================================================================
    // 回读
    // ========================================================================
    void playbackProgress(const QString &status, int progressPct,
                          qint64 doneBytes, qint64 totalBytes);
    void playbackCompleted(bool success, const QString &summary);

    // ========================================================================
    // 自检与状态
    // ========================================================================
    void selfTestProgress(const QString &name, const QString &status,
                          const QString &detail);
    void selfTestCompleted(const QString &overall,
                           const QList<QVariantMap> &items);

    // ========================================================================
    // 事件
    // ========================================================================
    void deviceEvent(const QString &eventType, const QString &data);
    void errorOccurred(int code, const QString &message);
    void logMessage(const QString &message);
    void commandLogMessage(const QString &message);
    void udpLogMessage(const QString &message);

    // ========================================================================
    // UDP 文件接收 (远程设备文件经 UDP 下发)
    // ========================================================================

    /// @brief 裸数据块已交给写盘线程 (只带元信息, 数据不再经过 GUI 线程)
    void rawFileReceived(const QString &fileName, qint64 bytes);

    /// @brief 结构化文件收尾 (complete=false 表示已标记为 .incomplete)
    void udpFileFinished(const QString &fileName, bool complete);

    /// @brief 写盘队列已排空 (队列空 + 静默 500ms), 停止采集后据此刷新文件表
    void udpWriteDrained();

    /// @brief 写盘线程日志/统计 (isError=true 时按错误级别显示)
    void udpSaveLog(const QString &message, bool isError);

    /// @brief 逐包诊断每秒摘要 (ADC TRACE ...)
    void udpDiagSummary(const QString &summary);
    /// @brief 逐包诊断日志/首个缺口告警
    void udpDiagLog(const QString &message, bool isError);

    /// @brief 链路曲线: 板端 ADC 运行状态 (ADC:STATUS? 的 points/packets 等)
    void adcStatusReceived(const QVariantMap &status);
    /// @brief 链路曲线: 上位机每秒接收采样 (已收最高帧号/完整帧号/缺片)
    void udpLinkSample(const QVariantMap &sample);

    /// @brief UDP 接收进度 (totalBytes < 0 表示总大小未知)
    void udpReceiveProgress(const QString &fileName, qint64 received,
                            qint64 totalBytes);
    /// @brief UDP 接收速率 (每 1 秒统计, 单位 B/s)
    void udpReceiveRate(qint64 bytesPerSec);

private:
    void registerCallbacks();   // 注册所有 std::function → Qt signal 的回调桥接

    // ---- 内部 ----
    std::unique_ptr<ClientModule> m_client;
    UdpReceiver *m_udp = nullptr;   ///< 运行在独立接收线程
    QThread     *m_udpThread = nullptr; ///< UDP 接收线程
    std::unique_ptr<UdpSaveWorker> m_saveWorker; ///< 独立写盘线程 (有界队列)
    std::unique_ptr<UdpCaptureDiag> m_diag;      ///< 逐包追踪/丢失定位
    QString m_udpSaveDir;                        ///< UDP 落盘目录 (诊断 sidecar 用)
    QString m_diagSelfTestReport;                ///< 合成包自测结果
    bool    m_diagSelfTestOk = false;
    qint64 m_udpBlockSize = 8LL * 1024 * 1024 * 1024;  ///< 裸数据落盘块大小
    int    m_udpBufferCount = 2;                        ///< 接收缓冲池块数
    bool m_connected = false;       ///< TCP 连接状态
};
