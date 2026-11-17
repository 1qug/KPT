#include "DeviceWidgets.h"
#include "UI/LogManager/LogWidgets.h"

#include <QMessageBox>
#include <QHostAddress>
#include <QTimer>
#include <QPushButton>
#include <QSettings>
#include <QCoreApplication>
#include <QDir>
#include <QFile>
#include <QStorageInfo>

DeviceWidgets::DeviceWidgets(QWidget *parent)
    : QWidget(parent)
{
    ui.setupUi(this);

    // UDP 端口输入防抖: 连续输入仅最后一次生效, 避免中间值反复重绑
    m_udpPortDebounce = new QTimer(this);
    m_udpPortDebounce->setSingleShot(true);
    m_udpPortDebounce->setInterval(400);
    connect(m_udpPortDebounce, &QTimer::timeout, this, [this]() {
        emit udpPortChanged(ui.spinBoxUdpPort->value());
    });

}

DeviceWidgets::~DeviceWidgets()
{
    // 程序退出时保存当前界面上的 IP / MAC / TCP 端口 / UDP 端口
    saveConfig();
}

int DeviceWidgets::udpPort() const
{
    return ui.spinBoxUdpPort->value();
}

QString DeviceWidgets::deviceIp() const
{
    return ui.lineEditIP->text().trimmed();
}

QString DeviceWidgets::configFilePath()
{
    return QCoreApplication::applicationDirPath() + "/config/config.ini";
}

void DeviceWidgets::loadConfig()
{
    // 确保 config 目录存在 (已存在时自动跳过)
    QDir().mkpath(QCoreApplication::applicationDirPath() + "/config");

    // 首次启动: 配置文件不存在 → 用当前界面默认值新建一份 config.ini
    if (!QFile::exists(configFilePath())) {
        saveConfig();
        return;
    }

    QSettings settings(configFilePath(), QSettings::IniFormat);

    // 逐项读取, 缺失项保留界面默认值
    const QString ip = settings.value("Device/IP").toString();
    const QString mac = settings.value("Device/MAC").toString();
    const int tcpPort = settings.value("Device/TCPPort").toInt();
    const int udpPort = settings.value("Device/UDPPort").toInt();

    if (!ip.trimmed().isEmpty())
        ui.lineEditIP->setText(ip.trimmed());
    if (!mac.trimmed().isEmpty())
        ui.lineEditMAC->setText(mac.trimmed());
    if (tcpPort >= 1 && tcpPort <= 65535)
        ui.spinBoxPort->setValue(tcpPort);
    if (udpPort >= 1 && udpPort <= 65535)
        ui.spinBoxUdpPort->setValue(udpPort);
}

void DeviceWidgets::saveConfig()
{
    // 确保 config 目录存在 (已存在时自动跳过)
    QDir().mkpath(QCoreApplication::applicationDirPath() + "/config");

    QSettings settings(configFilePath(), QSettings::IniFormat);
    settings.setValue("Device/IP", ui.lineEditIP->text().trimmed());
    settings.setValue("Device/MAC", ui.lineEditMAC->text().trimmed());
    settings.setValue("Device/TCPPort", ui.spinBoxPort->value());
    settings.setValue("Device/UDPPort", ui.spinBoxUdpPort->value());
    settings.sync();   // 立即落盘, 避免退出流程中未刷新
}

void DeviceWidgets::on_spinBoxUdpPort_valueChanged(int /*value*/)
{
    // 防抖: 输入过程中只重置定时器, 稳定 400ms 后才真正触发重绑
    m_udpPortDebounce->start();
}

void DeviceWidgets::on_btnConnectPanel_clicked()
{
    QString ip = ui.lineEditIP->text().trimmed();
    int port = ui.spinBoxPort->value();

    if (ip.isEmpty()) {
        QMessageBox::warning(this, "输入错误", "请输入设备IP地址");
        return;
    }

    QHostAddress addr(ip);
    if (addr.isNull()) {
        QMessageBox::warning(this, "输入错误", QString("无效的IP地址: %1").arg(ip));
        return;
    }

    emit connectRequested(ip, port);
}

void DeviceWidgets::on_btnDisconnectPanel_clicked()
{
    emit disconnectRequested();
}

