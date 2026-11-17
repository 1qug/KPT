#include "ui_business/AppController.h"

#include <QApplication>
#include <QFile>

int main(int argc, char *argv[])
{
    QApplication a(argc, argv);

    // 加载全局工业风格样式表
    QFile styleFile(":/style.qss");
    if (styleFile.open(QIODevice::ReadOnly | QIODevice::Text)) {
        a.setStyleSheet(styleFile.readAll());
        styleFile.close();
    }

    // 由 AppController 统一管理:
    //   1. 初始化认证 (SQLite)
    //   2. 预创建主窗口 (隐藏)
    //   3. 显示登录页
    //   4. 登录成功后连接全部 UI ↔ Core 信号槽
    AppController controller;
    controller.start();

    return QApplication::exec();
}
