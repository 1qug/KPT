#include "udp_save_worker.h"

#include <QDateTime>
#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QStorageInfo>
#include <QTextStream>

#ifdef Q_OS_WIN
#  ifndef NOMINMAX
#    define NOMINMAX
#  endif
#  ifndef WIN32_LEAN_AND_MEAN
#    define WIN32_LEAN_AND_MEAN
#  endif
#  include <windows.h>
#endif

#include <algorithm>
#include <chrono>
#include <cstring>

namespace {

constexpr qint64 kDefaultMaxPendingBytes = 2LL * 1024 * 1024 * 1024;  // 2 GiB
constexpr qint64 kDefaultMinFreeBytes    = 10LL * 1024 * 1024 * 1024; // 10 GiB
constexpr int    kEnqueueWaitMs          = 1500;   ///< 队列满时的背压等待上限
constexpr int    kLoopTickMs             = 250;    ///< 工作线程等待/自检周期
constexpr int    kStatsIntervalMs        = 1000;
constexpr int    kDiskCheckIntervalMs    = 2000;
constexpr int    kDrainQuietMs           = 500;    ///< 排空判定所需的静默时间
constexpr int    kWriteChunkBytes        = 16 * 1024 * 1024;

/// @brief 单调时钟毫秒 (跨线程安全, 不受系统时间调整影响)
qint64 nowMs()
{
    using namespace std::chrono;
    return duration_cast<milliseconds>(steady_clock::now().time_since_epoch()).count();
}

QString formatBytes(qint64 bytes)
{
    if (bytes < 0)
        return QStringLiteral("-");
    if (bytes < 1024LL * 1024 * 1024)
        return QString("%1 MB").arg(bytes / (1024.0 * 1024.0), 0, 'f', 1);
    return QString("%1 GB").arg(bytes / (1024.0 * 1024.0 * 1024.0), 0, 'f', 2);
}

/// @brief 在目录下生成不重名的文件路径
QString uniquePath(const QDir &dir, const QString &fileName)
{
    const QFileInfo fi(fileName);
    const QString base   = fi.completeBaseName();
    const QString suffix = fi.suffix();

    QString candidate = dir.absoluteFilePath(fileName);
    int counter = 1;
    while (QFile::exists(candidate)) {
        const QString newName = suffix.isEmpty()
            ? QString("%1_%2").arg(base).arg(counter++)
            : QString("%1_%2.%3").arg(base).arg(counter++).arg(suffix);
        candidate = dir.absoluteFilePath(newName);
    }
    return candidate;
}

/// @brief 去掉文件名中的路径成分, 防止 file_start 带路径穿越到保存目录之外
QString safeFileName(const QString &name)
{
    QString result = QFileInfo(name).fileName();
    if (result.isEmpty())
        result = QStringLiteral("udp_file.dat");
    return result;
}

} // namespace

// ==================== 构造/析构 ====================

UdpSaveWorker::UdpSaveWorker()
{
    m_lastEnqueueMs = nowMs();
    m_thread = std::thread([this]() { run(); });
}

UdpSaveWorker::~UdpSaveWorker()
{
    stop();
}

// ==================== 配置 ====================

void UdpSaveWorker::setDirectory(const QString &dir)
{
    const QString abs = QDir(dir).absolutePath();
    if (!QDir().mkpath(abs)) {
        logFromWorker(QString::fromUtf8("UDP SAVE: 无法创建保存目录 %1").arg(abs), true);
    }

    {
        QMutexLocker lock(&m_mutex);
        m_dir = abs;
        m_statsDirty = true;
    }
    // 目录变化后强制下一次重新检查可变/剩余空间
    m_diskChecked.store(false);
    m_cv.wakeAll();
}

void UdpSaveWorker::setMaxPendingBytes(qint64 bytes)
{
    QMutexLocker lock(&m_mutex);
    m_maxPendingBytes = qMax<qint64>(0, bytes);
    m_cv.wakeAll();
}

void UdpSaveWorker::setMinFreeBytes(qint64 bytes)
{
    QMutexLocker lock(&m_mutex);
    m_minFreeBytes = qMax<qint64>(0, bytes);
}

// ==================== 入队 ====================

