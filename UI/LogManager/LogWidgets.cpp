#include "LogWidgets.h"

#include <QAction>
#include <QKeySequence>
#include <QMenu>
#include <QScrollBar>
#include <QTextBlock>
#include <QTextCursor>
#include <QTextDocument>
#include <QTextEdit>

LogWidgets* LogWidgets::s_instance = nullptr;
QString LogWidgets::s_currentUser = QStringLiteral("未登录");

LogWidgets::LogWidgets(QWidget* parent)
    : QWidget(parent)
{
    ui.setupUi(this);
    ui.textEditLog->setReadOnly(true);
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

    ++m_totalWritten;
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

quint64 LogWidgets::totalWritten() const
{
    QMutexLocker locker(&m_mutex);
    return m_totalWritten;
}

void LogWidgets::clear()
{
    {
        QMutexLocker locker(&m_mutex);
        m_entries.clear();
        m_totalWritten = 0;
    }
    ui.textEditLog->clear();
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
    appendAndFollow(ui.textEditLog,
        QString("[%1] [%2] [%3] %4")
            .arg(timestamp, sourceToString(source), s_currentUser, message),
        MAX_ENTRIES);
}

void LogWidgets::appendAndFollow(QTextEdit* edit, const QString& text,
                                 int maxBlockCount)
{
    if (!edit)
        return;

    edit->append(text);

    // 限制文档段落数，避免日志无限增长占用内存
    if (maxBlockCount > 0) {
        QTextDocument* doc = edit->document();
        while (doc->blockCount() > maxBlockCount) {
            QTextCursor cursor(doc->firstBlock());
            cursor.movePosition(QTextCursor::Start);
            cursor.movePosition(QTextCursor::NextBlock, QTextCursor::KeepAnchor);
            cursor.removeSelectedText();
        }
    }

    // 无条件粘底：追加后始终滚动到最新内容
    edit->verticalScrollBar()->setValue(edit->verticalScrollBar()->maximum());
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

		QAction* deleteAllAction = menu.addAction(QStringLiteral("删除"));
        deleteAllAction->setShortcut(QKeySequence::Delete);
        deleteAllAction->setShortcutVisibleInContextMenu(true);

        QAction* chosen = menu.exec(edit->mapToGlobal(pos));
        if (chosen == copyAction)
            edit->copy();
        else if (chosen == selectAllAction)
            edit->selectAll();
        else if (chosen == deleteAllAction)
			edit->clear();
    });
}