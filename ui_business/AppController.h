#pragma once
// ============================================================================
// AppController — 应用主控制器
// 职责: 组装 Auth + Device + UI，连接全部信号槽，管理生命周期
// ============================================================================
#include <QObject>
#include <QPointer>

class AuthController;
class DeviceController;
class LoginPage;
class MainWindow;
class QTimer;

class AppController : public QObject
{
    Q_OBJECT

public:
    explicit AppController(QObject *parent = nullptr);
    ~AppController() override;

    /// @brief 启动应用: 初始化认证→显示登录页
    void start();

    /// @brief 获取认证控制器
    AuthController *auth() const { return m_auth; }

    /// @brief 获取设备控制器
    DeviceController *device() const { return m_device; }

private slots:
    // ---- 登录流程 ----
    void onLoginRequested(const QString &username, const QString &password);
    void onAuthLoginSuccess(const QString &username, const QString &role);
    void onAuthLoginFailed(const QString &message);
    void onLoginSuccess();  // LoginPage::loginSuccess → 显示主窗口

    // ---- 用户管理操作反馈 ----
    void onUserOperationDone(bool success, const QString &message);

private:
    // ---- 初始化 ----
    void initAuth();
    void initDevice();
    void initLoginPage();
    void initMainWindow();
    void connectMainWindowSignals();

    // ---- 控制器 ----
    AuthController   *m_auth   = nullptr;
    DeviceController *m_device = nullptr;

    // ---- UI ----
    QPointer<LoginPage>  m_loginPage;
    QPointer<MainWindow> m_mainWin;

    // ---- ADC 板端状态轮询 (链路监控曲线) ----
    QTimer *m_adcStatusTimer = nullptr;
    /// 已发 ADC:STOP、正在等写盘排空; 用于丢弃"上一轮迟到的排空信号"
    bool    m_adcRunStopping = false;

    // ---- 状态 ----
    QString m_currentUsername;
    QString m_currentRole;
};
