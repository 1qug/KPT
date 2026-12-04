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

    /// @brief ADC 采集默认保存目录 (写盘线程在装配时即使用该目录)
    static QString defaultSaveDir();

signals:
    void saveDirChanged(const QString &path);
    void downloadRequested(const QString &fileName);
    void deleteRequested(const QString &fileName);
    void refreshRemoteRequested();
    void remoteSearchRequested(const QString &startTime,
                               const QString &endTime,
                               const QString &nameFilter);

public slots:
    /// @brief ADC 开始采集: 固定保存到 D 盘并进入连续保存模式
    ///        接收期间暂停本地文件表刷新, 避免目录扫描拖慢落盘
    void startAcquisition();
    /// @brief ADC 停止采集: 冲刷残余数据, 写队列排空后刷新一次本地文件表
    void finishAcquisition();

    /// @brief 裸数据块已交给写盘线程 (仅界面提示, 不含数据本身)
    void onUdpBlockEnqueued(const QString &fileName, qint64 bytes);
    /// @brief 结构化文件收尾 (complete=false 表示已标记为 .incomplete)
    void onUdpFileFinished(const QString &fileName, bool complete);
    /// @brief 写盘队列已排空: 停止采集后刷新一次本地文件表并恢复控件
    void onUdpWriteDrained();
    void setRemoteFileList(const QList<QVariantMap> &files);

    /// @brief UDP 接收进度 (totalBytes < 0 表示总大小未知)
    void onUdpReceiveProgress(const QString &fileName, qint64 received,
                              qint64 totalBytes);
    /// @brief UDP 接收速率 (每 1 秒上报一次, 单位 B/s)
    void onUdpReceiveRate(qint64 bytesPerSec);

private slots:
    /// @brief 停止采集后等待落盘的兜底超时 (队列迟迟不排空时恢复界面)
    void onWriteDrainTimeout();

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

    /// @brief 采集期间禁用会阻塞 GUI 线程的文件对话框/刷新/检索控件
    void setAcquisitionUiEnabled(bool enabled);

    Ui::FileManagerPageClass ui;
    QStandardItemModel *m_remoteModel = nullptr;
    QStandardItemModel *m_localModel = nullptr;
    QString m_saveDir;   ///< 用户选择的保存文件夹 (空=未选择)

    // 写盘在 DeviceController 的独立线程中完成; 这里只做界面提示与刷新。
    QTimer        *m_refreshTimer = nullptr;   ///< 合并本地文件表刷新
    QTimer        *m_drainTimer   = nullptr;   ///< 停止采集后等待写队列排空 (10s 兜底)

    QElapsedTimer  m_recvUiTimer;   ///< 接收完成界面更新节流
    bool           m_receiveRateActive = false;  ///< 当前速率标签是否显示接收速率

    // 速率显示平滑: 最近 3 秒样本取平均, 消除 1 秒瞬时值的剧烈跳动,
    // 读数风格与资源管理器复制对话框的传输速率一致
    static constexpr int kRateSmoothSamples = 3;
    QQueue<qint64> m_rateSamples;   ///< 最近的每秒速率样本 (B/s)

    // ADC 采集期间的保存控制
    bool m_acquisitionActive      = false;  ///< 采集中: 暂停本地文件表刷新
    bool m_refreshAfterAcquisition= false;  ///< 停止后待写队列排空再刷新一次
};
