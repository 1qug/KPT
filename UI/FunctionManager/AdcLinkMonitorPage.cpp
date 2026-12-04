#include "AdcLinkMonitorPage.h"

#include <QDateTime>
#include <QLabel>
#include <QLocale>
#include <QPainter>
#include <QPainterPath>
#include <QVBoxLayout>

// ============================================================================
// LinkChartWidget — 轻量自绘曲线 (不引入 QtCharts, 不增加安装包 DLL)
// ============================================================================
class LinkChartWidget : public QWidget
{
public:
    explicit LinkChartWidget(QWidget *parent = nullptr) : QWidget(parent)
    {
        setMinimumHeight(300);
        setSizePolicy(QSizePolicy::Expanding, QSizePolicy::Expanding);
    }

    void clear()
    {
        m_board.clear();
        m_host.clear();
        m_complete.clear();
        m_epochs.clear();
        update();
    }

    void addBoard(double t, double frames)
    {
        append(m_board, t, frames);
        update();
    }

    /// complete = 自锚点完整帧数, maxFrame = 自锚点 socket 最高帧号
    /// pendingFrames/newHoles/newMissingFrames 供底部"帧连续性"色带使用
    void addHost(double t, double complete, double maxFrame,
                 int pendingFrames, int newHoles, int newMissingFrames)
    {
        append(m_host, t, complete);
        append(m_complete, t, maxFrame);
        m_epochs.append(Epoch{ t, pendingFrames, newHoles, newMissingFrames });
        if (m_epochs.size() > 20000)
            m_epochs.remove(0, 5000);
        update();
    }

protected:
    void paintEvent(QPaintEvent *) override
    {
        QPainter p(this);
        p.setRenderHint(QPainter::Antialiasing, true);
        p.fillRect(rect(), QColor(18, 22, 28));

        // 底部预留 26px 画"帧连续性"色带
        const QRectF plot = QRectF(rect()).adjusted(82, 44, -22, -72);
        if (plot.width() < 50 || plot.height() < 40)
            return;
        const QRectF strip(plot.left(), plot.bottom() + 4, plot.width(), 18);

        // 数据范围
        double xMax = 10.0;
        double yMax = 10.0;
        for (const auto *s : { &m_board, &m_host, &m_complete }) {
            for (const QPointF &pt : *s) {
                xMax = qMax(xMax, pt.x());
                yMax = qMax(yMax, pt.y());
            }
        }
        yMax *= 1.08;
        const double yMin = 0.0;
        const double xMin = 0.0;

        auto mapX = [&](double x) {
            return plot.left() + (x - xMin) / (xMax - xMin) * plot.width();
        };
        auto mapY = [&](double y) {
            return plot.bottom() - (y - yMin) / (yMax - yMin) * plot.height();
        };

        // 网格
        p.setPen(QPen(QColor(44, 52, 64), 1));
        for (int i = 0; i <= 5; ++i) {
            const double y = plot.top() + plot.height() * i / 5.0;
            p.drawLine(QPointF(plot.left(), y), QPointF(plot.right(), y));
        }
        for (int i = 0; i <= 6; ++i) {
            const double x = plot.left() + plot.width() * i / 6.0;
            p.drawLine(QPointF(x, plot.top()), QPointF(x, plot.bottom()));
        }

        // 坐标文字
        QFont small = font();
        small.setPointSizeF(qMax(7.0, small.pointSizeF() * 0.85));
        p.setFont(small);
        p.setPen(QColor(165, 175, 190));
        for (int i = 0; i <= 5; ++i) {
            const double v = yMax - (yMax - yMin) * i / 5.0;
            const double y = plot.top() + plot.height() * i / 5.0;
            p.drawText(QRectF(0, y - 11, plot.left() - 8, 22),
                       Qt::AlignRight | Qt::AlignVCenter,
                       QLocale().toString(qint64(v)));
        }
        for (int i = 0; i <= 6; ++i) {
            const double t = xMin + (xMax - xMin) * i / 6.0;
            const double x = plot.left() + plot.width() * i / 6.0;
            p.drawText(QRectF(x - 40, strip.bottom() + 4, 80, 18),
                       Qt::AlignHCenter | Qt::AlignTop,
                       QString("%1s").arg(t, 0, 'f', 0));
        }

        p.setPen(QColor(200, 210, 222));
        p.drawText(QRectF(plot.left(), 10, plot.width(), 22), Qt::AlignCenter,
                   QString::fromUtf8("逻辑帧号（自锚点起）"));
        p.drawText(QRectF(plot.left(), strip.bottom() + 24, plot.width(), 18),
                   Qt::AlignCenter, QString::fromUtf8("时间"));

        // ---- 帧连续性色带 (每秒一格) ----
        p.fillRect(strip, QColor(28, 33, 40));
        for (const Epoch &e : m_epochs) {
            double x0 = mapX(e.t);
            double x1 = mapX(e.t + 1.0);
            if (x1 <= plot.left() || x0 >= plot.right())
                continue;
            x0 = qMax(x0, plot.left());
            x1 = qMin(x1, plot.right());
            QColor c(46, 204, 113);                 // 绿: 无缺
            if (e.pending > 0)
                c = QColor(243, 156, 18);           // 橙: 乱序等待中
            if (e.newHoles > 0 || e.newMissing > 0)
                c = QColor(231, 76, 60);            // 红: 新增整帧缺失/残缺帧
            p.fillRect(QRectF(x0, strip.top(), qMax(1.0, x1 - x0), strip.height()), c);
        }
        p.setPen(QColor(150, 160, 175));
        p.drawText(QRectF(0, strip.top(), plot.left() - 8, strip.height()),
                   Qt::AlignRight | Qt::AlignVCenter, QString::fromUtf8("连续性"));

        // 色带图例 (右上角)
        {
            int lx2 = int(plot.right()) - 258;
            const int ly2 = 14;
            auto swatch = [&](const QColor &c, const QString &text) {
                p.fillRect(QRectF(lx2, ly2, 8, 8), c);
                p.setPen(QColor(170, 180, 195));
                p.drawText(lx2 + 12, ly2 + 8, text);
                lx2 += 86;
            };
            swatch(QColor(46, 204, 113), QString::fromUtf8("无缺"));
            swatch(QColor(243, 156, 18), QString::fromUtf8("等待"));
            swatch(QColor(231, 76, 60), QString::fromUtf8("缺失"));
        }

        if (m_board.isEmpty() && m_host.isEmpty() && m_complete.isEmpty()) {
            p.setPen(QColor(130, 140, 155));
            p.setFont(font());
            p.drawText(plot, Qt::AlignCenter,
                       QString::fromUtf8("等待 ADC:START / 板端 ADC:STATUS? 回执 ..."));
            return;
        }

        auto drawSeries = [&](const QVector<QPointF> &s, const QColor &color,
                              Qt::PenStyle style) {
            if (s.size() < 2)
                return;
            QPen pen(color);
            pen.setWidthF(2.0);
            pen.setStyle(style);
            p.setPen(pen);
            QPainterPath path;
            const int stride = qMax(1, int(s.size()) / 4000);
            bool first = true;
            for (int i = 0; i < s.size(); i += stride) {
                const QPointF pt(mapX(s.at(i).x()), mapY(s.at(i).y()));
                if (first) {
                    path.moveTo(pt);
                    first = false;
                } else {
                    path.lineTo(pt);
                }
            }
            if (!s.isEmpty())
                path.lineTo(mapX(s.last().x()), mapY(s.last().y()));
            p.drawPath(path);
        };

        drawSeries(m_complete, QColor(243, 156, 18), Qt::DashLine);
        drawSeries(m_host, QColor(46, 204, 113), Qt::SolidLine);
        drawSeries(m_board, QColor(64, 140, 255), Qt::SolidLine);

        // 图例 (含最新值)
        p.setFont(small);
        int lx = int(plot.left()) + 14;
        int ly = int(plot.top()) + 16;
        auto legend = [&](const QColor &c, const QString &text, bool dashed) {
            QPen pen(c);
            pen.setWidthF(3.0);
            if (dashed)
                pen.setStyle(Qt::DashLine);
            p.setPen(pen);
            p.drawLine(lx, ly, lx + 22, ly);
            p.setPen(QColor(215, 222, 232));
            p.drawText(lx + 28, ly + 5, text);
            ly += 19;
        };
        legend(QColor(64, 140, 255),
               QString::fromUtf8("板端（Δ包数/片数）  %1")
                   .arg(m_board.isEmpty() ? QStringLiteral("-")
                                          : QLocale().toString(qint64(m_board.last().y()))),
               false);
        legend(QColor(46, 204, 113),
               QString::fromUtf8("已完整入缓存帧数  %1")
                   .arg(m_host.isEmpty() ? QStringLiteral("-")
                                         : QLocale().toString(qint64(m_host.last().y()))),
               false);
        legend(QColor(243, 156, 18),
               QString::fromUtf8("socket 已收最高帧号  %1")
                   .arg(m_complete.isEmpty() ? QStringLiteral("-")
                                             : QLocale().toString(qint64(m_complete.last().y()))),
               true);
    }

private:
    static void append(QVector<QPointF> &s, double t, double v)
    {
        if (!s.isEmpty() && t < s.last().x())
            return;   // 时间倒退的样本丢弃
        s.append(QPointF(t, v));
        if (s.size() > 200000)
            s.remove(0, 50000);
    }

