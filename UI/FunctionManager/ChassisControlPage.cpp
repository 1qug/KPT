#include "ChassisControlPage.h"

ChassisControlPage::ChassisControlPage(QWidget* parent)
	: QWidget(parent)
{
	ui.setupUi(this);

	// ---- 两路 LED: led <1-2> <0-1> ----
	connect(ui.cb_Led1, &QCheckBox::toggled, this, [this](bool on) {
		sendCommand(QString("led 1,%1").arg(on ? 1 : 0));
	});
	connect(ui.cb_Led2, &QCheckBox::toggled, this, [this](bool on) {
		sendCommand(QString("led 2,%1").arg(on ? 1 : 0));
	});

	// ---- 8路光耦输入 (读): opinput / opinput <1-8> ----
	connect(ui.btn_Opinput_Read, &QPushButton::clicked, this, [this]() {
		int idx = ui.cmb_Opinput->currentIndex();   // 0 = 全部, 1..8 = CH1..8
		sendCommand(idx <= 0 ? QString("opinput") : QString("opinput %1").arg(idx));
	});

	// ---- 4路温度采集 (读): ds18b20 / ds18b20 <1-4> ----
	connect(ui.btn_Ds18b20_Read, &QPushButton::clicked, this, [this]() {
		int idx = ui.cmb_Ds18b20->currentIndex();   // 0 = 全部, 1..4 = CH1..4
		sendCommand(idx <= 0 ? QString("ds18b20") : QString("ds18b20 %1").arg(idx));
	});

	// ---- 8路风扇: 全部打开/关闭逐路下发 fan <1-8>,<0/1> ----
	connect(ui.btn_Fan_AllOn, &QPushButton::clicked, this, [this]() {
		for (int ch = 1; ch <= 8; ++ch)
			sendCommand(QString("fan %1,1").arg(ch));
	});
	connect(ui.btn_Fan_AllOff, &QPushButton::clicked, this, [this]() {
		for (int ch = 1; ch <= 8; ++ch)
			sendCommand(QString("fan %1,0").arg(ch));
	});
	const QList<QCheckBox*> fans = {
		ui.cb_Fan1, ui.cb_Fan2, ui.cb_Fan3, ui.cb_Fan4,
		ui.cb_Fan5, ui.cb_Fan6, ui.cb_Fan7, ui.cb_Fan8
	};
	for (int i = 0; i < fans.size(); ++i) {
		const int ch = i + 1;
		connect(fans[i], &QCheckBox::toggled, this, [this, ch](bool on) {
			sendCommand(QString("fan %1,%2").arg(ch).arg(on ? 1 : 0));
		});
	}

	// ---- 2路功率继电器: set_relay <1-2> 0/1, mes_relay ----
	connect(ui.cb_Relay1, &QCheckBox::toggled, this, [this](bool on) {
		sendCommand(QString("set_relay 1,%1").arg(on ? 1 : 0));
	});
	connect(ui.cb_Relay2, &QCheckBox::toggled, this, [this](bool on) {
		sendCommand(QString("set_relay 2,%1").arg(on ? 1 : 0));
	});
	connect(ui.btn_Relay_Read, &QPushButton::clicked, this, [this]() {
		sendCommand(QString("mes_relay"));
	});

	// ---- 2路电流检测: Voltage_6V / Voltage_28V ----
	connect(ui.btn_Volt6, &QPushButton::clicked, this, [this]() {
		sendCommand(QString("Voltage_6V"));
	});
	connect(ui.btn_Volt28, &QPushButton::clicked, this, [this]() {
		sendCommand(QString("Voltage_28V"));
	});

	// ---- 28V电流输出开关: adc 2,<0/1> (通道2固定, 每次点击取反) ----
	connect(ui.btn_Adc28_Open, &QPushButton::clicked, this, [this]() {
		m_adc28On = !m_adc28On;
		sendCommand(QString("adc 2,%1").arg(m_adc28On ? 1 : 0));
	});

	// ---- -7.5V输出控制: output_75V 0/1 ----
	connect(ui.cb_Output75, &QCheckBox::toggled, this, [this](bool on) {
		sendCommand(QString("output_75V %1").arg(on ? 1 : 0));
	});

	// ---- 7路TTL输出: 全部高/低逐路下发 ttl_set <2-8>,<0/1> ----
	connect(ui.btn_TtlSet_AllHigh, &QPushButton::clicked, this, [this]() {
		for (int ch = 2; ch <= 8; ++ch)
			sendCommand(QString("ttl_set %1,1").arg(ch));
	});
	connect(ui.btn_TtlSet_AllLow, &QPushButton::clicked, this, [this]() {
		for (int ch = 2; ch <= 8; ++ch)
			sendCommand(QString("ttl_set %1,0").arg(ch));
	});
	const QList<QCheckBox*> ttlOut = {
		ui.cb_TtlOut2, ui.cb_TtlOut3, ui.cb_TtlOut4, ui.cb_TtlOut5,
		ui.cb_TtlOut6, ui.cb_TtlOut7, ui.cb_TtlOut8
	};
	for (int i = 0; i < ttlOut.size(); ++i) {
		const int ch = i + 2;   // 通道号 2..8
		connect(ttlOut[i], &QCheckBox::toggled, this, [this, ch](bool on) {
			sendCommand(QString("ttl_set %1,%2").arg(ch).arg(on ? 1 : 0));
		});
	}

	// ---- 3路TTL输入 (读): ttl_mes <2-4> ----
	connect(ui.btn_TtlIn_Read, &QPushButton::clicked, this, [this]() {
		int ch = ui.cmb_TtlIn->currentIndex() + 2;   // 0..2 → 通道 2..4
		sendCommand(QString("ttl_mes %1").arg(ch));
	});
}

ChassisControlPage::~ChassisControlPage() {}

void ChassisControlPage::sendCommand(const QString& line)
{
	emit sendChassisCommand(line);
}
