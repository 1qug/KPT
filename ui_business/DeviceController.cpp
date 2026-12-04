
// ============================================================================
// DeviceController 实现 — 封装 ClientModule
// ============================================================================
#include "DeviceController.h"

#include "udp_receiver.h"
#include "udp_save_worker.h"
#include "udp_capture_diag.h"

#include <QHostAddress>
#include <QDir>
#include <QDebug>
#include <QThread>
#include <QMetaObject>

#include <cstdint>

DeviceController::DeviceController(QObject *parent)
    : QObject(parent)
    , m_client(std::make_unique<ClientModule>())
{
    // 独立写盘线程: UDP 接收线程直接入队, 不经过 GUI 事件循环。
    // 这样即使界面线程被对话框/刷新/检索卡住, 写盘也不会停。
    m_saveWorker = std::make_unique<UdpSaveWorker>();
    m_saveWorker->onLog = [this](const QString &msg, bool isError) {
        emit udpSaveLog(msg, isError);
    };
    m_saveWorker->onDrained = [this]() {
        QMetaObject::invokeMethod(this, [this]() { emit udpWriteDrained(); },
                                  Qt::QueuedConnection);
    };

    // 逐包追踪/丢失定位 (只增诊断, 不改接收架构)
    m_diag = std::make_unique<UdpCaptureDiag>();
    m_diag->onSummary = [this](const QString &summary) {
        emit udpDiagSummary(summary);
    };
    m_diag->onLog = [this](const QString &msg, bool isError) {
        emit udpDiagLog(msg, isError);
    };
    m_diag->pendingBytesProvider = [this]() -> qint64 {
        return m_saveWorker ? m_saveWorker->pendingBytes() : qint64(0);
    };
    m_diag->onLinkSample = [this](const UdpCaptureDiag::LinkSample &s) {
        QVariantMap m;
        m.insert(QStringLiteral("utc_ms"), s.utcMs);
        m.insert(QStringLiteral("capture"), s.captureId);
        m.insert(QStringLiteral("cfg_seq"), s.configSeq);
        m.insert(QStringLiteral("mask"), s.mask);
        m.insert(QStringLiteral("max_frame"), qulonglong(s.maxFrame));
        m.insert(QStringLiteral("max_complete"), qulonglong(s.maxCompleteFrame));
        m.insert(QStringLiteral("complete_frames"), qulonglong(s.completeFrames));
        m.insert(QStringLiteral("first_frame"), qulonglong(s.firstFrame));
        m.insert(QStringLiteral("last_frame"), qulonglong(s.lastFrame));
        m.insert(QStringLiteral("frames_seen"), qulonglong(s.framesSeen));
        m.insert(QStringLiteral("frame_holes"), qulonglong(s.frameHoles));
        m.insert(QStringLiteral("first_hole"), qulonglong(s.firstHole));
        m.insert(QStringLiteral("frames_missing_final"), qulonglong(s.framesMissingFinal));
        m.insert(QStringLiteral("frames_pending"), qulonglong(s.framesPending));
        m.insert(QStringLiteral("emitted_packets"), qulonglong(s.emittedPackets));
        m.insert(QStringLiteral("queued_packets"), qulonglong(s.queuedPackets));
        m.insert(QStringLiteral("written_packets"), qulonglong(s.writtenPackets));
        m.insert(QStringLiteral("rejected_packets"), qulonglong(s.rejectedPackets));
        m.insert(QStringLiteral("write_errors"), qulonglong(s.writeErrors));
        m.insert(QStringLiteral("fragment_total"), quint32(s.fragmentTotal));
        m.insert(QStringLiteral("invalid"), qulonglong(s.invalid));
        m.insert(QStringLiteral("read_errors"), qulonglong(s.readErrors));
        if (m_udp) {
            m.insert(QStringLiteral("starved"), qulonglong(m_udp->bufferStarvedPackets()));
            m.insert(QStringLiteral("starved_bytes"), qulonglong(m_udp->bufferStarvedBytes()));
        }
        m.insert(QStringLiteral("missing_final"), qulonglong(s.missingFinal));
        m.insert(QStringLiteral("pending_frags"), qulonglong(s.pendingFragments));
        m.insert(QStringLiteral("socket_packets"), qulonglong(s.socketPackets));
        m.insert(QStringLiteral("valid_packets"), qulonglong(s.validPackets));
        m.insert(QStringLiteral("duplicate"), qulonglong(s.duplicate));
        m.insert(QStringLiteral("trace_overflow"), qulonglong(s.traceOverflow));
        m.insert(QStringLiteral("pending_bytes"), qlonglong(s.pendingBytes));
        emit udpLinkSample(m);
    };
    m_saveWorker->onBlockWritten =
        [this](quint64 blockId, qint64 bytes, qint64 packets) {
            if (m_diag)
                m_diag->onBlockWritten(blockId, bytes, packets);
        };
    m_saveWorker->onBlockFailed =
        [this](quint64 blockId, const QString &reason) {
            if (m_diag)
                m_diag->onBlockFailed(blockId, reason);
        };
    // 写线程处理完毕归还整块缓冲 (所有权 move 回接收端缓冲池)
    m_saveWorker->onBlockReturned =
        [this](quint64 blockId, QByteArray data) {
            if (m_udp)
                m_udp->onBlockReturned(blockId, std::move(data));
        };

    // 合成包自测 (顺序/乱序/重复/缺片/换配置/坏长度/尾帧/flags), 结果在界面装配后写日志
    m_diagSelfTestOk = m_diag->runSelfTest(m_diagSelfTestReport);

    registerCallbacks();
}

