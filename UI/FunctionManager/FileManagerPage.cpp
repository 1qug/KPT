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

    // 接收落盘: 短间隔定时器分批保存, 每次少量文件后让出事件循环
    m_saveTimer = new QTimer(this);
    m_saveTimer->setInterval(5);
    connect(m_saveTimer, &QTimer::timeout, this, &FileManagerPage::processPendingSaves);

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

void FileManagerPage::onRawDataReceived(const QString &fileName, const QByteArray &data)
{
    m_receiveRateActive = true;

    // UI 最多 200ms 更新一次, 避免每秒大量文件时反复刷控件
    if (!m_recvUiTimer.isValid() || m_recvUiTimer.elapsed() >= 200) {
        m_recvUiTimer.restart();
        ui.labelProgress->setText(QString::fromUtf8("接收完成:"));
        ui.progressBarDownload->setRange(0, 100);
        ui.progressBarDownload->setValue(100);
        ui.labelFileName->setText(fileName);
    }

    // 落盘交给队列分批处理, 避免高速接收时界面卡顿
    m_pendingFiles.enqueue({fileName, data});
    if (m_saveTimer && !m_saveTimer->isActive())
        m_saveTimer->start();
}

void FileManagerPage::processPendingSaves()
{
    constexpr int kMaxPerTick = 16;   // 每轮最多保存 16 个文件

    int saved = 0;
    while (!m_pendingFiles.isEmpty() && saved < kMaxPerTick) {
        const PendingFile f = m_pendingFiles.dequeue();
        saveReceivedFile(f.fileName, f.data);
        ++saved;
    }

    if (m_pendingFiles.isEmpty() && m_saveTimer)
        m_saveTimer->stop();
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
    // 一旦接收过, 持续每秒刷新 (含空闲后的 0), 与资源监视器一致
    if (!m_receiveRateActive && bytesPerSec <= 0)
        return;

    if (bytesPerSec > 0)
        m_receiveRateActive = true;

    if (ui.labelProgress->text() != QString::fromUtf8("接收进度:")
        && ui.labelProgress->text() != QString::fromUtf8("接收完成:")) {
        ui.labelProgress->setText(QString::fromUtf8("接收进度:"));
    }

    ui.labelSpeed->setText(QString::fromUtf8("速率: %1 KB/s")
        .arg(bytesPerSec / 1024.0, 0, 'f', 1));
}

QString FileManagerPage::saveReceivedFile(const QString &fileName,
                                           const QByteArray &data)
{
    if (m_saveDir.isEmpty()) {
        if (LogWidgets::instance())
            LogWidgets::instance()->error(QString::fromUtf8("未选择保存文件夹, 无法保存: %1").arg(fileName));
        return QString();
    }

    QString filePath = dataDir().absoluteFilePath(fileName);

    if (QFile::exists(filePath)) {
        QFileInfo fi(fileName);
        QString base = fi.completeBaseName();
        QString ext = fi.suffix();
        int counter = 1;
        do {
            QString newName = QString("%1_%2.%3").arg(base).arg(counter++).arg(ext);
            filePath = dataDir().absoluteFilePath(newName);
        } while (QFile::exists(filePath));
    }

    QFile file(filePath);
    if (file.open(QIODevice::WriteOnly)) {
        file.write(data);
        file.close();

        // 日志限流: 每个突发只记录首个文件, 高密度接收时每秒汇总一次
        if (LogWidgets::instance()) {
            if (!m_saveLogTimer.isValid()) {
                m_saveLogTimer.start();
                LogWidgets::instance()->info(QString::fromUtf8("收到文件: %1 (%2)")
                    .arg(QFileInfo(filePath).fileName(), formatFileSize(data.size())));
            } else if (m_saveLogTimer.elapsed() >= 1000) {
                if (m_savedFileCount > 0) {
                    LogWidgets::instance()->info(
                        QString::fromUtf8("近 1 秒收到 %1 个文件, 共 %2")
                            .arg(m_savedFileCount).arg(formatFileSize(m_savedBytes)));
                }
                m_savedFileCount = 0;
                m_savedBytes     = 0;
                m_saveLogTimer.restart();
                LogWidgets::instance()->info(QString::fromUtf8("收到文件: %1 (%2)")
                    .arg(QFileInfo(filePath).fileName(), formatFileSize(data.size())));
            } else {
                ++m_savedFileCount;
                m_savedBytes += data.size();
            }
        }
    } else {
        if (LogWidgets::instance())
            LogWidgets::instance()->error(QString::fromUtf8("保存文件失败: %1").arg(filePath));
    }

    // 合并刷新: 1 秒内连续落盘多个文件只重建一次本地表
    if (m_refreshTimer && !m_refreshTimer->isActive())
        m_refreshTimer->start();

    return filePath;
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
    if (!ensureSaveDirSelected())
        return;
    refreshLocalFileList();
}

void FileManagerPage::on_btnLocalSearch_clicked()
{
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