bool UdpSaveWorker::enqueueBlock(const QString &fileName, QByteArray &data,
                                 quint64 blockId, qint64 packetCount)
{
    const qint64 bytes = data.size();
    Item item;
    item.kind        = Kind::Block;
    item.fileName    = fileName;
    item.size        = bytes;
    item.blockId     = blockId;
    item.packetCount = packetCount;
    // 接受时才把缓冲 move 进来 (所有权转移); 拒绝时 data 保持不变
    return enqueueItem(std::move(item), bytes, true, &data);
}

bool UdpSaveWorker::openFile(uint32_t transferId, const QString &fileName, qint64 totalSize)
{
    Item item;
    item.kind       = Kind::Open;
    item.transferId = transferId;
    item.fileName   = fileName;
    item.totalSize  = totalSize;
    return enqueueItem(std::move(item), 0, false);
}

bool UdpSaveWorker::writeAt(uint32_t transferId, qint64 offset, const QByteArray &data)
{
    Item item;
    item.kind       = Kind::WriteAt;
    item.transferId = transferId;
    item.offset     = offset;
    item.data       = data;
    item.size       = data.size();
    // 逐帧写入不等待: 队列满时立即拒绝, 避免把接收线程按帧阻塞 1.5 秒
    return enqueueItem(std::move(item), data.size(), false);
}

void UdpSaveWorker::closeFile(uint32_t transferId, const QString &fileName,
                              bool complete, const QString &missingInfo)
{
    Item item;
    item.kind       = Kind::Close;
    item.transferId = transferId;
    item.fileName   = fileName;
    item.complete   = complete;
    item.missing    = missingInfo;

    // 收尾条目必须入队 (即使磁盘告急/队列满), 否则文件永远停在 .part
    QMutexLocker lock(&m_mutex);
    m_queue.push_back(std::move(item));
    m_cv.wakeOne();
}

bool UdpSaveWorker::enqueueItem(Item &&item, qint64 costBytes, bool waitWhenFull,
                                QByteArray *moveData)
{
    bool rejected = false;
    bool logReject = false;
    qint64 pendingSnap = 0;
    qint64 maxSnap = 0;
    {
        QMutexLocker lock(&m_mutex);
        if (m_stop)
            return false;

        const bool overLimit = m_maxPendingBytes > 0
                               && m_pendingBytes + costBytes > m_maxPendingBytes;

        if (m_lowSpace.load() || overLimit) {
            if (waitWhenFull && overLimit && !m_lowSpace.load()) {
                // 背压: 等待写盘线程腾出空间, 给原始数据块一次机会
                const qint64 deadline = nowMs() + kEnqueueWaitMs;
                while (!m_stop && !m_lowSpace.load()
                       && m_pendingBytes + costBytes > m_maxPendingBytes
                       && nowMs() < deadline) {
                    m_cv.wait(&m_mutex, 100);
                }
                if (m_stop)
                    return false;
            }

            const bool stillFull = m_maxPendingBytes > 0
                                   && m_pendingBytes + costBytes > m_maxPendingBytes;
            if (m_lowSpace.load() || stillFull) {
                rejected = true;
                ++m_rejected;
                m_rejectedBytes += costBytes;
                m_statsDirty = true;
                pendingSnap = m_pendingBytes;
                maxSnap     = m_maxPendingBytes;
                const qint64 now = nowMs();
                if (now - m_lastRejectLogMs >= kStatsIntervalMs) {
                    m_lastRejectLogMs = now;
                    logReject = true;
                }
            }
        }

        if (!rejected) {
            if (item.dir.isEmpty())
                item.dir = m_dir;
            // 接受后才转移缓冲所有权 (拒绝路径不改动调用方的 data)
            if (moveData)
                item.data = std::move(*moveData);
            m_pendingBytes += costBytes;
            m_queuedBytes  += costBytes;
            m_lastEnqueueMs = nowMs();
            m_statsDirty   = true;
            m_queue.push_back(std::move(item));
            m_cv.wakeOne();
        }
    }

    if (rejected && logReject) {
        logFromWorker(QString::fromUtf8(
            "UDP SAVE: 队列/磁盘不可用, 丢弃 %1 数据 (积压 %2, 上限 %3, 剩余空间 %4)")
            .arg(formatBytes(costBytes))
            .arg(formatBytes(pendingSnap))
            .arg(formatBytes(maxSnap))
            .arg(formatBytes(m_freeDiskBytes.load())), true);
    }
    return !rejected;
}

