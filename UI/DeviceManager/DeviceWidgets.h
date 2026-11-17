#pragma once

#include <QWidget>
#include "ui_DeviceWidgets.h"

class QTimer;

class DeviceWidgets : public QWidget
{
    Q_OBJECT

public:
    DeviceWidgets(QWidget *parent = nullptr);
    ~DeviceWidgets();

    /// @brief 当前界面配置的 UDP 接收端口
    int udpPort() const;

    /// @brief 当前界面配置的设备 IP
    QString deviceIp() const;

    /// @brief 启动时加载设备连接配置 (IP/MAC/TCP/UDP 端口)
    ///        config/config.ini 不存在时按当前界面默认值新建, 存在时回填界面
    void loadConfig();

    /// @brief 按指定文件夹所在磁盘刷新设备状态的容量显示
    ///        总容量/剩余容量/使用率均取自该文件夹所在卷
    void showStorageInfo(const QString &path);

signals:
    void connectRequested(const QString &ip, int port);
    void disconnectRequested();
    void udpPortChanged(int port);

public slots:
    void onConnectionStateChanged(bool connected);
    void onCapacityUpdated(double totalGb, double freeGb, int usagePct);
    void onNetworkConfigReceived(bool isQuery, const QString &field, const QString &value);

private slots:
    void on_btnConnectPanel_clicked();
    void on_btnDisconnectPanel_clicked();
    void on_spinBoxUdpPort_valueChanged(int value);

private:
    void updateConnectionStatus();
    static QString configFilePath();   ///< exe 目录下 config/config.ini 完整路径
    void saveConfig();                 ///< 将当前界面配置写入 config/config.ini

    Ui::DeviceWidgetsClass ui;
    QTimer *m_udpPortDebounce = nullptr;  ///< UDP 端口输入防抖
};
