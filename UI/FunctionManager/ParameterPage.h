#pragma once

#include <QWidget>
#include <QByteArray>
#include <QList>
#include <QStringList>
#include "ui_ParameterPage.h"

class QLabel;
class QLineEdit;

class ParameterPage : public QWidget
{
    Q_OBJECT

public:
    ParameterPage(QWidget *parent = nullptr);
    ~ParameterPage();

public slots:
    /// @brief 某个波形文件重试后仍上注失败 (fileIndex 从 0 开始, 对应本次实际发送顺序)
    void onWaveformFileUploadFailed(int fileIndex);
    /// @brief 波形批次上注全部处理完成 (恢复上注按钮)
    void onWaveformUploadAllDone();

signals:
    void applyDDCRequested(double bandwidth, double pulseWidth,
                           double sampleRate, double centerFreq, double pulsePeriod);
    void applyPolicyRequested(bool circular, int fileSizeMb);
    /// @brief 批量上注: 按所选顺序依次发送, 收到 success 后再发下一个
    ///        fileNumbers 与 dataList 一一对应, 为波形文件固定序号 (波形文件1 → 1)
    void uploadWaveformRequested(const QList<QByteArray> &dataList,
                                 const QList<int> &fileNumbers);
    void centerFreqSettingRequested(int centerFreqMhz);
    void transmitControlRequested(const QString &mode);

private slots:
    void on_btnApplyDDC_clicked();
    void on_btnApplyPolicy_clicked();
    void on_btnUploadWaveform_clicked();
    void on_btnSendCenterFreq_clicked();
    void on_btnTxContinuous_clicked();
    void on_btnTxStop_clicked();
    void on_btnTxSingle_clicked();

private:
    void bindWaveformBrowseButtons();
    void browseWaveformFile(QLineEdit *edit);
    QList<QLineEdit *> waveformPathEdits() const;
    QList<QLabel *> waveformFileLabels() const;
    /// @brief 根据路径框是否有文件, 切换对应波形文件标签的亮/暗状态
    void updateWaveformLabelState(int index);
    bool readWaveformPayload(const QString &filePath, QByteArray &payload,
                             QString &error) const;

    Ui::ParameterPageClass ui;
    QStringList m_uploadFileNames;   ///< 本批次实际发送的文件路径 (index 与设备回调一致)
    bool m_uploadInProgress = false; ///< 批次上注进行中, 防止重复点击
};
