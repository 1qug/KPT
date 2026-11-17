#pragma once

#include <QWidget>
#include "ui_SelfTestPage.h"

class SelfTestPage : public QWidget
{
    Q_OBJECT

public:
    SelfTestPage(QWidget *parent = nullptr);
    ~SelfTestPage();

signals:
    void selfTestRequested();

public slots:
    void appendTestResult(const QString &text);

private slots:
    void on_btnSelfTest_clicked();

private:
    Ui::SelfTestPageClass ui;
};
