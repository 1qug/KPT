#pragma once

#include <QWidget>
#include "ui_LoginPage.h"

class LoginPage : public QWidget
{
    Q_OBJECT

public:
    explicit LoginPage(QWidget *parent = nullptr);
    ~LoginPage();

    QString loggedInUser() const { return m_loggedInUser; }

public slots:
    void onLoginResult(bool success, const QString &message);

signals:
    void loginRequested(const QString &username, const QString &password);
    void loginSuccess();

private slots:
    void on_btnLogin_clicked();
    void on_btnExit_clicked();

private:
    Ui::LoginPageClass ui;
    QString m_loggedInUser;
};