// ==================== 排空/停止 ====================

void UdpSaveWorker::requestDrain()
{
    QMutexLocker lock(&m_mutex);
    m_drainRequested = true;
    m_cv.wakeAll();
}

void UdpSaveWorker::cancelDrain()
{
    QMutexLocker lock(&m_mutex);
    m_drainRequested = false;
}

bool UdpSaveWorker::idle()
{
    QMutexLocker lock(&m_mutex);
    return m_queue.empty() && !m_writing;
}

qint64 UdpSaveWorker::pendingBytes()
{
    QMutexLocker lock(&m_mutex);
    return m_pendingBytes;
}

UdpSaveWorker::Stats UdpSaveWorker::stats()
{
    QMutexLocker lock(&m_mutex);
    Stats s;
    s.queuedBytes     = m_queuedBytes;
    s.writtenBytes    = m_writtenBytes;
    s.pendingBytes    = m_pendingBytes;
    s.pendingItems    = static_cast<qint64>(m_queue.size());
    s.writeErrors     = m_writeErrors;
    s.rejected        = m_rejected;
    s.rejectedBytes   = m_rejectedBytes;
    s.filesWritten    = m_filesWritten;
    s.filesIncomplete = m_filesIncomplete;
    s.freeDiskBytes   = m_freeDiskBytes.load();
    s.lowSpace        = m_lowSpace.load();
    return s;
}

void UdpSaveWorker::stop()
{
    {
        QMutexLocker lock(&m_mutex);
        if (m_stop)
            return;
        m_stop = true;
    }
    m_cv.wakeAll();
    if (m_thread.joinable())
        m_thread.join();
}

// ==================== 工作线程 ====================

void UdpSaveWorker::run()
{
    qint64 lastLogMs  = nowMs();
    qint64 lastDiskMs = 0;

    for (;;) {
        Item item;
        bool hasItem = false;
        bool stopAndEmpty = false;

        {
            QMutexLocker lock(&m_mutex);
            if (m_queue.empty() && !m_stop)
                m_cv.wait(&m_mutex, kLoopTickMs);

            if (!m_queue.empty()) {
                item = std::move(m_queue.front());
                m_queue.pop_front();
                if (item.kind == Kind::Block || item.kind == Kind::WriteAt)
                    m_pendingBytes -= item.size;
                m_writing = true;
                hasItem = true;
            } else if (m_stop) {
                stopAndEmpty = true;
            }
        }

        if (hasItem) {
            process(item);
            QMutexLocker lock(&m_mutex);
            m_writing = false;
        }

        const qint64 now = nowMs();

        if (now - lastDiskMs >= kDiskCheckIntervalMs || !m_diskChecked.load()) {
            lastDiskMs = now;
            checkDiskSpace();
        }
        if (now - lastLogMs >= kStatsIntervalMs) {
            lastLogMs = now;
            logStats(false);
        }

        bool drained = false;
        {
            QMutexLocker lock(&m_mutex);
            if (m_drainRequested && m_queue.empty() && !m_writing
                && (now - m_lastEnqueueMs) >= kDrainQuietMs) {
                m_drainRequested = false;
                drained = true;
            }
        }
        if (drained && onDrained)
            onDrained();

        if (stopAndEmpty)
            break;
    }

    logStats(true);
}

void UdpSaveWorker::process(Item &item)
{
    switch (item.kind) {
    case Kind::Block:   processBlock(item);   break;
    case Kind::Open:    processOpen(item);    break;
    case Kind::WriteAt: processWriteAt(item); break;
    case Kind::Close:   processClose(item);   break;
    }
}

