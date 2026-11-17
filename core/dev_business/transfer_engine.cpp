// ============================================================================
// KST TransferEngine 实现 — 文件下载/上注管线引擎
// ============================================================================
//
// ## 职责
//   - 下载管线: 发 FILE_DOWNLOAD → 收数据帧写磁盘 → SHA256 校验
//   - 上注分块管线: 分块读文件 → TokenBucket 限速 → 编码数据帧 (波形上注复用)
//   - 中止传输: 清理文件句柄、通知设备 STOP
//
// ## 设计
//   本类不是 QObject — 状态变更和进度通知通过回调钩子推送。
//   发送控制帧命令通过 requestCommand 钩子委托给 RequestManager。
//   编码数据帧通过 encodeDataFrame 钩子委托给 IProtocol。
//
// ## 数据流关键路径
//
//   [下载路径] startDownload → requestCommand(FILE_DOWNLOAD)
//     → handleDownloadResponse → processFileData (写磁盘, 报告进度)
//     → onDownloadComplete (SHA256 异步校验)
//
//   [上注路径] startUploadTransfer
//     → onUploadChunk (Timer 驱动分块读取 → encodeDataFrame → onSendToDevice)
//
// NOTE: 若编译报错 m_alive 未声明，请在 transfer_engine.h 的 private 区域添加:
//       std::shared_ptr<std::atomic<bool>> m_alive;
// ============================================================================
#include "transfer_engine.h"
#include "verify/decoder.h"
#include <QCoreApplication>
#include <QDateTime>
#include <QDir>
#include <QFileInfo>
#include <cstdlib>

// ============================================================================
// 常量 — 千兆网口 (125MB/s 线速) + 嵌入式设备内存预算
// ============================================================================
static constexpr int     GIGABIT_SPEED   = 125LL * 1024 * 1024; ///< 千兆线速 125 MB/s (TokenBucket 上限)
static constexpr int64_t CHUNK_SIZE      = 1LL * 1024 * 1024;   ///< 默认分块 1MB (千兆 ~8.4ms/块)
static constexpr int     DEFAULT_TIMEOUT = 5000;                 ///< 通用命令超时 5s

// ---------------------------------------------------------------------------
// [L4-TE] 解析数据串首个逗号字段为 int64 (如 "file_size" 字段).
// NOTE: 字段以逗号分隔; 只取首字段, 忽略后续内容. 解析失败返回 ok=false.
// ---------------------------------------------------------------------------
static int64_t parseFirstFieldInt64(const std::string &data, bool &ok)
{
    ok = false;
    std::string field = data;
    size_t pos = data.find(',');
    if (pos != std::string::npos) {
        field = data.substr(0, pos);
    }
    if (field.empty()) return 0;

    char *end = nullptr;
    long long v = std::strtoll(field.c_str(), &end, 10);
    if (end != field.c_str() && *end == '\0') {
        ok = true;
        return static_cast<int64_t>(v);
    }
    return 0;
}

// ============================================================================
// 构造/析构
// ============================================================================

// ---------------------------------------------------------------------------
// [L4-TE] 构造：初始化 m_alive 存活标记。
// NOTE: m_alive 是 shared_ptr<atomic<bool>>，由 onDownloadComplete 中
//       verifyFileAsync 的 lambda 捕获，用于在后台线程回调排队到主线程后
//       检查 this 是否已被析构。
// ---------------------------------------------------------------------------
TransferEngine::TransferEngine()
{
    m_alive = std::make_shared<std::atomic<bool>>(true);
}

// ---------------------------------------------------------------------------
// [L4-TE] 析构：标记对象已死 (防止异步回调在销毁后访问)、中止当前传输、
// 清理定时器。
// Flow: m_alive→false → abortTransfer → delete m_ulTicker
// ---------------------------------------------------------------------------
TransferEngine::~TransferEngine()
{
    m_alive->store(false, std::memory_order_release);
    abortTransfer();
    delete m_ulTicker;
    m_ulTicker = nullptr;
}

