#pragma once

#include <QWidget>
#include "ui_PlaybackPage.h"
#include <QStandardItemModel>

class PlaybackPage : public QWidget
{
    Q_OBJECT

public:
    PlaybackPage(QWidget *parent = nullptr);
    ~PlaybackPage();

signals:
    void queryRecordsRequested(const QString &startTime,
                               const QString &endTime);
    void startPlaybackRequested(const QString &savePath,
                                const QStringList &recordIds);
    void stopPlaybackRequested();

public slots:
    void onQueryResult(const QList<QVariantMap> &records);
    void onPlaybackProgress(const QString &filename, int pct,
                            qint64 doneBytes, qint64 totalBytes);

private slots:
    void on_btnQueryRecords_clicked();
    void on_btnStartPlayback_clicked();
    void on_btnStopPlayback_clicked();
    void on_btnBrowse_clicked();

private:
    void initRecordsTable();

    Ui::PlaybackPageClass ui;
    QStandardItemModel *m_recordModel = nullptr;
};