// ---------------------------------------------------------------------------
// 原始数据块: 整块顺序写成一个文件 (接收线程已把裸数据拼成固定大小的块)
// ---------------------------------------------------------------------------
void UdpSaveWorker::processBlock(Item &item)
{
    // 块数据的所有权在本函数内; 无论成功/失败都必须归还给接收端缓冲池
    auto returnBuffer = [&]() {
        if (onBlockReturned)
            onBlockReturned(item.blockId, std::move(item.data));
    };

    if (item.dir.isEmpty()) {
        {
            QMutexLocker lock(&m_mutex);
            ++m_writeErrors;
            m_statsDirty = true;
        }
        logFromWorker(QString::fromUtf8(
            "UDP SAVE FAILED: 未设置保存目录, 丢弃数据块 %1").arg(item.fileName), true);
        if (item.blockId && onBlockFailed)
            onBlockFailed(item.blockId, QString::fromUtf8("未设置保存目录"));
        returnBuffer();
        return;
    }

    QDir dir(item.dir);
    if (!dir.exists() && !QDir().mkpath(item.dir)) {
        {
            QMutexLocker lock(&m_mutex);
            ++m_writeErrors;
            m_statsDirty = true;
        }
        logFromWorker(QString::fromUtf8("UDP SAVE FAILED: 保存目录不可用 %1").arg(item.dir), true);
        if (item.blockId && onBlockFailed)
            onBlockFailed(item.blockId, QString::fromUtf8("保存目录不可用"));
        returnBuffer();
        return;
    }

    const QString path = uniquePath(dir, safeFileName(item.fileName));

    OutputFile f;
    if (!openNative(f, path)) {
        {
            QMutexLocker lock(&m_mutex);
            ++m_writeErrors;
            m_statsDirty = true;
        }
        logFromWorker(QString::fromUtf8("UDP SAVE FAILED: 无法创建 %1").arg(path), true);
        if (item.blockId && onBlockFailed)
            onBlockFailed(item.blockId, QString::fromUtf8("无法创建文件"));
        returnBuffer();
        return;
    }

    const bool ok = writeNative(f, 0, item.data.constData(), item.size);
    closeNative(f);

    if (!ok) {
        QFile::remove(path);
        {
            QMutexLocker lock(&m_mutex);
            ++m_writeErrors;
            m_statsDirty = true;
        }
        logFromWorker(QString::fromUtf8(
            "UDP SAVE FAILED: 写入失败, 已删除残缺文件 %1 (%2)")
            .arg(path).arg(formatBytes(item.size)), true);
        if (item.blockId && onBlockFailed)
            onBlockFailed(item.blockId, QString::fromUtf8("写入失败"));
        returnBuffer();
        return;
    }

    {
        QMutexLocker lock(&m_mutex);
        m_writtenBytes += item.size;
        ++m_filesWritten;
        m_statsDirty = true;
    }
    if (item.blockId && onBlockWritten)
        onBlockWritten(item.blockId, item.size, item.packetCount);
    returnBuffer();
}

// ---------------------------------------------------------------------------
// 会话文件打开: 建立 <final>.part, 已知大小时预分配, 避免边写边扩
// ---------------------------------------------------------------------------
void UdpSaveWorker::processOpen(const Item &item)
{
    if (item.dir.isEmpty()) {
        {
            QMutexLocker lock(&m_mutex);
            ++m_writeErrors;
            m_statsDirty = true;
        }
        logFromWorker(QString::fromUtf8(
            "UDP FILE FAILED: 未设置保存目录, 文件 %1 不会落盘")
            .arg(safeFileName(item.fileName)), true);
        return;
    }

    QDir dir(item.dir);
    if (!dir.exists() && !QDir().mkpath(item.dir)) {
        {
            QMutexLocker lock(&m_mutex);
            ++m_writeErrors;
            m_statsDirty = true;
        }
        logFromWorker(QString::fromUtf8("UDP FILE FAILED: 保存目录不可用 %1").arg(item.dir), true);
        return;
    }

    const QString name = safeFileName(item.fileName);

    if (item.totalSize > 0) {
        const qint64 free = m_freeDiskBytes.load();
        if (free >= 0 && item.totalSize + m_minFreeBytes > free) {
            {
                QMutexLocker lock(&m_mutex);
                ++m_writeErrors;
                m_statsDirty = true;
            }
            logFromWorker(QString::fromUtf8(
                "UDP FILE FAILED: 磁盘空间不足, %1 需要 %2, 剩余 %3")
                .arg(name).arg(formatBytes(item.totalSize)).arg(formatBytes(free)), true);
            return;
        }
    }

    auto out = std::make_unique<OutputFile>();
    out->originalName = name;
    out->finalPath    = uniquePath(dir, name);
    out->partPath     = out->finalPath + QStringLiteral(".part");
    out->totalSize    = item.totalSize;

    if (!openNative(*out, out->partPath)) {
        {
            QMutexLocker lock(&m_mutex);
            ++m_writeErrors;
            m_statsDirty = true;
        }
        logFromWorker(QString::fromUtf8("UDP FILE FAILED: 无法创建 %1").arg(out->partPath), true);
        return;
    }
    out->opened = true;

    if (item.totalSize > 0 && !preallocateNative(*out, item.totalSize)) {
        logFromWorker(QString::fromUtf8(
            "UDP FILE: %1 预分配 %2 失败, 继续按需写")
            .arg(name).arg(formatBytes(item.totalSize)), false);
    }

    m_files[item.transferId] = std::move(out);
}

