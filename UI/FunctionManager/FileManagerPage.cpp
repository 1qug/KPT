#include "FileManagerPage.h"
#include "UI/LogManager/LogWidgets.h"

#include <QMessageBox>
#include <QFileDialog>
#include <QInputDialog>
#include <QDateTime>
#include <QHeaderView>
#include <QFile>
#include <QFileInfo>
#include <QDir>
#include <QApplication>
#include <QSplitter>
#include <QDesktopServices>
#include <QUrl>
#include <QTimer>

// 写盘在线程中完成 (DeviceController/UdpSaveWorker), 本页面只做界面提示与刷新。
QString FileManagerPage::defaultSaveDir()
{
    return QStringLiteral("D:/KPT_ADC_DATA");
}

FileManagerPage::FileManagerPage(QWidget *parent)
    : QWidget(parent)
{
    ui.setupUi(this);

    initRemoteTableModel();
    initLocalTableModel();
    refreshLocalFileList();

    // 上下分栏初始比例 1:1
    ui.splitterFilePanels->setStretchFactor(0, 1);
    ui.splitterFilePanels->setStretchFactor(1, 1);

    QDateTime now = QDateTime::currentDateTime();
    ui.dateTimeRemoteStart->setDateTime(now.addDays(-7));
    ui.dateTimeRemoteEnd->setDateTime(now);
    ui.dateTimeLocalStart->setDateTime(now.addDays(-7));
    ui.dateTimeLocalEnd->setDateTime(now);

    // 停止采集后等待写盘线程排空的兜底超时 (正常情况下由 udpWriteDrained 触发)
    m_drainTimer = new QTimer(this);
    m_drainTimer->setSingleShot(true);
    m_drainTimer->setInterval(10000);
    connect(m_drainTimer, &QTimer::timeout, this, &FileManagerPage::onWriteDrainTimeout);

    // 本地文件表刷新合并: 1 秒内多次收文件只刷新一次 (避免目录扫描/建表卡顿)
    m_refreshTimer = new QTimer(this);
    m_refreshTimer->setSingleShot(true);
    m_refreshTimer->setInterval(1000);
    connect(m_refreshTimer, &QTimer::timeout, this, &FileManagerPage::refreshLocalFileList);

    if (LogWidgets::instance())
        LogWidgets::instance()->info(QString::fromUtf8("请选择保存文件夹"));

	ui.groupBoxRemote->hide(); // 远程文件表暂时隐藏, 由业务层决定是否显示
}

FileManagerPage::~FileManagerPage()
{
    // 写盘线程由 DeviceController 持有并在其析构中排空, 这里无需处理
}

// ==================== 远程文件表 (上方) ====================

void FileManagerPage::initRemoteTableModel()
{
    m_remoteModel = new QStandardItemModel(this);
    m_remoteModel->setHorizontalHeaderLabels({
        QString::fromUtf8("文件名"),
        QString::fromUtf8("大小"),
        QString::fromUtf8("修改时间"),
        QString::fromUtf8("类型")
    });
    ui.tableViewRemote->setModel(m_remoteModel);
    ui.tableViewRemote->horizontalHeader()->setStretchLastSection(true);
    ui.tableViewRemote->setSelectionBehavior(QAbstractItemView::SelectRows);
    ui.tableViewRemote->setEditTriggers(QAbstractItemView::NoEditTriggers);
    ui.tableViewRemote->verticalHeader()->setVisible(false);
    ui.tableViewRemote->setColumnWidth(0, 220);
    ui.tableViewRemote->setColumnWidth(1, 80);
    ui.tableViewRemote->setColumnWidth(2, 150);
}

void FileManagerPage::refreshRemoteFileList()
{
    m_remoteModel->removeRows(0, m_remoteModel->rowCount());
    // 远程文件列表由业务层填充，此处为空壳
}

// ==================== 本地文件表 (下方) ====================

