#ifndef TRANSFER_ENGINE_V14_H
#define TRANSFER_ENGINE_V14_H
// ============================================================================
// KST TransferEngine — 文件下载/上注管线引擎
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
// ============================================================================
#include <QFile>
#include <QElapsedTimer>
#include <QTimer>
#include <memory>
#include <atomic>
#include <functional>
#include <string>
#include <vector>

#include "public/comm_types.h"
#include "utils/token_bucket.h"

class TransferEngine {
public:
    TransferEngine();
    ~TransferEngine();

    // ========================================================================
    // 配置
    // ========================================================================

    void setStorageDir(const QString &dir);
    void setAlive(std::shared_ptr<std::atomic<bool>> alive) { m_alive = std::move(alive); }

    // ========================================================================
    // 下载
    // ========================================================================

    /// @brief 启动下载: 创建本地文件占位, 发 FILE_DOWNLOAD 命令
    void startDownload(const std::string &filename, int64_t fileSize);

    /// @brief 接收数据帧: 写入本地文件, 报告进度
    void processFileData(const comm::DataFrame &frame);

    /// @brief 下载完成回调 (由 DeviceService 在收到 DATA_COMPLETE 后调用)
    /// @param sha256 设备报告的 SHA256, 空字符串跳过校验
    void onDownloadComplete(const std::string &sha256, bool success);

    // ========================================================================
    // 上注
    // ========================================================================

    /// @brief 中止当前传输
    void abortTransfer();

    // ========================================================================
    // 状态查询
    // ========================================================================

    bool isDownloading() const { return m_dlActive; }
    bool isUploading()   const { return m_ulActive; }
    bool isBusy()        const { return m_dlActive || m_ulActive; }

    std::string currentDlFilename() const { return m_dlFilename; }
    QString     currentDlFilePath() const { return m_dlFilePath; }
    int64_t     dlFileSize()       const { return m_dlFileSize; }

    /// @brief 关闭并删除下载文件句柄 (由 DeviceService 在 DATA_COMPLETE 前调用)
    void closeDownloadFile();

    /// @brief 直接启动上注分块管线 (波形上注复用)
    void startUploadTransfer(const std::string &filename);

    // ========================================================================
    // 回调钩子 — 由 DeviceService 在装配时设置
    // ========================================================================

    std::function<void(const QByteArray &)> onSendToDevice;   ///< 将编码好的帧写入 TCP
    std::function<void(const std::string &)> onLog;           ///< 日志输出
    std::function<void(const comm::Progress &)> onProgress;   ///< 传输进度
    std::function<void(const std::string &, bool)> onTransferDone; ///< 单文件传输完成
    std::function<void(comm::ErrorCode, const std::string &)> onError; ///< 错误通知

    /// @brief 发送文本行命令 (委托给 RequestManager)
    std::function<void(const std::string &tag, const std::string &data,
                       std::function<void(comm::ErrorCode, const std::string &)>, int)>
        requestCommand;

    /// @brief 编码数据帧 (委托给 IProtocol)
    std::function<QByteArray(uint32_t, int64_t, const QByteArray &)> encodeDataFrame;

    // ========================================================================
    // 文件列表缓存 — 供下载时查询文件大小
    // ========================================================================

    std::vector<comm::FileEntry> fileListCache;

private:
    // --- 下载响应处理器 ---
    void handleDownloadResponse(comm::ErrorCode code, const std::string &data);

    // --- 上注分块 ---
    void startUploadTransfer();
    void onUploadChunk();

    // --- 辅助 ---
    bool    validatePath(const std::string &filename) const;
    QString safePath(const std::string &filename) const;
    comm::Progress makeProgress(const std::string &filename, int64_t transferred,
                                  int64_t total, const QElapsedTimer &timer) const;

    // --- 生命周期 ---
    std::shared_ptr<std::atomic<bool>> m_alive;

    // --- 配置 ---
    QString  m_storageDir;

    // --- 下载状态 ---
    bool        m_dlActive    = false;
    std::string m_dlFilename;
    QString     m_dlFilePath;
    int64_t     m_dlFileSize  = 0;
    int64_t     m_dlReceived  = 0;
    QFile      *m_dlFile      = nullptr;
    QElapsedTimer m_dlTimer;

    // --- 上传状态 ---
    bool        m_ulActive    = false;
    std::string m_ulFilename;
    QFile      *m_ulFile      = nullptr;
    int64_t     m_ulFileSize  = 0;
    int64_t     m_ulSent      = 0;
    std::unique_ptr<TokenBucket> m_ulBucket;
    QTimer      *m_ulTicker   = nullptr;
    QElapsedTimer m_ulTimer;
};

#endif // TRANSFER_ENGINE_V14_H