// ---------------------------------------------------------------------------
// 会话数据块: 按 offset 直接写入, 内存中不缓存整文件
// ---------------------------------------------------------------------------
void UdpSaveWorker::processWriteAt(const Item &item)
{
    auto it = m_files.find(item.transferId);
    if (it == m_files.end()) {
        // 打开失败或已收尾: 计入错误但不刷屏 (接收侧会把这些区间标记为缺块)
        QMutexLocker lock(&m_mutex);
        ++m_writeErrors;
        m_statsDirty = true;
        return;
    }

    OutputFile &f = *it->second;
    if (!writeNative(f, item.offset, item.data.constData(), item.size)) {
        f.writeFailed = true;
        {
            QMutexLocker lock(&m_mutex);
            ++m_writeErrors;
            m_statsDirty = true;
        }
        logFromWorker(QString::fromUtf8(
            "UDP FILE: 写入失败 tid=%1 offset=%2 len=%3")
            .arg(item.transferId).arg(item.offset).arg(item.size), true);
        return;
    }

    f.maxEnd    = qMax(f.maxEnd, item.offset + item.size);
    f.received += item.size;

    QMutexLocker lock(&m_mutex);
    m_writtenBytes += item.size;
    m_statsDirty = true;
}

// ---------------------------------------------------------------------------
// 会话收尾:
//   完整 → .part 改名为正常文件名;
//   残缺 → 改名为 .incomplete 并写 .missing.txt (缺块区间 + 写失败标记)
// ---------------------------------------------------------------------------
void UdpSaveWorker::processClose(const Item &item)
{
    auto it = m_files.find(item.transferId);
    if (it == m_files.end()) {
        {
            QMutexLocker lock(&m_mutex);
            ++m_writeErrors;
            ++m_filesIncomplete;
            m_statsDirty = true;
        }
        logFromWorker(QString::fromUtf8(
            "UDP FILE INCOMPLETE: %1 (没有可收尾的文件, 打开阶段已失败)")
            .arg(safeFileName(item.fileName)), true);
        return;
    }

    std::unique_ptr<OutputFile> holder = std::move(it->second);
    m_files.erase(it);

    OutputFile &f = *holder;
    closeNative(f);

    const bool complete = item.complete && !f.writeFailed && f.opened
                          && QFile::exists(f.partPath)
                          && f.maxEnd >= (f.totalSize >= 0 ? f.totalSize : 0);

    if (complete) {
        QDir dir = QFileInfo(f.finalPath).dir();
        QString finalPath = f.finalPath;
        if (QFile::exists(finalPath))
            finalPath = uniquePath(dir, QFileInfo(finalPath).fileName());

        if (QFile::rename(f.partPath, finalPath)) {
            {
                QMutexLocker lock(&m_mutex);
                ++m_filesWritten;
                m_statsDirty = true;
            }
            logFromWorker(QString::fromUtf8("UDP FILE OK: %1 (%2)")
                .arg(QFileInfo(finalPath).fileName())
                .arg(formatBytes(QFileInfo(finalPath).size())), false);
            return;
        }

        // 改名失败也不能把 .part 当成正常文件, 转残缺收尾
        logFromWorker(QString::fromUtf8("UDP FILE: 改名失败 %1, 按残缺文件收尾")
                          .arg(f.partPath), true);
    }

    const QDir outDir = QFileInfo(f.finalPath).dir();
    const QString incompletePath = uniquePath(
        outDir, QFileInfo(f.finalPath).fileName() + QStringLiteral(".incomplete"));
    if (QFile::exists(f.partPath))
        QFile::rename(f.partPath, incompletePath);

    const QString sidecarPath = f.finalPath + QStringLiteral(".missing.txt");
    QFile sidecar(sidecarPath);
    if (sidecar.open(QIODevice::WriteOnly | QIODevice::Text | QIODevice::Truncate)) {
        QTextStream ts(&sidecar);
        ts << "file: " << f.finalPath << "\n";
        ts << "total_size: " << f.totalSize << "\n";
        ts << "written_unique_bytes: " << (f.totalSize >= 0 ? f.totalSize : f.maxEnd) << "\n";
        if (f.writeFailed)
            ts << "write_failed: true (存在写盘失败的数据块)\n";
        ts << "missing_ranges:\n" << item.missing << "\n";
    }
    sidecar.close();

    {
        QMutexLocker lock(&m_mutex);
        ++m_filesIncomplete;
        m_statsDirty = true;
    }
    logFromWorker(QString::fromUtf8(
        "UDP FILE INCOMPLETE: %1 -> %2 (缺块: %3)")
        .arg(QFileInfo(f.finalPath).fileName(), QFileInfo(incompletePath).fileName(),
             item.missing.isEmpty() ? QString::fromUtf8("写盘失败") : item.missing), true);
}

