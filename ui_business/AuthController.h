#pragma once
// ============================================================================
// AuthController — 本地登录认证 + 用户管理
// 纯本地操作，只依赖 SQLite (DbManager)，与传输层/设备通信无关
// ============================================================================
#include <QObject>
#include <QList>
#include <QVariantMap>
#include <QString>

class AuthController : public QObject
{
    Q_OBJECT

public:
    explicit AuthController(QObject *parent = nullptr);

    /// @brief 初始化数据库 (调用 DbManager::init)，建库/建表/迁移/插入默认管理员
    /// @return true=成功
    bool initialize();

public slots:
    // ---- 登录 ----
    void login(const QString &username, const QString &password);

    // ---- 用户管理 (管理员功能) ----
    void addUser(const QString &username, const QString &password,
                 const QString &role, const QString &roleDisplay);
    void deleteUser(const QString &username);
    void changePassword(const QString &username,
                        const QString &oldPassword,
                        const QString &newPassword);
    void refreshUserList();

signals:
    /// 登录成功 → AppController 收到后显示主窗口
    void loginSuccess(const QString &username, const QString &role);

    /// 登录失败 → AppController 调 LoginPage::onLoginResult(false, msg)
    void loginFailed(const QString &message);

    /// 用户列表更新 → SystemManagerPage::refreshUserTable(users)
    void userListUpdated(const QList<QVariantMap> &users);

    /// 通用操作结果 (增/删/改密码)
    void operationDone(bool success, const QString &message);

    /// 日志输出
    void logMessage(const QString &message);

private:
    QString currentTime() const;
    QString roleDisplayName(const QString &role) const;

    bool m_initialized = false;
};
