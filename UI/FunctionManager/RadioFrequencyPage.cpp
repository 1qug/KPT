#include "RadioFrequencyPage.h"
#include <QDebug>
#include <QEvent>
#include <QMessageBox>
#include <QSignalBlocker>
#include <QStringList>
#include <QStyle>

RadioFrequencyPage::RadioFrequencyPage(QWidget* parent)
	: QWidget(parent)
{
	ui.setupUi(this);

	// 绑定增益（RX1~RX8）
	bindGainControls(ui.sl_XX_RX1_Gain, ui.sb_XX_RX1_Gain);
	bindGainControls(ui.sl_XX_RX2_Gain, ui.sb_XX_RX2_Gain);
	bindGainControls(ui.sl_XX_RX3_Gain, ui.sb_XX_RX3_Gain);
	bindGainControls(ui.sl_XX_RX4_Gain, ui.sb_XX_RX4_Gain);
	bindGainControls(ui.sl_XX_RX5_Gain, ui.sb_XX_RX5_Gain);
	bindGainControls(ui.sl_XX_RX6_Gain, ui.sb_XX_RX6_Gain);
	bindGainControls(ui.sl_XX_RX7_Gain, ui.sb_XX_RX7_Gain);
	bindGainControls(ui.sl_XX_RX8_Gain, ui.sb_XX_RX8_Gain);

	// 连接所有通道（1~9）
	for (int ch = 1; ch <= 9; ++ch) {
		connectChannelWidgets(ch);
	}

	// 按钮
	connect(ui.btn_XX_SendRS232, &QPushButton::clicked,
		this, &RadioFrequencyPage::onSendCurrentCommand);
	connect(ui.btn_XX_Query, &QPushButton::clicked,
		this, &RadioFrequencyPage::onQueryCurrentChannel);

	// C频段读写衰减下发按钮
	connect(ui.btn_Catt_Write, &QPushButton::clicked,
		this, &RadioFrequencyPage::onCattWrite);
	connect(ui.btn_Catt_Read, &QPushButton::clicked,
		this, &RadioFrequencyPage::onCattRead);
	connect(ui.btn_Catt_PaSwitch, &QPushButton::clicked,
		this, &RadioFrequencyPage::onPaSwitchClicked);

	// C频段衰减滑块: 射频 0~127, 中频码值 0~126, 步进 1; 合计显示两者相加
	connect(ui.sl_Catt_RfDb, &QSlider::valueChanged,
		this, [this](int) { updateCattAttenuationDisplay(); });
	connect(ui.sl_Catt_IfDb, &QSlider::valueChanged,
		this, [this](int) { updateCattAttenuationDisplay(); });
	updateCattAttenuationDisplay();

	// C频段通道按钮: 三态循环 (原状 -> 绿 -> 灰 -> 原状), 三种状态下点功放开关
	// 分别不下发 / 下发 channel n,0 / 下发 channel n,1
	for (int ch = 1; ch <= 8; ++ch) {
		QPushButton* btn = cattChannelButton(ch);
		if (!btn) continue;
		btn->setCheckable(false);
		setCattChannelState(btn, CattChannelState::Normal);
		connect(btn, &QPushButton::clicked,
			this, [this, btn]() { cycleCattChannelState(btn); });
	}
	// 默认选中 CH1 (绿色)
	setCattChannelState(ui.btn_Catt_Ch1, CattChannelState::Green);

	// 射频模块控制 (风扇/灯/温度)
	connect(ui.btn_Module_Fan, &QPushButton::toggled,
		this, &RadioFrequencyPage::onFanSwitchToggled);
	connect(ui.btn_Module_Led, &QPushButton::toggled,
		this, &RadioFrequencyPage::onLedSwitchToggled);
	connect(ui.btn_Module_Temp, &QPushButton::clicked,
		this, &RadioFrequencyPage::onTemperatureRead);

	// 指示灯：点击选中/取消对应通道（支持多选）
	for (int ch = 1; ch <= 9; ++ch) {
		QLabel* led = getIndicatorLabel(ch);
		if (led) {
			led->setCursor(Qt::PointingHandCursor);
			led->setToolTip(QString("点击选中/取消 %1")
				.arg(ch == 9 ? QString("TX1") : QString("RX%1").arg(ch)));
			led->installEventFilter(this);
		}
	}

	// 默认选中 RX1
	selectChannel(1);

	updateIndicatorLights();
	updateMirroredFreqValues();
	updateCommandPreview();
}