// ==================== 原生文件 IO ====================

#ifdef Q_OS_WIN

bool UdpSaveWorker::openNative(OutputFile &f, const QString &path)
{
    f.usingWin32 = true;
    HANDLE h = ::CreateFileW(reinterpret_cast<const wchar_t *>(path.utf16()),
                             GENERIC_WRITE, FILE_SHARE_READ, nullptr,
                             CREATE_ALWAYS,
                             FILE_ATTRIBUTE_NORMAL | FILE_FLAG_OVERLAPPED
                                 | FILE_FLAG_SEQUENTIAL_SCAN,
                             nullptr);
    f.handle = (h == INVALID_HANDLE_VALUE) ? nullptr : h;
    return f.handle != nullptr;
}

bool UdpSaveWorker::preallocateNative(OutputFile &f, qint64 size)
{
    if (!f.handle || size <= 0)
        return false;
    HANDLE h = static_cast<HANDLE>(f.handle);
    LARGE_INTEGER li;
    li.QuadPart = size;
    if (!::SetFilePointerEx(h, li, nullptr, FILE_BEGIN))
        return false;
    return ::SetEndOfFile(h) != FALSE;
}

bool UdpSaveWorker::writeNative(OutputFile &f, qint64 offset, const char *data, qint64 len)
{
    if (!f.handle)
        return false;
    HANDLE h = static_cast<HANDLE>(f.handle);
    const char *p = data;
    qint64 remaining = len;

    while (remaining > 0) {
        const DWORD chunk = static_cast<DWORD>(qMin<qint64>(remaining, kWriteChunkBytes));
        OVERLAPPED ov;
        std::memset(&ov, 0, sizeof(ov));
        ov.Offset     = static_cast<DWORD>(static_cast<quint64>(offset) & 0xFFFFFFFFu);
        ov.OffsetHigh = static_cast<DWORD>((static_cast<quint64>(offset) >> 32) & 0xFFFFFFFFu);

        DWORD written = 0;
        if (!::WriteFile(h, p, chunk, &written, &ov)) {
            const DWORD err = ::GetLastError();
            if (err != ERROR_IO_PENDING)
                return false;
            if (!::GetOverlappedResult(h, &ov, &written, TRUE))
                return false;
        }
        if (written == 0)
            return false;
        p         += written;
        offset    += written;
        remaining -= written;
    }
    return true;
}

