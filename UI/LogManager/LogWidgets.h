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
    void clear();

    static QString levelToString(Level level);
    static QString sourceToString(Source source);

    /// @brief 为日志文本框安装与软件主题一致的右键菜单（复制 / 全选）
    static void installLogContextMenu(QTextEdit* edit);

private:
    void appendLog(Level level, const QString& timestamp,
                   const QString& message, Source source = Local);

    QStringList m_entries;
    mutable QMutex m_mutex;
    static constexpr int MAX_ENTRIES = 2000;

    // 修改 1：改为静态指针，不再使用静态对象
    static LogWidgets* s_instance;
    static QString s_currentUser;   // 当前登录用户，附加到每条日志

    Ui::LogWidgetsClass ui;
};