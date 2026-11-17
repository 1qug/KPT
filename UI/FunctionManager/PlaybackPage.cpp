#include "PlaybackPage.h"
#include "UI/LogManager/LogWidgets.h"

#include <QMessageBox>
#include <QFileDialog>
#include <QDateTime>
#include <QHeaderView>

PlaybackPage::PlaybackPage(QWidget *parent)
    : QWidget(parent)
{
    ui.setupUi(this);

    initRecordsTable();

    QDateTime now = QDateTime::currentDateTime();
    ui.dateTimeStart->setDateTime(now.addDays(-1));
    ui.dateTimeEnd->setDateTime(now);
}

PlaybackPage::~PlaybackPage()
{
}

void PlaybackPage::initRecordsTable()
{
    m_recordModel = new QStandardItemModel(this);
    m_recordModel->setHorizontalHeaderLabels({
        QString::fromUtf8("记录时间"),
        QString::fromUtf8("时长"),
        QString::fromUtf8("数据量")
    });
    ui.tableViewRecords->setModel(m_recordModel);
    ui.tableViewRecords->horizontalHeader()->setStretchLastSection(true);
    ui.tableViewRecords->setSelectionBehavior(QAbstractItemView::SelectRows);
    ui.tableViewRecords->setSelectionMode(QAbstractItemView::ExtendedSelection);
    ui.tableViewRecords->setEditTriggers(QAbstractItemView::NoEditTriggers);
    ui.tableViewRecords->verticalHeader()->setVisible(false);
    ui.tableViewRecords->setColumnWidth(0, 200);
    ui.tableViewRecords->setColumnWidth(1, 100);
    ui.tableViewRecords->setColumnWidth(2, 100);
}

void PlaybackPage::on_btnQueryRecords_clicked()
{
    QString startTime = ui.dateTimeStart->dateTime().toString("yyyy-MM-dd HH:mm:ss");
    QString endTime = ui.dateTimeEnd->dateTime().toString("yyyy-MM-dd HH:mm:ss");

    m_recordModel->removeRows(0, m_recordModel->rowCount());

    if (LogWidgets::instance())
        LogWidgets::instance()->info(QString::fromUtf8("查询记录: %1 ~ %2").arg(startTime, endTime));

    emit queryRecordsRequested(startTime, endTime);
}

void PlaybackPage::onQueryResult(const QList<QVariantMap> &records)
{
    m_recordModel->removeRows(0, m_recordModel->rowCount());

    for (const auto &rec : records) {
        QList<QStandardItem *> row;
        row.append(new QStandardItem(rec.value("recordTime").toString()));
        row.append(new QStandardItem(rec.value("duration").toString()));
        row.append(new QStandardItem(rec.value("dataSize").toString()));
        m_recordModel->appendRow(row);
    }

    if (LogWidgets::instance())
        LogWidgets::instance()->info(QString::fromUtf8("查询到 %1 条记录").arg(records.size()));
}

void PlaybackPage::on_btnStartPlayback_clicked()
{
    QString savePath = ui.lineEditSavePath->text().trimmed();
    if (savePath.isEmpty()) {
        QMessageBox::warning(this, QString::fromUtf8("未选择路径"),
            QString::fromUtf8("请先选择保存目录"));
        return;
    }

    QStringList selected;
    QModelIndexList selectedRows = ui.tableViewRecords->selectionModel()->selectedRows();
    if (selectedRows.isEmpty()) {
        QMessageBox::information(this, QString::fromUtf8("未选择记录"),
            QString::fromUtf8("请先在记录列表中勾选要回读的记录"));
        return;
    }

    for (const QModelIndex &index : selectedRows) {
        selected.append(m_recordModel->item(index.row(), 0)->text());
    }

    ui.btnStartPlayback->setEnabled(false);
    ui.btnStopPlayback->setEnabled(true);

    emit startPlaybackRequested(savePath, selected);

    if (LogWidgets::instance())
        LogWidgets::instance()->info(QString::fromUtf8("开始回读 %1 条记录").arg(selected.size()));
}

void PlaybackPage::on_btnStopPlayback_clicked()
{
    emit stopPlaybackRequested();
    ui.btnStartPlayback->setEnabled(true);
    ui.btnStopPlayback->setEnabled(false);
}

void PlaybackPage::on_btnBrowse_clicked()
{
    QString dir = QFileDialog::getExistingDirectory(this,
        QString::fromUtf8("选择保存目录"));
    if (!dir.isEmpty()) {
        ui.lineEditSavePath->setText(dir);
    }
}

void PlaybackPage::onPlaybackProgress(const QString &filename, int pct,
                                      qint64 doneBytes, qint64 totalBytes)
{
    ui.labelCurrentFile->setText(
        QString::fromUtf8("正在回读: %1").arg(filename));
    ui.labelPlaybackProgress->setText(
        QString::fromUtf8("已接收: %1 MB / %2 MB  速度: --")
            .arg(doneBytes / (1024.0 * 1024.0), 0, 'f', 1)
            .arg(totalBytes / (1024.0 * 1024.0), 0, 'f', 1));
    ui.progressBarPlayback->setValue(pct);
}
