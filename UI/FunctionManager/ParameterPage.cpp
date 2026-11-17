#include "ParameterPage.h"

#include <QMessageBox>
#include <QFileDialog>
#include <QFileInfo>
#include <QFile>
#include <QByteArray>
#include <QLabel>

namespace {

bool isHexChar(char c)
{
    return (c >= '0' && c <= '9') ||
           (c >= 'a' && c <= 'f') ||
           (c >= 'A' && c <= 'F');
}

bool isWhitespace(char c)
{
    return c == ' ' || c == '\t' || c == '\r' || c == '\n' || c == '\v' || c == '\f';
}

// 去掉空白后是否全部为十六进制字符（且至少含一个十六进制字符）
bool isHexText(const QByteArray &data)
{
    bool hasHex = false;
    for (char c : data) {
        if (isWhitespace(c))
            continue;
        if (!isHexChar(c))
            return false;
        hasHex = true;
    }
    return hasHex;
}

} // namespace

ParameterPage::ParameterPage(QWidget *parent)
    : QWidget(parent)
{
    ui.setupUi(this);

    // QScrollArea 的视口默认用 QPalette::Base(白色) 填充，与暗色主题冲突；
    // 关闭视口自动填充后，其背景透出下方的主题色（#232323），与分组框一致。
    ui.scrollArea->viewport()->setAutoFillBackground(false);

    // 8 个波形文件的浏览/清空按钮 → 对应的路径输入框
    bindWaveformBrowseButtons();
    ui.groupBoxRecordPolicy->hide();// 先隐藏，后续根据设备能力再显示
}

ParameterPage::~ParameterPage()
{
}

void ParameterPage::on_btnApplyDDC_clicked()
{
    double bandwidth    = ui.spinBandwidth->value();
    double pulseWidth   = ui.spinPulseWidth->value();
    double sampleRate   = ui.spinSampleRate->value();
    double centerFreq   = ui.spinCenterFreq->value();
    double pulsePeriod  = ui.spinPulsePeriod->value();

    emit applyDDCRequested(bandwidth, pulseWidth, sampleRate, centerFreq, pulsePeriod);
}

void ParameterPage::on_btnApplyPolicy_clicked()
{
    bool circular = ui.checkCircular->isChecked();
    int fileSize = ui.spinFileSize->value();
    QString unit = ui.comboFileSizeUnit->currentText();

    // 单位统一换算为 MB 下发
    int fileSizeMb = (unit == QStringLiteral("GB")) ? fileSize * 1024 : fileSize;

    emit applyPolicyRequested(circular, fileSizeMb);
}

void ParameterPage::bindWaveformBrowseButtons()
{
    const QList<QLineEdit *> edits = waveformPathEdits();
    const QList<QPushButton *> buttons = {
        ui.btnBrowseWaveform1, ui.btnBrowseWaveform2,
        ui.btnBrowseWaveform3, ui.btnBrowseWaveform4,
        ui.btnBrowseWaveform5, ui.btnBrowseWaveform6,
        ui.btnBrowseWaveform7, ui.btnBrowseWaveform8
    };
    const QList<QPushButton *> clearButtons = {
        ui.btnClearWaveform1, ui.btnClearWaveform2,
        ui.btnClearWaveform3, ui.btnClearWaveform4,
        ui.btnClearWaveform5, ui.btnClearWaveform6,
        ui.btnClearWaveform7, ui.btnClearWaveform8
    };

    for (int i = 0; i < edits.size() && i < buttons.size(); ++i) {
        QLineEdit *edit = edits.at(i);
        connect(buttons.at(i), &QPushButton::clicked, this, [this, edit]() {
            browseWaveformFile(edit);
        });

        // 清空按钮: 清除该行已选择的波形数据文件 (不参与后续上注)
        QPushButton *clearButton = clearButtons.at(i);
        connect(clearButton, &QPushButton::clicked, this, [edit]() {
            edit->clear();
        });

        // 浏览选中文件后(setText 触发 textChanged)对应标签变亮, 清空则恢复变暗;
        // 未选择文件时清空按钮不可用
        connect(edit, &QLineEdit::textChanged, this, [this, i, clearButton](const QString &text) {
            updateWaveformLabelState(i);
            clearButton->setEnabled(!text.trimmed().isEmpty());
        });
        updateWaveformLabelState(i);
        clearButton->setEnabled(!edit->text().trimmed().isEmpty());
    }
}

QList<QLineEdit *> ParameterPage::waveformPathEdits() const
{
    return {
        ui.lineEditWaveformPath1, ui.lineEditWaveformPath2,
        ui.lineEditWaveformPath3, ui.lineEditWaveformPath4,
        ui.lineEditWaveformPath5, ui.lineEditWaveformPath6,
        ui.lineEditWaveformPath7, ui.lineEditWaveformPath8
    };
}

QList<QLabel *> ParameterPage::waveformFileLabels() const
{
    return {
        ui.labelWaveformFile1, ui.labelWaveformFile2,
        ui.labelWaveformFile3, ui.labelWaveformFile4,
        ui.labelWaveformFile5, ui.labelWaveformFile6,
        ui.labelWaveformFile7, ui.labelWaveformFile8
    };
}