// ============================================================================
// 配置
// ============================================================================

// ---------------------------------------------------------------------------
// [L4-TE] 设置文件存储根目录 (下载文件写入位置)，目录不存在则自动创建。
// Flow: caller → mkpath → m_storageDir
// ---------------------------------------------------------------------------
void TransferEngine::setStorageDir(const QString &dir)
{
    m_storageDir = dir;
    QDir().mkpath(m_storageDir);
}

// ============================================================================
// 下载
// ============================================================================

// ---------------------------------------------------------------------------
// [L4-TE] 校验路径、设状态、发 FILE_DOWNLOAD 控制帧。
// Flow: caller → validatePath → requestCommand(FILE_DOWNLOAD)
//       → handleDownloadResponse (异步回调)
// NOTE: fileSize 由调用方 (DeviceService) 从缓存中获取后传入。
// ---------------------------------------------------------------------------
void TransferEngine::startDownload(const std::string &filename, int64_t fileSize)
{
    if (!validatePath(filename)) {
        if (onLog) onLog("拒绝下载: 路径非法 '" + filename + "'");
        if (onError) onError(comm::ErrorCode::PATH_INVALID, "下载路径非法: " + filename);
        return;
    }

    m_dlFilename = filename;
    m_dlReceived = 0;
    m_dlFileSize = fileSize;

    m_dlActive = true;

    // file_download <path>,<offset>,<length>
    std::string data = "\"" + filename + "\",0,-1";  // offset=0, length=-1 表示全部

    if (requestCommand) {
        requestCommand("file_download", data,
            [this](comm::ErrorCode code, const std::string &data) {
                handleDownloadResponse(code, data);
            }, DEFAULT_TIMEOUT * 6);  // 大文件列表场景放宽
    }
}

// ---------------------------------------------------------------------------
// [L4-TE] 处理下载应答：提取 file_size、创建本地 QFile、启动接收计时器。
// Flow: requestCommand 回调 → handleDownloadResponse → 打开 m_dlFile 写入
// ---------------------------------------------------------------------------
void TransferEngine::handleDownloadResponse(comm::ErrorCode code, const std::string &data)
{
    if (code != comm::ErrorCode::OK) {
        m_dlActive = false;
        if (onLog) onLog("DOWNLOAD 失败");
        if (onTransferDone) onTransferDone(m_dlFilename, false);
        return;
    }

    // 响应数据首个字段 = file_size (字节)
    bool ok = false;
    int64_t size = parseFirstFieldInt64(data, ok);
    if (ok) {
        m_dlFileSize = size;
    }

    // 创建本地文件
    QString path = safePath(m_dlFilename);
    m_dlFilePath = path;
    m_dlFile = new QFile(path);
    if (!m_dlFile->open(QIODevice::WriteOnly)) {
        if (onLog) onLog("无法创建文件: " + path.toStdString());
        delete m_dlFile; m_dlFile = nullptr;
        m_dlActive = false;
        if (onTransferDone) onTransferDone(m_dlFilename, false);
        return;
    }

    m_dlTimer.start();
    if (onLog) onLog("开始接收: " + m_dlFilename + " (" + std::to_string(m_dlFileSize) + " bytes)");
}

// ---------------------------------------------------------------------------
// [L4-TE] 将收到的数据块写入打开的文件句柄，报告进度，检测收完状态。
// Flow: DeviceService → processFileData → QFile::write → onProgress 回调
//       收完后等待异步 onDownloadComplete
// NOTE: 不在此处结束下载——切换到 Idle 在 onDownloadComplete 中异步完成。
// ---------------------------------------------------------------------------
void TransferEngine::processFileData(const comm::DataFrame &frame)
{
    if (!m_dlFile) return;

    qint64 toWrite = std::min(static_cast<int64_t>(frame.data.size()),
                              m_dlFileSize - m_dlReceived);
    if (toWrite <= 0) return;

    qint64 written = m_dlFile->write(reinterpret_cast<const char*>(frame.data.data()), toWrite);
    if (written < 0) {
        if (onLog) onLog("磁盘写入失败: " + m_dlFilename);
        abortTransfer();
        return;
    }
    m_dlReceived += written;

    if (onProgress) {
        onProgress(makeProgress(m_dlFilename, m_dlReceived, m_dlFileSize, m_dlTimer));
    }

    // 收完 → 等待 DeviceService 调用 onDownloadComplete
    if (m_dlReceived >= m_dlFileSize) {
        m_dlFile->close();
        delete m_dlFile; m_dlFile = nullptr;
    }
}

