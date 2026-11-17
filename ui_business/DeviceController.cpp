
// ============================================================================
// DeviceController 实现 — 封装 ClientModule
// ============================================================================
#include "DeviceController.h"

#include "udp_receiver.h"

#include <QHostAddress>
#include <QDir>
#include <QDebug>
#include <QThread>
#include <QMetaObject>

DeviceController::DeviceController(QObject *parent)
    : QObject(parent)
    , m_client(std::make_unique<ClientModule>())
{
    registerCallbacks();
}

DeviceController::~DeviceController()
{
    // 停止 UDP 接收线程 (close 必须在接收线程执行)
    if (m_udpThread) {
        if (m_udp) {
            QMetaObject::invokeMethod(m_udp, [this]() { m_udp->close(); },
                                      Qt::BlockingQueuedConnection);
        }
        m_udpThread->quit();
        m_udpThread->wait(3000);
        m_udp = nullptr;
        m_udpThread = nullptr;
    }

    if (m_client && m_client->isConnected())
        m_client->disconnectFromDevice();
}

bool DeviceController::initialize(const QString &storageDir)
{
    if (!storageDir.trimmed().isEmpty()) {
        QDir().mkpath(storageDir);
        m_client->setStorageDir(storageDir.toStdString());
        emit logMessage(QString::fromUtf8("[设备] 存储目录: %1").arg(storageDir));
    } else {
        emit logMessage(QString::fromUtf8("[设备] 未设置存储目录 (请在文件管理页选择保存文件夹)"));
    }

    // UDP 文件接收由 AppController 在装配主窗口时按界面配置的端口启动 (见 startUdpReceiver)
    return true;
}

void DeviceController::setStorageDir(const QString &dir)
{
    if (dir.trimmed().isEmpty())
        return;

    QDir().mkpath(dir);
    m_client->setStorageDir(dir.toStdString());
    emit logMessage(QString::fromUtf8("[设备] 存储目录: %1").arg(dir));
}

bool DeviceController::isConnected() const { return m_connected; }

bool DeviceController::isBusy() const
{
    // ClientModule 没有直接暴露 isBusy(), 但内部状态机管控
    // 对于 UI 来说, 连接状态就是基本判断依据
    return !m_connected;
}

// ========================================================================
// UDP 文件接收
// ========================================================================

void DeviceController::startUdpReceiver(quint16 port)
{
    if (!m_udp) {
        // 接收放到独立线程: 高速数据不会和界面绘制抢事件循环
        m_udpThread = new QThread(this);
        m_udp = new UdpReceiver();   // 无 parent, 便于 moveToThread

        // 重组完成的完整文件 → Qt 信号 (AppController 转交 FileManagerPage 存盘)
        m_udp->onFile = [this](const QString &fileName, const QByteArray &data) {
            emit rawFileReceived(fileName, data);
        };
        m_udp->onLog = [this](const QString &msg) {
            emit udpLogMessage(msg);
        };
        // 接收进度 → Qt 信号 (界面显示文件名/进度)
        m_udp->onReceiveProgress = [this](const QString &name, qint64 received,
                                          qint64 total) {
            emit udpReceiveProgress(name, received, total);
        };
        // 接收速率 → Qt 信号 (每秒统计一次)
        m_udp->onReceiveRate = [this](qint64 bytesPerSec) {
            emit udpReceiveRate(bytesPerSec);
        };

        m_udp->moveToThread(m_udpThread);
        connect(m_udpThread, &QThread::finished, m_udp, &QObject::deleteLater);
        m_udpThread->start();
    }

    // bind/close 必须在该对象所属线程执行
    UdpReceiver *receiver = m_udp;
    QMetaObject::invokeMethod(receiver, [receiver, port]() {
        if (receiver->isListening() && receiver->localPort() == port)
            return;   // 已在监听同一端口, 避免重复绑定/刷日志
        receiver->bind(port);
    }, Qt::QueuedConnection);
}

