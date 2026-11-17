#include "AdcControlPage.h"

#include <QMessageBox>
#include <QPushButton>

AdcControlPage::AdcControlPage(QWidget* parent)
	: QWidget(parent)
{
	ui.setupUi(this);

	// ---- 通道选择: 前 8 个按钮可多选, 第 9 个按钮发送
	//      选中几个通道就依次下发几条 ADC:channel <通道号> ----
	const QList<QPushButton*> channelButtons = {
		ui.btn_Channel1, ui.btn_Channel2, ui.btn_Channel3, ui.btn_Channel4,
		ui.btn_Channel5, ui.btn_Channel6, ui.btn_Channel7, ui.btn_Channel8
	};
	connect(ui.btn_SendChannels, &QPushButton::clicked, this,
		[this, channelButtons]() {
			QList<int> channels;
			for (int i = 0; i < channelButtons.size(); ++i) {
				if (channelButtons.at(i)->isChecked())
					channels << i + 1;
			}
			if (channels.isEmpty()) {
				QMessageBox::information(this, QString::fromUtf8("未选择通道"),
					QString::fromUtf8("请先选择至少一个通道。"));
				return;
			}
			// 每个通道单独一条指令, 如选中 1、7 → "ADC:channel 1"、"ADC:channel 7"
			for (int channel : channels)
				sendCommand(QStringLiteral("ADC:channel %1").arg(channel));
		});

	// ---- ADC:CONF F,MODE ----
	connect(ui.btn_ApplyConf, &QPushButton::clicked, this, [this]() {
		const quint32 saveHz = static_cast<quint32>(ui.sb_SaveHz->value());
		const int mode = ui.cmb_DataSource->currentIndex();   // 0=真实ADC, 1=FPGA测试码
		sendCommand(QStringLiteral("ADC:CONF %1,%2").arg(saveHz*1000).arg(mode));
	});

	// ---- ADC:NET <接收端网口> ----
	connect(ui.cmb_Net, QOverload<int>::of(&QComboBox::currentIndexChanged), this, [this](int index) {
		if (index < 0) return;
		sendCommand(QStringLiteral("ADC:NET %1").arg(index + 1));
	});
	connect(ui.btn_ApplyNet, &QPushButton::clicked, this, [this]() {
		if (ui.cmb_Net->currentIndex() < 0) return;
		sendCommand(QStringLiteral("ADC:NET %1").arg(ui.cmb_Net->currentIndex() + 1));
	});

	// ---- ADC:PORT 源端口,目的端口 ----
	connect(ui.btn_ApplyPort, &QPushButton::clicked, this, [this]() {
		sendCommand(QStringLiteral("ADC:PORT %1,%2")
			.arg(ui.sb_SrcPort->value())
			.arg(ui.sb_DstPort->value()));
	});

	// ---- 采集控制 ----
	connect(ui.btn_Start, &QPushButton::clicked, this, [this]() {
		sendCommand(QStringLiteral("ADC:START"));
	});
	connect(ui.btn_Stop, &QPushButton::clicked, this, [this]() {
		sendCommand(QStringLiteral("ADC:STOP"));
	});
	connect(ui.btn_Clear, &QPushButton::clicked, this, [this]() {
		sendCommand(QStringLiteral("ADC:CLEAR"));
	});
	connect(ui.btn_Status, &QPushButton::clicked, this, [this]() {
		sendCommand(QStringLiteral("ADC:STATUS?"));
	});
}

AdcControlPage::~AdcControlPage() {}

void AdcControlPage::sendCommand(const QString& line)
{
	// 此处只传命令文本, 不加换行; RequestManager::sendCommand 统一追加 \r\n,
	// 并按现有 8 字节帧头 (类型=命令) 封装后经 TCP 发送。
	emit sendAdcCommand(line);
}