    struct Epoch {
        double t = 0.0;
        int pending = 0;
        int newHoles = 0;
        int newMissing = 0;
    };

    QVector<QPointF> m_board;
    QVector<QPointF> m_host;
    QVector<QPointF> m_complete;
    QVector<Epoch>   m_epochs;
};

// ============================================================================
// AdcLinkMonitorPage
// ============================================================================

AdcLinkMonitorPage::AdcLinkMonitorPage(QWidget *parent)
    : QWidget(parent)
{
    auto *layout = new QVBoxLayout(this);
    layout->setContentsMargins(6, 6, 6, 6);
    layout->setSpacing(6);

    auto *title = new QLabel(QString::fromUtf8(
        "ADC 链路监控 — 板端逻辑帧号 vs 上位机接收帧号（差值持续增大 = 数据未完整进入缓存）"),
        this);
    QFont tf = title->font();
    tf.setBold(true);
    title->setFont(tf);

    m_chart = new LinkChartWidget(this);
    m_stats = new QLabel(QString::fromUtf8("等待 ADC:START ..."), this);
    m_stats->setTextFormat(Qt::RichText);
    m_stats->setTextInteractionFlags(Qt::TextSelectableByMouse);
    m_stats->setWordWrap(true);

    layout->addWidget(title);
    layout->addWidget(m_chart, 1);
    layout->addWidget(m_stats);
}

