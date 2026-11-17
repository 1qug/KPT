#include "SystemManagerPage.h"

#include <QMessageBox>
#include <QDialog>
#include <QDialogButtonBox>
#include <QLineEdit>
#include <QComboBox>
#include <QLabel>
#include <QFormLayout>
#include <QVBoxLayout>
#include <QHeaderView>

// ======================================================================
// 新增用户对话框（纯 UI — 不做任何业务校验）
// ======================================================================
class AddUserDialog : public QDialog
{
public:
    AddUserDialog(QWidget *parent = nullptr)
        : QDialog(parent)
    {
        setWindowTitle(QString::fromUtf8("新增用户"));
        setMinimumWidth(350);

        auto *layout = new QFormLayout(this);
        layout->setSpacing(10);
        layout->setContentsMargins(20, 20, 20, 20);

        m_usernameEdit = new QLineEdit(this);
        m_usernameEdit->setPlaceholderText(QString::fromUtf8("请输入用户名"));
        layout->addRow(QString::fromUtf8("用户名:"), m_usernameEdit);

        m_passwordEdit = new QLineEdit(this);
        m_passwordEdit->setEchoMode(QLineEdit::Password);
        m_passwordEdit->setPlaceholderText(QString::fromUtf8("请输入密码"));
        layout->addRow(QString::fromUtf8("密码:"), m_passwordEdit);

        m_confirmEdit = new QLineEdit(this);
        m_confirmEdit->setEchoMode(QLineEdit::Password);
        m_confirmEdit->setPlaceholderText(QString::fromUtf8("请再次输入密码"));
        layout->addRow(QString::fromUtf8("确认密码:"), m_confirmEdit);

        m_roleCombo = new QComboBox(this);
        m_roleCombo->addItem(QString::fromUtf8("普通用户"), "user");
        m_roleCombo->addItem(QString::fromUtf8("管理员"), "admin");
        layout->addRow(QString::fromUtf8("角色:"), m_roleCombo);

        auto *btnBox = new QDialogButtonBox(
            QDialogButtonBox::Ok | QDialogButtonBox::Cancel, this);
        btnBox->button(QDialogButtonBox::Ok)->setText(QString::fromUtf8("确定"));
        btnBox->button(QDialogButtonBox::Cancel)->setText(QString::fromUtf8("取消"));
        layout->addRow(btnBox);

        connect(btnBox, &QDialogButtonBox::accepted, this, [this]() {
            if (m_usernameEdit->text().trimmed().isEmpty()) {
                QMessageBox::warning(this, QString::fromUtf8("输入错误"),
                    QString::fromUtf8("用户名不能为空。"));
                return;
            }
            if (m_passwordEdit->text().isEmpty()) {
                QMessageBox::warning(this, QString::fromUtf8("输入错误"),
                    QString::fromUtf8("密码不能为空。"));
                return;
            }
            if (m_passwordEdit->text() != m_confirmEdit->text()) {
                QMessageBox::warning(this, QString::fromUtf8("输入错误"),
                    QString::fromUtf8("两次输入的密码不一致。"));
                return;
            }
            accept();
        });
        connect(btnBox, &QDialogButtonBox::rejected, this, &QDialog::reject);
    }

    QString username() const { return m_usernameEdit->text().trimmed(); }
    QString password() const { return m_passwordEdit->text(); }
    QString role() const { return m_roleCombo->currentData().toString(); }
    QString roleDisplay() const { return m_roleCombo->currentText(); }

private:
    QLineEdit *m_usernameEdit;
    QLineEdit *m_passwordEdit;
    QLineEdit *m_confirmEdit;
    QComboBox *m_roleCombo;
};

// ======================================================================
// 修改密码对话框（纯 UI — 不做任何业务校验）
// ======================================================================
class ChangePasswordDialog : public QDialog
{
public:
    ChangePasswordDialog(const QString &username, QWidget *parent = nullptr)
        : QDialog(parent)
    {
        setWindowTitle(QString::fromUtf8("修改密码 - %1").arg(username));
        setMinimumWidth(350);

        auto *layout = new QFormLayout(this);
        layout->setSpacing(10);
        layout->setContentsMargins(20, 20, 20, 20);

        m_oldPasswordEdit = new QLineEdit(this);
        m_oldPasswordEdit->setEchoMode(QLineEdit::Password);
        m_oldPasswordEdit->setPlaceholderText(QString::fromUtf8("请输入旧密码"));
        layout->addRow(QString::fromUtf8("旧密码:"), m_oldPasswordEdit);

        m_newPasswordEdit = new QLineEdit(this);
        m_newPasswordEdit->setEchoMode(QLineEdit::Password);
        m_newPasswordEdit->setPlaceholderText(QString::fromUtf8("请输入新密码"));
        layout->addRow(QString::fromUtf8("新密码:"), m_newPasswordEdit);

        m_confirmEdit = new QLineEdit(this);
        m_confirmEdit->setEchoMode(QLineEdit::Password);
        m_confirmEdit->setPlaceholderText(QString::fromUtf8("请再次输入新密码"));
        layout->addRow(QString::fromUtf8("确认新密码:"), m_confirmEdit);

        auto *btnBox = new QDialogButtonBox(
            QDialogButtonBox::Ok | QDialogButtonBox::Cancel, this);
        btnBox->button(QDialogButtonBox::Ok)->setText(QString::fromUtf8("确定"));
        btnBox->button(QDialogButtonBox::Cancel)->setText(QString::fromUtf8("取消"));
        layout->addRow(btnBox);

        connect(btnBox, &QDialogButtonBox::accepted, this, [this]() {
            if (m_oldPasswordEdit->text().isEmpty()) {
                QMessageBox::warning(this, QString::fromUtf8("输入错误"),
                    QString::fromUtf8("旧密码不能为空。"));
                return;
            }
            if (m_newPasswordEdit->text().isEmpty()) {
                QMessageBox::warning(this, QString::fromUtf8("输入错误"),
                    QString::fromUtf8("新密码不能为空。"));
                return;
            }
            if (m_newPasswordEdit->text() != m_confirmEdit->text()) {
                QMessageBox::warning(this, QString::fromUtf8("输入错误"),
                    QString::fromUtf8("两次输入的新密码不一致。"));
                return;
            }
            accept();
        });
        connect(btnBox, &QDialogButtonBox::rejected, this, &QDialog::reject);
    }