void FileManagerPage::initLocalTableModel()
{
    m_localModel = new QStandardItemModel(this);
    m_localModel->setHorizontalHeaderLabels({
        QString::fromUtf8("文件名"),
        QString::fromUtf8("大小"),
        QString::fromUtf8("修改时间"),
        QString::fromUtf8("类型")
    });
    ui.tableViewLocal->setModel(m_localModel);
    ui.tableViewLocal->horizontalHeader()->setStretchLastSection(true);
    ui.tableViewLocal->setSelectionBehavior(QAbstractItemView::SelectRows);
    ui.tableViewLocal->setEditTriggers(QAbstractItemView::NoEditTriggers);
    ui.tableViewLocal->verticalHeader()->setVisible(false);
    ui.tableViewLocal->setColumnWidth(0, 220);
    ui.tableViewLocal->setColumnWidth(1, 80);
    ui.tableViewLocal->setColumnWidth(2, 150);

    // 双击「文件名」列 → 用系统默认程序打开该文件
    connect(ui.tableViewLocal, &QTableView::doubleClicked, this,
        [this](const QModelIndex &index) {
            if (!index.isValid() || index.column() != 0)
                return;

            QStandardItem *item = m_localModel->item(index.row(), 0);
            if (!item)
                return;

            const QString path = dataDir().absoluteFilePath(item->text());
            if (!QFileInfo::exists(path)) {
                QMessageBox::warning(this, QString::fromUtf8("文件不存在"),
                    QString::fromUtf8("文件不存在:\n%1").arg(path));
                return;
            }

            if (!QDesktopServices::openUrl(QUrl::fromLocalFile(path))) {
                QMessageBox::warning(this, QString::fromUtf8("打开失败"),
                    QString::fromUtf8("无法打开文件:\n%1").arg(path));
            }
        });
}

void FileManagerPage::refreshLocalFileList()
{
    m_localModel->removeRows(0, m_localModel->rowCount());
    if (m_saveDir.isEmpty())
        return;

    QFileInfoList fileList = dataDir().entryInfoList(
        QDir::Files | QDir::NoDotAndDotDot, QDir::Time | QDir::Reversed);

    for (const QFileInfo &fi : fileList) {
        // 正在接收中的会话文件 (.part) 不列入文件表, 收尾后才会以正常文件名出现
        if (fi.fileName().endsWith(QStringLiteral(".part")))
            continue;

        QList<QStandardItem *> row;
        row.append(new QStandardItem(fi.fileName()));
        row.append(new QStandardItem(formatFileSize(fi.size())));
        row.append(new QStandardItem(fi.lastModified().toString("yyyy-MM-dd HH:mm:ss")));
        row.append(new QStandardItem(resolveFileType(fi.suffix().toLower())));

        m_localModel->appendRow(row);
    }
}

// ==================== 数据接收（由 App 层调用） ====================

void FileManagerPage::setRemoteFileList(const QList<QVariantMap> &files)
{
    m_remoteModel->removeRows(0, m_remoteModel->rowCount());
    for (const auto &f : files) {
        QList<QStandardItem *> row;
        row.append(new QStandardItem(f["name"].toString()));
        row.append(new QStandardItem(formatFileSize(f["size"].toLongLong())));
        row.append(new QStandardItem(f["modified"].toString()));
        row.append(new QStandardItem(f["type"].toString()));
        m_remoteModel->appendRow(row);
    }
}

// ==================== ADC 采集保存控制 ====================

void FileManagerPage::startAcquisition()
{
    // 连续保存模式: 接收期间不刷新本地文件表, 并禁用会长时间占住 GUI 线程的
    // 文件对话框/刷新/检索控件。
    m_acquisitionActive       = true;
    m_refreshAfterAcquisition = false;
    if (m_refreshTimer)
        m_refreshTimer->stop();
    if (m_drainTimer)
        m_drainTimer->stop();
    setAcquisitionUiEnabled(false);

    // 保存目录: 已手动选择过目录 (例如新装的 NVMe 盘) 则沿用;
    // 未选择时默认 D:\KPT_ADC_DATA。目录变化经 saveDirChanged 同步给写盘线程。
    if (m_saveDir.isEmpty()) {
        setSaveDir(defaultSaveDir());
    } else {
        QDir().mkpath(m_saveDir);
    }

    if (LogWidgets::instance())
        LogWidgets::instance()->info(
            QString::fromUtf8("开始ADC采集: UDP 数据连续保存到 %1")
                .arg(QDir::toNativeSeparators(m_saveDir)));
}