void ParameterPage::updateWaveformLabelState(int index)
{
    const QList<QLineEdit *> edits = waveformPathEdits();
    const QList<QLabel *> labels = waveformFileLabels();
    if (index < 0 || index >= edits.size() || index >= labels.size())
        return;

    const bool selected = !edits.at(index)->text().trimmed().isEmpty();
    labels.at(index)->setStyleSheet(
        selected ? QStringLiteral("color: #5a97ff; font-weight: bold;")
                 : QStringLiteral("color: #6f6f6f;"));
}

void ParameterPage::browseWaveformFile(QLineEdit *edit)
{
    if (!edit)
        return;

    QString filePath = QFileDialog::getOpenFileName(
        this, "选择波形文件", QString(),
        "波形数据文件 所有文件 (*)");

    if (!filePath.isEmpty()) {
        edit->setText(filePath);
    }
}

// 读取并转换单个波形文件: 删除前两行 → 删除逗号 → 十六进制文本解码为二进制
bool ParameterPage::readWaveformPayload(const QString &filePath, QByteArray &payload,
                                        QString &error) const
{
    QFileInfo fi(filePath);
    if (!fi.exists()) {
        error = "文件不存在";
        return false;
    }

    QFile file(filePath);
    if (!file.open(QIODevice::ReadOnly)) {
        error = "无法读取波形文件";
        return false;
    }
    const QByteArray content = file.readAll();
    file.close();

    // 删除文件最前面的两行（以 '\n' 分隔，兼容 \r\n）
    const int firstLineEnd = content.indexOf('\n');
    if (firstLineEnd < 0) {
        error = "波形文件缺少前两行";
        return false;
    }
    const int secondLineEnd = content.indexOf('\n', firstLineEnd + 1);
    if (secondLineEnd < 0) {
        error = "波形文件不足两行";
        return false;
    }
    const QByteArray body = content.mid(secondLineEnd + 1);

    // 删除数据中的所有逗号（适用于CSV等带分隔符的数据）
    QByteArray bodyNoComma = body;
    bodyNoComma.replace(",", "");

    // 传输的是二进制 payload，不做转 ASCII：
    //   16 进制文本 → fromHex 解码为二进制；二进制 → 原样保留
    if (isHexText(bodyNoComma))
        payload = QByteArray::fromHex(bodyNoComma);   // 16进制文本 → 二进制
    else
        payload = bodyNoComma;                        // 已是二进制 → 原样

    if (payload.isEmpty()) {
        error = "波形文件无有效数据";
        return false;
    }
    return true;
}

void ParameterPage::on_btnUploadWaveform_clicked()
{
    if (m_uploadInProgress)
        return;

    // 收集所有已选择的波形文件（可只选其中几个）
    // NOTE: 同时记录每个文件对应的固定序号 (波形文件1~8 → 1~8),
    //       上注时 finish 命令必须使用该固定序号, 而不是本次发送顺序。
    const QList<QLineEdit *> edits = waveformPathEdits();
    QStringList selectedPaths;
    QList<int> selectedNumbers;
    for (int i = 0; i < edits.size(); ++i) {
        const QString path = edits.at(i)->text().trimmed();
        if (!path.isEmpty()) {
            selectedPaths << path;
            selectedNumbers << i + 1;
        }
    }

    if (selectedPaths.isEmpty()) {
        QMessageBox::warning(this, "未选择文件", "请先选择要上注的波形文件");
        return;
    }

    // 逐个读取并转换 payload；读取失败的文件提示后跳过
    QList<QByteArray> payloads;
    QList<int> payloadNumbers;
    QStringList payloadNames;
    for (int i = 0; i < selectedPaths.size(); ++i) {
        const QString &path = selectedPaths.at(i);
        QByteArray payload;
        QString error;
        if (!readWaveformPayload(path, payload, error)) {
            QMessageBox::warning(this, "波形文件读取失败",
                QString("波形文件%1读取失败：\n%2\n\n%3")
                    .arg(selectedNumbers.at(i)).arg(path, error));
            continue;
        }
        payloads << payload;
        payloadNumbers << selectedNumbers.at(i);
        payloadNames << path;
    }

    if (payloads.isEmpty())
        return;

    // 记录实际发送顺序，供失败提示定位“第几个波形文件”
    m_uploadFileNames = payloadNames;
    m_uploadInProgress = true;
    ui.btnUploadWaveform->setEnabled(false);

    emit uploadWaveformRequested(payloads, payloadNumbers);
}

void ParameterPage::onWaveformFileUploadFailed(int fileIndex)
{
    const int number = fileIndex + 1;
    QString message = QString("第 %1 个波形文件发送失败").arg(number);
    if (fileIndex >= 0 && fileIndex < m_uploadFileNames.size()) {
        message += QString("：\n%1").arg(m_uploadFileNames.at(fileIndex));
    }

    QMessageBox::warning(this, "波形上注失败", message);
}

void ParameterPage::onWaveformUploadAllDone()
{
    m_uploadInProgress = false;
    m_uploadFileNames.clear();
    ui.btnUploadWaveform->setEnabled(true);
}

void ParameterPage::on_btnSendCenterFreq_clicked()
{
	// 下发命令: tx_coe_nco <中心频点MHz>
	emit centerFreqSettingRequested(ui.spinCenterFreqSetting->value());
}

void ParameterPage::on_btnTxContinuous_clicked()
{
    emit transmitControlRequested(QStringLiteral("continuous"));
}

void ParameterPage::on_btnTxStop_clicked()
{
    emit transmitControlRequested(QStringLiteral("stop"));
}

void ParameterPage::on_btnTxSingle_clicked()
{
    emit transmitControlRequested(QStringLiteral("single"));
}