// ========================================================================
// 一、连接管理
// ========================================================================

void DeviceController::connectToDevice(const QString &ip, int port)
{
    // 二次校验 IP (前端已校验，这里作为安全兜底)
    if (ip.trimmed().isEmpty()) {
        emit errorOccurred(-1, QString::fromUtf8("IP 地址不能为空"));
        return;
    }

    QHostAddress addr(ip.trimmed());
    if (addr.isNull() || addr.protocol() == QAbstractSocket::UnknownNetworkLayerProtocol) {
        emit errorOccurred(-1, QString::fromUtf8("无效的 IP 地址: %1").arg(ip));
        return;
    }

    if (port < 1 || port > 65535) {
        emit errorOccurred(-1, QString::fromUtf8("端口号范围: 1~65535, 当前: %1").arg(port));
        return;
    }

    emit logMessage(QString::fromUtf8("[设备] 正在连接 %1:%2 ...").arg(ip.trimmed()).arg(port));
    m_client->connectToDevice(ip.trimmed().toStdString(), port);
}

void DeviceController::disconnectFromDevice()
{
    emit logMessage(QString::fromUtf8("[设备] 主动断开连接"));
    m_client->disconnectFromDevice();
}

// ========================================================================
// 二、文件传输
// ========================================================================

void DeviceController::listFiles()
{
    if (!m_connected) {
        emit errorOccurred(-1, QString::fromUtf8("请先连接设备"));
        return;
    }
    m_client->listFiles();
}

void DeviceController::downloadFile(const QString &filename)
{
    if (!m_connected) {
        emit errorOccurred(-1, QString::fromUtf8("请先连接设备"));
        return;
    }
    if (filename.trimmed().isEmpty()) {
        emit errorOccurred(-1, QString::fromUtf8("文件名不能为空"));
        return;
    }
    emit logMessage(QString::fromUtf8("[设备] 开始下载: %1").arg(filename));
    m_client->downloadFile(filename.toStdString());
}

void DeviceController::abortTransfer()
{
    m_client->abortTransfer();

    emit logMessage(QString::fromUtf8("[设备] 已请求中止传输"));
}

// ========================================================================
// 三、参数配置
// ========================================================================

void DeviceController::setDdcParams(double bandwidth, double pulseWidth,
                                    double sampleRate, double centerFreq, double pulsePeriod)
{
    // TCP 命令通道
    if (!m_connected) {
        emit errorOccurred(-1, QString::fromUtf8("请先连接设备"));
        return;
    }
    comm::DdcParams p;
    p.bandwidth    = bandwidth;
    p.pulse_width  = pulseWidth;
    p.sample_rate  = sampleRate;
    p.center_freq  = centerFreq;
    p.pulse_period = pulsePeriod;
    m_client->setDdcParams(p);
    emit logMessage(QString::fromUtf8("[设备] 已下发 DDC 参数: BW=%1MHz PW=%2us SR=%3MSPS CF=%4MHz PRI=%5us")
                    .arg(bandwidth).arg(pulseWidth).arg(sampleRate).arg(centerFreq).arg(pulsePeriod));
}

void DeviceController::getDdcParams()
{
    if (!m_connected) { emit errorOccurred(-1, QString::fromUtf8("请先连接设备")); return; }
    m_client->getDdcParams();
}

void DeviceController::setStoragePolicy(bool circular, int fileSizeMb)
{
    if (!m_connected) { emit errorOccurred(-1, QString::fromUtf8("请先连接设备")); return; }
    comm::StoragePolicy p;
    p.circular      = circular;
    p.file_size_mb  = fileSizeMb;
    m_client->setStoragePolicy(p);
    emit logMessage(QString::fromUtf8("[设备] 已下发存储策略"));
}

void DeviceController::getStoragePolicy()
{
    if (!m_connected) { emit errorOccurred(-1, QString::fromUtf8("请先连接设备")); return; }
    m_client->getStoragePolicy();
}