// ---------------------------------------------------------------------------
// [L4-TE] 下载完成回调 (由 DeviceService 在收到 DATA_COMPLETE 后调用)。
// Flow: DeviceService (解析 DATA_COMPLETE 帧) → onDownloadComplete(sha256, success)
//       → 若 success && sha256 非空 → Decoder::verifyFileAsync (后台线程)
//         → QMetaObject::invokeMethod 排队到主线程
//         → 检查 m_alive (防 this 已析构)
//         → shaOk → onTransferDone(true)
//         → !shaOk → QFile::remove → onTransferDone(false)
//       → 若 success && sha256 为空 → onTransferDone(true)
//       → 若 !success → QFile::remove → onTransferDone(false)
// ---------------------------------------------------------------------------
void TransferEngine::onDownloadComplete(const std::string &sha256, bool success)
{
    // 确保文件句柄已关闭 (设备可能在数据帧未发完时提前发 DATA_COMPLETE)
    if (m_dlFile) {
        if (m_dlFile->isOpen()) m_dlFile->close();
        delete m_dlFile;
        m_dlFile = nullptr;
    }

    if (!success) {
        if (onLog) onLog("传输异常结束: " + m_dlFilename);
        QFile::remove(m_dlFilePath);
        m_dlActive = false;
        if (onTransferDone) onTransferDone(m_dlFilename, false);
        return;
    }

    // SHA256 校验 (方案B: 不重传)
    if (!sha256.empty()) {
        std::string filePath = m_dlFilePath.toStdString();
        std::string filename = m_dlFilename;
        auto        alive    = m_alive;

        Decoder::verifyFileAsync(filePath, sha256,
            [this, alive, filename, filePath = m_dlFilePath](bool shaOk) {
                // Worker thread → marshal 到主线程 (通过 qApp 上下文, 避免 this 悬空)
                QMetaObject::invokeMethod(QCoreApplication::instance(),
                    [this, alive, filename, filePath, shaOk]() {
                        if (!alive->load(std::memory_order_acquire)) return;

                        if (shaOk) {
                            if (onLog) onLog("传输完成: " + filename + " (SHA256 OK)");
                            m_dlActive = false;
                            if (onTransferDone) onTransferDone(filename, true);
                        } else {
                            if (onLog) onLog("SHA256校验失败: " + filename);
                            QFile::remove(filePath);
                            m_dlActive = false;
                            if (onTransferDone) onTransferDone(filename, false);
                        }
                    }, Qt::QueuedConnection);
            });
        return;
    }

    // 空 SHA256 — 跳过校验, 直接标记成功
    m_dlActive = false;
    if (onTransferDone) onTransferDone(m_dlFilename, true);
}

// ---------------------------------------------------------------------------
// [L4-TE] 关闭并删除下载文件句柄 (由 DeviceService 在 DATA_COMPLETE 前调用)
// ---------------------------------------------------------------------------
void TransferEngine::closeDownloadFile()
{
    if (m_dlFile) {
        if (m_dlFile->isOpen()) m_dlFile->close();
        delete m_dlFile;
        m_dlFile = nullptr;
    }
}

// ---------------------------------------------------------------------------
// [L4-TE] 直接启动上注分块管线 (波形上注复用)
// ---------------------------------------------------------------------------
void TransferEngine::startUploadTransfer(const std::string &filename)
{
    m_ulFilename = filename;
    startUploadTransfer();
}