void UdpSaveWorker::closeNative(OutputFile &f)
{
    if (f.handle) {
        ::CloseHandle(static_cast<HANDLE>(f.handle));
        f.handle = nullptr;
    }
}

#else // !Q_OS_WIN

bool UdpSaveWorker::openNative(OutputFile &f, const QString &path)
{
    f.usingWin32 = false;
    QFile *qf = new QFile(path);
    if (!qf->open(QIODevice::WriteOnly)) {
        delete qf;
        return false;
    }
    f.qtFile = qf;
    return true;
}

bool UdpSaveWorker::preallocateNative(OutputFile &f, qint64 size)
{
    QFile *qf = static_cast<QFile *>(f.qtFile);
    return qf && qf->resize(size);
}

bool UdpSaveWorker::writeNative(OutputFile &f, qint64 offset, const char *data, qint64 len)
{
    QFile *qf = static_cast<QFile *>(f.qtFile);
    if (!qf)
        return false;
    if (!qf->seek(offset))
        return false;
    const char *p = data;
    qint64 remaining = len;
    while (remaining > 0) {
        const qint64 n = qf->write(p, remaining);
        if (n <= 0)
            return false;
        p += n;
        remaining -= n;
    }
    return true;
}

void UdpSaveWorker::closeNative(OutputFile &f)
{
    QFile *qf = static_cast<QFile *>(f.qtFile);
    if (qf) {
        qf->close();
        delete qf;
        f.qtFile = nullptr;
    }
}

#endif // Q_OS_WIN

// ==================== 磁盘空间/统计 ====================

void UdpSaveWorker::checkDiskSpace()
{
    QString dir;
    {
        QMutexLocker lock(&m_mutex);
        dir = m_dir;
    }
    m_diskChecked.store(true);

    if (dir.isEmpty()) {
        m_freeDiskBytes.store(-1);
        m_lowSpace.store(false);
        return;
    }

    if (!QFileInfo(dir).isDir() && !QDir().mkpath(dir)) {
        const bool prev = m_lowSpace.exchange(true);
        m_freeDiskBytes.store(-1);
        if (!prev)
            logFromWorker(QString::fromUtf8(
                "UDP SAVE: 保存目录不可创建/不可用 %1, 暂停落盘").arg(dir), true);
        return;
    }

    QStorageInfo si(dir);
    const qint64 free = (si.isValid() && si.isReady()) ? si.bytesAvailable() : -1;
    m_freeDiskBytes.store(free);

    const bool low = (free >= 0 && free < m_minFreeBytes);
    const bool prev = m_lowSpace.exchange(low);
    if (low && !prev) {
        logFromWorker(QString::fromUtf8(
            "UDP SAVE: 磁盘剩余空间不足 (剩余 %1, 下限 %2), 暂停接收落盘")
            .arg(formatBytes(free)).arg(formatBytes(m_minFreeBytes)), true);
    } else if (!low && prev) {
        logFromWorker(QString::fromUtf8(
            "UDP SAVE: 磁盘剩余空间恢复 (%1), 继续接收落盘").arg(formatBytes(free)), false);
    }
}

void UdpSaveWorker::logStats(bool force)
{
    Stats s = stats();
    {
        QMutexLocker lock(&m_mutex);
        if (!m_statsDirty && !force && s.pendingBytes == 0)
            return;
        m_statsDirty = false;
    }

    const bool isError = (s.rejected > 0) || s.lowSpace;
    logFromWorker(QString::fromUtf8(
        "UDP SAVE queued=%1 written=%2 pending=%3 items=%4 files=%5 incomplete=%6 "
        "errors=%7 rejected=%8 dropped=%9 free=%10")
        .arg(formatBytes(s.queuedBytes), formatBytes(s.writtenBytes),
             formatBytes(s.pendingBytes))
        .arg(s.pendingItems).arg(s.filesWritten).arg(s.filesIncomplete)
        .arg(s.writeErrors).arg(s.rejected).arg(formatBytes(s.rejectedBytes),
                                                formatBytes(s.freeDiskBytes)),
        isError);
}

void UdpSaveWorker::logFromWorker(const QString &msg, bool isError)
{
    if (onLog)
        onLog(msg, isError);
}
