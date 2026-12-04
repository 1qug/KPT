#ifndef UDP_SAVE_WORKER_H
#define UDP_SAVE_WORKER_H
// ============================================================================
// UdpSaveWorker — UDP 接收数据的独立写盘线程 (有界队列 + 直写 + 丢弃统计)
//
// 背景: 万兆(10G, 约 1.25 GB/s)级 UDP 数据需要持续落盘。接收线程把整块缓冲的
//       所有权 move 入队 (不复制、不隐式共享), 真正的文件 IO 在本类工作线程完成;
//       写完/失败后通过 onBlockReturned 把缓冲 move 回接收端缓冲池。
//
// 队列:
//   - 按字节数设上限 (类默认 2 GiB; 启动时按落盘块大小保证 ≥ 块+512 MiB,
//     默认块 8 GiB → 队列 8.5 GiB)。超过上限时:
//       * 原始数据块 (enqueueBlock): 最多等待 1.5s 腾出空间 (背压), 超时丢弃并计数;
//       * 会话分块   (writeAt)     : 立即拒绝并计数 —— 不让逐帧写入卡住接收线程。
//   - 这样即使磁盘慢于网络, 进程内存也有上界, 不会无界增长到 OOM。
//
// 写盘:
//   - Windows: CreateFileW(FILE_FLAG_OVERLAPPED|FILE_FLAG_SEQUENTIAL_SCAN) +
//     WriteFile/GetOverlappedResult 直接写, 不经过 Qt 文件层; 文件按已知大小预分配。
//   - 其它平台: QFile 顺序写 (编译兜底)。
//
// 会话文件 (file_start/file_end 协议):
//   - 边收边写: 数据块按 offset 直接写入 <name>.part, 内存中不再缓存整文件;
//   - 收尾时由 UdpReceiver 计算缺块区间:
//       * 完整 → <name>.part 改名为 <name>;
//       * 残缺 → 改名为 <name>.incomplete, 并写 <name>.missing.txt 记录缺块区间。
//     因此正常文件名只会在数据完整时出现, 残缺文件不会被误当成正常文件。
//
// 统计/告警 (每秒一次):
//   queued/written/pending/items/files/incomplete/errors/rejected/dropped/free。
//   rejected>0 或磁盘剩余空间低于阈值时以 error 级别上报。
//
// 线程模型:
//   - enqueueBlock/openFile/writeAt/closeFile/setDirectory 可从任意线程调用;
//   - 文件句柄表、队列只在写盘线程/锁内访问;
//   - 回调 onLog / onDrained 在写盘线程触发, 上层须自行切回目标线程。
// ============================================================================

#include <QByteArray>
#include <QMutex>
#include <QString>
#include <QWaitCondition>

#include <atomic>
#include <cstdint>
#include <deque>
#include <functional>
#include <map>
#include <memory>
#include <thread>

class UdpSaveWorker
{
public:
    struct Stats {
        qint64 queuedBytes    = 0;   ///< 累计入队字节
        qint64 writtenBytes   = 0;   ///< 累计写盘成功字节
        qint64 pendingBytes   = 0;   ///< 当前队列积压字节
        qint64 pendingItems   = 0;   ///< 当前队列积压条目数
        qint64 writeErrors    = 0;   ///< 写盘失败次数
        qint64 rejected       = 0;   ///< 因队列满/磁盘不可用被拒绝的次数
        qint64 rejectedBytes  = 0;   ///< 被拒绝的数据字节
        qint64 filesWritten   = 0;   ///< 完整写出的文件数
        qint64 filesIncomplete= 0;   ///< 残缺收尾的文件数
        qint64 freeDiskBytes  = -1;  ///< 目标卷剩余空间 (-1 = 未知)
        bool   lowSpace       = false;///< 当前是否因剩余空间不足而拒收
    };

    UdpSaveWorker();
    ~UdpSaveWorker();

    UdpSaveWorker(const UdpSaveWorker &) = delete;
    UdpSaveWorker &operator=(const UdpSaveWorker &) = delete;

    // ---- 配置 ----
    void setDirectory(const QString &dir);      ///< 保存目录 (任意线程)
    void setMaxPendingBytes(qint64 bytes);      ///< 队列字节上限 (默认 2 GiB)
    void setMinFreeBytes(qint64 bytes);         ///< 磁盘剩余空间下限 (默认 10 GiB)

    // ---- 入队 (任意线程; 返回 false 表示被丢弃) ----
    /// @param data        输入/输出; 接受时 move 走 (缓冲所有权转移给写线程)
    /// @param blockId     诊断用块号
    /// @param packetCount 本块内合法 ADC 包数 (诊断用)
    /// @return false = 拒绝, data 保持不变
    bool enqueueBlock(const QString &fileName, QByteArray &data,
                      quint64 blockId, qint64 packetCount);
    bool openFile(uint32_t transferId, const QString &fileName, qint64 totalSize);
    bool writeAt(uint32_t transferId, qint64 offset, const QByteArray &data);
    void closeFile(uint32_t transferId, const QString &fileName,
                   bool complete, const QString &missingInfo);

