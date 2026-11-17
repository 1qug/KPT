#include "LogWidgets.h"

#include <QAction>
#include <QKeySequence>
#include <QMenu>
#include <QTextEdit>

LogWidgets* LogWidgets::s_instance = nullptr;
QString LogWidgets::s_currentUser = QStringLiteral("未登录");

LogWidgets::LogWidgets(QWidget* parent)
    : QWidget(parent)
{
    ui.setupUi(this);
    installLogContextMenu(ui.textEditLog);
}

LogWidgets::~LogWidgets()
{
}

LogWidgets* LogWidgets::instance()
{
    return s_instance;
}

void LogWidgets::setInstance(LogWidgets* instance)
{
    s_instance = instance;
}

void LogWidgets::setCurrentUser(const QString& user)
{
    s_currentUser = user;
}

QString LogWidgets::currentUser()
{
    return s_currentUser;
}

void LogWidgets::log(Level level, const QString& message, Source source)
{
    QMutexLocker locker(&m_mutex);
    QString timestamp = QDateTime::currentDateTime().toString("yyyy-MM-dd hh:mm:ss.zzz");
    QString entry = QString("[%1] [%2] [%3] [%4] %5")
        .arg(timestamp,
             levelToString(level),
             sourceToString(source),
             s_currentUser,
             message);

    m_entries.append(entry);
    if (m_entries.size() > MAX_ENTRIES) {
        m_entries.removeFirst();
    }
    appendLog(level, timestamp, message, source);
}

QStringList LogWidgets::entries() const
{
    QMutexLocker locker(&m_mutex);
    return m_entries;
}

void LogWidgets::clear()
{
    QMutexLocker locker(&m_mutex);
    m_entries.clear();
}

QString LogWidgets::levelToString(Level level)
{
    switch (level) {
    case Debug:   return QStringLiteral("DEBUG");
    case Info:    return QStringLiteral("INFO ");
    case Warning: return QStringLiteral("WARN ");
    case Error:   return QStringLiteral("ERROR");
    }
    return QStringLiteral("?????");
}

QString LogWidgets::sourceToString(Source source)
{
    switch (source) {
    case Local:  return QStringLiteral("本地");
    case Tcp:    return QStringLiteral("TCP ");
    case Udp:    return QStringLiteral("UDP ");
    }
    return QStringLiteral("????");
}

void LogWidgets::appendLog(Level level, const QString& timestamp,
                           const QString& message, Source source)
{
    Q_UNUSED(level);
    ui.textEditLog->append(QString("[%1] [%2] [%3] %4")
        .arg(timestamp, sourceToString(source), s_currentUser, message));
}

void LogWidgets::installLogContextMenu(QTextEdit* edit)
{
    if (!edit)
        return;

    edit->setContextMenuPolicy(Qt::CustomContextMenu);

    QObject::connect(edit, &QWidget::customContextMenuRequested, edit,
                     [edit](const QPoint& pos) {
        QMenu menu(edit);

        QAction* copyAction = menu.addAction(QStringLiteral("复制"));
        copyAction->setShortcut(QKeySequence::Copy);
        copyAction->setShortcutVisibleInContextMenu(true);
        copyAction->setEnabled(edit->textCursor().hasSelection());

        QAction* selectAllAction = menu.addAction(QStringLiteral("全选"));
        selectAllAction->setShortcut(QKeySequence::SelectAll);
        selectAllAction->setShortcutVisibleInContextMenu(true);

        QAction* chosen = menu.exec(edit->mapToGlobal(pos));
        if (chosen == copyAction)
            edit->copy();
        else if (chosen == selectAllAction)
            edit->selectAll();
    });
}