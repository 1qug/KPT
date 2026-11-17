#pragma once

#include <QWidget>
#include "ui_AdcControlPage.h"

// ============================================================================
// AdcControlPage — ADC 控制参数设置
// 依据 doc/ADC.md, 提供 ADC:CONF / ADC:NET / ADC:PORT / ADC:START / ADC:STOP /
// ADC:CLEAR / ADC:STATUS? / ADC:channel 等命令的控件, 全部经 TCP 命令通道下发。
// 命令文本统一由 RequestManager 追加 \r\n 并加 8 字节帧头后发送。
// ============================================================================
class AdcControlPage : public QWidget
{
	Q_OBJECT

public:
	explicit AdcControlPage(QWidget* parent = nullptr);
	~AdcControlPage();

signals:
	// ADC 命令 (命令名与首参数空格分隔, 多参数用逗号分隔,
	// 如 "ADC:CONF 1000000,1" 或 "ADC:channel 1"), 由 AppController 转 TCP 下发
	void sendAdcCommand(const QString& line);

private:
	Ui::AdcControlPageClass ui;

	void sendCommand(const QString& line);
};
