#include "licensedlg.h"

#include <QDesktopServices>
#include <QHBoxLayout>
#include <QLabel>
#include <QLineEdit>
#include <QMessageBox>
#include <QPushButton>
#include <QUrl>
#include <QVBoxLayout>

QString LicenseDialog::BuyUrl() {
    QString base = qEnvironmentVariable("BIZZUX_LICENSE_URL", "https://bizzux.com");
    while (base.endsWith('/')) base.chop(1);
    return base + "/screen-recorder#buy";
}

LicenseDialog::LicenseDialog(bz::LicenseManager* mgr, QWidget* parent) : QDialog(parent), mgr_(mgr) {
    setWindowTitle("Licence"); setModal(true); setMinimumWidth(460);
    setWindowFlag(Qt::WindowContextHelpButtonHint, false);
    auto* root = new QVBoxLayout(this);
    statusLbl_ = new QLabel; statusLbl_->setWordWrap(true); statusLbl_->setStyleSheet("font-weight:600;font-size:11pt;");
    root->addWidget(statusLbl_);

    root->addSpacing(6);
    root->addWidget(new QLabel("Licence key"));
    keyEd_ = new QLineEdit; keyEd_->setPlaceholderText("BSR-XXXX-XXXX-XXXX-XXXX"); keyEd_->setMaxLength(40);
    root->addWidget(keyEd_);
    auto* row = new QHBoxLayout; activateBtn_ = new QPushButton("Activate"); activateBtn_->setDefault(true);
    buyBtn_ = new QPushButton("Buy a licence · ₹1,999"); row->addWidget(activateBtn_); row->addStretch(); row->addWidget(buyBtn_); root->addLayout(row);

    msgLbl_ = new QLabel; msgLbl_->setWordWrap(true); msgLbl_->setTextInteractionFlags(Qt::TextSelectableByMouse); root->addWidget(msgLbl_);

    devBox_ = new QWidget; devLayout_ = new QVBoxLayout(devBox_); devLayout_->setContentsMargins(0, 0, 0, 0);
    devicesLbl_ = new QLabel("This key is already active on 2 PCs. Free one of them to use it here:"); devicesLbl_->setWordWrap(true);
    devLayout_->addWidget(devicesLbl_); root->addWidget(devBox_); devBox_->hide();

    root->addSpacing(8);
    auto* bottom = new QHBoxLayout; deactivateBtn_ = new QPushButton("Deactivate this PC"); closeBtn_ = new QPushButton("Close");
    bottom->addWidget(deactivateBtn_); bottom->addStretch(); bottom->addWidget(closeBtn_); root->addLayout(bottom);

    connect(activateBtn_, &QPushButton::clicked, this, &LicenseDialog::onActivate);
    connect(keyEd_, &QLineEdit::returnPressed, this, &LicenseDialog::onActivate);
    connect(buyBtn_, &QPushButton::clicked, this, [] { QDesktopServices::openUrl(QUrl(BuyUrl())); });
    connect(deactivateBtn_, &QPushButton::clicked, this, &LicenseDialog::onDeactivateThisPc);
    connect(closeBtn_, &QPushButton::clicked, this, &QDialog::accept);
    connect(mgr_, &bz::LicenseManager::activationFinished, this, &LicenseDialog::onActivated);
    connect(mgr_, &bz::LicenseManager::deactivationFinished, this, &LicenseDialog::onDeactivated);
    connect(mgr_, &bz::LicenseManager::statusChanged, this, &LicenseDialog::refresh);
    refresh();
}

void LicenseDialog::refresh() {
    const bz::LicStatus st = mgr_->status();
    const bool licensed = !mgr_->currentKey().isEmpty() && (st.state == bz::LicState::Licensed || st.state == bz::LicState::LicensedOverdue);
    QString t = st.summary;
    if (licensed) t += "\nKey: " + st.maskedKey;
    statusLbl_->setText(t);
    deactivateBtn_->setVisible(!mgr_->currentKey().isEmpty());
    keyEd_->setEnabled(!licensed); activateBtn_->setEnabled(!licensed); buyBtn_->setVisible(!licensed);
    if (licensed) keyEd_->setPlaceholderText("This PC is licensed");
}

void LicenseDialog::setBusy(bool busy, const QString& msg) {
    activateBtn_->setEnabled(!busy); deactivateBtn_->setEnabled(!busy); keyEd_->setEnabled(!busy);
    for (QPushButton* b : devBox_->findChildren<QPushButton*>()) b->setEnabled(!busy);
    msgLbl_->setStyleSheet(""); msgLbl_->setText(msg);
    if (!busy) refresh();
}

void LicenseDialog::clearDevices() {
    for (QWidget* w : devBox_->findChildren<QWidget*>(QString(), Qt::FindDirectChildrenOnly)) if (w != devicesLbl_) w->deleteLater();
    devBox_->hide();
}

void LicenseDialog::showDevices(const QList<bz::ActivationResult::Device>& devices) {
    clearDevices();
    for (const auto& d : devices) {
        auto* line = new QWidget; auto* h = new QHBoxLayout(line); h->setContentsMargins(0, 0, 0, 0);
        h->addWidget(new QLabel(d.name.isEmpty() ? "Unnamed PC" : d.name), 1);
        auto* b = new QPushButton("Free this PC"); h->addWidget(b);
        connect(b, &QPushButton::clicked, this, [this, id = d.id, name = d.name] {
            if (QMessageBox::question(this, "Free this PC", QString("Stop using this key on \"%1\"? That PC will need to be activated again to keep recording.").arg(name.isEmpty() ? "that PC" : name)) != QMessageBox::Yes) return;
            setBusy(true, "Working…"); mgr_->deactivate(pendingKey_, id);
        });
        devLayout_->addWidget(line);
    }
    devBox_->setVisible(!devices.isEmpty());
}

void LicenseDialog::onActivate() {
    const QString key = keyEd_->text().trimmed();
    if (key.isEmpty()) { msgLbl_->setStyleSheet("color:#b42318;"); msgLbl_->setText("Type or paste your licence key first."); return; }
    pendingKey_ = key; clearDevices(); setBusy(true, "Checking your key…"); mgr_->activate(key);
}

void LicenseDialog::onActivated(const bz::ActivationResult& r) {
    if (!isVisible() && !pendingKey_.size()) return;
    setBusy(false);
    if (r.ok) { msgLbl_->setStyleSheet("color:#067647;"); msgLbl_->setText("Licence activated. Thank you!"); keyEd_->clear(); pendingKey_.clear(); clearDevices(); return; }
    msgLbl_->setStyleSheet("color:#b42318;"); msgLbl_->setText(r.message);
    if (r.code == "device_limit") showDevices(r.devices);
}

void LicenseDialog::onDeactivateThisPc() {
    if (QMessageBox::question(this, "Deactivate this PC", "Stop using your licence on this PC? You can activate it again later, or use the key on another PC.") != QMessageBox::Yes) return;
    pendingKey_.clear(); setBusy(true, "Working…"); mgr_->deactivate();
}

void LicenseDialog::onDeactivated(const bz::ActivationResult& r) {
    setBusy(false);
    if (!r.ok) { msgLbl_->setStyleSheet("color:#b42318;"); msgLbl_->setText(r.message); return; }
    clearDevices();
    if (!pendingKey_.isEmpty()) { msgLbl_->setText("PC freed. Activating here…"); setBusy(true, "Checking your key…"); mgr_->activate(pendingKey_); return; }
    msgLbl_->setStyleSheet("color:#067647;"); msgLbl_->setText("This PC is no longer using the licence.");
}