RadioFrequencyPage::~RadioFrequencyPage() {}

void RadioFrequencyPage::bindGainControls(QSlider* slider, QSpinBox* spinBox)
{
	connect(slider, &QSlider::valueChanged, spinBox, &QSpinBox::setValue);
	connect(spinBox, QOverload<int>::of(&QSpinBox::valueChanged), slider, &QSlider::setValue);
}

void RadioFrequencyPage::connectChannelWidgets(int chIndex)
{
	QCheckBox* cb = getSwitchCheckBox(chIndex);
	QSlider* sl = getGainSlider(chIndex);
	QSpinBox* sb = getGainSpinBox(chIndex);
	QDoubleSpinBox* dsb = getFreqSpinBox(chIndex);

	if (cb) {
		connect(cb, &QCheckBox::stateChanged, this, [this, chIndex]() {
			onChannelParamChanged(chIndex);
			});
	}
	if (sl) {
		connect(sl, &QSlider::valueChanged, this, [this, chIndex]() {
			onChannelParamChanged(chIndex);
			});
	}
	if (sb) {
		connect(sb, QOverload<int>::of(&QSpinBox::valueChanged), this, [this, chIndex]() {
			onChannelParamChanged(chIndex);
			});
	}
	if (dsb) {
		connect(dsb, QOverload<double>::of(&QDoubleSpinBox::valueChanged), this, [this, chIndex]() {
			onChannelParamChanged(chIndex);
			});
	}
}

// ---------- 控件获取函数（支持 RX5~RX8） ----------
QCheckBox* RadioFrequencyPage::getSwitchCheckBox(int chIndex) const
{
	switch (chIndex) {
	case 1: return ui.cb_XX_RX1_Switch;
	case 2: return ui.cb_XX_RX2_Switch;
	case 3: return ui.cb_XX_RX3_Switch;
	case 4: return ui.cb_XX_RX4_Switch;
	case 5: return ui.cb_XX_RX5_Switch;
	case 6: return ui.cb_XX_RX6_Switch;
	case 7: return ui.cb_XX_RX7_Switch;
	case 8: return ui.cb_XX_RX8_Switch;
	case 9: return ui.cb_XX_TX1_Switch;
	default: return nullptr;
	}
}

QSlider* RadioFrequencyPage::getGainSlider(int chIndex) const
{
	switch (chIndex) {
	case 1: return ui.sl_XX_RX1_Gain;
	case 2: return ui.sl_XX_RX2_Gain;
	case 3: return ui.sl_XX_RX3_Gain;
	case 4: return ui.sl_XX_RX4_Gain;
	case 5: return ui.sl_XX_RX5_Gain;
	case 6: return ui.sl_XX_RX6_Gain;
	case 7: return ui.sl_XX_RX7_Gain;
	case 8: return ui.sl_XX_RX8_Gain;
	default: return nullptr;  // TX1 无增益
	}
}

QSpinBox* RadioFrequencyPage::getGainSpinBox(int chIndex) const
{
	switch (chIndex) {
	case 1: return ui.sb_XX_RX1_Gain;
	case 2: return ui.sb_XX_RX2_Gain;
	case 3: return ui.sb_XX_RX3_Gain;
	case 4: return ui.sb_XX_RX4_Gain;
	case 5: return ui.sb_XX_RX5_Gain;
	case 6: return ui.sb_XX_RX6_Gain;
	case 7: return ui.sb_XX_RX7_Gain;
	case 8: return ui.sb_XX_RX8_Gain;
	default: return nullptr;
	}
}