void DeviceController::uploadWaveformFiles(const QList<QByteArray> &dataList,
                                           const QList<int> &fileNumbers)
{
    if (!m_connected) {
        emit errorOccurred(-1, QString::fromUtf8("请先连接设备"));
        emit waveformUploadAllDone();   // 通知 UI 恢复“上注波形”按钮
        return;
    }
    if (dataList.isEmpty()) {
        emit errorOccurred(-1, QString::fromUtf8("波形数据为空"));
        emit waveformUploadAllDone();
        return;
    }

    std::vector<std::vector<uint8_t>> files;
    std::vector<int> numbers;
    files.reserve(static_cast<size_t>(dataList.size()));
    numbers.reserve(static_cast<size_t>(fileNumbers.size()));
    qint64 totalBytes = 0;
    for (int i = 0; i < dataList.size(); ++i) {
        const QByteArray &data = dataList.at(i);
        files.emplace_back(reinterpret_cast<const uint8_t *>(data.constData()),
                           reinterpret_cast<const uint8_t *>(data.constData()) + data.size());
        totalBytes += data.size();
        // 波形文件固定序号: 与数据一一对应, 缺失时退回发送顺序
        numbers.push_back(i < fileNumbers.size() ? fileNumbers.at(i) : i + 1);
    }

    m_client->uploadWaveformFiles(files, numbers);
    emit logMessage(QString::fromUtf8("[设备] 开始批量上注波形: %1 个文件, 共 %2 bytes")
                    .arg(dataList.size()).arg(totalBytes));
}

void DeviceController::sendTransmitControl(const QString &mode)
{
    if (!m_connected) { emit errorOccurred(-1, QString::fromUtf8("请先连接设备")); return; }
    m_client->sendTransmitControl(mode.toStdString());
    emit logMessage(QString::fromUtf8("[设备] 发射控制: %1").arg(mode));
}

void DeviceController::sendRawCommand(const QString &line)
{
    if (!m_connected) { emit errorOccurred(-1, QString::fromUtf8("请先连接设备")); return; }
    if (line.trimmed().isEmpty()) {
        emit errorOccurred(-1, QString::fromUtf8("命令为空"));
        return;
    }
    m_client->sendRawCommand(line.toStdString());
    emit logMessage(QString::fromUtf8("[设备] 发送命令: %1").arg(line));
}

void DeviceController::beginRs232Readback()
{
    if (!m_connected) return;   // 未连接时 sendRawCommand 已报错, 无需开窗
    m_client->beginRs232Readback();
}

void DeviceController::queryNetworkConfig()
{
    if (!m_connected) { emit errorOccurred(-1, QString::fromUtf8("请先连接设备")); return; }
    m_client->queryNetworkConfig();
    emit logMessage(QString::fromUtf8("[设备] 查询网络配置 (MAC/IP/端口)"));
}

void DeviceController::setNetworkConfig(const QString &ip, int port, const QString &mac)
{
    if (!m_connected) { emit errorOccurred(-1, QString::fromUtf8("请先连接设备")); return; }
    m_client->setNetworkConfig(ip.trimmed().toStdString(), port, mac.trimmed().toStdString());
    emit logMessage(QString::fromUtf8("[设备] 下发网络配置: IP=%1 端口=%2 MAC=%3")
                    .arg(ip.trimmed()).arg(port).arg(mac.trimmed()));
}

void DeviceController::sendCattRead(int channel)
{
    if (!m_connected) { emit errorOccurred(-1, QString::fromUtf8("请先连接设备")); return; }
    m_client->sendCattRead(channel);
    emit logMessage(QString::fromUtf8("[设备] C频段读衰减: 通道 CH%1").arg(channel));
}

