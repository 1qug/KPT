#pragma once

#include <QWidget>
#include "ui_SystemManagerPage.h"

class SystemManagerPage : public QWidget
{
	Q_OBJECT

public:
	SystemManagerPage(QWidget* parent = nullptr);
	~SystemManagerPage();

signals:
	void addUserRequested(const QString& username, const QString& password,
		const QString& role, const QString& roleDisplay);
	void deleteUserRequested(const QString& username);
	void changePasswordRequested(const QString& username,
		const QString& oldPassword,
		const QString& newPassword);

public slots:
	void refreshUserTable(const QList<QVariantMap>& users);

private slots:
	void on_btnAddUser_clicked();
	void on_btnDeleteUser_clicked();
	void on_btnChangePassword_clicked();

private:
	Ui::SystemManagerPageClass ui;
};