QDoubleSpinBox* RadioFrequencyPage::getFreqSpinBox(int chIndex) const
{
	// 仅本振参考通道(RX2/RX6)与 TX1 的频率可编辑,
	// RX1/RX3/RX4 跟随 RX2, RX5/RX7/RX8 跟随 RX6, 对应控件为只读 QLabel。
	switch (chIndex) {
	case 2: return ui.dsb_XX_RX2_Freq;
	case 6: return ui.dsb_XX_RX6_Freq;
	case 9: return ui.dsb_XX_TX1_Freq;
	default: return nullptr;
	}
}

// 返回通道实际下发的频率: RX1/3/4 取 RX2, RX5/7/8 取 RX6。
double RadioFrequencyPage::channelFreqGHz(int chIndex) const
{
	switch (chIndex) {
	case 1:
	case 3:
	case 4:
	case 2: return ui.dsb_XX_RX2_Freq->value();
	case 5:
	case 7:
	case 8:
	case 6: return ui.dsb_XX_RX6_Freq->value();
	case 9: return ui.dsb_XX_TX1_Freq->value();
	default: return 0.0;
	}
}

// 同步只读频率框: RX1/3/4 ← RX2, RX5/7/8 ← RX6。
// 这些控件的 valueChanged 未连接, 程序赋值不会触发通道选择。
void RadioFrequencyPage::updateMirroredFreqValues()
{
	const double rx2 = ui.dsb_XX_RX2_Freq->value();
	ui.dsb_XX_RX1_Freq->setValue(rx2);
	ui.dsb_XX_RX3_Freq->setValue(rx2);
	ui.dsb_XX_RX4_Freq->setValue(rx2);

	const double rx6 = ui.dsb_XX_RX6_Freq->value();
	ui.dsb_XX_RX5_Freq->setValue(rx6);
	ui.dsb_XX_RX7_Freq->setValue(rx6);
	ui.dsb_XX_RX8_Freq->setValue(rx6);
}

// 选择 RX1/RX3/RX4 时默认打开 RX2 开关; 选择 RX5/RX7/RX8 时默认打开 RX6 开关。
// 仅改变控件显示状态, 不把参考通道加入选中集合, 避免多发 RX2/RX6 的 GAIN 指令。
void RadioFrequencyPage::syncReferenceSwitchState()
{
	const bool group2Selected = m_selectedChannels.contains(1) ||
		m_selectedChannels.contains(3) || m_selectedChannels.contains(4);
	const bool group6Selected = m_selectedChannels.contains(5) ||
		m_selectedChannels.contains(7) || m_selectedChannels.contains(8);

	auto forceChecked = [](QCheckBox* cb, bool on) {
		if (!cb || !on || cb->isChecked())
			return;
		QSignalBlocker blocker(cb);
		cb->setChecked(true);
	};

	forceChecked(getSwitchCheckBox(2), group2Selected);
	forceChecked(getSwitchCheckBox(6), group6Selected);
}

QLabel* RadioFrequencyPage::getIndicatorLabel(int chIndex) const
{
	switch (chIndex) {
	case 1: return ui.led_XX_RX1;
	case 2: return ui.led_XX_RX2;
	case 3: return ui.led_XX_RX3;
	case 4: return ui.led_XX_RX4;
	case 5: return ui.led_XX_RX5;
	case 6: return ui.led_XX_RX6;
	case 7: return ui.led_XX_RX7;
	case 8: return ui.led_XX_RX8;
	case 9: return ui.led_XX_TX1;
	default: return nullptr;
	}
}

bool RadioFrequencyPage::getChannelSwitch(int chIndex) const
{
	QCheckBox* cb = getSwitchCheckBox(chIndex);
	return cb ? cb->isChecked() : false;
}

void RadioFrequencyPage::onGainSliderChanged(int value)
{
	Q_UNUSED(value);
}