void FileManagerPage::finishAcquisition()
{
    // 停止采集: 等写盘线程排空 (DeviceController 冲刷尾部数据后发 udpWriteDrained),
    // 排空后再刷新一次文件表并恢复控件; 10s 未排空则由兜底超时恢复界面。
    m_acquisitionActive       = false;
    m_refreshAfterAcquisition = true;
    if (m_refreshTimer)
        m_refreshTimer->stop();

    if (m_drainTimer)
        m_drainTimer->start();

    if (LogWidgets::instance())
        LogWidgets::instance()->info(QString::fromUtf8("停止ADC采集: 等待剩余数据落盘后刷新文件表"));
}

void FileManagerPage::onUdpWriteDrained()
{
    if (!m_refreshAfterAcquisition)
        return;

    m_refreshAfterAcquisition = false;
    if (m_drainTimer)
        m_drainTimer->stop();
    refreshLocalFileList();
    setAcquisitionUiEnabled(true);

    if (LogWidgets::instance())
        LogWidgets::instance()->info(QString::fromUtf8("停止ADC采集: 剩余数据已落盘, 文件表已刷新"));
}

void FileManagerPage::onWriteDrainTimeout()
{
    if (!m_refreshAfterAcquisition)
        return;

    m_refreshAfterAcquisition = false;
    if (m_drainTimer)
        m_drainTimer->stop();
    refreshLocalFileList();
    setAcquisitionUiEnabled(true);

    if (LogWidgets::instance())
        LogWidgets::instance()->warning(QString::fromUtf8(
            "停止ADC采集: 等待写盘排空超时 (10s), 已刷新文件表 (写盘线程可能仍在写)"));
}

void FileManagerPage::setAcquisitionUiEnabled(bool enabled)
{
    // 采集期间禁止打开原生文件对话框 / 同步扫描目录 / 重建文件表:
    // 这些操作会长时间占住 GUI 线程, 影响停止采集后的收尾与用户操作。
    ui.btnChooseSaveDir->setEnabled(enabled);
    ui.btnRefreshAll->setEnabled(enabled);
    ui.btnLocalSearch->setEnabled(enabled);
    ui.lineEditLocalNameFilter->setEnabled(enabled);
    ui.dateTimeLocalStart->setEnabled(enabled);
    ui.dateTimeLocalEnd->setEnabled(enabled);
    ui.tableViewLocal->setEnabled(enabled);
}

void FileManagerPage::onUdpBlockEnqueued(const QString &fileName, qint64 bytes)
{
    Q_UNUSED(bytes)
    m_receiveRateActive = true;

    // 数据已由接收线程直接交给写盘线程; 这里只做界面提示
    if (m_saveDir.isEmpty())
        setSaveDir(defaultSaveDir());

    // UI 最多 200ms 更新一次, 避免每秒大量文件时反复刷控件
    if (!m_recvUiTimer.isValid() || m_recvUiTimer.elapsed() >= 200) {
        m_recvUiTimer.restart();
        ui.labelProgress->setText(QString::fromUtf8("接收完成:"));
        ui.progressBarDownload->setRange(0, 100);
        ui.progressBarDownload->setValue(100);
        ui.labelFileName->setText(fileName);
    }

    // 非采集时段: 收到数据后合并刷新一次文件表
    if (!m_acquisitionActive && m_refreshTimer && !m_refreshTimer->isActive())
        m_refreshTimer->start();
}

void FileManagerPage::onUdpFileFinished(const QString &fileName, bool complete)
{
    Q_UNUSED(fileName)
    Q_UNUSED(complete)
    m_receiveRateActive = true;

    // 完整/残缺的详细日志由接收器与写盘线程输出, 这里只触发文件表刷新
    if (!m_acquisitionActive && m_refreshTimer && !m_refreshTimer->isActive())
        m_refreshTimer->start();
}