AdcLinkMonitorPage::~AdcLinkMonitorPage() = default;

void AdcLinkMonitorPage::startRun()
{
    m_runStartUtcMs = QDateTime::currentMSecsSinceEpoch();
    m_runActive = true;

    m_boardBaseValid = false;
    m_lastPoints = m_lastPackets = 0;
    m_pointsAccum = m_packetsAccum = 0;
    m_N = m_F = 0;
    m_boardFrames = 0.0;
    m_boardPackets = 0;
    m_lastStatusUtcMs = 0;
    m_boardCapture = m_boardCfg = 0;

    m_hostHistory.clear();
    m_boardHasPoint = false;
    m_haveDiff = false;
    m_diffFrames = 0.0;
    m_hostFrames = m_hostComplete = 0;
    m_missingFinal = m_pendingFrags = m_duplicates = 0;
    m_socketPackets = m_validPackets = 0;
    m_hostCapture = m_hostCfg = 0;

    m_frameFirst = m_frameLast = m_framesSeen = 0;
    m_frameHoles = m_firstHole = 0;
    m_framesMissingFinal = m_framesPending = 0;
    m_prevFrameHoles = m_prevFramesMissing = 0;
    m_emittedPackets = m_queuedPackets = m_writtenPackets = 0;
    m_rejectedPackets = m_writeErrors = 0;
    m_pendingBytes = 0;
    m_fragmentTotal = 0;
    m_boardPointsFrames = 0.0;
    m_invalidPackets = m_readErrors = 0;
    m_starvedPackets = m_starvedBytes = 0;

    m_boardHistory.clear();
    m_anchored = false;
    m_boardOrigin = 0.0;
    m_hostOrigin = 0;
    m_maxFrameOrigin = 0;

    m_note.clear();
    if (m_chart)
        m_chart->clear();
    updateStats(QString::fromUtf8("已开始，等待板端 ADC:STATUS? 基线 ..."));
}

void AdcLinkMonitorPage::stopRun()
{
    m_runActive = false;
    if (m_note.isEmpty())
        m_note = QString::fromUtf8("采集已停止（保留曲线，等待 STOP 回执终值）");
    updateStats();
}

