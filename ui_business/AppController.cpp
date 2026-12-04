// ============================================================================
// AppController 实现 — 全部信号槽连接
// ============================================================================
#include "AppController.h"
#include "AuthController.h"
#include "DeviceController.h"

#include <QElapsedTimer>

#include "UI/FunctionManager/LoginPage.h"
#include "UI/mainwindow.h"
#include "UI/DeviceManager/DeviceWidgets.h"
#include "UI/FunctionManager/ParameterPage.h"
#include "UI/FunctionManager/SelfTestPage.h"
#include "UI/FunctionManager/SystemManagerPage.h"
#include "UI/FunctionManager/FileManagerPage.h"
#include "UI/FunctionManager/PlaybackPage.h"
#include "UI/FunctionManager/RadioFrequencyPage.h"
#include "UI/FunctionManager/ChassisControlPage.h"
#include "UI/FunctionManager/AdcControlPage.h"
#include "UI/LogManager/LogWidgets.h"

#include <QApplication>
#include <QMessageBox>
#include <QSettings>
#include <QCoreApplication>
#include <QTimer>

#include "UI/FunctionManager/AdcLinkMonitorPage.h"

AppController::AppController(QObject *parent)
    : QObject(parent)
{
    // 采集期间 1Hz 轮询板端运行状态 (points/packets), 供链路监控曲线使用
    m_adcStatusTimer = new QTimer(this);
    m_adcStatusTimer->setInterval(1000);
    connect(m_adcStatusTimer, &QTimer::timeout, this, [this]() {
        if (m_device)
            m_device->sendAdcStatusQuery();
    });
}

AppController::~AppController()
{
    delete m_mainWin;
    delete m_loginPage;
    // m_auth / m_device 由 QObject parent 管理
}

// ========================================================================
// 启动
// ========================================================================

void AppController::start()
{
    initAuth();
    initDevice();
    initMainWindow();  // 预创建主窗口 (隐藏)
    initLoginPage();   // 最后显示登录页
}

// ========================================================================
// 认证初始化
// ========================================================================

void AppController::initAuth()
{
    m_auth = new AuthController(this);

    if (!m_auth->initialize()) {
        QMessageBox::critical(nullptr, QString::fromUtf8("启动失败"),
            QString::fromUtf8("无法初始化本地数据库!\n"
                               "请检查 qlite 目录写入权限。"));
        QApplication::quit();
        return;
    }
}

// ========================================================================
// 设备控制器初始化
// ========================================================================

void AppController::initDevice()
{
    m_device = new DeviceController(this);

    // UDP 落盘参数 (config/config.ini 可调):
    //   [UDP] BlockSizeMb      裸数据块大小, 默认 8192 (8 GiB), 钳制 64~8192
    //   [UDP] BufferCount      接收缓冲池块数, 默认 2 (2~8), 内存上界=块数×块大小
    //   [UDP] QueueLimitMb     写盘队列积压上限, 默认 8704 (块+512 MiB)
    //   [UDP] MinFreeGb        磁盘剩余空间下限, 默认 10
    //   [UDP] TraceEnabled     逐包 sidecar 开关, 默认 1
    //   [UDP] ReorderWindowMs  乱序等待窗口, 默认 2000
    //   [UDP] TraceRingMb      追踪环形队列大小, 默认 64 MiB
    const QString iniPath =
        QCoreApplication::applicationDirPath() + "/config/config.ini";
    QSettings settings(iniPath, QSettings::IniFormat);
    const int blockMb   = settings.value("UDP/BlockSizeMb", 8192).toInt();
    const int bufCount  = settings.value("UDP/BufferCount", 2).toInt();
    const int queueMb   = settings.value("UDP/QueueLimitMb", 8704).toInt();
    const int minFreeGb = settings.value("UDP/MinFreeGb", 10).toInt();
    const bool traceEnabled = settings.value("UDP/TraceEnabled", 1).toInt() != 0;
    const int reorderMs = settings.value("UDP/ReorderWindowMs", 2000).toInt();
    const int traceRingMb = settings.value("UDP/TraceRingMb", 64).toInt();

    constexpr qint64 kMiB = 1024LL * 1024;
    const qint64 blockBytes = qBound(64LL * kMiB, qint64(blockMb) * kMiB,
                                     8192LL * kMiB);
    // 队列上限至少要能容纳整个缓冲池 (内存上界由池保证), 否则池里合法的块会被
    // 队列上限误判为超限而丢弃
    qint64 queueBytes = qint64(queueMb) * kMiB;
    const qint64 minQueue = blockBytes * qMax(1, bufCount) + 512LL * kMiB;
    if (queueBytes < minQueue) {
        queueBytes = minQueue;
        if (LogWidgets::instance()) {
            LogWidgets::instance()->warning(QString::fromUtf8(
                "UDP 队列上限 (%1 MiB) 小于落盘块 (%2 MiB), 已自动调整为 %3 MiB")
                .arg(queueMb).arg(blockBytes / kMiB).arg(queueBytes / kMiB));
        }
    }

    m_device->setUdpBlockSize(blockBytes);
    m_device->setUdpBufferCount(bufCount);
    m_device->setUdpQueueLimit(queueBytes);
    m_device->setUdpMinFreeBytes(qint64(minFreeGb) * 1024 * 1024 * 1024);
    m_device->setUdpDiagConfig(traceEnabled, reorderMs,
                               qint64(traceRingMb) * 1024 * 1024);

    // 不再使用默认 Data 目录, 由用户在文件管理页选择保存文件夹
    m_device->initialize(QString());
}