void FileManagerPage::onUdpReceiveProgress(const QString &fileName, qint64 received,
                                           qint64 totalBytes)
{
    m_receiveRateActive = true;
    ui.labelProgress->setText(QString::fromUtf8("接收进度:"));
    ui.labelFileName->setText(fileName);

    if (totalBytes > 0) {
        // 与下载一致: 最大值 = min(文件大小, 1 GiB)
        constexpr qint64 kProgressCap = 1024LL * 1024 * 1024;
        const qint64 maxVal = qMin<qint64>(totalBytes, kProgressCap);
        ui.progressBarDownload->setRange(0, static_cast<int>(maxVal));
        ui.progressBarDownload->setValue(static_cast<int>(
            qMin<qint64>(received, maxVal)));
    } else {
        // 总大小未知: 按 1 GiB 标尺显示已接收字节
        constexpr qint64 kProgressCap = 1024LL * 1024 * 1024;
        ui.progressBarDownload->setRange(0, static_cast<int>(kProgressCap));
        ui.progressBarDownload->setValue(static_cast<int>(
            qMin<qint64>(received, kProgressCap)));
    }
}

void FileManagerPage::onUdpReceiveRate(qint64 bytesPerSec)
{
    // 未进入接收状态且当前速率为 0 时不覆盖下载的速率显示;
    // 一旦接收过, 持续每秒刷新 (含空闲后的 0)
    if (!m_receiveRateActive && bytesPerSec <= 0)
        return;

    if (bytesPerSec > 0)
        m_receiveRateActive = true;

    if (ui.labelProgress->text() != QString::fromUtf8("接收进度:")
        && ui.labelProgress->text() != QString::fromUtf8("接收完成:")) {
        ui.labelProgress->setText(QString::fromUtf8("接收进度:"));
    }

    // 与资源管理器复制对话框一致: 取最近 3 秒样本的滑动平均,
    // 避免单秒瞬时值忽高忽低; 字节口径仍是文件载荷字节 (不含 UDP/IP 头),
    // 与资源管理器统计的"文件字节/秒"一致。
    m_rateSamples.enqueue(bytesPerSec);
    while (m_rateSamples.size() > kRateSmoothSamples)
        m_rateSamples.dequeue();

    qint64 sampleSum = 0;
    for (qint64 v : m_rateSamples)
        sampleSum += v;
    const double smoothed = static_cast<double>(sampleSum) / m_rateSamples.size();

    // 单位同样按 1024 进制: 达到 1 MB/s 显示 MB/s, 否则 KB/s,
    // 与资源管理器的传输速率显示量级一致
    constexpr double kMiB = 1024.0 * 1024.0;
    const QString speedText = smoothed >= kMiB
        ? QString::fromUtf8("%1 MB/s").arg(smoothed / kMiB, 0, 'f', 1)
        : QString::fromUtf8("%1 KB/s").arg(smoothed / 1024.0, 0, 'f', 1);

    ui.labelSpeed->setText(QString::fromUtf8("速率: %1").arg(speedText));
}

// ==================== 工具方法 ====================

QDir FileManagerPage::dataDir() const
{
    return QDir(m_saveDir);
}

void FileManagerPage::setSaveDir(const QString &path)
{
    if (path.isEmpty())
        return;

    m_saveDir = QDir(path).absolutePath();  // Qt 约定: '/' 分隔
    QDir().mkpath(m_saveDir);

    ui.lineEditSaveDir->setText(QDir::toNativeSeparators(m_saveDir));

    emit saveDirChanged(m_saveDir);
    if (!m_acquisitionActive)
        refreshLocalFileList();

    if (LogWidgets::instance())
        LogWidgets::instance()->info(QString::fromUtf8("保存目录: %1").arg(m_saveDir));
}

bool FileManagerPage::ensureSaveDirSelected()
{
    if (!m_saveDir.isEmpty())
        return true;

    // 未选择 → 仅弹窗提示 (不自动打开选择对话框)
    QMessageBox::information(this, QString::fromUtf8("提示"),
        QString::fromUtf8("请先选择保存文件夹"));
    return false;
}

