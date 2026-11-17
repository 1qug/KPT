#pragma once

#include <QWidget>
#include "ui_LogWidgets.h"
#include <QObject>
#include <QString>
#include <QStringList>
#include <QDateTime>
#include <QMutex>

class QTextEdit;

class LogWidgets : public QWidget
{
    Q_OBJECT

public:
    explicit LogWidgets(QWidget* parent = nullptr);
    ~LogWidgets();

    static LogWidgets* instance();
    static void setInstance(LogWidgets* instance);

    enum Level { Debug, Info, Warning, Error };
    enum Source { Local, Tcp, Udp };

    void log(Level level, const QString& message, Source source = Local);
    void debug(const QString& msg) { log(Debug, msg); }
    void info(const QString& msg) { log(Info, msg); }
    void warning(const QString& msg) { log(Warning, msg); }
    void error(const QString& msg) { log(Error, msg); }

    /// @brief 设置当前登录用户，日志条目会附加该用户名
    static void setCurrentUser(const QString& user);
    static QString currentUser();

    QStringList entries() const;

    /// @brief 累计写入的日志条数（含因缓冲区上限被淘汰的条目）；
    ///        日志被 clear() 后归零，可用于判断是否有新日志以及是否被清空
    quint64 totalWritten() const;

    void clear();

    static constexpr int MAX_ENTRIES = 2000;

    /// @brief 向日志文本框追加一段文字
    /// @param maxBlockCount 大于 0 时限制文档保留的最大段落数，超出后丢弃最旧的段落
    ///
    /// 追加后无条件滚动到最新内容（粘底），新日志始终可见。
    static void appendAndFollow(QTextEdit* edit, const QString& text,
                                int maxBlockCount = 0);

    static QString levelToString(Level level);
    static QString sourceToString(Source source);

    /// @brief 为日志文本框安装与软件主题一致的右键菜单（复制 / 全选）
    static void installLogContextMenu(QTextEdit* edit);

private:
    void appendLog(Level level, const QString& timestamp,
                   const QString& message, Source source = Local);

    QStringList m_entries;
    quint64 m_totalWritten = 0;
    mutable QMutex m_mutex;

    // 修改 1：改为静态指针，不再使用静态对象
    static LogWidgets* s_instance;
    static QString s_currentUser;   // 当前登录用户，附加到每条日志

    Ui::LogWidgetsClass ui;
};