quint64 AdcLinkMonitorPage::counterDelta(quint64 now, quint64 prev, bool &ok) const
{
    ok = true;
    if (now >= prev)
        return now - prev;

    // 计数回退: 可能是 32 位回绕, 也可能是清零。
    if (now == 0) {
        ok = false;
        return 0;
    }
    const quint64 wrapped = (quint64(1) << 32) - prev + now;
    if (wrapped < (quint64(1) << 31))
        return wrapped;

    ok = false;
    return 0;
}

void AdcLinkMonitorPage::onAdcStatus(const QVariantMap &status)
{
    if (m_runStartUtcMs == 0)
        return;

    const qint64 nowMs = QDateTime::currentMSecsSinceEpoch();
    const quint64 points  = status.value(QStringLiteral("points")).toULongLong();
    const quint64 packets = status.value(QStringLiteral("packets")).toULongLong();
    const quint64 N       = status.value(QStringLiteral("N")).toULongLong();
    const quint64 F       = status.value(QStringLiteral("F")).toULongLong();
    m_boardCapture = status.value(QStringLiteral("capture")).toUInt();
    m_boardCfg     = status.value(QStringLiteral("cfg_seq")).toUInt();

    if (!m_boardBaseValid) {
        m_boardBaseValid = true;
        m_lastPoints = points;
        m_lastPackets = packets;
        m_N = N;
        m_F = F;
        m_lastStatusUtcMs = nowMs;
        updateStats(QString::fromUtf8("板端基线: points=%1 packets=%2 N=%3 F=%4")
                        .arg(points).arg(packets).arg(N).arg(F));
        return;
    }

    // 空闲时基线可能没有 N: 一旦拿到有效 N 直接采用, 继续用已有基线做增量
    if (N > 0 && m_N == 0) {
        m_N = N;
        m_F = F;
    } else if (N > 0 && N != m_N) {
        // 采集中配置变化: 帧号映射改变, 重新取增量基线
        m_N = N;
        m_F = F;
        m_lastPoints = points;
        m_lastPackets = packets;
        m_lastStatusUtcMs = nowMs;
        m_note = QString::fromUtf8("板端 N 变化为 %1, 增量基线已重置").arg(N);
        updateStats();
        return;
    }

    bool okPoints = false;
    bool okPackets = false;
    const quint64 dPoints = counterDelta(points, m_lastPoints, okPoints);
    const quint64 dPackets = counterDelta(packets, m_lastPackets, okPackets);
    if (!okPoints || !okPackets)
        m_note = QString::fromUtf8("板端计数清零/异常回退, 已重新取基线");

    m_lastPoints = points;
    m_lastPackets = packets;
    m_pointsAccum += dPoints;
    m_packetsAccum += dPackets;
    m_lastStatusUtcMs = nowMs;

    // 板端帧号优先用 Δ包数 / 每帧片数 (板端 points 计数器在回退/口径上不可靠)
    m_boardPointsFrames = (m_N > 0) ? double(m_pointsAccum) / double(m_N) : 0.0;
    m_boardFrames = (m_fragmentTotal > 0)
                        ? double(m_packetsAccum) / double(m_fragmentTotal)
                        : m_boardPointsFrames;
    m_boardPackets = m_packetsAccum;

    // 还不知道每帧片数时先不画板端曲线, 等主机采样给出 fragment_total
    if (m_fragmentTotal == 0) {
        updateStats();
        return;
    }

    const double t = double(nowMs - m_runStartUtcMs) / 1000.0;
    m_boardHistory.append(QPointF(t, m_boardFrames));
    if (m_boardHistory.size() > 200000)
        m_boardHistory.remove(0, 50000);
    m_boardHasPoint = true;

    // 等首个主机采样把两边锚定到同一时刻后再画, 消除基线采样时刻差造成的固定偏置
    if (!m_anchored) {
        updateStats();
        return;
    }

    const double boardAdj = m_boardFrames - m_boardOrigin;
    if (m_chart)
        m_chart->addBoard(t, boardAdj);

    // 用同一时刻插值出的主机完整帧数计算差值
    if (!m_hostHistory.isEmpty()) {
        m_diffFrames = boardAdj - hostFramesAt(t);
        m_haveDiff = true;
    }
    updateStats();
}