void FileManagerPage::on_btnChooseSaveDir_clicked()
{
    if (m_acquisitionActive)
        return;   // 采集期间禁止弹文件对话框 (会阻塞 GUI 线程)

    QString start = m_saveDir.isEmpty() ? QDir::homePath() : m_saveDir;
    QString dir = QFileDialog::getExistingDirectory(
        this, QString::fromUtf8("选择保存文件夹"), start,
        QFileDialog::ShowDirsOnly | QFileDialog::DontResolveSymlinks);
    if (dir.isEmpty())
        return;
    setSaveDir(dir);
}

QString FileManagerPage::formatFileSize(qint64 bytes) const
{
    if (bytes < 1024)
        return QString("%1 B").arg(bytes);
    else if (bytes < 1024 * 1024)
        return QString("%1 KB").arg(bytes / 1024.0, 0, 'f', 1);
    else if (bytes < 1024LL * 1024 * 1024)
        return QString("%1 MB").arg(bytes / (1024.0 * 1024.0), 0, 'f', 1);
    else
        return QString("%1 GB").arg(bytes / (1024.0 * 1024.0 * 1024.0), 0, 'f', 2);
}

QString FileManagerPage::resolveFileType(const QString &suffix) const
{
    if (suffix == "dat" || suffix == "bin")
        return QString::fromUtf8("数据文件");
    else if (suffix == "txt" || suffix == "log")
        return QString::fromUtf8("文本文件");
    else if (suffix == "wav" || suffix == "iq")
        return QString::fromUtf8("波形文件");
    else if (suffix == "ini" || suffix == "cfg" || suffix == "xml")
        return QString::fromUtf8("配置文件");
    else
        return suffix.isEmpty() ? QString::fromUtf8("未知") : suffix.toUpper() + " 文件";
}

QStringList FileManagerPage::getSelectedRemoteFiles() const
{
    QStringList files;
    QModelIndexList selected = ui.tableViewRemote->selectionModel()->selectedRows();
    for (const QModelIndex &index : selected) {
        files.append(m_remoteModel->item(index.row(), 0)->text());
    }
    return files;
}

QStringList FileManagerPage::getSelectedLocalFiles() const
{
    QStringList files;
    QModelIndexList selected = ui.tableViewLocal->selectionModel()->selectedRows();
    for (const QModelIndex &index : selected) {
        files.append(m_localModel->item(index.row(), 0)->text());
    }
    return files;
}

// ========== 按钮槽函数 - 远程 ==========

void FileManagerPage::on_btnRefreshRemote_clicked()
{
    emit refreshRemoteRequested();
    if (LogWidgets::instance())
        LogWidgets::instance()->info(QString::fromUtf8("已请求刷新远程文件列表"));
}

void FileManagerPage::on_btnRemoteSearch_clicked()
{
    QString nameFilter = ui.lineEditRemoteNameFilter->text().trimmed();
    QDateTime startTime = ui.dateTimeRemoteStart->dateTime();
    QDateTime endTime = ui.dateTimeRemoteEnd->dateTime();

    // 远程检索 — 按条件搜索设备文件
    emit remoteSearchRequested(
        startTime.toString("yyyy-MM-dd HH:mm:ss"),
        endTime.toString("yyyy-MM-dd HH:mm:ss"),
        nameFilter);

    if (LogWidgets::instance())
        LogWidgets::instance()->info(QString::fromUtf8("检索远程文件: %1 ~ %2")
            .arg(startTime.toString("MM-dd hh:mm"), endTime.toString("MM-dd hh:mm")));
}

// ========== 按钮槽函数 - 本地 ==========

void FileManagerPage::on_btnRefreshAll_clicked()
{
    if (m_acquisitionActive)
        return;   // 采集期间禁止同步扫描目录

    if (!ensureSaveDirSelected())
        return;
    refreshLocalFileList();
}

