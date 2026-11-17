// ============================================================================
// DbManager — SQLite 数据库管理, 负责建库 / 建表 / 插入默认数据
// 在 KPT 启动时调用一次即可
// ============================================================================
#ifndef DBMANAGER_H
#define DBMANAGER_H

#include <QString>
#include <QSqlDatabase>

class DbManager {
public:
    /// @brief 获取默认数据库路径 (相对于可执行文件所在目录的 qlite 文件夹)
    /// @return 如 "<exe目录>/qlite/kst_login.db"
    static QString defaultDbPath();

    /// @brief 初始化数据库 (首次自动建库 + 建表 + 插入默认管理员)
    /// @param dbPath 数据库文件路径, 留空则使用默认路径
    /// @return true=成功
    static bool init(const QString &dbPath = QString());

    /// @brief 获取数据库连接 (由 AuthController 持有复用)
    static QSqlDatabase database();
};

#endif // DBMANAGER_H
