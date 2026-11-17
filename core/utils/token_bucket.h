#ifndef TOKEN_BUCKET_H
#define TOKEN_BUCKET_H
// 令牌桶限速器 — 千兆网口上传流量控制
#include <QElapsedTimer>
#include <QMutex>
#include <QMutexLocker>
#include <QThread>
#include <algorithm>
#include <memory>

class TokenBucket {
public:
    explicit TokenBucket(qint64 rateBytesPerSec = 0)
        : m_rate(rateBytesPerSec), m_tokens(0)
        , m_mutex(std::make_unique<QMutex>())
    {
        if (m_rate > 0) m_tokens = m_rate;
        m_timer.start();
    }

    ~TokenBucket() = default;

    // 移动语义 (QElapsedTimer 无move构造, fallback到copy; unique_ptr 正确move)
    TokenBucket(TokenBucket&&) = default;
    TokenBucket& operator=(TokenBucket&&) = default;

    TokenBucket(const TokenBucket&) = delete;
    TokenBucket& operator=(const TokenBucket&) = delete;

    void setRate(qint64 rateBytesPerSec) {
        QMutexLocker lock(m_mutex.get());
        m_rate = rateBytesPerSec;
        m_tokens = rateBytesPerSec;
        m_timer.restart();
    }

    qint64 consume(qint64 desired) {
        QMutexLocker lock(m_mutex.get());
        if (m_rate <= 0) return desired;
        replenish();
        qint64 granted = std::min(desired, m_tokens);
        m_tokens -= granted;
        return granted;
    }

    qint64 waitAndConsume(qint64 desired) {
        while (true) {
            {
                QMutexLocker lock(m_mutex.get());
                if (m_rate <= 0) return desired;
                if (desired > m_rate) desired = m_rate;
                replenish();
                if (m_tokens >= desired) { m_tokens -= desired; return desired; }
            }
            QThread::msleep(1);
        }
    }

    qint64 rate() const {
        QMutexLocker lock(m_mutex.get());
        return m_rate;
    }

private:
    void replenish() {
        qint64 elapsedNs = m_timer.nsecsElapsed();
        if (elapsedNs <= 0) return;
        double seconds = static_cast<double>(elapsedNs) / 1'000'000'000.0;
        qint64 newTokens = static_cast<qint64>(static_cast<double>(m_rate) * seconds);
        m_tokens += newTokens;
        if (m_tokens > m_rate) m_tokens = m_rate;
        m_timer.restart();
    }

    qint64                     m_rate;
    qint64                     m_tokens;
    QElapsedTimer              m_timer;
    std::unique_ptr<QMutex>    m_mutex;
};

#endif // TOKEN_BUCKET_H