// ============================================================================
// 上注
// ============================================================================

// ---------------------------------------------------------------------------
// [L4-TE] 打开本地文件、创建 TokenBucket 限速器、启动定时驱动分块泵。
// Flow: caller → startUploadTransfer → 打开 QFile
//       → 创建 TokenBucket(GIGABIT_SPEED) → 启动 m_ulTicker 定时器 → onUploadChunk 触发
// NOTE: TransferEngine 非 QObject, QTimer 以无父对象方式创建, lambda 连接。
//       析构时 delete m_ulTicker 前已通过 abortTransfer() 停止定时器。
// ---------------------------------------------------------------------------
void TransferEngine::startUploadTransfer()
{
    QString path = m_storageDir + "/" + QString::fromStdString(m_ulFilename);

    m_ulFile = new QFile(path);
    if (!m_ulFile->open(QIODevice::ReadOnly)) {
        if (onLog) onLog("无法打开: " + m_ulFilename);
        delete m_ulFile; m_ulFile = nullptr;
        m_ulActive = false;
        return;
    }

    m_ulSent = 0;
    m_ulBucket = std::make_unique<TokenBucket>(GIGABIT_SPEED);

    if (!m_ulTicker) {
        m_ulTicker = new QTimer();
        QObject::connect(m_ulTicker, &QTimer::timeout, [this]() {
            onUploadChunk();
        });
    }

    m_ulTimer.start();
    m_ulTicker->start(1);  // 立即触发第一次
    if (onLog) onLog("开始上传: " + m_ulFilename);
}

// ---------------------------------------------------------------------------
// [L4-TE] Qt 定时器槽位：从文件读取分块 (受 TokenBucket 限速)，编码数据帧，
// 通过 onSendToDevice 发送。
// Flow: m_ulTicker timeout → onUploadChunk → TokenBucket::consume → QFile::read
//       → encodeDataFrame 回调 → onSendToDevice → onProgress
// NOTE: 最后一个分块发送后清理文件句柄、bucket、ticker 并置 m_ulActive=false。
// ---------------------------------------------------------------------------
void TransferEngine::onUploadChunk()
{
    if (!m_ulFile || !onSendToDevice) { if (m_ulTicker) m_ulTicker->stop(); return; }

    qint64 allowed = m_ulBucket->consume(CHUNK_SIZE);
    if (allowed <= 0) { m_ulTicker->start(1); return; }

    qint64 toRead = std::min(allowed, m_ulFileSize - m_ulSent);
    QByteArray buf(static_cast<int>(toRead), Qt::Uninitialized);
    qint64 nread = m_ulFile->read(buf.data(), toRead);
    if (nread <= 0) { m_ulTicker->stop(); return; }
    buf.resize(static_cast<int>(nread));

    // 编码数据帧
    if (encodeDataFrame) {
        QByteArray frame = encodeDataFrame(1, m_ulSent, buf);
        onSendToDevice(frame);
    }

    m_ulSent += nread;

    if (onProgress) {
        onProgress(makeProgress(m_ulFilename, m_ulSent, m_ulFileSize, m_ulTimer));
    }

    if (m_ulSent >= m_ulFileSize) {
        m_ulFile->close(); delete m_ulFile; m_ulFile = nullptr;
        m_ulBucket.reset();
        m_ulTicker->stop();
        m_ulActive = false;
        if (onTransferDone) onTransferDone(m_ulFilename, true);
        if (onLog) onLog("上传完成: " + m_ulFilename);
        return;
    }
    m_ulTicker->start(std::max(1, static_cast<int>(CHUNK_SIZE * 1000 / GIGABIT_SPEED)));
}

// ============================================================================
// 中止
// ============================================================================

