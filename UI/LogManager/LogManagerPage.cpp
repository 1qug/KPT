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
    ui.textEditLog->setReadOnly(true);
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
    LogWidgets* logger = LogWidgets::instance();
    if (!logger)
        return;

    const QStringList entries = logger->entries();
    const quint64 total = logger->totalWritten();

    // 日志被清空（累计计数归零）时整体重建
    if (total < m_displayedSequence) {
        ui.textEditLog->clear();
        m_displayedSequence = 0;
    }

    const quint64 pending = total - m_displayedSequence;
    if (pending == 0)
        return;

    if (pending > quint64(entries.size())) {
        // 新增日志已超出缓冲区容量，无法逐条补齐，按当前缓冲区整体重建
        ui.textEditLog->clear();
        for (const QString& entry : entries)
            LogWidgets::appendAndFollow(ui.textEditLog, entry,
                                        LogWidgets::MAX_ENTRIES);
    } else {
        // 缓冲区未满：只需追加本次新增的日志
        for (int i = entries.size() - int(pending); i < entries.size(); ++i)
            LogWidgets::appendAndFollow(ui.textEditLog, entries.at(i),
                                        LogWidgets::MAX_ENTRIES);
    }
    m_displayedSequence = total;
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