DeviceController::~DeviceController()
{
    // 1) 先停止 UDP 接收线程 (close 必须在接收线程执行, 会冲刷尾部数据并
    //    把未完成会话交给写盘线程收尾)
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

    // 2) 再停止写盘线程: 把接收线程收尾阶段入队的残余数据写完
    if (m_saveWorker) {
        m_saveWorker->stop();
        m_saveWorker.reset();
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
        m_udp->setRawBlockSize(m_udpBlockSize);
        m_udp->setRawBufferCount(m_udpBufferCount);
        m_udp->setCaptureDiag(m_diag.get());

        // 落盘直投: 接收线程 → UdpSaveWorker (线程安全入队),
        // 中间不再经过 GUI 事件循环; 只把文件名/大小等元信息发回界面。
        m_udp->fileSink.writeBlock =
            [this](const QString &fileName, QByteArray &data,
                   quint64 blockId, qint64 adcPackets) -> bool {
                if (!m_saveWorker)
                    return false;
                const qint64 bytes = data.size();   // 接受后 data 会被 move 走
                const bool ok = m_saveWorker->enqueueBlock(
                    fileName, data, blockId, adcPackets);
                if (ok)
                    emit rawFileReceived(fileName, bytes);
                return ok;
            };
        m_udp->fileSink.openFile =
            [this](uint32_t tid, const QString &fileName, qint64 totalSize) -> bool {
                return m_saveWorker && m_saveWorker->openFile(tid, fileName, totalSize);
            };
        m_udp->fileSink.writeAt =
            [this](uint32_t tid, qint64 offset, const QByteArray &data) -> bool {
                return m_saveWorker && m_saveWorker->writeAt(tid, offset, data);
            };
        m_udp->fileSink.closeFile =
            [this](uint32_t tid, const QString &fileName, bool complete,
                   const QString &missingInfo) {
                if (m_saveWorker)
                    m_saveWorker->closeFile(tid, fileName, complete, missingInfo);
                emit udpFileFinished(fileName, complete);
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

void DeviceController::flushUdpReceiver()
{
    if (!m_udp) {
        requestUdpWriteDrain();
        return;
    }

    // flushRawBuffer 必须在接收器所属线程执行。
    // 冲刷完成后再请求排空, 否则写盘队列可能先判定为空, 导致文件表刷新过早。
    UdpReceiver *receiver = m_udp;
    QMetaObject::invokeMethod(receiver, [this, receiver]() {
        receiver->flushPending();
        QMetaObject::invokeMethod(this, [this]() { requestUdpWriteDrain(); },
                                  Qt::QueuedConnection);
    }, Qt::QueuedConnection);
}

void DeviceController::setUdpSaveDir(const QString &dir)
{
    if (dir.trimmed().isEmpty())
        return;
    m_udpSaveDir = dir;
    if (m_saveWorker)
        m_saveWorker->setDirectory(dir);
}

void DeviceController::setUdpDiagConfig(bool traceEnabled, int reorderWindowMs,
                                        qint64 ringBytes)
{
    if (!m_diag)
        return;
    m_diag->setTraceEnabled(traceEnabled);
    m_diag->setReorderWindowMs(reorderWindowMs);
    if (ringBytes > 0)
        m_diag->setTraceRingBytes(ringBytes);
}

void DeviceController::beginUdpDiagnostics()
{
    if (!m_udp) {
        emit udpDiagLog(QString::fromUtf8(
            "ADC TRACE 无法开始: UDP 接收器未启动"), true);
        return;
    }

    // 清除上一轮 STOP 尚未触发的排空请求, 避免它在本次采集途中触发
    // "释放缓冲 + 结束诊断", 表现为链路曲线中途冻结
    if (m_saveWorker)
        m_saveWorker->cancelDrain();

    // 必须在 ADC:START 下发前完成 (打开 sidecar、重置计数), 用阻塞投递保证顺序。
    UdpReceiver *receiver = m_udp;
    const QString dir = m_udpSaveDir;
    QMetaObject::invokeMethod(receiver, [receiver, dir]() {
        receiver->diagBegin(dir);
    }, Qt::BlockingQueuedConnection);
}

void DeviceController::endUdpDiagnostics()
{
    if (!m_udp)
        return;
    UdpReceiver *receiver = m_udp;
    QMetaObject::invokeMethod(receiver, [receiver]() {
        receiver->diagEnd();
    }, Qt::QueuedConnection);
}

void DeviceController::setUdpBufferCount(int count)
{
    m_udpBufferCount = qBound(2, count, 8);
    if (!m_udp)
        return;
    UdpReceiver *receiver = m_udp;
    const int n = m_udpBufferCount;
    QMetaObject::invokeMethod(receiver, [receiver, n]() {
        receiver->setRawBufferCount(n);
    }, Qt::QueuedConnection);
}

void DeviceController::setUdpBlockSize(qint64 bytes)
{
    constexpr qint64 kMin = 64LL * 1024 * 1024;
    constexpr qint64 kMax = 8LL * 1024 * 1024 * 1024;
    m_udpBlockSize = qBound(kMin, bytes, kMax);
    if (!m_udp)
        return;

    UdpReceiver *receiver = m_udp;
    const qint64 size = m_udpBlockSize;
    QMetaObject::invokeMethod(receiver, [receiver, size]() {
        receiver->setRawBlockSize(size);
    }, Qt::QueuedConnection);
}

void DeviceController::setUdpQueueLimit(qint64 bytes)
{
    // 下限 64 MiB, 上限 16 GiB: 防止配置成 0 导致队列无界
    constexpr qint64 kMin = 64LL * 1024 * 1024;
    constexpr qint64 kMax = 16LL * 1024 * 1024 * 1024;
    if (m_saveWorker)
        m_saveWorker->setMaxPendingBytes(qBound(kMin, bytes, kMax));
}

void DeviceController::setUdpMinFreeBytes(qint64 bytes)
{
    constexpr qint64 kMax = 64LL * 1024 * 1024 * 1024;
    if (m_saveWorker)
        m_saveWorker->setMinFreeBytes(qBound<qint64>(0, bytes, kMax));
}

void DeviceController::requestUdpWriteDrain()
{
    if (m_saveWorker)
        m_saveWorker->requestDrain();
}

void DeviceController::releaseUdpBuffers()
{
    if (!m_udp)
        return;
    UdpReceiver *receiver = m_udp;
    QMetaObject::invokeMethod(receiver, [receiver]() {
        receiver->releaseRawBuffers();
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

void DeviceController::sendAdcStatusQuery()
{
    if (!m_connected)
        return;
    m_client->sendRawCommandNoWait("ADC:STATUS?");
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

    // ---- ADC 运行状态回执 (板端 points/packets 累计计数) ----
    m_client->onAdcStatus([this](const comm::AdcStatusInfo &s) {
        QVariantMap m;
        m.insert(QStringLiteral("rc"), s.rc);
        m.insert(QStringLiteral("status"), s.status);
        m.insert(QStringLiteral("error"), s.error);
        m.insert(QStringLiteral("net"), s.net);
        m.insert(QStringLiteral("cfg_seq"), s.cfgSeq);
        m.insert(QStringLiteral("capture"), s.capture);
        m.insert(QStringLiteral("F"), qulonglong(s.F));
        m.insert(QStringLiteral("N"), qulonglong(s.N));
        m.insert(QStringLiteral("mode"), s.mode);
        m.insert(QStringLiteral("points"), qulonglong(s.points));
        m.insert(QStringLiteral("packets"), qulonglong(s.packets));
        emit adcStatusReceived(m);
    });
}
