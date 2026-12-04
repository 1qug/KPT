#pragma once

#include <QWidget>
#include "ui_ChassisControlPage.h"

// ============================================================================
// ChassisControlPage — 机箱控制参数设置
// 依据 doc/机箱控制板指令标准.docx, 提供 led / opinput / ds18b20 / fan /
// mes_relay / set_relay / Voltage_6V / Voltage_28V / adc 2,<0/1> / output_75V /
// ttl_set / ttl_mes 等命令的控件, 全部经 TCP 命令通道下发。
// ============================================================================
class ChassisControlPage : public QWidget
{
	Q_OBJECT

public:
	explicit ChassisControlPage(QWidget* parent = nullptr);
	~ChassisControlPage();

signals:
	// 机箱控制命令 (命令名与首参数空格分隔, 多参数用逗号分隔, 如 "led 1,1"), 由 AppController 转 TCP 下发
	void sendChassisCommand(const QString& line);

private:
	Ui::ChassisControlPageClass ui;

	bool m_adc28On = false;   ///< "打开28V电流" 开关状态: 每次点击在 1/0 之间切换
	void sendCommand(const QString& line);
};