void RadioFrequencyPage::onGainSpinBoxChanged(int value)
{
	Q_UNUSED(value);
}
void RadioFrequencyPage::onChannelParamChanged(int chIndex)
{
	if (chIndex < 1 || chIndex > 9) return;
	// 调节某通道参数即将其加入选择（保留已选的其他通道）
	selectChannel(chIndex);
	updateMirroredFreqValues();
	updateCommandPreview();
	updateIndicatorLights();
}

bool RadioFrequencyPage::isChannelSelected(int chIndex) const
{
	return m_selectedChannels.contains(chIndex);
}

void RadioFrequencyPage::selectChannel(int chIndex)
{
	if (chIndex < 1 || chIndex > 9) return;
	m_selectedChannels.insert(chIndex);
	syncReferenceSwitchState();
}

void RadioFrequencyPage::toggleChannelSelection(int chIndex)
{
	if (chIndex < 1 || chIndex > 9) return;
	if (m_selectedChannels.contains(chIndex)) {
		m_selectedChannels.remove(chIndex);
	}
	else {
		m_selectedChannels.insert(chIndex);
	}
	syncReferenceSwitchState();
	updateCommandPreview();
	updateIndicatorLights();
}

QList<int> RadioFrequencyPage::selectedChannels() const
{
	QList<int> list;
	for (int ch = 1; ch <= 9; ++ch) {
		if (m_selectedChannels.contains(ch)) {
			list << ch;
		}
	}
	return list;
}

void RadioFrequencyPage::updateIndicatorLights()
{
	for (int ch = 1; ch <= 9; ++ch) {
		QLabel* led = getIndicatorLabel(ch);
		if (!led) continue;
		bool on = isChannelSelected(ch);
		led->setStyleSheet(on
			? "background-color:#00c853; border:1px solid #69f0ae; border-radius:8px;"
			: "background-color:#4a4a4a; border:1px solid #666666; border-radius:8px;");
	}
}

bool RadioFrequencyPage::eventFilter(QObject* obj, QEvent* event)
{
	if (event->type() == QEvent::MouseButtonPress) {
		for (int ch = 1; ch <= 9; ++ch) {
			if (obj == getIndicatorLabel(ch)) {
				toggleChannelSelection(ch);
				return true;
			}
		}
	}
	return QWidget::eventFilter(obj, event);
}