double AdcLinkMonitorPage::boardFramesAt(double t) const
{
    if (m_boardHistory.isEmpty())
        return 0.0;
    if (t <= m_boardHistory.first().x())
        return m_boardHistory.first().y();
    if (t >= m_boardHistory.last().x())
        return m_boardHistory.last().y();

    int lo = 0;
    int hi = m_boardHistory.size() - 1;
    while (hi - lo > 1) {
        const int mid = (lo + hi) / 2;
        if (m_boardHistory.at(mid).x() <= t)
            lo = mid;
        else
            hi = mid;
    }
    const QPointF &a = m_boardHistory.at(lo);
    const QPointF &b = m_boardHistory.at(hi);
    const double span = b.x() - a.x();
    if (span <= 1e-9)
        return b.y();
    const double f = (t - a.x()) / span;
    return a.y() + f * (b.y() - a.y());
}

double AdcLinkMonitorPage::hostFramesAt(double t) const
{
    if (m_hostHistory.isEmpty())
        return 0.0;
    if (t <= m_hostHistory.first().x())
        return m_hostHistory.first().y();
    if (t >= m_hostHistory.last().x())
        return m_hostHistory.last().y();

    int lo = 0;
    int hi = m_hostHistory.size() - 1;
    while (hi - lo > 1) {
        const int mid = (lo + hi) / 2;
        if (m_hostHistory.at(mid).x() <= t)
            lo = mid;
        else
            hi = mid;
    }
    const QPointF &a = m_hostHistory.at(lo);
    const QPointF &b = m_hostHistory.at(hi);
    const double span = b.x() - a.x();
    if (span <= 1e-9)
        return b.y();
    const double f = (t - a.x()) / span;
    return a.y() + f * (b.y() - a.y());
}

