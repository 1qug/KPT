#include "LogManagerPage.h"
#include "UI/LogManager/LogWidgets.h"

#include <QMessageBox>
#include <QFileDialog>
#include <QFile>
#include <QTextStream>
#include <QDateTime>
#include <QTimer>

LogManagerPage::LogManagerPage(QWidget *parent)
    : QWidget(parent)
{
    ui.setupUi(this);
    LogWidgets::installLogContextMenu(ui.textEditLog);
    refreshLogDisplay();

    // 定时刷新，实时展示 LogWidgets(本地) 与设备(TCP) 的日志
    m_refreshTimer = new QTimer(this);
    m_refreshTimer->setInterval(500);
    connect(m_refreshTimer, &QTimer::timeout, this, &LogManagerPage::refreshLogDisplay);
    m_refreshTimer->start();
}

LogManagerPage::~LogManagerPage()
{
}

void LogManagerPage::refreshLogDisplay()
{
    if (!LogWidgets::instance())
        return;

    const QStringList entries = LogWidgets::instance()->entries();

    // 追加新条目；若日志被清空/截断则整体重建
    if (entries.size() < m_displayedCount) {
        ui.textEditLog->clear();
        m_displayedCount = 0;
    }
    for (int i = m_displayedCount; i < entries.size(); ++i) {
        ui.textEditLog->append(entries.at(i));
    }
    m_displayedCount = entries.size();
}

void LogManagerPage::on_btnClearLog_clicked()
{
    QMessageBox::StandardButton reply = QMessageBox::question(
        this, QString::fromUtf8("确认清空"),
        QString::fromUtf8("确定要清空所有日志吗？\n此操作不可撤销！"),
        QMessageBox::Yes | QMessageBox::No, QMessageBox::No);

    if (reply != QMessageBox::Yes)
        return;

    if (LogWidgets::instance()) {
        LogWidgets::instance()->clear();
        LogWidgets::instance()->info(QString::fromUtf8("日志已清空"));
    }
    refreshLogDisplay();
}

void LogManagerPage::on_btnExportLog_clicked()
{
    QString defaultName = QString("KPT_log_%1.txt")
        .arg(QDateTime::currentDateTime().toString("yyyyMMdd_HHmmss"));
    QString filePath = QFileDialog::getSaveFileName(
        this, QString::fromUtf8("导出日志"), defaultName,
        QString::fromUtf8("文本文件 (*.txt);;所有文件 (*)"));

    if (filePath.isEmpty())
        return;

    QFile file(filePath);
    if (!file.open(QIODevice::WriteOnly | QIODevice::Text)) {
        QMessageBox::warning(this, QString::fromUtf8("导出失败"),
            QString::fromUtf8("无法写入文件:\n%1").arg(file.errorString()));
        return;
    }

    QTextStream stream(&file);
    if (LogWidgets::instance()) {
        const QStringList entries = LogWidgets::instance()->entries();
        for (const QString &entry : entries) {
            stream << entry << "\n";
        }
    }
    file.close();

    if (LogWidgets::instance())
        LogWidgets::instance()->info(QString::fromUtf8("日志已导出: %1").arg(filePath));
}