    // ---- 排空/停止 ----
    /// @brief 请求在队列排空且静默 500ms 后回调 onDrained (一次)
    void requestDrain();
    /// @brief 取消尚未触发的排空请求 (新一轮 START 时清除上一轮遗留请求)
    void cancelDrain();
    bool idle();
    qint64 pendingBytes();
    Stats stats();

    /// @brief 停止线程: 先把队列里剩余数据写完, 再退出 (可能耗时)
    void stop();

    // ---- 回调 (写盘线程触发) ----
    std::function<void(const QString &msg, bool isError)> onLog;
    std::function<void()> onDrained;
    /// 块写成功 (blockId, 字节数, ADC 包数) —— 供逐包诊断标记 WRITTEN
    std::function<void(quint64, qint64, qint64)> onBlockWritten;
    /// 块写失败 (blockId, 原因)
    std::function<void(quint64, const QString &)> onBlockFailed;
    /// 块处理完毕 (成功或失败) 归还缓冲: (blockId, move 回来的缓冲数据)
    std::function<void(quint64, QByteArray)> onBlockReturned;

private:
    enum class Kind { Block, Open, WriteAt, Close };

    struct Item {
        Kind      kind = Kind::Block;
        QString   fileName;
        QString   dir;
        QByteArray data;
        qint64    size      = 0;
        qint64    offset    = 0;
        uint32_t  transferId= 0;
        qint64    totalSize = -1;
        bool      complete  = false;
        QString   missing;
        quint64   blockId   = 0;   ///< 诊断用块号
        qint64    packetCount = 0; ///< 本块内合法 ADC 包数
    };

    struct OutputFile {
        QString  originalName;
        QString  finalPath;
        QString  partPath;
        qint64   totalSize   = -1;
        qint64   maxEnd      = 0;
        qint64   received    = 0;
        bool     opened      = false;
        bool     writeFailed = false;
        bool     usingWin32  = false;
#ifdef Q_OS_WIN
        void    *handle      = nullptr;   ///< HANDLE
#else
        void    *qtFile      = nullptr;   ///< QFile*
#endif
    };

    void run();
    void process(Item &item);
    void processBlock(Item &item);
    void processOpen(const Item &item);
    void processWriteAt(const Item &item);
    void processClose(const Item &item);
    void finalizeOutput(uint32_t tid, bool complete, const QString &missingInfo);

    bool openNative(OutputFile &f, const QString &path);
    bool preallocateNative(OutputFile &f, qint64 size);
    bool writeNative(OutputFile &f, qint64 offset, const char *data, qint64 len);
    void closeNative(OutputFile &f);

    bool enqueueItem(Item &&item, qint64 costBytes, bool waitWhenFull,
                     QByteArray *moveData = nullptr);
    void rejectLocked(qint64 bytes, bool isError, const QString &what);
    void checkDiskSpace();
    void logStats(bool force);
    void logFromWorker(const QString &msg, bool isError);

    // ---- 线程/队列 ----
    std::thread       m_thread;
    QMutex            m_mutex;
    QWaitCondition    m_cv;
    std::deque<Item>  m_queue;
    QString           m_dir;
    qint64            m_maxPendingBytes = 2LL * 1024 * 1024 * 1024;
    qint64            m_minFreeBytes    = 10LL * 1024 * 1024 * 1024;
    qint64            m_pendingBytes    = 0;
    qint64            m_queuedBytes     = 0;
    qint64            m_writtenBytes    = 0;
    qint64            m_writeErrors     = 0;
    qint64            m_rejected        = 0;
    qint64            m_rejectedBytes   = 0;
    qint64            m_filesWritten    = 0;
    qint64            m_filesIncomplete = 0;
    qint64            m_lastEnqueueMs   = 0;
    qint64            m_lastRejectLogMs = 0;
    bool              m_statsDirty      = false;
    bool              m_drainRequested  = false;
    bool              m_stop            = false;
    bool              m_writing         = false;

    // ---- 跨线程只读状态 ----
    std::atomic<bool>  m_lowSpace{false};
    std::atomic<qint64> m_freeDiskBytes{-1};
    std::atomic<bool>  m_diskChecked{false};

    // ---- 仅写盘线程访问 ----
    std::map<uint32_t, std::unique_ptr<OutputFile>> m_files;
    qint64 m_lastLogMs  = 0;
    qint64 m_lastDiskMs = 0;
};

#endif // UDP_SAVE_WORKER_H