void FileManagerPage::on_btnLocalSearch_clicked()
{
    if (m_acquisitionActive)
        return;   // 采集期间禁止同步扫描目录

    if (!ensureSaveDirSelected())
        return;

    QString nameFilter = ui.lineEditLocalNameFilter->text().trimmed();
    QDateTime startTime = ui.dateTimeLocalStart->dateTime();
    QDateTime endTime = ui.dateTimeLocalEnd->dateTime();

    m_localModel->removeRows(0, m_localModel->rowCount());

    QDir::Filters filters = QDir::Files | QDir::NoDotAndDotDot;
    QFileInfoList fileList = dataDir().entryInfoList(filters, QDir::Time | QDir::Reversed);

    for (const QFileInfo &fi : fileList) {
        if (!nameFilter.isEmpty() && !fi.fileName().contains(nameFilter, Qt::CaseInsensitive))
            continue;

        QDateTime effectiveEnd(endTime.date(), QTime(23, 59, 59, 999));
        if (fi.lastModified() < startTime || fi.lastModified() > effectiveEnd)
            continue;

        QList<QStandardItem *> row;
        row.append(new QStandardItem(fi.fileName()));
        row.append(new QStandardItem(formatFileSize(fi.size())));
        row.append(new QStandardItem(fi.lastModified().toString("yyyy-MM-dd HH:mm:ss")));
        row.append(new QStandardItem(resolveFileType(fi.suffix().toLower())));

        m_localModel->appendRow(row);
    }

    if (LogWidgets::instance())
        LogWidgets::instance()->info(QString::fromUtf8("检索完成，匹配 %1 个文件").arg(m_localModel->rowCount()));
}

// ========== 按钮槽函数 - 文件操作 ==========

void FileManagerPage::on_btnDownload_clicked()
{
    if (!ensureSaveDirSelected())
        return;

    QStringList selectedFiles = getSelectedRemoteFiles();
    if (selectedFiles.isEmpty()) {
        QMessageBox::information(this, QString::fromUtf8("提示"),
            QString::fromUtf8("请在上方远程设备文件列表中选中要下载的文件，或直接输入文件名"));
        bool ok = false;
        QString fileName = QInputDialog::getText(this, QString::fromUtf8("下载文件"),
            QString::fromUtf8("输入要下载的文件名:"), QLineEdit::Normal, "", &ok);
        if (!ok || fileName.isEmpty())
            return;
        selectedFiles.append(fileName);
    }

    // 下载速率显示接管速率标签, 接收速率不再覆盖
    m_receiveRateActive = false;
    m_rateSamples.clear();   // 丢弃上一次接收的平滑样本, 避免干扰后续显示

    // 下载进度条按字节计量: 先按 1 GiB 初始化,
    // 收到文件大小后由 AppController 调整为 min(文件大小, 1 GiB)
    ui.labelProgress->setText(QString::fromUtf8("下载进度:"));
    ui.progressBarDownload->setRange(0, 1024 * 1024 * 1024);
    ui.progressBarDownload->setValue(0);
    ui.labelFileName->setText(QString::fromUtf8("--"));
    ui.labelSpeed->setText(QString::fromUtf8("速率: --"));

    for (const QString &file : selectedFiles) {
        emit downloadRequested(file);
    }

    if (LogWidgets::instance())
        LogWidgets::instance()->info(QString::fromUtf8("已请求下载 %1 个文件")
            .arg(selectedFiles.size()));
}