// ========================================================================
// 登录页初始化
// ========================================================================

void AppController::initLoginPage()
{
    m_loginPage = new LoginPage();
    m_loginPage->setWindowTitle(QString::fromUtf8("KST 系统登录"));

    // 登录请求 → AuthController
    connect(m_loginPage, &LoginPage::loginRequested,
            this, &AppController::onLoginRequested);

    // 登录成功 → 显示主窗口
    connect(m_loginPage, &LoginPage::loginSuccess,
            this, &AppController::onLoginSuccess);

    // 认证结果反馈
    connect(m_auth, &AuthController::loginSuccess,
            this, &AppController::onAuthLoginSuccess);
    connect(m_auth, &AuthController::loginFailed,
            this, &AppController::onAuthLoginFailed);

    // 认证/设备日志 → LogWidgets
    connect(m_auth, &AuthController::logMessage, this, [](const QString &msg) {
        if (LogWidgets::instance()) LogWidgets::instance()->info(msg);
    });

    m_loginPage->show();
}

// ========================================================================
// 登录流程
// ========================================================================

void AppController::onLoginRequested(const QString &username, const QString &password)
{
    // 委托给认证控制器 (同步查库，结果通过 signal 返回)
    m_auth->login(username, password);
}

void AppController::onAuthLoginSuccess(const QString &username, const QString &role)
{
    m_currentUsername = username;
    m_currentRole     = role;

    // 日志附加当前用户
    if (LogWidgets::instance())
        LogWidgets::setCurrentUser(username);

    // 通知 LoginPage (会 emit loginSuccess)
    m_loginPage->onLoginResult(true, QString());
}

void AppController::onAuthLoginFailed(const QString &message)
{
    m_loginPage->onLoginResult(false, message);
}

void AppController::onLoginSuccess()
{
    // 设置窗口标题
    m_mainWin->setWindowTitle(QString("KST - %1 (%2)")
        .arg(m_currentUsername,
             m_currentRole == "administrator" || m_currentRole == "admin"
                 ? QString::fromUtf8("管理员")
                 : QString::fromUtf8("操作员")));

    // 刷新用户管理页
    if (m_mainWin->findChild<SystemManagerPage *>("tabSystemManager")) {
        m_auth->refreshUserList();
    }

    m_mainWin->show();
    m_loginPage->close();
}

// ========================================================================
// 主窗口初始化 — 连接所有 UI 控件信号到业务层
// ========================================================================

void AppController::initMainWindow()
{
    m_mainWin = new MainWindow();
    // 不显示 — 等登录成功后 show

    LogWidgets::instance()->info(QString::fromUtf8("应用程序启动完成"));

    connectMainWindowSignals();
}