void DeviceController::sendSpiFan(bool on)
{
    if (!m_connected) { emit errorOccurred(-1, QString::fromUtf8("请先连接设备")); return; }
    m_client->sendSpiFan(on);
    emit logMessage(QString::fromUtf8("[设备] 风扇控制: %1")
                    .arg(on ? QString::fromUtf8("开") : QString::fromUtf8("关")));
}

void DeviceController::sendSpiLed(int ledIndex, bool on)
{
    if (!m_connected) { emit errorOccurred(-1, QString::fromUtf8("请先连接设备")); return; }
    m_client->sendSpiLed(ledIndex, on);
    emit logMessage(QString::fromUtf8("[设备] 灯控制: 灯%1 %2")
                    .arg(ledIndex)
                    .arg(on ? QString::fromUtf8("开") : QString::fromUtf8("关")));
}

void DeviceController::sendSpiTemperature()
{
    if (!m_connected) { emit errorOccurred(-1, QString::fromUtf8("请先连接设备")); return; }
    m_client->sendSpiTemperature();
    emit logMessage(QString::fromUtf8("[设备] 读取温度"));
}

// ========================================================================
// 四、回读控制
// ========================================================================

void DeviceController::startPlaybackByFiles(const QStringList &files,
                                            const QString &savePath)
{
    if (!m_connected) { emit errorOccurred(-1, QString::fromUtf8("请先连接设备")); return; }
    QDir().mkpath(savePath);
    std::vector<std::string> fileVec;
    for (const auto &f : files)
        fileVec.push_back(f.toStdString());
    m_client->startPlaybackByFiles(fileVec, savePath.toStdString());
    emit logMessage(QString::fromUtf8("[设备] 按文件回读 (%1 个)").arg(files.size()));
}

void DeviceController::stopPlayback()
{
    m_client->stopPlayback();
    emit logMessage(QString::fromUtf8("[设备] 已停止回读"));
}

// ========================================================================
// 五、文件检索
// ========================================================================

void DeviceController::searchFiles(const QString &startTime, const QString &endTime,
                                   const QString &nameFilter, const QString &typeFilter)
{
    if (!m_connected) { emit errorOccurred(-1, QString::fromUtf8("请先连接设备")); return; }
    comm::FileSearchFilter filter;
    filter.start_time = startTime.toStdString();
    filter.end_time   = endTime.toStdString();
    filter.name_filter = nameFilter.toStdString();
    filter.type_filter = typeFilter.toStdString();
    m_client->searchFiles(filter);
}

// ========================================================================
// 六、自检与状态
// ========================================================================

//void DeviceController::startSelfTest(const QString &level)
//{
//    if (!m_connected) { emit errorOccurred(-1, QString::fromUtf8("请先连接设备")); return; }
//    std::string lvl = (level == QString::fromUtf8("快速")) ? "quick" : "full";
//    m_client->startSelfTest(lvl);
//    emit logMessage(QString::fromUtf8("[设备] 启动自检 (级别: %1)").arg(level));
//}
void DeviceController::startSelfTest()
{
	if (!m_connected) { emit errorOccurred(-1, QString::fromUtf8("请先连接设备")); return; }
	m_client->startSelfTest();
	emit logMessage(QString::fromUtf8("[设备] 启动自检 "));
}

// ========================================================================
// 回调注册 — std::function → Qt signals
// ========================================================================