void FileManagerPage::on_btnDelete_clicked()
{
    if (!ensureSaveDirSelected())
        return;

    QStringList selectedFiles = getSelectedLocalFiles();
    if (selectedFiles.isEmpty()) {
        QMessageBox::information(this, QString::fromUtf8("提示"),
            QString::fromUtf8("请在下方本地文件列表中选中要删除的文件"));
        return;
    }

    QMessageBox::StandardButton reply = QMessageBox::question(
        this, QString::fromUtf8("确认删除"),
        QString::fromUtf8("确定要删除选中的 %1 个文件吗？\n此操作不可撤销！").arg(selectedFiles.size()),
        QMessageBox::Yes | QMessageBox::No, QMessageBox::No);

    if (reply != QMessageBox::Yes)
        return;

    for (const QString &fileName : selectedFiles) {
        QString filePath = dataDir().absoluteFilePath(fileName);
        QFile file(filePath);
        if (file.exists()) {
            if (file.remove()) {
                if (LogWidgets::instance())
                    LogWidgets::instance()->info(QString::fromUtf8("已删除本地文件: %1").arg(fileName));
            } else {
                if (LogWidgets::instance())
                    LogWidgets::instance()->error(QString::fromUtf8("删除失败: %1 - %2").arg(fileName, file.errorString()));
            }
        }

        emit deleteRequested(fileName);
    }

    refreshLocalFileList();
}

void FileManagerPage::on_btnRename_clicked()
{
    if (!ensureSaveDirSelected())
        return;

    QStringList selectedFiles = getSelectedLocalFiles();
    if (selectedFiles.isEmpty()) {
        QMessageBox::information(this, QString::fromUtf8("提示"),
            QString::fromUtf8("请在下方本地文件列表中选中要重命名的文件"));
        return;
    }

    QString oldName = selectedFiles.first();
    QFileInfo oldFi(dataDir().absoluteFilePath(oldName));
    if (!oldFi.exists()) {
        QMessageBox::warning(this, QString::fromUtf8("文件不存在"),
            QString::fromUtf8("文件不存在:\n%1").arg(oldFi.absoluteFilePath()));
        return;
    }

    bool ok = false;
    QString newName = QInputDialog::getText(
        this, QString::fromUtf8("重命名文件"),
        QString::fromUtf8("新文件名 (原: %1):").arg(oldName),
        QLineEdit::Normal, oldName, &ok);

    if (!ok || newName.isEmpty() || newName == oldName)
        return;

    QString newPath = dataDir().absoluteFilePath(newName);
    if (QFile::exists(newPath)) {
        QMessageBox::warning(this, QString::fromUtf8("重命名失败"),
            QString::fromUtf8("目标文件已存在:\n%1").arg(newName));
        return;
    }

    QString oldPath = dataDir().absoluteFilePath(oldName);
    QFile file(oldPath);
    if (file.rename(newPath)) {
        if (LogWidgets::instance())
            LogWidgets::instance()->info(QString::fromUtf8("重命名: %1 → %2").arg(oldName, newName));
    } else {
        if (LogWidgets::instance())
            LogWidgets::instance()->error(QString::fromUtf8("重命名失败: %1 - %2").arg(oldName, file.errorString()));
        QMessageBox::warning(this, QString::fromUtf8("重命名失败"),
            QString::fromUtf8("无法重命名文件:\n%1").arg(file.errorString()));
    }

    refreshLocalFileList();
}

void FileManagerPage::on_btnFormat_clicked()
{
    if (!ensureSaveDirSelected())
        return;

    QMessageBox::StandardButton reply = QMessageBox::critical(
        this, QString::fromUtf8("确认清空"),
        QString::fromUtf8("确定要清空本地数据目录吗？\n\n目录: %1\n此操作将删除目录下所有文件且不可恢复！")
            .arg(QDir::toNativeSeparators(dataDir().absolutePath())),
        QMessageBox::Yes | QMessageBox::No, QMessageBox::No);

    if (reply != QMessageBox::Yes)
        return;

    int removed = 0;
    int failed = 0;
    const QFileInfoList fileList = dataDir().entryInfoList(
        QDir::Files | QDir::NoDotAndDotDot);

    for (const QFileInfo &fi : fileList) {
        if (QFile::remove(fi.absoluteFilePath()))
            ++removed;
        else
            ++failed;
    }

    refreshLocalFileList();

    if (LogWidgets::instance()) {
        if (failed == 0)
            LogWidgets::instance()->info(QString::fromUtf8("已清空本地数据目录，删除 %1 个文件").arg(removed));
        else
            LogWidgets::instance()->warning(QString::fromUtf8("清空完成：删除 %1 个，失败 %2 个").arg(removed).arg(failed));
    }
}