void AdcLinkMonitorPage::onHostSample(const QVariantMap &sample)
{
    if (m_runStartUtcMs == 0)
        return;

    const qint64 utcMs = sample.value(QStringLiteral("utc_ms")).toLongLong();
    const quint64 maxFrame = sample.value(QStringLiteral("max_frame")).toULongLong();
    const quint64 completeFrames =
        sample.value(QStringLiteral("complete_frames")).toULongLong();
    const quint32 capture = sample.value(QStringLiteral("capture")).toUInt();
    const quint32 cfg = sample.value(QStringLiteral("cfg_seq")).toUInt();

    m_missingFinal = sample.value(QStringLiteral("missing_final")).toULongLong();
    m_pendingFrags = sample.value(QStringLiteral("pending_frags")).toULongLong();
    m_duplicates = sample.value(QStringLiteral("duplicate")).toULongLong();
    m_socketPackets = sample.value(QStringLiteral("socket_packets")).toULongLong();
    m_validPackets = sample.value(QStringLiteral("valid_packets")).toULongLong();

    m_frameFirst = sample.value(QStringLiteral("first_frame")).toULongLong();
    m_frameLast = sample.value(QStringLiteral("last_frame")).toULongLong();
    m_framesSeen = sample.value(QStringLiteral("frames_seen")).toULongLong();
    m_frameHoles = sample.value(QStringLiteral("frame_holes")).toULongLong();
    m_firstHole = sample.value(QStringLiteral("first_hole")).toULongLong();
    m_framesMissingFinal =
        sample.value(QStringLiteral("frames_missing_final")).toULongLong();
    m_framesPending = sample.value(QStringLiteral("frames_pending")).toULongLong();
    m_emittedPackets = sample.value(QStringLiteral("emitted_packets")).toULongLong();
    m_queuedPackets = sample.value(QStringLiteral("queued_packets")).toULongLong();
    m_writtenPackets = sample.value(QStringLiteral("written_packets")).toULongLong();
    m_rejectedPackets = sample.value(QStringLiteral("rejected_packets")).toULongLong();
    m_writeErrors = sample.value(QStringLiteral("write_errors")).toULongLong();
    m_pendingBytes = sample.value(QStringLiteral("pending_bytes")).toLongLong();
    m_invalidPackets = sample.value(QStringLiteral("invalid")).toULongLong();
    m_readErrors = sample.value(QStringLiteral("read_errors")).toULongLong();
    m_starvedPackets = sample.value(QStringLiteral("starved")).toULongLong();
    m_starvedBytes = sample.value(QStringLiteral("starved_bytes")).toULongLong();

    // 每帧片数变化 = 通道选择/mask 变化: 板端帧号(包/片)的换算基准变了,
    // 清空两边基线, 等下一次板端状态与主机采样重新锚定
    const quint32 ft = sample.value(QStringLiteral("fragment_total")).toUInt();
    if (ft > 0 && m_fragmentTotal > 0 && ft != m_fragmentTotal) {
        m_note = QString::fromUtf8("每帧片数 %1→%2, 板端计数与锚点已重置")
                     .arg(m_fragmentTotal).arg(ft);
        m_boardBaseValid = false;
        m_pointsAccum = 0;
        m_packetsAccum = 0;
        m_boardFrames = 0.0;
        m_boardPointsFrames = 0.0;
        m_boardPackets = 0;
        m_boardHistory.clear();
        m_hostHistory.clear();
        m_anchored = false;
        m_haveDiff = false;
    }
    if (ft > 0)
        m_fragmentTotal = ft;

    const quint64 newHoles = (m_frameHoles > m_prevFrameHoles)
                                 ? (m_frameHoles - m_prevFrameHoles) : 0;
    const quint64 newMissing = (m_framesMissingFinal > m_prevFramesMissing)
                                   ? (m_framesMissingFinal - m_prevFramesMissing) : 0;
    m_prevFrameHoles = m_frameHoles;
    m_prevFramesMissing = m_framesMissingFinal;

    // capture/config 变化: 帧号重新编号, 主机历史重来并重新锚定
    if (!m_hostHistory.isEmpty() && (capture != m_hostCapture || cfg != m_hostCfg)) {
        m_hostHistory.clear();
        m_haveDiff = false;
        m_anchored = false;
        m_note = QString::fromUtf8("capture/config 变化, 主机帧号基线已重置并重新锚定");
    }
    m_hostCapture = capture;
    m_hostCfg = cfg;

    m_hostFrames = (maxFrame > 0) ? (maxFrame - 1) : 0;
    m_hostComplete = completeFrames;

    const double t = double(utcMs - m_runStartUtcMs) / 1000.0;
    if (t < 0.0) {
        updateStats();
        return;
    }

    if (!m_anchored) {
        if (!m_boardBaseValid || m_boardHistory.isEmpty()) {
            updateStats();
            return;   // 等板端基线与至少一个板端采样到了再锚定
        }
        // 在首个主机采样时刻把两边都归零: 板端取该时刻插值帧数, 主机取当前完整帧数
        m_anchored = true;
        m_hostOrigin = m_hostComplete;
        m_maxFrameOrigin = m_hostFrames;
        m_boardOrigin = boardFramesAt(t);

        if (m_chart)
            m_chart->clear();
        m_hostHistory.clear();
        m_hostHistory.append(QPointF(t, 0.0));
        if (m_chart) {
            m_chart->addBoard(t, 0.0);
            m_chart->addHost(t, 0.0, 0.0, 0, 0, 0);
        }
        m_note = QString::fromUtf8("已按首个主机采样对齐板端/主机基线");
    } else {
        const double hostAdj = double(m_hostComplete - m_hostOrigin);
        const double maxAdj = double(m_hostFrames > m_maxFrameOrigin
                                         ? (m_hostFrames - m_maxFrameOrigin) : 0);
        m_hostHistory.append(QPointF(t, hostAdj));
        if (m_hostHistory.size() > 200000)
            m_hostHistory.remove(0, 50000);
        if (m_chart) {
            m_chart->addHost(t, hostAdj, maxAdj,
                             int(qMin<quint64>(m_framesPending, 1000000)),
                             int(qMin<quint64>(newHoles, 1000000)),
                             int(qMin<quint64>(newMissing, 1000000)));
        }
    }
    updateStats();
}

