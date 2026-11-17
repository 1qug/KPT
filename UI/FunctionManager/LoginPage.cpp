#include "LoginPage.h"

#include <QApplication>
#include <QMessageBox>
#include <QTimer>

LoginPage::LoginPage(QWidget *parent)
    : QWidget(parent)
{
    ui.setupUi(this);
    setWindowFlags(windowFlags() & ~Qt::WindowContextHelpButtonHint);

    QTimer::singleShot(0, ui.lineEditUsername, [this]() {
        ui.lineEditUsername->setFocus();
    });

    connect(ui.lineEditPassword, &QLineEdit::returnPressed, this, &LoginPage::on_btnLogin_clicked);
    connect(ui.lineEditUsername, &QLineEdit::returnPressed, ui.lineEditPassword, [this]() {
        ui.lineEditPassword->setFocus();
    });
}

LoginPage::~LoginPage() {}

void LoginPage::on_btnLogin_clicked()
{
    QString username = ui.lineEditUsername->text().trimmed();
    QString password = ui.lineEditPassword->text();

    if (username.isEmpty()) {
        ui.labelMessage->setText(QString::fromUtf8("请输入用户名"));
        ui.lineEditUsername->setFocus();
        return;
    }
    if (password.isEmpty()) {
        ui.labelMessage->setText(QString::fromUtf8("请输入密码"));
        ui.lineEditPassword->setFocus();
        return;
    }

    m_loggedInUser = username;
    emit loginRequested(username, password);

    // 登录结果由 AppController → AuthController 异步处理
    // 成功后调用 onLoginResult(true, "") → emit loginSuccess()
}

void LoginPage::onLoginResult(bool success, const QString &message)
{
    if (success) {
        emit loginSuccess();
    } else {
        ui.labelMessage->setText(message);
        ui.lineEditPassword->selectAll();
        ui.lineEditPassword->setFocus();
        m_loggedInUser.clear();
    }
}

void LoginPage::on_btnExit_clicked()
{
    QApplication::quit();
}
