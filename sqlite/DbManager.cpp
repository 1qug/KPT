// ============================================================================
// DbManager — SQLite 数据库管理实现
// ============================================================================
#include "DbManager.h"

#include <QCoreApplication>
#include <QDebug>
#include <QDir>
#include <QFileInfo>
#include <QSqlError>
#include <QSqlQuery>

QString DbManager::defaultDbPath()
{
    return QCoreApplication::applicationDirPath() + "/qlite/kst_login.db";
}

bool DbManager::init(const QString &dbPath)
{
    QString path = dbPath.isEmpty() ? defaultDbPath() : dbPath;

    qDebug() << "[DbManager] 数据库路径:" << path;

    // 确保目录存在 (目录已存在时自动跳过)
    QDir dir;
    QString dirPath = QFileInfo(path).absolutePath();
    if (!dir.mkpath(dirPath)) {
        qWarning() << "[DbManager] 无法创建目录:" << dirPath;
        return false;
    }
    qDebug() << "[DbManager] 目录已就绪:" << dirPath;

    // 打开/创建 SQLite 数据库
    QSqlDatabase db = QSqlDatabase::addDatabase("QSQLITE", "kst_connection");
    db.setDatabaseName(path);

    if (!db.open()) {
        qWarning() << "[DbManager] 无法打开数据库:" << db.lastError().text();
        return false;
    }
    qDebug() << "[DbManager] 数据库已打开";

    QSqlQuery query(db);

    // 建表 (包含 created_at / last_login 字段)
    const QString createSql =
        "CREATE TABLE IF NOT EXISTS login ("
        "  id         INTEGER PRIMARY KEY AUTOINCREMENT,"
        "  username   TEXT    NOT NULL UNIQUE,"
        "  password   TEXT    NOT NULL,"
        "  role       TEXT    NOT NULL DEFAULT 'operator',"
        "  created_at TEXT    NOT NULL DEFAULT (datetime('now','localtime')),"
        "  last_login TEXT"
        ")";

    if (!query.exec(createSql)) {
        qWarning() << "[DbManager] 建表失败:" << query.lastError().text();
        return false;
    }
    qDebug() << "[DbManager] login 表已就绪";

    // 迁移: 旧表可能缺少 created_at / last_login 列 (忽略错误)
    query.exec("ALTER TABLE login ADD COLUMN created_at TEXT NOT NULL DEFAULT (datetime('now','localtime'))");
    query.exec("ALTER TABLE login ADD COLUMN last_login TEXT");

    // 插入默认管理员
    query.prepare("INSERT OR IGNORE INTO login (id, username, password, role) "
                   "VALUES (1, :username, :password, :role)");
    query.bindValue(":username", "admin");
    query.bindValue(":password", "123456");
    query.bindValue(":role",     "administrator");

    if (!query.exec()) {
        qWarning() << "[DbManager] 插入默认用户失败:" << query.lastError().text();
        return false;
    }

    qDebug() << "[DbManager] 数据库初始化完成:" << path;
    return true;
}

QSqlDatabase DbManager::database()
{
    return QSqlDatabase::database("kst_connection");
}
