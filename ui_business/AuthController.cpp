// ============================================================================
// AuthController 实现 — SQLite 本地认证
// ============================================================================
#include "AuthController.h"
#include "DbManager.h"

#include <QSqlQuery>
#include <QSqlError>
#include <QSqlRecord>
#include <QDateTime>
#include <QDebug>

AuthController::AuthController(QObject *parent)
    : QObject(parent)
{
}

bool AuthController::initialize()
{
    if (m_initialized)
        return true;

    // 使用默认路径: <exe目录>/qlite/kst_login.db
    if (!DbManager::init()) {
        emit logMessage(QString::fromUtf8("[认证] 数据库初始化失败"));
        return false;
    }

    m_initialized = true;
    emit logMessage(QString::fromUtf8("[认证] 本地数据库就绪"));
    return true;
}

// ========================================================================
// 登录
// ========================================================================

void AuthController::login(const QString &username, const QString &password)
{
    if (!m_initialized) {
        emit loginFailed(QString::fromUtf8("认证系统未就绪"));
        return;
    }

    if (username.isEmpty()) {
        emit loginFailed(QString::fromUtf8("请输入用户名"));
        return;
    }
    if (password.isEmpty()) {
        emit loginFailed(QString::fromUtf8("请输入密码"));
        return;
    }

    QSqlDatabase db = DbManager::database();
    if (!db.isOpen()) {
        emit loginFailed(QString::fromUtf8("数据库连接已断开"));
        return;
    }

    QSqlQuery query(db);
    query.prepare("SELECT id, username, password, role FROM login WHERE username = :username");
    query.bindValue(":username", username);

    if (!query.exec()) {
        emit logMessage(QString::fromUtf8("[认证] 查询失败: %1").arg(query.lastError().text()));
        emit loginFailed(QString::fromUtf8("系统错误，请联系管理员"));
        return;
    }

    if (!query.next()) {
        emit loginFailed(QString::fromUtf8("用户名或密码错误"));
        return;
    }

    QString dbPassword = query.value("password").toString();
    QString role       = query.value("role").toString();

    if (dbPassword != password) {
        emit loginFailed(QString::fromUtf8("用户名或密码错误"));
        return;
    }

    // 更新最后登录时间
    QSqlQuery updateQuery(db);
    updateQuery.prepare("UPDATE login SET last_login = :now WHERE username = :username");
    updateQuery.bindValue(":now", currentTime());
    updateQuery.bindValue(":username", username);
    updateQuery.exec(); // 静默忽略更新失败

    emit logMessage(QString::fromUtf8("[认证] %1 登录成功 (角色: %2)")
                    .arg(username, roleDisplayName(role)));
    emit loginSuccess(username, role);
}

// ========================================================================
// 新增用户
// ========================================================================

void AuthController::addUser(const QString &username, const QString &password,
                             const QString &role, const QString &roleDisplay)
{
    Q_UNUSED(roleDisplay)
    if (!m_initialized) {
        emit operationDone(false, QString::fromUtf8("认证系统未就绪"));
        return;
    }

    if (username.trimmed().isEmpty()) {
        emit operationDone(false, QString::fromUtf8("用户名不能为空"));
        return;
    }
    if (password.isEmpty()) {
        emit operationDone(false, QString::fromUtf8("密码不能为空"));
        return;
    }
    if (username.trimmed().length() > 32) {
        emit operationDone(false, QString::fromUtf8("用户名过长 (最多32字符)"));
        return;
    }

    QSqlDatabase db = DbManager::database();
    QSqlQuery query(db);

    // 检查重名
    query.prepare("SELECT COUNT(*) FROM login WHERE username = :username");
    query.bindValue(":username", username.trimmed());
    if (query.exec() && query.next() && query.value(0).toInt() > 0) {
        emit operationDone(false, QString::fromUtf8("用户 \"%1\" 已存在").arg(username.trimmed()));
        return;
    }

    query.prepare("INSERT INTO login (username, password, role) "
                   "VALUES (:username, :password, :role)");
    query.bindValue(":username", username.trimmed());
    query.bindValue(":password", password);
    query.bindValue(":role",     role);

    if (!query.exec()) {
        emit logMessage(QString::fromUtf8("[认证] 新增用户失败: %1").arg(query.lastError().text()));
        emit operationDone(false, QString::fromUtf8("新增用户失败: %1").arg(query.lastError().text()));
        return;
    }

    emit logMessage(QString::fromUtf8("[认证] 新增用户: %1 (角色: %2)")
                    .arg(username.trimmed(), roleDisplayName(role)));
    emit operationDone(true, QString::fromUtf8("用户 \"%1\" 创建成功").arg(username.trimmed()));
    refreshUserList();
}

// ========================================================================
// 删除用户
// ========================================================================