// ---------- 构建指令 ----------
// 发送按钮的下发序列：按已选通道逐条下发 GAIN / FRE / SWITCH。
// 多选规则：
//  - 选了 RX1/RX3/RX4（一个或多个）而未选 RX2：先补发 RX2 的 FRE、SWITCH，
//    再下发所选通道的 GAIN、FRE、SWITCH；
//  - 只选 RX2：直接下发 RX2 的 GAIN、FRE、SWITCH；
//  - 同时选了 RX1/RX3/RX4 和 RX2：只按所选通道下发（RX2 排最前），不重复补发；
//  - RX5/RX6/RX7/RX8 规则一致，本振参考通道为 RX6；
//  - 选择同组任意通道时, 参考本振通道 (RX2/RX6) 的 SWITCH 强制为 1 (默认打开)；
//  - RX1/RX3/RX4 的频率跟随 RX2, RX5/RX7/RX8 的频率跟随 RX6, 控件为只读；
//  - 所有通道都下发 FRE: RX1/RX3/RX4 取 RX2 的值, RX5/RX7/RX8 取 RX6 的值；
//  - TX1 无增益，只发 FRE、SWITCH (独立发射变频通道)。
QString RadioFrequencyPage::buildSelectedChannelsCommands() const
{
	const QList<int> selected = selectedChannels();
	if (selected.isEmpty()) return QString();

	QStringList lines;

	// 补发本振参考通道：FRE 在前，SWITCH 在后
	// 选择同组任一通道时, 参考本振通道默认打开 (SWITCH=1)
	auto appendRef = [this, &lines](int refIndex) {
		lines << QString("RS232:RX:CH%1:FRE %2")
			.arg(refIndex).arg(freqToHzString(channelFreqGHz(refIndex)));
		lines << QString("RS232:RX:CH%1:SWITCH 1").arg(refIndex);
	};

	const bool selRx2 = selected.contains(2);
	const bool selRx6 = selected.contains(6);
	if (!selRx2 && (selected.contains(1) || selected.contains(3) || selected.contains(4))) {
		appendRef(2);
	}
	if (!selRx6 && (selected.contains(5) || selected.contains(7) || selected.contains(8))) {
		appendRef(6);
	}

	// 所选通道：本振通道 RX2/RX6 优先，其余按通道号
	QList<int> order;
	if (selRx2) order << 2;
	if (selRx6) order << 6;
	for (int ch : selected) {
		if (ch != 2 && ch != 6) order << ch;
	}

	for (int ch : order) {
		QCheckBox* cb = getSwitchCheckBox(ch);
		if (!cb) continue;

		const QString prefix = (ch == 9) ? "TX" : "RX";
		const QString chName = (ch == 9) ? "CH1" : QString("CH%1").arg(ch);

		if (QSpinBox* sb = getGainSpinBox(ch)) {
			lines << QString("RS232:%1:%2:GAIN %3")
				.arg(prefix, chName).arg(sb->value());
		}
		// 每个通道都下发 FRE: RX1/3/4 取 RX2 的值, RX5/7/8 取 RX6 的值,
		// TX1 为独立发射变频通道, 取自身 FRE。
		lines << QString("RS232:%1:%2:FRE %3")
			.arg(prefix, chName).arg(freqToHzString(channelFreqGHz(ch)));

		// 参考本振通道: 同组任意通道被选中时, 其开关默认打开
		const bool refForced =
			(ch == 2 && (selected.contains(1) || selected.contains(3) || selected.contains(4))) ||
			(ch == 6 && (selected.contains(5) || selected.contains(7) || selected.contains(8)));
		lines << QString("RS232:%1:%2:SWITCH %3")
			.arg(prefix, chName).arg((refForced || cb->isChecked()) ? 1 : 0);
	}

	return lines.join("\r\n");
}

QString RadioFrequencyPage::buildQueryCommands(int chIndex) const
{
	QString prefix;
	int chNum;
	if (chIndex >= 1 && chIndex <= 8) {
		prefix = "RX";
		chNum = chIndex;
	}
	else if (chIndex == 9) {
		prefix = "TX";
		chNum = 1;
	}
	else {
		return QString();
	}

	// X波段查询指令: 开关 / 增益(仅接收) / 频率 (见 RS-232 控制协议 表3/表5)
	// 频率只由本振参考通道下发, 查询同理: 仅 RX2/RX6 与 TX1 查询 FRE,
	// RX1/3/4/5/7/8 只查开关与增益。
	QString cmd;
	cmd += QString("%1:CH:SWITCH:READ %2\r\n").arg(prefix).arg(chNum);
	if (chIndex >= 1 && chIndex <= 8) {
		cmd += QString("%1:CH:GAIN:READ %2\r\n").arg(prefix).arg(chNum);
	}
	if (chIndex == 2 || chIndex == 6 || chIndex == 9) {
		cmd += QString("%1:CH:FRE:READ %2\r\n").arg(prefix).arg(chNum);
	}
	return cmd;
}

QString RadioFrequencyPage::freqToHzString(double freqGHz) const
{
	quint64 freqHz = static_cast<quint64>(freqGHz * 1e9);
	return QString::number(freqHz);
}

void RadioFrequencyPage::updateCommandPreview()
{
	QString cmd = buildSelectedChannelsCommands();
	cmd.replace("\r\n", " | ");
	ui.le_XX_Command->setText(cmd);
}

void RadioFrequencyPage::onSendCurrentCommand()
{
	// 发送前再次同步参考本振开关的控件状态 (SWITCH 默认 1)
	syncReferenceSwitchState();
	updateCommandPreview();

	// 按已选通道拆分下发（含 RX2/RX6 本振通道补发规则）
	QString cmd = buildSelectedChannelsCommands();
	if (!cmd.isEmpty()) {
		emit sendRS232Command(cmd);
	}
}