    QString oldPassword() const { return m_oldPasswordEdit->text(); }
    QString newPassword() const { return m_newPasswordEdit->text(); }

private:
    QLineEdit *m_oldPasswordEdit;
    QLineEdit *m_newPasswordEdit;
    QLineEdit *m_confirmEdit;
};

// ======================================================================
// SystemManagerPage 实现
// ======================================================================

SystemManagerPage::SystemManagerPage(QWidget *parent)
    : QWidget(parent)
{
    ui.setupUi(this);

    ui.tableWidgetUsers->verticalHeader()->setVisible(false);
    ui.tableWidgetUsers->horizontalHeader()->setStretchLastSection(true);
    ui.tableWidgetUsers->setColumnWidth(0, 120);
    ui.tableWidgetUsers->setColumnWidth(1, 80);
    ui.tableWidgetUsers->setColumnWidth(2, 160);
    ui.tableWidgetUsers->setColumnWidth(3, 160);
}

SystemManagerPage::~SystemManagerPage()
{
}

// ======================================================================
// 刷新用户列表（由 App 层调用）
// ======================================================================

void SystemManagerPage::refreshUserTable(const QList<QVariantMap> &users)
{
    ui.tableWidgetUsers->setRowCount(0);

    for (const auto &u : users) {
        int row = ui.tableWidgetUsers->rowCount();
        ui.tableWidgetUsers->insertRow(row);

        ui.tableWidgetUsers->setItem(row, 0, new QTableWidgetItem(u.value("username").toString()));
        ui.tableWidgetUsers->setItem(row, 1, new QTableWidgetItem(u.value("roleDisplay").toString()));
        ui.tableWidgetUsers->setItem(row, 2, new QTableWidgetItem(u.value("created").toString()));
        ui.tableWidgetUsers->setItem(row, 3, new QTableWidgetItem(u.value("lastLogin").toString()));
    }
}

// ======================================================================
// 新增用户
// ======================================================================

void SystemManagerPage::on_btnAddUser_clicked()
{
    AddUserDialog dlg(this);
    if (dlg.exec() != QDialog::Accepted)
        return;

    emit addUserRequested(dlg.username(), dlg.password(),
                          dlg.role(), dlg.roleDisplay());
}

// ======================================================================
// 删除用户
// ======================================================================

void SystemManagerPage::on_btnDeleteUser_clicked()
{
    int row = ui.tableWidgetUsers->currentRow();
    if (row < 0) {
        QMessageBox::information(this, QString::fromUtf8("提示"),
            QString::fromUtf8("请先在用户列表中选中要删除的用户。"));
        return;
    }

    QString username = ui.tableWidgetUsers->item(row, 0)->text();

    QMessageBox::StandardButton reply = QMessageBox::question(
        this, QString::fromUtf8("确认删除"),
        QString::fromUtf8("确定要删除用户 \"%1\" 吗？\n此操作不可撤销！").arg(username),
        QMessageBox::Yes | QMessageBox::No, QMessageBox::No);

    if (reply != QMessageBox::Yes)
        return;

    emit deleteUserRequested(username);
}

// ======================================================================
// 修改密码
// ======================================================================

void SystemManagerPage::on_btnChangePassword_clicked()
{
    int row = ui.tableWidgetUsers->currentRow();
    if (row < 0) {
        QMessageBox::information(this, QString::fromUtf8("提示"),
            QString::fromUtf8("请先在用户列表中选中要修改密码的用户。"));
        return;
    }

    QString username = ui.tableWidgetUsers->item(row, 0)->text();

    ChangePasswordDialog dlg(username, this);
    if (dlg.exec() != QDialog::Accepted)
        return;

    emit changePasswordRequested(username, dlg.oldPassword(), dlg.newPassword());
}
