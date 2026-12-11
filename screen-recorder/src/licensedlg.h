// Bizzux Screen Recorder: the "Licence" dialog (status, enter a key, free a PC, buy).
#pragma once
#include <QDialog>
#include "license.h"

class QLabel;
class QLineEdit;
class QPushButton;
class QVBoxLayout;

class LicenseDialog : public QDialog {
    Q_OBJECT
public:
    LicenseDialog(bz::LicenseManager* mgr, QWidget* parent = nullptr);
    static QString BuyUrl();
private slots:
    void onActivate();
    void onActivated(const bz::ActivationResult& r);
    void onDeactivateThisPc();
    void onDeactivated(const bz::ActivationResult& r);
    void refresh();
private:
    void setBusy(bool busy, const QString& msg = QString());
    void showDevices(const QList<bz::ActivationResult::Device>& devices);
    void clearDevices();

    bz::LicenseManager* mgr_;
    QLabel *statusLbl_, *msgLbl_, *devicesLbl_;
    QLineEdit* keyEd_;
    QPushButton *activateBtn_, *deactivateBtn_, *buyBtn_, *closeBtn_;
    QVBoxLayout* devLayout_;
    QWidget* devBox_;
    QString pendingKey_;
};