void RadioFrequencyPage::onQueryCurrentChannel()
{
	const QList<int> selected = selectedChannels();

	QStringList queryLines;
	for (int ch : selected) {
		QString query = buildQueryCommands(ch);
		if (!query.isEmpty()) {
			queryLines << query;
		}
	}

	// 本振参考通道补查 (放在末尾): 选了 RX1/3/4 而未选 RX2 时补 RX:CH:FRE:READ 2,
	// 选了 RX5/7/8 而未选 RX6 时补 RX:CH:FRE:READ 6
	if (!selected.contains(2) &&
		(selected.contains(1) || selected.contains(3) || selected.contains(4))) {
		queryLines << QString("RX:CH:FRE:READ 2\r\n");
	}
	if (!selected.contains(6) &&
		(selected.contains(5) || selected.contains(7) || selected.contains(8))) {
		queryLines << QString("RX:CH:FRE:READ 6\r\n");
	}
	if (queryLines.isEmpty()) {
		return;
	}

	QString cmd = queryLines.join("");
	QString preview = cmd;
	preview.replace("\r\n", " | ");
	ui.le_XX_Command->setText(preview);
	emit sendRS232Command(cmd);
}

// ---------- C频段读写衰减 ----------
QPushButton* RadioFrequencyPage::cattChannelButton(int channel) const
{
	switch (channel) {
	case 1: return ui.btn_Catt_Ch1;
	case 2: return ui.btn_Catt_Ch2;
	case 3: return ui.btn_Catt_Ch3;
	case 4: return ui.btn_Catt_Ch4;
	case 5: return ui.btn_Catt_Ch5;
	case 6: return ui.btn_Catt_Ch6;
	case 7: return ui.btn_Catt_Ch7;
	case 8: return ui.btn_Catt_Ch8;
	default: return nullptr;
	}
}

RadioFrequencyPage::CattChannelState RadioFrequencyPage::cattChannelState(QPushButton* btn) const
{
	if (!btn) return CattChannelState::Normal;
	const QString state = btn->property("cattState").toString();
	if (state == QStringLiteral("green")) return CattChannelState::Green;
	if (state == QStringLiteral("gray")) return CattChannelState::Gray;
	return CattChannelState::Normal;
}

void RadioFrequencyPage::setCattChannelState(QPushButton* btn, CattChannelState state)
{
	if (!btn) return;

	QString value = QStringLiteral("normal");
	if (state == CattChannelState::Green) value = QStringLiteral("green");
	else if (state == CattChannelState::Gray) value = QStringLiteral("gray");

	btn->setProperty("cattState", value);
	// 动态属性变化后需重新 polish, 样式表才会立即生效
	btn->style()->unpolish(btn);
	btn->style()->polish(btn);
	btn->update();
}

void RadioFrequencyPage::cycleCattChannelState(QPushButton* btn)
{
	// 原状 -> 绿 -> 灰 -> 原状
	switch (cattChannelState(btn)) {
	case CattChannelState::Normal:
		setCattChannelState(btn, CattChannelState::Green);
		break;
	case CattChannelState::Green:
		setCattChannelState(btn, CattChannelState::Gray);
		break;
	case CattChannelState::Gray:
		setCattChannelState(btn, CattChannelState::Normal);
		break;
	}
}

// 参与下发的通道: 绿色(功放关)与灰色(功放开)都算选中, 原状不参与
QList<int> RadioFrequencyPage::selectedCattChannels() const
{
	QList<int> channels;
	for (int ch = 1; ch <= 8; ++ch) {
		if (cattChannelState(cattChannelButton(ch)) != CattChannelState::Normal) {
			channels << ch;
		}
	}
	return channels;
}

// 刷新滑块数值与合计显示:
//   射频 0~127 (步进 1), 中频码值 0~126 (步进 1), 合计 = 两者相加
void RadioFrequencyPage::updateCattAttenuationDisplay()
{
	const int rf = ui.sl_Catt_RfDb->value();
	const int ifCode = ui.sl_Catt_IfDb->value();

	ui.label_Catt_RfValue->setText(QString::number(rf));
	ui.label_Catt_IfValue->setText(QString::number(ifCode));
	ui.dsb_Catt_Total->setValue(rf + ifCode);
}