// ---------------------------------------------------------------------------
// [L4-TE] 紧急停止：关闭并删除打开的文件句柄、停止 ticker、重置上传 bucket、
// 通知设备 STOP (fire-and-forget)。
// Flow: caller → 清理 m_dlFile / m_ulFile → 停止 m_ulTicker → 重置 m_ulBucket
//       → requestCommand STOP (不等待响应) → m_dlActive=m_ulActive=false
// NOTE: 设备 STOP 命令为 fire-and-forget (nullptr callback, 1000ms timeout)
//       ——我们不等响应直接清理本地状态。
//       playback 回读管线清理由 DeviceService 负责, 本类不处理。
// ---------------------------------------------------------------------------
void TransferEngine::abortTransfer()
{
    // 清理下载
    if (m_dlFile && m_dlFile->isOpen()) { m_dlFile->close(); }
    delete m_dlFile; m_dlFile = nullptr;
    if (!m_dlFilePath.isEmpty()) { QFile::remove(m_dlFilePath); m_dlFilePath.clear(); }

    // 清理上传
    if (m_ulTicker) { m_ulTicker->stop(); }
    if (m_ulFile && m_ulFile->isOpen()) m_ulFile->close();
    delete m_ulFile; m_ulFile = nullptr;
    m_ulBucket.reset();

    // 通知设备中止 (fire-and-forget, 不等待响应)
    if (requestCommand) {
        if (m_dlActive) {
            requestCommand("file_download_stop", std::string(), nullptr, 1000);
        }
        if (m_ulActive) {
            requestCommand("file_upload_stop", std::string(), nullptr, 1000);
        }
    }

    m_dlActive = false;
    m_ulActive = false;
    if (onLog) onLog("传输已中止");
}

// ============================================================================
// 辅助方法
// ============================================================================

// ---------------------------------------------------------------------------
// [L4-TE] 检查文件名中是否含路径穿越字符 (.., /, \) — 客户端侧防御。
// Flow: caller → validatePath → bool (true = 安全)
// NOTE: 这是客户端侧路径穿越防御，设备端也应独立校验路径。
// ---------------------------------------------------------------------------
bool TransferEngine::validatePath(const std::string &filename) const
{
    return !filename.empty()
        && filename.find("..") == std::string::npos
        && filename.find('/')  == std::string::npos
        && filename.find('\\') == std::string::npos;
}

// ---------------------------------------------------------------------------
// [L4-TE] 构造安全的本地文件路径：剥离穿越字符 / 目录分隔符，加时间戳后缀防冲突。
// Flow: caller → safePath → 清除 ".." 和目录符 → m_storageDir + "/" + sanitized + "." + timestamp
// ---------------------------------------------------------------------------
QString TransferEngine::safePath(const std::string &filename) const
{
    QString base = QString::fromStdString(filename);
    base.replace("..", "").replace("/", "_").replace("\\", "_");
    return m_storageDir + "/" + base + "." +
           QString::number(QDateTime::currentMSecsSinceEpoch());
}

// ---------------------------------------------------------------------------
// [L4-TE] 根据当前传输指标构造 Progress 结构体：文件名、已传/总字节、
// 百分比、速率 (Mbps)、预估剩余秒数。
// Flow: caller → makeProgress → 计算 pct / speed_mbps / remain_sec → return Progress
// ---------------------------------------------------------------------------
comm::Progress TransferEngine::makeProgress(const std::string &filename,
                                            int64_t transferred, int64_t total,
                                            const QElapsedTimer &timer) const
{
    comm::Progress p;
    p.filename    = filename;
    p.transferred = transferred;
    p.total       = total;
    p.pct         = total > 0 ? static_cast<int>(transferred * 100 / total) : 0;

    qint64 elapsed = timer.elapsed();
    if (elapsed > 0) {
        p.speed_mbps = (transferred / 1048576.0) / (elapsed / 1000.0);
        p.remain_sec = p.speed_mbps > 0
                           ? static_cast<int64_t>((total - transferred) / (p.speed_mbps * 1048576.0))
                           : 0;
    }
    return p;
}
