#pragma once

#include <QWidget>
#include "ui_LogManagerPage.h"

class QTimer;

class LogManagerPage : public QWidget
{
    Q_OBJECT

public:
    explicit LogManagerPage(QWidget *parent = nullptr);
    ~LogManagerPage();

private slots:
    void on_btnClearLog_clicked();
    void on_btnExportLog_clicked();

private:
    void refreshLogDisplay();

    Ui::LogManagerPageClass ui;
    QTimer *m_refreshTimer = nullptr;
    /// @brief 上次刷新时已展示到的累计日志序号（见 LogWidgets::totalWritten）
    quint64 m_displayedSequence = 0;
};
