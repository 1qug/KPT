#include "SelfTestPage.h"

#include <QMessageBox>
#include <QDateTime>

SelfTestPage::SelfTestPage(QWidget *parent)
    : QWidget(parent)
{
    ui.setupUi(this);
}

SelfTestPage::~SelfTestPage()
{
}

void SelfTestPage::on_btnSelfTest_clicked()
{
    ui.btnSelfTest->setEnabled(false);
    ui.textEditResult->clear();

    QString timestamp = QDateTime::currentDateTime().toString("hh:mm:ss");
    ui.textEditResult->append(QString("[%1] 主动自检开始...").arg(timestamp));

    emit selfTestRequested();

    ui.btnSelfTest->setEnabled(true);
}

void SelfTestPage::appendTestResult(const QString &text)
{
    QString timestamp = QDateTime::currentDateTime().toString("hh:mm:ss");
    ui.textEditResult->append(QString("[%1] %2").arg(timestamp, text));
}