void DeviceWidgets::onConnectionStateChanged(bool connected)
{
    if (connected) {
        ui.indicatorConnection->setStyleSheet(
            "border-radius: 9px; background-color: #22c55e;");
        ui.labelConnectionStatus->setText(QString::fromUtf8("已连接"));
        ui.labelConnectionStatus->setStyleSheet(
            "color: #22c55e; font-size: 14px; font-weight: bold;");
        ui.btnConnectPanel->setEnabled(false);
        ui.btnDisconnectPanel->setEnabled(true);
        ui.lineEditIP->setEnabled(false);
        ui.lineEditMAC->setEnabled(false);
        ui.spinBoxPort->setEnabled(false);
    } else {
        ui.indicatorConnection->setStyleSheet(
            "border-radius: 9px; background-color: #555;");
        ui.labelConnectionStatus->setText(QString::fromUtf8("未连接"));
        ui.labelConnectionStatus->setStyleSheet(
            "color: #9a9a9a; font-size: 14px; font-weight: bold;");
        ui.btnConnectPanel->setEnabled(true);
        ui.btnDisconnectPanel->setEnabled(false);
        ui.lineEditIP->setEnabled(true);
        ui.lineEditMAC->setEnabled(true);
        ui.spinBoxPort->setEnabled(true);
    }
}

void DeviceWidgets::onNetworkConfigReceived(bool isQuery, const QString &field, const QString &value)
{
    if (isQuery) {
        // 查询结果 (Current ...) → 回填对应输入框
        if (field == "ip") {
            ui.lineEditIP->setText(value);
        } else if (field == "port") {
            bool ok = false;
            int p = value.toInt(&ok);
            if (ok && p >= 1 && p <= 65535)
                ui.spinBoxPort->setValue(p);
        } else if (field == "mac") {
            ui.lineEditMAC->setText(value);
        }
    } else {
        // 下发成功回执 (New ...) → 记录到 TCP 日志
        if (LogWidgets::instance()) {
            LogWidgets::instance()->log(LogWidgets::Info,
                QString::fromUtf8("[配置] %1 已下发成功").arg(field.toUpper()),
                LogWidgets::Tcp);
        }
    }
}

void DeviceWidgets::onCapacityUpdated(double totalGb, double freeGb, int usagePct)
{
    ui.labelTotalCapacity->setText(
        QString::fromUtf8("总容量: %1 GB").arg(totalGb, 0, 'f', 1));

    ui.labelRemainCapacity->setText(
        QString::fromUtf8("剩余容量: %1 GB").arg(freeGb, 0, 'f', 1));

    ui.progressBarCapacity->setValue(usagePct);
    // usagePct: 0→绿色, ≥80→橙色, ≥95→红色
    QString barColor = (usagePct >= 95) ? "#f87171"     // 红
                     : (usagePct >= 80) ? "#fbbf24"     // 橙
                     :                    "#22c55e";    // 绿
    ui.progressBarCapacity->setStyleSheet(
        QString("QProgressBar::chunk { background-color: %1; }").arg(barColor));
}

void DeviceWidgets::showStorageInfo(const QString &path)
{
    QStorageInfo storage(path);
    storage.refresh();

    // 路径无效 / 未就绪 (如网络盘掉线) → 恢复占位显示
    if (path.isEmpty() || !storage.isValid() || !storage.isReady()
        || storage.bytesTotal() <= 0) {
        ui.labelTotalCapacity->setText(QString::fromUtf8("总容量: --"));
        ui.labelRemainCapacity->setText(QString::fromUtf8("剩余容量: --"));
        ui.progressBarCapacity->setValue(0);
        return;
    }

    constexpr double kBytesPerGb = 1024.0 * 1024.0 * 1024.0;
    const double totalGb = storage.bytesTotal() / kBytesPerGb;
    const double freeGb  = storage.bytesAvailable() / kBytesPerGb;
    const int usagePct = qBound(0, static_cast<int>(
        qRound((totalGb - freeGb) * 100.0 / totalGb)), 100);

    onCapacityUpdated(totalGb, freeGb, usagePct);
}

void DeviceWidgets::updateConnectionStatus()
{
}
