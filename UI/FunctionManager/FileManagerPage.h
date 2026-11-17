#pragma once

#include <QWidget>
#include "ui_FileManagerPage.h"
#include <QStandardItemModel>
#include <QDir>
#include <QMap>
#include <QQueue>
#include <QElapsedTimer>

class QTimer;

class FileManagerPage : public QWidget
{
    Q_OBJECT

public:
    FileManagerPage(QWidget *parent = nullptr);
    ~FileManagerPage();

signals:
    void saveDirChanged(const QString &path);
    void downloadRequested(const QString &fileName);
    void deleteRequested(const QString &fileName);
    void refreshRemoteRequested();
    void remoteSearchRequested(const QString &startTime,
                               const QString &endTime,
                               const QString &nameFilter);

public slots:
    void onRawDataReceived(const QString &fileName, const QByteArray &data);
    void setRemoteFileList(const QList<QVariantMap> &files);

    /// @brief UDP 接收进度 (totalBytes < 0 表示总大小未知)
    void onUdpReceiveProgress(const QString &fileName, qint64 received,
                              qint64 totalBytes);
    /// @brief UDP 接收速率 (每 1 秒统计, 单位 B/s)
    void onUdpReceiveRate(qint64 bytesPerSec);

private slots:
    void processPendingSaves();

    void on_btnLocalSearch_clicked();
    void on_btnRefreshAll_clicked();
    void on_btnRemoteSearch_clicked();
    void on_btnRefreshRemote_clicked();
    void on_btnChooseSaveDir_clicked();
    void on_btnDownload_clicked();
    void on_btnDelete_clicked();
    void on_btnRename_clicked();
    void on_btnFormat_clicked();

private:
    void initRemoteTableModel();
    void initLocalTableModel();
    void refreshLocalFileList();
    void refreshRemoteFileList();
    void setSaveDir(const QString &path);
    bool ensureSaveDirSelected();
    QDir dataDir() const;
    QStringList getSelectedRemoteFiles() const;
    QStringList getSelectedLocalFiles() const;
    QString formatFileSize(qint64 bytes) const;
    QString resolveFileType(const QString &suffix) const;
    QString saveReceivedFile(const QString &fileName, const QByteArray &data);

    Ui::FileManagerPageClass ui;
    QStandardItemModel *m_remoteModel = nullptr;
    QStandardItemModel *m_localModel = nullptr;
    QString m_saveDir;   ///< 用户选择的保存文件夹 (空=未选择)

    // 接收落盘队列: 高速接收时分批保存, 避免阻塞界面
    struct PendingFile {
        QString    fileName;
        QByteArray data;
    };
    QQueue<PendingFile> m_pendingFiles;
    QTimer *m_saveTimer    = nullptr;   ///< 0ms 定时器, 每次处理少量文件
    QTimer *m_refreshTimer = nullptr;   ///< 合并本地文件表刷新

    // 接收日志限流 (每秒最多汇总一次, 避免刷爆日志控件)
    int            m_savedFileCount = 0;
    qint64         m_savedBytes     = 0;
    QElapsedTimer  m_saveLogTimer;
    QElapsedTimer  m_recvUiTimer;   ///< 接收完成界面更新节流
    bool           m_receiveRateActive = false;  ///< 当前速率标签是否显示接收速率
};