void AuthController::deleteUser(const QString &username)
{
    if (!m_initialized) {
        emit operationDone(false, QString::fromUtf8("认证系统未就绪"));
        return;
    }

    if (username.trimmed().isEmpty()) {
        emit operationDone(false, QString::fromUtf8("用户名不能为空"));
        return;
    }

    // 不能删除自己 (当前登录用户) — 由 AppController 层面判断，这里仅校验是否最后一个管理员
    QSqlDatabase db = DbManager::database();
    QSqlQuery query(db);

    // 检查是否是管理员，以及管理员数量
    query.prepare("SELECT role FROM login WHERE username = :username");
    query.bindValue(":username", username.trimmed());
    if (!query.exec() || !query.next()) {
        emit operationDone(false, QString::fromUtf8("用户 \"%1\" 不存在").arg(username.trimmed()));
        return;
    }

    QString targetRole = query.value("role").toString();

    // 如果删除的是管理员，确保至少还有另一个管理员
    if (targetRole == "administrator" || targetRole == "admin") {
        QSqlQuery countQuery(db);
        countQuery.prepare("SELECT COUNT(*) FROM login WHERE role IN ('administrator', 'admin')");
        if (countQuery.exec() && countQuery.next() && countQuery.value(0).toInt() <= 1) {
            emit operationDone(false, QString::fromUtf8("不能删除最后一个管理员账号"));
            return;
        }
    }

    query.prepare("DELETE FROM login WHERE username = :username");
    query.bindValue(":username", username.trimmed());

    if (!query.exec()) {
        emit logMessage(QString::fromUtf8("[认证] 删除用户失败: %1").arg(query.lastError().text()));
        emit operationDone(false, QString::fromUtf8("删除失败: %1").arg(query.lastError().text()));
        return;
    }

    emit logMessage(QString::fromUtf8("[认证] 已删除用户: %1").arg(username.trimmed()));
    emit operationDone(true, QString::fromUtf8("用户 \"%1\" 已删除").arg(username.trimmed()));
    refreshUserList();
}

// ========================================================================
// 修改密码
// ========================================================================

void AuthController::changePassword(const QString &username,
                                    const QString &oldPassword,
                                    const QString &newPassword)
{
    if (!m_initialized) {
        emit operationDone(false, QString::fromUtf8("认证系统未就绪"));
        return;
    }

    if (oldPassword.isEmpty()) {
        emit operationDone(false, QString::fromUtf8("旧密码不能为空"));
        return;
    }
    if (newPassword.isEmpty()) {
        emit operationDone(false, QString::fromUtf8("新密码不能为空"));
        return;
    }
    if (newPassword.length() < 4) {
        emit operationDone(false, QString::fromUtf8("新密码长度不能少于4位"));
        return;
    }

    QSqlDatabase db = DbManager::database();
    QSqlQuery query(db);

    // 验证旧密码
    query.prepare("SELECT password FROM login WHERE username = :username");
    query.bindValue(":username", username);
    if (!query.exec() || !query.next()) {
        emit operationDone(false, QString::fromUtf8("用户不存在"));
        return;
    }
    if (query.value("password").toString() != oldPassword) {
        emit operationDone(false, QString::fromUtf8("旧密码不正确"));
        return;
    }

    // 更新密码
    query.prepare("UPDATE login SET password = :newPassword WHERE username = :username");
    query.bindValue(":newPassword", newPassword);
    query.bindValue(":username", username);

    if (!query.exec()) {
        emit logMessage(QString::fromUtf8("[认证] 修改密码失败: %1").arg(query.lastError().text()));
        emit operationDone(false, QString::fromUtf8("修改密码失败"));
        return;
    }

    emit logMessage(QString::fromUtf8("[认证] %1 的密码已修改").arg(username));
    emit operationDone(true, QString::fromUtf8("密码修改成功"));
    refreshUserList();
}

// ========================================================================
// 刷新用户列表
// ========================================================================

void AuthController::refreshUserList()
{
    if (!m_initialized)
        return;

    QSqlDatabase db = DbManager::database();
    QSqlQuery query(db);

    if (!query.exec("SELECT username, role, created_at, last_login FROM login ORDER BY id")) {
        emit logMessage(QString::fromUtf8("[认证] 查询用户列表失败: %1").arg(query.lastError().text()));
        return;
    }

    QList<QVariantMap> users;
    while (query.next()) {
        QVariantMap u;
        u["username"]   = query.value("username").toString();
        u["role"]       = query.value("role").toString();
        u["roleDisplay"] = roleDisplayName(query.value("role").toString());
        u["created"]    = query.value("created_at").toString();
        u["lastLogin"]  = query.value("last_login").isNull()
                            ? QString::fromUtf8("从未登录")
                            : query.value("last_login").toString();
        users.append(u);
    }

    emit userListUpdated(users);
}

// ========================================================================
// 辅助
// ========================================================================

QString AuthController::currentTime() const
{
    return QDateTime::currentDateTime().toString("yyyy-MM-dd HH:mm:ss");
}

QString AuthController::roleDisplayName(const QString &role) const
{
    if (role == "administrator" || role == "admin")
        return QString::fromUtf8("管理员");
    if (role == "operator" || role == "user")
        return QString::fromUtf8("普通用户");
    return role;
}
