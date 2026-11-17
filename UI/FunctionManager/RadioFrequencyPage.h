#pragma once

#include <QWidget>
#include <QSet>
#include "ui_RadioFrequencyPage.h"

class RadioFrequencyPage : public QWidget
{
	Q_OBJECT

public:
	explicit RadioFrequencyPage(QWidget* parent = nullptr);
	~RadioFrequencyPage();

	/// @brief C 频段读衰减回执回填 (通道/射频衰减/中频衰减)
	void onCattReadResult(int channel, double rfDb, double ifDb);

signals:
	void sendRS232Command(const QString& command);
	void cattReadRequested(int channel);   // C 频段读衰减: 下发 catt_read <通道>

	// 射频模块控制: 风扇/灯/温度 (经 TCP + 8 字节帧头下发)
	void spiFanRequested(bool on);              // spi_fan <1|0>
	void spiLedRequested(int ledIndex, bool on); // spi_led <1|2> <1|0>
	void spiTemperatureRequested();              // spi_ds18b20

private slots:
	void onChannelParamChanged(int channelIndex);
	void onGainSliderChanged(int value);
	void onGainSpinBoxChanged(int value);
	void onSendCurrentCommand();
	void onQueryCurrentChannel();
	void onCattWrite();
	void onCattRead();
	void onPaSwitchClicked();
	void onFanSwitchToggled(bool checked);
	void onLedSwitchToggled(bool checked);
	void onTemperatureRead();

private:
	Ui::RadioFrequencyPageClass ui;
	QSet<int> m_selectedChannels;   // 已选通道: 1~8:RX1~RX8, 9:TX1（可多选）

	bool eventFilter(QObject* obj, QEvent* event) override;

	void bindGainControls(QSlider* slider, QSpinBox* spinBox);
	void connectChannelWidgets(int chIndex);
	QString buildSelectedChannelsCommands() const;
	QString buildQueryCommands(int chIndex) const;
	QString freqToHzString(double freqGHz) const;
	double channelFreqGHz(int chIndex) const;
	void updateCommandPreview();
	void updateIndicatorLights();
	void updateMirroredFreqValues();
	void syncReferenceSwitchState();

	// 控件获取（新增 RX5~RX8 的 case）
	QCheckBox* getSwitchCheckBox(int chIndex) const;
	QSlider* getGainSlider(int chIndex) const;
	QSpinBox* getGainSpinBox(int chIndex) const;
	QDoubleSpinBox* getFreqSpinBox(int chIndex) const;
	QLabel* getIndicatorLabel(int chIndex) const;

	// 对外接口：获取通道开关状态
	bool getChannelSwitch(int chIndex) const;

	// 通道多选
	bool isChannelSelected(int chIndex) const;
	void selectChannel(int chIndex);
	void toggleChannelSelection(int chIndex);
	QList<int> selectedChannels() const;

	// C 频段衰减
	// 通道按钮三态: 原状 -> 绿 -> 灰 -> 原状
	//   绿: 点功放开关时下发 channel n,0
	//   灰: 点功放开关时下发 channel n,1
	//   原状: 点功放开关时不下发
	enum class CattChannelState { Normal, Green, Gray };

	QPushButton* cattChannelButton(int channel) const;
	QList<int> selectedCattChannels() const;
	CattChannelState cattChannelState(QPushButton* btn) const;
	void setCattChannelState(QPushButton* btn, CattChannelState state);
	void cycleCattChannelState(QPushButton* btn);
	void updateCattAttenuationDisplay();
};