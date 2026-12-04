#pragma once
// ============================================================================
// AdcLinkMonitorPage — ADC 链路监控 (方案 A)
//
// 曲线对比"两边的逻辑帧号":
//   1) 板端: ADC:STATUS? 回执的累计 points / N 推算的逻辑帧号 (发送进度);
//   2) 上位机: 64 B 应用头逐帧核对后"累计完整收齐的帧数"(所有片都到齐才计数),
//      以及 socket 已收到的最高帧号 (辅助)。
//
// 差值 = 板端已发帧数 - 上位机完整收齐帧数; 丢任意一片该帧不计入, 差值永久增大,
// 因此差值曲线直接反映"UDP 数据是否完整进入缓存"。
// 数据来源:
//   - 板端: DeviceController::adcStatusReceived (1Hz 轮询 ADC:STATUS?);
//   - 上位机: DeviceController::udpLinkSample (UdpCaptureDiag 每秒采样)。
// ============================================================================
#include <QWidget>
#include <QVariantMap>
#include <QVector>
#include <QPointF>

class QLabel;
class LinkChartWidget;

class AdcLinkMonitorPage : public QWidget
{
    Q_OBJECT
public:
    explicit AdcLinkMonitorPage(QWidget *parent = nullptr);
    ~AdcLinkMonitorPage() override;

public slots:
    /// @brief ADC:START: 清零曲线, 重新取板端/主机基线
    void startRun();
    /// @brief ADC:STOP: 停止本轮 (保留曲线, 仍接收 STOP 回执的最终值)
    void stopRun();
    /// @brief 板端 ADC 状态回执 (points/packets/N/F/capture/cfg_seq)
    void onAdcStatus(const QVariantMap &status);
    /// @brief 上位机每秒采样 (max_frame/max_complete/missing_final/...)
    void onHostSample(const QVariantMap &sample);

private:
    void updateStats(const QString &note = QString());
    quint64 counterDelta(quint64 now, quint64 prev, bool &ok) const;
    /// @brief 按时间线性插值主机完整帧数曲线 (消除板端/主机 1Hz 采样相位差)
    double hostFramesAt(double t) const;
    /// @brief 按时间线性插值板端帧数 (用于锚点时刻对齐)
    double boardFramesAt(double t) const;

    LinkChartWidget *m_chart = nullptr;
    QLabel *m_stats = nullptr;

    qint64  m_runStartUtcMs = 0;
    bool    m_runActive = false;

    // ---- 板端 ----
    bool    m_boardBaseValid = false;
    quint64 m_lastPoints = 0;
    quint64 m_lastPackets = 0;
    quint64 m_pointsAccum = 0;
    quint64 m_packetsAccum = 0;
    quint64 m_N = 0;
    quint64 m_F = 0;
    double  m_boardFrames = 0.0;
    quint64 m_boardPackets = 0;
    qint64  m_lastStatusUtcMs = 0;
    quint32 m_boardCapture = 0;
    quint32 m_boardCfg = 0;

    // ---- 上位机 ----
    QVector<QPointF> m_hostHistory;   ///< (秒, 自锚点完整帧数) 用于与板端采样对齐插值
    bool    m_boardHasPoint = false;
    bool    m_haveDiff = false;
    double  m_diffFrames = 0.0;
    quint64 m_hostFrames = 0;
    quint64 m_hostComplete = 0;

    // ---- 帧号连续性 / 落盘一致性 ----
    quint64 m_frameFirst = 0, m_frameLast = 0, m_framesSeen = 0;
    quint64 m_frameHoles = 0, m_firstHole = 0;
    quint64 m_framesMissingFinal = 0, m_framesPending = 0;
    quint64 m_prevFrameHoles = 0, m_prevFramesMissing = 0;
    quint64 m_emittedPackets = 0, m_queuedPackets = 0, m_writtenPackets = 0;
    quint64 m_rejectedPackets = 0, m_writeErrors = 0;
    qint64  m_pendingBytes = 0;
    quint32 m_fragmentTotal = 0;      ///< 每帧片数 (板端帧号 = Δ包数/片数)
    double  m_boardPointsFrames = 0.0;///< points/N 参考值
    quint64 m_invalidPackets = 0, m_readErrors = 0;
    quint64 m_starvedPackets = 0, m_starvedBytes = 0;

    // ---- 板端/主机基线对齐 (首个主机采样处锚定) ----
    QVector<QPointF> m_boardHistory;  ///< (秒, 板端累计帧数) 用于锚点插值
    bool    m_anchored = false;
    double  m_boardOrigin = 0.0;
    quint64 m_hostOrigin = 0;
    quint64 m_maxFrameOrigin = 0;
    quint64 m_missingFinal = 0;
    quint64 m_pendingFrags = 0;
    quint64 m_duplicates = 0;
    quint64 m_socketPackets = 0;
    quint64 m_validPackets = 0;
    quint32 m_hostCapture = 0;
    quint32 m_hostCfg = 0;

    QString m_note;
};