void AdcLinkMonitorPage::updateStats(const QString &note)
{
    if (!m_stats)
        return;
    if (!note.isEmpty())
        m_note = note;

    const double boardDisp = m_anchored ? (m_boardFrames - m_boardOrigin)
                                        : m_boardFrames;
    const quint64 hostDisp = (m_anchored && m_hostComplete >= m_hostOrigin)
                                 ? (m_hostComplete - m_hostOrigin) : m_hostComplete;
    const quint64 maxDisp = (m_anchored && m_hostFrames >= m_maxFrameOrigin)
                                ? (m_hostFrames - m_maxFrameOrigin) : m_hostFrames;

    const bool haveDiff = m_anchored && m_boardHasPoint && m_haveDiff;
    const double diff = haveDiff ? m_diffFrames : (boardDisp - double(hostDisp));
    const qint64 diffI = qRound64(diff);

    QString diffColor = QStringLiteral("#9AA7B8");
    QString diffText = QStringLiteral("—");
    if (haveDiff) {
        diffColor = QStringLiteral("#2ECC71");
        if (diffI > 0)
            diffColor = QStringLiteral("#F39C12");
        if (diffI > 100)
            diffColor = QStringLiteral("#E74C3C");
        diffText = QString::number(diffI);
    }

    const quint64 expected = (m_frameFirst > 0 && m_frameLast >= m_frameFirst)
                                 ? (m_frameLast - m_frameFirst + 1) : 0;
    const QString firstHoleText = m_firstHole ? QString::number(m_firstHole)
                                              : QStringLiteral("—");

    const bool frameOk = (m_frameLast > 0) && m_frameHoles == 0
                         && m_framesMissingFinal == 0 && m_framesPending == 0;
    QString diskVerdict;
    if (m_runActive) {
        diskVerdict = QString::fromUtf8("采集中");
    } else if (m_rejectedPackets == 0 && m_writeErrors == 0
               && m_pendingBytes == 0 && m_writtenPackets == m_queuedPackets) {
        diskVerdict = QString::fromUtf8("一致");
    } else {
        diskVerdict = QString::fromUtf8("不一致");
    }

    const QString status = m_runActive ? QString::fromUtf8("采集中")
                                       : QString::fromUtf8("已停止");

    const qint64 boardMinusSocket = qint64(m_boardPackets) - qint64(m_socketPackets);

    m_stats->setText(QString::fromUtf8(
        "<span style='color:#408CFF'>板端帧号(包/片) %1</span> &nbsp; "
        "<span style='color:#2ECC71'>已完整入缓存 %2</span> &nbsp; "
        "<span style='color:%3'>差值 %4 帧</span> &nbsp; "
        "<span style='color:#F39C12'>socket最高帧 %5</span><br/>"
        "帧号 [%6..%7] 见到 %8 / 应到 %9 &nbsp; "
        "整帧缺失 %10 (首个缺号 %11) &nbsp; 残缺帧 %12 &nbsp; "
        "待定帧 %13 &nbsp; 重复 %14<br/>"
        "未收齐片 %15 &nbsp; 累计缺片 %16 &nbsp; 板端包数 %17 &nbsp; "
        "socket包 %18 &nbsp; capture=%19/%20 cfg=%21/%22 N=%23 &nbsp; %24<br/>"
        "emitted %25 &nbsp; queued %26 &nbsp; written %27 &nbsp; "
        "pending %28 &nbsp; rejected %29 &nbsp; errors %30 &nbsp; "
        "帧完整:%31 落盘:%32<br/>"
        "points/N参考 %33 &nbsp; invalid %34 &nbsp; read_errors %35 &nbsp; "
        "缓冲饥饿 %36 包/%37 &nbsp; 板端包-已收包 %38<br/>"
        "<span style='color:#9AA7B8'>%39</span>")
        .arg(qRound64(boardDisp))
        .arg(hostDisp)
        .arg(diffColor)
        .arg(diffText)
        .arg(maxDisp)
        .arg(m_frameFirst)
        .arg(m_frameLast)
        .arg(m_framesSeen)
        .arg(expected)
        .arg(m_frameHoles)
        .arg(firstHoleText)
        .arg(m_framesMissingFinal)
        .arg(m_framesPending)
        .arg(m_duplicates)
        .arg(m_pendingFrags)
        .arg(m_missingFinal)
        .arg(m_boardPackets)
        .arg(m_socketPackets)
        .arg(m_boardCapture)
        .arg(m_hostCapture)
        .arg(m_boardCfg)
        .arg(m_hostCfg)
        .arg(m_N)
        .arg(status)
        .arg(m_emittedPackets)
        .arg(m_queuedPackets)
        .arg(m_writtenPackets)
        .arg(m_pendingBytes)
        .arg(m_rejectedPackets)
        .arg(m_writeErrors)
        .arg(frameOk ? QString::fromUtf8("是") : QString::fromUtf8("否"))
        .arg(diskVerdict)
        .arg(qRound64(m_boardPointsFrames))
        .arg(m_invalidPackets)
        .arg(m_readErrors)
        .arg(m_starvedPackets)
        .arg(m_starvedBytes)
        .arg(boardMinusSocket)
        .arg(m_note.isEmpty() ? QString::fromUtf8("—") : m_note));
}
