#include "mainwindow.h"
#include "ui_mainwindow.h"

#include "UI/LogManager/LogWidgets.h"

#include <QMessageBox>

MainWindow::MainWindow(QWidget *parent)
    : QMainWindow(parent)
    , ui(new Ui::MainWindow)
{
    ui->setupUi(this);
    resize(1300, 850);
    setWindowIcon(QIcon(":/new/img/ico.png"));

    LogWidgets::setInstance(ui->dockWidgetContents);

    // 网络客户端由 DeviceWidgets（左侧面板）负责创建和管理
    // 千兆网口（控制命令 + 数据通道）：ui->leftPanel 中的 m_client
}

MainWindow::~MainWindow()
{
    delete ui;
}

void MainWindow::on_actionAbout_triggered()
{
    QMessageBox::about(this, "关于 KPT",
        "<h3>KPT 上位机软件</h3>"
        "<p>版本: 1.0.0  使用环境: Windows</p>"
        "<p>功能: DDC参数设置 / 波形上注 / 记录回读 / "
        "数据访问 / 文件管理 / 自检与状态上报</p>"
        "<p>通过千兆网口与下位机通信</p>");
}