void RadioFrequencyPage::onCattWrite()
{
	const QList<int> channels = selectedCattChannels();
	if (channels.isEmpty()) {
		QMessageBox::warning(this, "未选择通道", "请先选择要下发的 C 频段通道");
		return;
	}

	const int rf = ui.sl_Catt_RfDb->value();
	const int ifCode = ui.sl_Catt_IfDb->value();

	// 选几个通道就下发几条 catt 指令
	QStringList cmds;
	for (int ch : channels) {
		cmds << QString("catt %1,%2,%3")
			.arg(ch)
			.arg(rf)
			.arg(ifCode);
	}
	emit sendRS232Command(cmds.join("\r\n"));
}

void RadioFrequencyPage::onCattRead()
{
	const QList<int> channels = selectedCattChannels();
	if (channels.isEmpty()) {
		QMessageBox::warning(this, "未选择通道", "请先选择要读取的 C 频段通道");
		return;
	}

	// 选几个通道就下发几条 catt_read 指令
	for (int ch : channels) {
		emit cattReadRequested(ch);
	}
}

void RadioFrequencyPage::onPaSwitchClicked()
{
	// 按通道按钮颜色决定下发内容:
	//   绿色 -> channel n,0
	//   灰色 -> channel n,1
	//   原状 -> 不下发
	QStringList cmds;
	for (int ch = 1; ch <= 8; ++ch) {
		QPushButton* btn = cattChannelButton(ch);
		const CattChannelState state = cattChannelState(btn);
		if (state == CattChannelState::Green) {
			cmds << QString("channel %1,0").arg(ch);
		} else if (state == CattChannelState::Gray) {
			cmds << QString("channel %1,1").arg(ch);
		}
	}

	// 所有通道均为原状时不发送, 并弹窗提示
	if (cmds.isEmpty()) {
		QMessageBox::warning(this, "未选择通道",
			"所有通道均未选择, 请先将通道点击为绿色(下发 0)或灰色(下发 1)");
		return;
	}
	emit sendRS232Command(cmds.join("\r\n"));
}

void RadioFrequencyPage::onCattReadResult(int channel, double rfDb, double ifDb)
{
	// 回执对应的通道按钮置为绿色, 便于确认数据来源;
	// 若用户已手动置为绿/灰, 则保留其选择, 不覆盖功放开关的意图
	if (QPushButton* btn = cattChannelButton(channel)) {
		if (cattChannelState(btn) == CattChannelState::Normal) {
			setCattChannelState(btn, CattChannelState::Green);
		}
	}

	// 回填两个滑块 (射频 0~127, 中频码值 0~126, 步进 1)
	const int rf = qBound(0, qRound(rfDb), ui.sl_Catt_RfDb->maximum());
	const int ifCode = qBound(0, qRound(ifDb), ui.sl_Catt_IfDb->maximum());
	ui.sl_Catt_RfDb->setValue(rf);
	ui.sl_Catt_IfDb->setValue(ifCode);
	updateCattAttenuationDisplay();
}

// ---------- 射频模块控制 (风扇/灯/温度) ----------
void RadioFrequencyPage::onFanSwitchToggled(bool checked)
{
	// 风扇开关: 开 → spi_fan 1, 关 → spi_fan 0
	emit spiFanRequested(checked);
}

void RadioFrequencyPage::onLedSwitchToggled(bool checked)
{
	// 灯开关: 灯序号取自下拉框 (灯1/灯2), 开 → spi_led <n> 1, 关 → spi_led <n> 0
	int ledIndex = ui.cmb_Module_Led->currentIndex() + 1;  // 0→灯1, 1→灯2
	emit spiLedRequested(ledIndex, checked);
}

void RadioFrequencyPage::onTemperatureRead()
{
	// 读取温度: 下发 spi_ds18b20
	emit spiTemperatureRequested();
}