void AppController::connectMainWindowSignals()
{
    // UDP 接收日志 → 单独 Udp 来源分类
    // NOTE: 必须在 startUdpReceiver 之前连接, 否则初始绑定的「监听端口」日志
    //       会同步 emit 却无人接收, 导致启动时看不到监听状态。
    connect(m_device, &DeviceController::udpLogMessage, this,
        [](const QString &msg) {
            if (LogWidgets::instance())
                LogWidgets::instance()->log(LogWidgets::Info, msg,
                                            LogWidgets::Udp);
        });

    // ========================================================================
    // 1. DeviceWidgets (左侧连接面板) — 设备连接/断开
    // ========================================================================
    auto *deviceWidget = m_mainWin->findChild<DeviceWidgets *>("leftPanel");
    if (deviceWidget) {
        // 启动时加载连接配置: config/config.ini 不存在则按界面默认值新建, 存在则回填界面
        deviceWidget->loadConfig();

        // 连接按钮 → DeviceController
        connect(deviceWidget, &DeviceWidgets::connectRequested, this,
            [this](const QString &ip, int port) {
                m_device->connectToDevice(ip, port);
            });

        // 断开按钮 → DeviceController
        connect(deviceWidget, &DeviceWidgets::disconnectRequested, this,
            [this]() { m_device->disconnectFromDevice(); });

        // UDP 端口变更 → 重绑 UDP 文件接收
        connect(deviceWidget, &DeviceWidgets::udpPortChanged, this,
            [this](int port) { m_device->startUdpReceiver(port); });
        m_device->startUdpReceiver(deviceWidget->udpPort());  // 初始绑定 (与界面默认一致)

        // 网络配置回执 → 回填界面输入框
        connect(m_device, &DeviceController::networkConfigReceived, this,
            [deviceWidget](bool isQuery, const QString &field, const QString &value) {
                deviceWidget->onNetworkConfigReceived(isQuery, field, value);
            });

        // 连接状态变化 → 更新面板指示器
        connect(m_device, &DeviceController::connected, this, [this, deviceWidget]() {
            deviceWidget->onConnectionStateChanged(true);
            LogWidgets::instance()->log(LogWidgets::Info,
                QString::fromUtf8("设备已连接"), LogWidgets::Tcp);
        });
        connect(m_device, &DeviceController::disconnected, this, [this, deviceWidget]() {
            deviceWidget->onConnectionStateChanged(false);
            // 断开后重置容量显示
            deviceWidget->onCapacityUpdated(0, 0, 0);
            if (m_adcStatusTimer)
                m_adcStatusTimer->stop();
            LogWidgets::instance()->log(LogWidgets::Warning,
                QString::fromUtf8("设备已断开"), LogWidgets::Tcp);
        });
    }

    // ========================================================================
    // 2. ParameterPage (DDC参数 / 存储策略 / 波形上注)
    // ========================================================================
    auto *paramPage = m_mainWin->findChild<ParameterPage *>("tabParameter");
    if (paramPage) {
        // 应用 DDC 参数
        connect(paramPage, &ParameterPage::applyDDCRequested, this,
            [this](double bandwidth, double pulseWidth,
                   double sampleRate, double centerFreq, double pulsePeriod) {
                m_device->setDdcParams(bandwidth, pulseWidth, sampleRate,
                                       centerFreq, pulsePeriod);
            });

        // 应用存储策略
        connect(paramPage, &ParameterPage::applyPolicyRequested, this,
            [this](bool circular, int fileSizeMb) {
                m_device->setStoragePolicy(circular, fileSizeMb);
            });

        // 上注波形（按所选顺序批量发送处理后的数据）
        connect(paramPage, &ParameterPage::uploadWaveformRequested, this,
            [this](const QList<QByteArray> &dataList, const QList<int> &fileNumbers) {
                m_device->uploadWaveformFiles(dataList, fileNumbers);
            });

        // 波形文件重试后仍失败 → 弹窗提示第几个文件发送失败
        connect(m_device, &DeviceController::waveformFileUploadFailed, this,
            [paramPage](int fileIndex) {
                paramPage->onWaveformFileUploadFailed(fileIndex);
            });

        // 波形批次处理完成 → 恢复上注按钮
        connect(m_device, &DeviceController::waveformUploadAllDone, this,
            [paramPage]() {
                paramPage->onWaveformUploadAllDone();
            });

        // 中心频点设置 → tx_coe_nco <MHz>
        connect(paramPage, &ParameterPage::centerFreqSettingRequested, this,
            [this](int centerFreqMhz) {
                m_device->sendRawCommand(QStringLiteral("tx_coe_nco %1").arg(centerFreqMhz));
            });

        // 发射控制 (连续/停止/单次)
        connect(paramPage, &ParameterPage::transmitControlRequested, this,
            [this](const QString &mode) {
                m_device->sendTransmitControl(mode);
            });

        // DDC 参数回读显示
        connect(m_device, &DeviceController::ddcParamsReceived, this,
            [](double bandwidth, double pulseWidth,
               double sampleRate, double centerFreq, double pulsePeriod) {
                LogWidgets::instance()->log(LogWidgets::Info,
                    QString::fromUtf8("[DDC] BW=%1MHz PW=%2us SR=%3MSPS CF=%4MHz PRI=%5us")
                        .arg(bandwidth).arg(pulseWidth).arg(sampleRate)
                        .arg(centerFreq).arg(pulsePeriod),
                    LogWidgets::Tcp);
            });

        // 存储策略回读显示
        connect(m_device, &DeviceController::storagePolicyReceived, this,
            [](bool circular, int fileSizeMb) {
                LogWidgets::instance()->log(LogWidgets::Info,
                    QString::fromUtf8("[存储策略] 循环覆盖=%1 文件大小=%2MB")
                        .arg(circular ? QString::fromUtf8("是") : QString::fromUtf8("否"))
                        .arg(fileSizeMb),
                    LogWidgets::Tcp);
            });

    }

    // ========================================================================
    // 2.5 RadioFrequencyPage (射频参数 — RS-232 命令改走 TCP 发送)
    // ========================================================================
    auto *rfPage = m_mainWin->findChild<RadioFrequencyPage *>("tabRadioFrequencyPage");
    if (rfPage) {
        connect(rfPage, &RadioFrequencyPage::sendRS232Command, this,
            [this](const QString &cmd) {
                m_device->sendRawCommand(cmd);

                // X\X（RS-232 通道控制）: 发送/查询后开启 5 秒回读窗口 —
                // 每收到一行回读数据就重新计时, 连续 5 秒无新数据才停止读取。
                // 仅匹配 X\X 页签的指令 (RS232:... / RX:CH... / TX:CH...),
                // 同页的 C 频段指令 (catt / channel) 不触发。
                if (cmd.startsWith(QStringLiteral("RS232:")) ||
                    cmd.startsWith(QStringLiteral("RX:CH")) ||
                    cmd.startsWith(QStringLiteral("TX:CH"))) {
                    m_device->beginRs232Readback();
                }
            });

        // C 频段读衰减: 下发 catt_read <通道>; 回执经 cattReadResult 回填控件
        connect(rfPage, &RadioFrequencyPage::cattReadRequested, this,
            [this](int channel) {
                m_device->sendCattRead(channel);
            });
        connect(m_device, &DeviceController::cattReadResult, this,
            [rfPage](int channel, double rfDb, double ifDb) {
                rfPage->onCattReadResult(channel, rfDb, ifDb);
            });

        // 射频模块控制: 风扇/灯/温度 (经 TCP 命令通道 + 8 字节帧头)
        connect(rfPage, &RadioFrequencyPage::spiFanRequested, this,
            [this](bool on) { m_device->sendSpiFan(on); });
        connect(rfPage, &RadioFrequencyPage::spiLedRequested, this,
            [this](int ledIndex, bool on) { m_device->sendSpiLed(ledIndex, on); });
        connect(rfPage, &RadioFrequencyPage::spiTemperatureRequested, this,
            [this]() { m_device->sendSpiTemperature(); });
    }

    // ========================================================================
    // 2.6 ChassisControlPage (机箱控制参数 — 命令走 TCP 发送通道)
    // ========================================================================
    auto *chassisPage = m_mainWin->findChild<ChassisControlPage *>("tabChassisControl");
    if (chassisPage) {
        connect(chassisPage, &ChassisControlPage::sendChassisCommand, this,
            [this](const QString &cmd) {
                m_device->sendRawCommand(cmd);
            });
    }

    // ========================================================================
    // 2.7 AdcControlPage (ADC 控制参数 — SCPI 文本命令走 TCP 命令通道)
    //     RequestManager 统一追加 \r\n 并按 8 字节帧头 (type=1) 封装。
    // ========================================================================
    auto *adcPage = m_mainWin->findChild<AdcControlPage *>("tabAdcControl");
    if (adcPage) {
        auto *filePage = m_mainWin->findChild<FileManagerPage *>("tabFileManager");
        auto *linkPage = m_mainWin->findChild<AdcLinkMonitorPage *>("tabAdcLink");
        connect(adcPage, &AdcControlPage::sendAdcCommand, this,
            [this, filePage, linkPage](const QString &cmd) {
                // 开始采集: 先开诊断/链路曲线基线, 再发 START;
                // 停止采集: 先停轮询, 再冲刷 UDP 尾部数据, 写盘排空后结束诊断/刷新文件表。
                if (cmd == QLatin1String("ADC:START")) {
                    m_adcRunStopping = false;   // 新一轮开始, 忽略上一轮迟到的排空信号
                    m_device->beginUdpDiagnostics();
                    if (filePage)
                        filePage->startAcquisition();
                    if (linkPage)
                        linkPage->startRun();
                    // 先取板端累计计数基线 (points/packets), 再启动采集
                    m_device->sendAdcStatusQuery();
                    m_device->sendRawCommand(QStringLiteral("ADC:START"));
                    if (m_adcStatusTimer)
                        m_adcStatusTimer->start();
                } else if (cmd == QLatin1String("ADC:STOP")) {
                    m_adcRunStopping = true;
                    if (m_adcStatusTimer)
                        m_adcStatusTimer->stop();
                    m_device->sendRawCommand(QStringLiteral("ADC:STOP"));
                    m_device->flushUdpReceiver();
                    if (filePage)
                        filePage->finishAcquisition();
                    if (linkPage)
                        linkPage->stopRun();
                } else {
                    m_device->sendRawCommand(cmd);
                }
            });
    }

    // ========================================================================
    // 2.8 AdcLinkMonitorPage (ADC 链路监控 — 板端 vs 上位机逻辑帧号曲线)
    // ========================================================================
    auto *adcLinkPage = m_mainWin->findChild<AdcLinkMonitorPage *>("tabAdcLink");
    if (adcLinkPage) {
        connect(m_device, &DeviceController::adcStatusReceived,
                adcLinkPage, &AdcLinkMonitorPage::onAdcStatus);
        connect(m_device, &DeviceController::udpLinkSample,
                adcLinkPage, &AdcLinkMonitorPage::onHostSample);
    }

    // ========================================================================
    // 3. SelfTestPage (设备自检)
    // ========================================================================
    auto *selfTestPage = m_mainWin->findChild<SelfTestPage *>("tabSelfTest");
    if (selfTestPage) {
        // 启动自检
        connect(selfTestPage, &SelfTestPage::selfTestRequested, this,
            [this]() { m_device->startSelfTest(); });

        // 自检逐项进度 → 实时追加到 textEdit
        connect(m_device, &DeviceController::selfTestProgress, this,
            [selfTestPage](const QString &name, const QString &status,
                           const QString &detail) {
                selfTestPage->appendTestResult(
                    QString("[%1] %2 — %3").arg(name, status, detail));
            });

        // 自检总结果
        connect(m_device, &DeviceController::selfTestCompleted, this,
            [selfTestPage](const QString &overall, const QList<QVariantMap> &items) {
                selfTestPage->appendTestResult(
                    QString::fromUtf8("========== 自检完成: %1 ==========").arg(overall));
                Q_UNUSED(items)
            });
    }

    // ========================================================================
    // 4. SystemManagerPage (用户管理)
    // ========================================================================
    auto *sysPage = m_mainWin->findChild<SystemManagerPage *>("tabSystemManager");
    if (sysPage) {
        // 新增用户
        connect(sysPage, &SystemManagerPage::addUserRequested, this,
            [this](const QString &username, const QString &password,
                   const QString &role, const QString &roleDisplay) {
                m_auth->addUser(username, password, role, roleDisplay);
            });

        // 删除用户
        connect(sysPage, &SystemManagerPage::deleteUserRequested, this,
            [this](const QString &username) {
                // 安全检查: 不能删除自己
                if (username == m_currentUsername) {
                    QMessageBox::warning(m_mainWin,
                        QString::fromUtf8("操作被拒绝"),
                        QString::fromUtf8("不能删除当前登录的账号!"));
                    return;
                }
                m_auth->deleteUser(username);
            });

        // 修改密码
        connect(sysPage, &SystemManagerPage::changePasswordRequested, this,
            [this](const QString &username, const QString &oldPassword,
                   const QString &newPassword) {
                m_auth->changePassword(username, oldPassword, newPassword);
            });

        // 用户列表刷新
        connect(m_auth, &AuthController::userListUpdated, this,
            [sysPage](const QList<QVariantMap> &users) {
                sysPage->refreshUserTable(users);
            });

        // 操作结果提示
        connect(m_auth, &AuthController::operationDone, this,
            &AppController::onUserOperationDone);
    }

    // ========================================================================
    // 5. FileManagerPage (文件管理 — 本地 + 远程)
    // ========================================================================
    auto *filePage = m_mainWin->findChild<FileManagerPage *>("tabFileManager");
    if (filePage) {
        // 保存文件夹选择 → 更新设备存储目录 (下载保存位置),
        // UDP 落盘线程的保存目录, 并让左侧「设备状态」显示磁盘容量
        connect(filePage, &FileManagerPage::saveDirChanged, this,
            [this](const QString &path) {
                m_device->setStorageDir(path);
                m_device->setUdpSaveDir(path);
                if (auto *dw = m_mainWin->findChild<DeviceWidgets *>("leftPanel"))
                    dw->showStorageInfo(path);
            });

        // UDP 落盘默认目录: 接收线程可能在用户选择目录之前就收到数据,
        // 这里先给写盘线程一个合法目录, 保证"收到即保存"
        m_device->setUdpSaveDir(FileManagerPage::defaultSaveDir());

        // 下载 → 设备→PC
        connect(filePage, &FileManagerPage::downloadRequested, this,
            [this](const QString &fileName) {
                m_device->downloadFile(fileName);
            });

        // 刷新远程文件列表
        connect(filePage, &FileManagerPage::refreshRemoteRequested, this,
            [this]() { m_device->listFiles(); });

        // 远程检索 (按时间+文件名过滤)
        connect(filePage, &FileManagerPage::remoteSearchRequested, this,
            [this](const QString &startTime, const QString &endTime,
                   const QString &nameFilter) {
                m_device->searchFiles(startTime, endTime, nameFilter);
            });

        // 文件列表回调 → 更新远程文件表
        connect(m_device, &DeviceController::fileListReady, this,
            [filePage](const QList<QVariantMap> &files) {
                filePage->setRemoteFileList(files);
                LogWidgets::instance()->log(LogWidgets::Info,
                    QString::fromUtf8("[文件] 远程文件 %1 个").arg(files.size()),
                    LogWidgets::Tcp);
            });

        // UDP 裸数据块已交给写盘线程 (仅元信息, 数据不经过 GUI 线程)
        connect(m_device, &DeviceController::rawFileReceived,
                filePage, &FileManagerPage::onUdpBlockEnqueued);

        // 结构化文件收尾 (完整/残缺) → 触发文件表刷新
        connect(m_device, &DeviceController::udpFileFinished,
                filePage, &FileManagerPage::onUdpFileFinished);

        // 写盘队列排空 → 停止采集后刷新文件表并恢复控件
        connect(m_device, &DeviceController::udpWriteDrained,
                filePage, &FileManagerPage::onUdpWriteDrained);

        // 写盘排空后: 归还包括两块 8 GiB 在内的接收缓冲, 再结束逐包诊断。
        // 只处理"本轮 STOP"的排空; 上一轮 STOP 留下的迟到信号可能在新一轮采集途中
        // 才满足条件, 必须丢弃, 否则会在采集途中 endRun/释放缓冲, 表现为曲线冻结。
        connect(m_device, &DeviceController::udpWriteDrained, this,
                [this]() {
                    if (!m_adcRunStopping)
                        return;
                    m_adcRunStopping = false;
                    m_device->releaseUdpBuffers();
                    m_device->endUdpDiagnostics();
                });

        // 逐包诊断每秒摘要 / 首个缺口告警
        connect(m_device, &DeviceController::udpDiagSummary, this,
            [](const QString &summary) {
                if (LogWidgets::instance())
                    LogWidgets::instance()->log(LogWidgets::Info, summary,
                                                LogWidgets::Udp);
            });
        connect(m_device, &DeviceController::udpDiagLog, this,
            [](const QString &msg, bool isError) {
                if (LogWidgets::instance())
                    LogWidgets::instance()->log(
                        isError ? LogWidgets::Error : LogWidgets::Info,
                        msg, LogWidgets::Udp);
            });

        // 启动时合成包自测结果 (解析/乱序/缺片/尾帧/flags)
        if (LogWidgets::instance()) {
            LogWidgets::instance()->log(
                m_device->udpDiagSelfTestOk() ? LogWidgets::Info
                                              : LogWidgets::Error,
                m_device->udpDiagSelfTestReport(), LogWidgets::Udp);
        }

        // 写盘线程统计/告警 (UDP SAVE ...) → 日志
        connect(m_device, &DeviceController::udpSaveLog, this,
            [](const QString &msg, bool isError) {
                if (LogWidgets::instance())
                    LogWidgets::instance()->log(
                        isError ? LogWidgets::Error : LogWidgets::Info,
                        msg, LogWidgets::Udp);
            });

        // UDP 接收进度 → 界面显示接收文件名 / 进度
        connect(m_device, &DeviceController::udpReceiveProgress,
                filePage, &FileManagerPage::onUdpReceiveProgress);
        // UDP 接收速率 (每秒统计一次) → 速率标签
        connect(m_device, &DeviceController::udpReceiveRate,
                filePage, &FileManagerPage::onUdpReceiveRate);

        // 传输进度 → 速率 + 进度条 + 日志 (节流: 最多每200ms刷新一次UI)
        connect(m_device, &DeviceController::transferProgress, this,
            [filePage](const QString &filename, int pct, double speedMbps,
               qint64 remainSec, qint64 transferred, qint64 total) {
                // ---- 时间节流: 避免每帧(1024次/GB)都刷QLabel ----
                static QElapsedTimer throttle;
                static int lastLoggedPct = -1;
                if (!throttle.isValid()) throttle.start();

                // 下载进度条按字节计量: 最大值 = min(文件大小, 1 GiB)
                // 文件小于 1 GiB 时按实际大小铺满; 超过 1 GiB 时封顶
                auto *bar = filePage->findChild<QProgressBar *>("progressBarDownload");
                if (bar) {
                    constexpr qint64 kProgressCap = 1024LL * 1024 * 1024;  // 1 GiB
                    const qint64 maxVal = total > 0
                        ? qMin<qint64>(total, kProgressCap)
                        : static_cast<qint64>(bar->maximum());
                    if (maxVal > 0 && bar->maximum() != maxVal)
                        bar->setRange(0, static_cast<int>(maxVal));
                    bar->setValue(static_cast<int>(
                        qMin<qint64>(transferred, maxVal)));
                }

                // 文件名与进度条同列显示 (进度条右侧)
                auto *nameLbl = filePage->findChild<QLabel *>("labelFileName");
                if (nameLbl && nameLbl->text() != filename)
                    nameLbl->setText(filename);

                bool tick = throttle.elapsed() >= 200;  // 200ms刷一次

                // 速率标签: 200ms 或 最后10% (保证尾部不跳帧)
                if (tick || pct >= 90) {
                    auto *lbl = filePage->findChild<QLabel *>("labelSpeed");
                    if (lbl) lbl->setText(QString::fromUtf8("速率: %1 MB/s  剩余: %2s")
                        .arg(speedMbps, 0, 'f', 1).arg(remainSec));
                }

                // 日志: 每个百分点只记一次 (pct从0到100每变一次记一条)
                if (tick && pct != lastLoggedPct) {
                    lastLoggedPct = pct;
                    LogWidgets::instance()->log(LogWidgets::Info,
                        QString::fromUtf8("[传输] %1: %2% 速率:%3MB/s 剩余:%4s")
                            .arg(filename).arg(pct)
                            .arg(speedMbps, 0, 'f', 1)
                            .arg(remainSec),
                        LogWidgets::Tcp);
                    throttle.restart();
                }

                // 传输完成
                if (pct >= 100) {
                    lastLoggedPct = -1;
                    throttle.invalidate();
                }
            });

        // 传输完成
        connect(m_device, &DeviceController::transferDone, this,
            [filePage](const QString &filename, bool success) {
                if (success) {
                    LogWidgets::instance()->log(LogWidgets::Info,
                        QString::fromUtf8("[传输] %1 完成").arg(filename),
                        LogWidgets::Tcp);
                } else {
                    LogWidgets::instance()->log(LogWidgets::Error,
                        QString::fromUtf8("[传输] %1 失败").arg(filename),
                        LogWidgets::Tcp);
                }
            });
    }

    // ========================================================================
    // 6. PlaybackPage (记录回读)
    // ========================================================================
    auto *playbackPage = m_mainWin->findChild<PlaybackPage *>("tabPlayback");
    if (playbackPage) {
        // 查询记录 → 按时间范围搜索设备文件
        connect(playbackPage, &PlaybackPage::queryRecordsRequested, this,
            [this](const QString &startTime, const QString &endTime) {
                m_device->searchFiles(startTime, endTime);
            });

        // 搜索结果 → 填充回读记录表
        connect(m_device, &DeviceController::fileListReady, this,
            [playbackPage](const QList<QVariantMap> &files) {
                QList<QVariantMap> records;
                for (const auto &f : files) {
                    QVariantMap rec;
                    rec["recordTime"] = f["modified"];
                    rec["duration"]   = QString::fromUtf8("—");
                    rec["dataSize"]   = f["size"];
                    records.append(rec);
                }
                playbackPage->onQueryResult(records);
            });

        // 开始回读
        connect(playbackPage, &PlaybackPage::startPlaybackRequested, this,
            [this](const QString &savePath, const QStringList &recordIds) {
                m_device->startPlaybackByFiles(recordIds, savePath);
            });

        // 停止回读
        connect(playbackPage, &PlaybackPage::stopPlaybackRequested, this,
            [this]() { m_device->stopPlayback(); });

        // 回读进度 → PlaybackPage + 日志
        connect(m_device, &DeviceController::playbackProgress, this,
            [playbackPage](const QString &status, int progressPct,
               qint64 doneBytes, qint64 totalBytes) {
                playbackPage->onPlaybackProgress(status, progressPct,
                                                 doneBytes, totalBytes);
                LogWidgets::instance()->log(LogWidgets::Info,
                    QString::fromUtf8("[回读] %1 %2% (%3/%4)")
                        .arg(status).arg(progressPct)
                        .arg(doneBytes).arg(totalBytes),
                    LogWidgets::Tcp);
            });

        // 回读完成
        connect(m_device, &DeviceController::playbackCompleted, this,
            [](bool success, const QString &summary) {
                if (success)
                    LogWidgets::instance()->log(LogWidgets::Info,
                        QString::fromUtf8("[回读] 完成 — %1").arg(summary),
                        LogWidgets::Tcp);
                else
                    LogWidgets::instance()->log(LogWidgets::Error,
                        QString::fromUtf8("[回读] 失败 — %1").arg(summary),
                        LogWidgets::Tcp);
            });
    }

    // ========================================================================
    // 7. 通用错误处理 — DeviceController → LogWidgets + MessageBox
    // ========================================================================
    connect(m_device, &DeviceController::errorOccurred, this,
        [this](int code, const QString &message) {
            Q_UNUSED(code)
            LogWidgets::instance()->log(LogWidgets::Error,
                QString::fromUtf8("[错误] %1").arg(message), LogWidgets::Tcp);
            // 关键错误弹窗 (连接失败 / 传输失败)
            if (message.contains(QString::fromUtf8("连接"))
                || message.contains(QString::fromUtf8("传输"))
                || message.contains(QString::fromUtf8("失败"))) {
                QMessageBox::warning(m_mainWin,
                    QString::fromUtf8("操作失败"), message);
            }
        });

    // ========================================================================
    // 8. 设备日志 (经 TCP 通道来自设备的日志)
    // ========================================================================
    connect(m_device, &DeviceController::logMessage, this,
        [](const QString &msg) {
            if (LogWidgets::instance())
                LogWidgets::instance()->log(LogWidgets::Info, msg,
                                            LogWidgets::Tcp);
        });

    // ========================================================================
    // 8b. 命令通道日志 (命令/应答经 TCP)
    // ========================================================================
    connect(m_device, &DeviceController::commandLogMessage, this,
        [](const QString &msg) {
            if (LogWidgets::instance())
                LogWidgets::instance()->log(LogWidgets::Info, msg,
                                            LogWidgets::Tcp);
        });

    // ========================================================================
    // 9. 设备事件 (告警/状态变化)
    // ========================================================================
    connect(m_device, &DeviceController::deviceEvent, this,
        [](const QString &eventType, const QString &data) {
            LogWidgets::instance()->log(LogWidgets::Warning,
                QString::fromUtf8("[事件] %1: %2").arg(eventType, data),
                LogWidgets::Tcp);
        });
}

// ========================================================================
// 用户管理操作反馈
// ========================================================================

void AppController::onUserOperationDone(bool success, const QString &message)
{
    if (success) {
        LogWidgets::instance()->info(message);
    } else {
        LogWidgets::instance()->error(message);
        QMessageBox::warning(m_mainWin,
            QString::fromUtf8("用户管理"), message);
    }
}