void DeviceController::registerCallbacks()
{
    // ---- 日志 ----
    m_client->onLog([this](const std::string &msg) {
        emit logMessage(QString::fromStdString(msg));
    });

    // ---- 命令通道日志 ----
    m_client->onCommandLog([this](const std::string &msg) {
        emit commandLogMessage(QString::fromStdString(msg));
    });

    // ---- 连接状态变化 ----
    m_client->onConnectionChange([this](comm::LinkState state) {
        m_connected = (state == comm::LinkState::Connected);
        if (m_connected)
            emit connected();
        else
            emit disconnected();
    });

    // ---- 文件列表 ----
    m_client->onFileList([this](const std::vector<comm::FileEntry> &entries) {
        QList<QVariantMap> list;
        for (const auto &e : entries) {
            QVariantMap m;
            m["name"]     = QString::fromStdString(e.name);
            m["size"]     = QVariant::fromValue(e.size);
            m["modified"] = QString::fromStdString(e.modified);
            m["type"]     = QString::fromStdString(e.file_type);
            m["id"]       = QVariant::fromValue(e.id);
            list.append(m);
        }
        emit fileListReady(list);
    });

    // ---- 传输进度 ----
    m_client->onProgress([this](const comm::Progress &p) {
        emit transferProgress(
            QString::fromStdString(p.filename),
            p.pct,
            p.speed_mbps,
            p.remain_sec,
            p.transferred,
            p.total
        );
    });

    // ---- 单文件传输完成 ----
    m_client->onTransferDone([this](const std::string &filename, bool success) {
        emit transferDone(QString::fromStdString(filename), success);
    });

    // ---- 波形文件重试后仍失败 ----
    m_client->onWaveformFileFailed([this](int fileIndex) {
        emit waveformFileUploadFailed(fileIndex);
    });

    // ---- 波形批次处理完成 ----
    m_client->onWaveformBatchDone([this]() {
        emit waveformUploadAllDone();
    });

    // ---- 自检结果 ----
    m_client->onSelfTestResult([this](const comm::SelfTestResult &r) {
        QList<QVariantMap> items;
        for (const auto &it : r.items) {
            QVariantMap im;
            im["name"]   = QString::fromStdString(it.name);
            im["status"] = QString::fromStdString(it.status);
            im["detail"] = QString::fromStdString(it.detail);
            items.append(im);
        }
        emit selfTestCompleted(QString::fromStdString(r.overall), items);
    });

    // ---- 自检逐项进度 ----
    m_client->onSelfTestProgress([this](const comm::SelfTestItem &item) {
        emit selfTestProgress(
            QString::fromStdString(item.name),
            QString::fromStdString(item.status),
            QString::fromStdString(item.detail)
        );
    });

    // ---- 通用错误 ----
    m_client->onError([this](comm::ErrorCode code, const std::string &msg) {
        emit errorOccurred(static_cast<int>(code), QString::fromStdString(msg));
    });

    // ---- DDC 参数 ----
    m_client->onDdcParams([this](const comm::DdcParams &p) {
        emit ddcParamsReceived(
            p.bandwidth,
            p.pulse_width,
            p.sample_rate,
            p.center_freq,
            p.pulse_period
        );
    });

    // ---- 存储策略 ----
    m_client->onStoragePolicy([this](const comm::StoragePolicy &p) {
        emit storagePolicyReceived(p.circular, p.file_size_mb);
    });

    // ---- 回读进度 ----
    m_client->onPlaybackStatus([this](const std::string &status, int progressPct,
                                       int64_t doneBytes, int64_t totalBytes) {
        emit playbackProgress(QString::fromStdString(status), progressPct,
                              doneBytes, totalBytes);
    });

    // ---- 回读完成 ----
    m_client->onPlaybackComplete([this](bool success, const std::string &summary) {
        emit playbackCompleted(success, QString::fromStdString(summary));
    });

    // ---- 设备事件推送 ----
    m_client->onDeviceEvent([this](const std::string &eventType,
                                    const std::string &data) {
        emit deviceEvent(QString::fromStdString(eventType),
                         QString::fromStdString(data));
    });

    // ---- 设备网络配置回执 ----
    m_client->onNetworkConfig([this](bool isQuery, const std::string &field,
                                     const std::string &value) {
        emit networkConfigReceived(isQuery, QString::fromStdString(field),
                                   QString::fromStdString(value));
    });

    // ---- C 频段读衰减回执 ----
    m_client->onCattRead([this](int channel, double rfDb, double ifDb) {
        emit cattReadResult(channel, rfDb, ifDb);
    });
}
