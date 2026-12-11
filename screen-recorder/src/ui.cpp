// Bizzux Screen Recorder: Qt Widgets user interface implementation.
#include "ui.h"
#include "licensedlg.h"

#include <QApplication>
#include <QCheckBox>
#include <QCloseEvent>
#include <QComboBox>
#include <QDateTime>
#include <QDesktopServices>
#include <QDir>
#include <QFileDialog>
#include <QFileInfo>
#include <QGroupBox>
#include <QGuiApplication>
#include <QHBoxLayout>
#include <QKeyEvent>
#include <QLabel>
#include <QLineEdit>
#include <QMenu>
#include <QMessageBox>
#include <QMouseEvent>
#include <QPainter>
#include <QPushButton>
#include <QRadioButton>
#include <QScreen>
#include <QSettings>
#include <QStandardPaths>
#include <QSystemTrayIcon>
#include <QUrl>
#include <QVBoxLayout>
#include <QStyle>
#include <algorithm>
#include <windows.h>
#include <shellapi.h>

#ifndef WDA_EXCLUDEFROMCAPTURE
#define WDA_EXCLUDEFROMCAPTURE 0x00000011
#endif

static QString FmtTime(double s) {
    int t = int(s); return QString("%1:%2:%3").arg(t / 3600).arg((t / 60) % 60, 2, 10, QChar('0')).arg(t % 60, 2, 10, QChar('0'));
}

// ====================================================================== RegionSelector
RegionSelector::RegionSelector(QScreen* screen) : QWidget(nullptr, Qt::FramelessWindowHint | Qt::WindowStaysOnTopHint | Qt::Tool) {
    setAttribute(Qt::WA_TranslucentBackground);
    setAttribute(Qt::WA_DeleteOnClose);
    setCursor(Qt::CrossCursor);
    setFocusPolicy(Qt::StrongFocus);
    setGeometry(screen->geometry());
}
QRect RegionSelector::Current() const { return QRect(a_, b_).normalized(); }
void RegionSelector::paintEvent(QPaintEvent*) {
    QPainter p(this);
    p.setCompositionMode(QPainter::CompositionMode_Source);
    p.fillRect(rect(), QColor(0, 0, 0, 120));
    QRect r = Current();
    if (dragging_ && r.width() > 1 && r.height() > 1) {
        p.fillRect(r, QColor(255, 255, 255, 1));     // nearly clear but still receives the mouse
        p.setCompositionMode(QPainter::CompositionMode_SourceOver);
        p.setPen(QPen(QColor(226, 48, 48), 2)); p.setBrush(Qt::NoBrush); p.drawRect(r.adjusted(0, 0, -1, -1));
        QString t = QString("%1 × %2").arg(int(r.width() * devicePixelRatioF())).arg(int(r.height() * devicePixelRatioF()));
        QFontMetrics fm(p.font()); QRect tr(r.left(), std::max(0, r.top() - fm.height() - 8), fm.horizontalAdvance(t) + 14, fm.height() + 6);
        p.fillRect(tr, QColor(24, 32, 52, 230)); p.setPen(Qt::white); p.drawText(tr, Qt::AlignCenter, t);
    } else {
        p.setCompositionMode(QPainter::CompositionMode_SourceOver);
        QString t = "Drag to choose the area to record.   Esc to cancel.";
        QFont f = p.font(); f.setPointSize(14); p.setFont(f); QFontMetrics fm(f);
        QRect tr(0, 0, fm.horizontalAdvance(t) + 40, fm.height() + 24); tr.moveCenter(rect().center());
        p.setBrush(QColor(24, 32, 52, 230)); p.setPen(Qt::NoPen); p.drawRoundedRect(tr, 10, 10);
        p.setPen(Qt::white); p.drawText(tr, Qt::AlignCenter, t);
    }
}
void RegionSelector::mousePressEvent(QMouseEvent* e) { if (e->button() == Qt::LeftButton) { a_ = b_ = e->pos(); dragging_ = true; update(); } }
void RegionSelector::mouseMoveEvent(QMouseEvent* e) { if (dragging_) { b_ = e->pos(); update(); } }
void RegionSelector::mouseReleaseEvent(QMouseEvent* e) {
    if (!dragging_ || e->button() != Qt::LeftButton) return;
    b_ = e->pos(); dragging_ = false; QRect r = Current().intersected(rect()); done_ = true;
    if (r.width() < 32 || r.height() < 32) emit cancelled(); else emit selected(r);
    close();
}
void RegionSelector::keyPressEvent(QKeyEvent* e) { if (e->key() == Qt::Key_Escape) { done_ = true; emit cancelled(); close(); } }
void RegionSelector::closeEvent(QCloseEvent* e) { if (!done_) { done_ = true; emit cancelled(); } e->accept(); }

// ====================================================================== MainWindow
MainWindow::MainWindow() {
    setWindowTitle("Bizzux Screen Recorder");
    setMinimumWidth(440);
    setStyleSheet(
        "QWidget{font-family:'Segoe UI';font-size:10pt;}"
        "QGroupBox{font-weight:600;border:1px solid #d5d9e2;border-radius:8px;margin-top:12px;padding:12px 10px 8px 10px;}"
        "QGroupBox::title{subcontrol-origin:margin;left:10px;padding:0 4px;}"
        "QPushButton{padding:6px 12px;border:1px solid #c3c9d6;border-radius:6px;background:#f5f6fa;}"
        "QPushButton:hover{background:#e9ecf4;} QPushButton:disabled{color:#9aa1b2;background:#f0f1f5;}"
        "QPushButton#rec{background:#d92d20;color:white;border:none;font-size:12pt;font-weight:700;min-height:40px;}"
        "QPushButton#rec:hover{background:#b92318;} QPushButton#rec[recording=true]{background:#1f2a44;}"
        "QLabel#time{font-family:Consolas;font-size:26pt;font-weight:600;color:#1f2a44;}");

    auto* root = new QVBoxLayout(this);

    auto* gWhat = new QGroupBox("What to record");
    auto* wl = new QVBoxLayout(gWhat);
    displayCb_ = new QComboBox; wl->addWidget(displayCb_);
    auto* modeRow = new QHBoxLayout; fullRb_ = new QRadioButton("Full screen"); regionRb_ = new QRadioButton("Part of the screen");
    fullRb_->setChecked(true); modeRow->addWidget(fullRb_); modeRow->addWidget(regionRb_); modeRow->addStretch(); wl->addLayout(modeRow);
    auto* regRow = new QHBoxLayout; pickBtn_ = new QPushButton("Choose area…"); regionLbl_ = new QLabel("No area chosen yet"); regionLbl_->setStyleSheet("color:#5b6478;");
    regRow->addWidget(pickBtn_); regRow->addWidget(regionLbl_, 1); wl->addLayout(regRow);
    root->addWidget(gWhat);

    auto* gSound = new QGroupBox("Sound");
    auto* sl = new QVBoxLayout(gSound);
    sysCb_ = new QCheckBox("Computer sound (what you hear)"); micCb_ = new QCheckBox("Microphone");
    sl->addWidget(sysCb_); sl->addWidget(micCb_);
    root->addWidget(gSound);

    auto* gVideo = new QGroupBox("Video");
    auto* vl = new QHBoxLayout(gVideo);
    fpsCb_ = new QComboBox; for (int f : {15, 24, 30, 60}) fpsCb_->addItem(QString("%1 frames/s").arg(f), f);
    qualCb_ = new QComboBox; qualCb_->addItems({"Smaller file", "Balanced", "Best quality"});
    vl->addWidget(new QLabel("Speed")); vl->addWidget(fpsCb_); vl->addSpacing(12); vl->addWidget(new QLabel("Quality")); vl->addWidget(qualCb_); vl->addStretch();
    root->addWidget(gVideo);

    auto* gSave = new QGroupBox("Save to");
    auto* fl = new QHBoxLayout(gSave);
    folderEd_ = new QLineEdit; browseBtn_ = new QPushButton("Browse…"); fl->addWidget(folderEd_, 1); fl->addWidget(browseBtn_);
    root->addWidget(gSave);

    timeLbl_ = new QLabel("0:00:00"); timeLbl_->setObjectName("time"); timeLbl_->setAlignment(Qt::AlignCenter); root->addWidget(timeLbl_);
    auto* bRow = new QHBoxLayout; recBtn_ = new QPushButton("Start recording"); recBtn_->setObjectName("rec"); pauseBtn_ = new QPushButton("Pause");
    pauseBtn_->setMinimumHeight(40); bRow->addWidget(recBtn_, 3); bRow->addWidget(pauseBtn_, 1); root->addLayout(bRow);
    statusLbl_ = new QLabel("Ready."); statusLbl_->setWordWrap(true); root->addWidget(statusLbl_);
    auto* oRow = new QHBoxLayout; openBtn_ = new QPushButton("Show in folder"); playBtn_ = new QPushButton("Play last recording");
    oRow->addWidget(openBtn_); oRow->addWidget(playBtn_); oRow->addStretch(); root->addLayout(oRow);
    hintLbl_ = new QLabel("Shortcuts: Ctrl+Alt+R start/stop · Ctrl+Alt+P pause/resume"); hintLbl_->setStyleSheet("color:#5b6478;font-size:9pt;"); root->addWidget(hintLbl_);
    auto* licRow = new QHBoxLayout; licLbl_ = new QLabel; licLbl_->setStyleSheet("color:#5b6478;font-size:9pt;"); licLbl_->setWordWrap(true);
    licBtn_ = new QPushButton("Licence…"); licRow->addWidget(licLbl_, 1); licRow->addWidget(licBtn_); root->addLayout(licRow);

    QSettings s;
    folderEd_->setText(s.value("folder", QDir::toNativeSeparators(QStandardPaths::writableLocation(QStandardPaths::MoviesLocation) + "/Bizzux Recordings")).toString());
    sysCb_->setChecked(s.value("sys", true).toBool()); micCb_->setChecked(s.value("mic", true).toBool());
    fpsCb_->setCurrentIndex(std::max(0, fpsCb_->findData(s.value("fps", 30).toInt()))); qualCb_->setCurrentIndex(std::clamp(s.value("quality", 1).toInt(), 0, 2));
    (s.value("region", false).toBool() ? regionRb_ : fullRb_)->setChecked(true);

    refreshDisplays();
    connect(recBtn_, &QPushButton::clicked, this, &MainWindow::onRecordClicked);
    connect(licBtn_, &QPushButton::clicked, this, &MainWindow::openLicenseDialog);
    connect(&lic_, &bz::LicenseManager::statusChanged, this, &MainWindow::updateLicenseUi);
    connect(&lic_, &bz::LicenseManager::licenceWithdrawn, this, [this](const QString& msg) {
        QMessageBox::warning(this, "Licence", msg + "\n\nIf you think this is a mistake, contact Bizzux support with your key.");
    });
    licTimer_.setInterval(3600 * 1000); connect(&licTimer_, &QTimer::timeout, &lic_, &bz::LicenseManager::refreshIfDue); licTimer_.start();
    QTimer::singleShot(3000, &lic_, &bz::LicenseManager::refreshIfDue);
    updateLicenseUi();
    connect(pauseBtn_, &QPushButton::clicked, this, &MainWindow::onPauseClicked);
    connect(pickBtn_, &QPushButton::clicked, this, &MainWindow::pickRegion);
    connect(browseBtn_, &QPushButton::clicked, this, &MainWindow::browseFolder);
    connect(fullRb_, &QRadioButton::toggled, this, &MainWindow::updateUi);
    connect(displayCb_, &QComboBox::currentIndexChanged, this, [this] { haveRegion_ = false; updateUi(); });
    connect(openBtn_, &QPushButton::clicked, this, [this] {
        if (!lastPath_.isEmpty() && QFileInfo::exists(lastPath_)) { QString arg = "/select,\"" + QDir::toNativeSeparators(lastPath_) + "\""; ShellExecuteW(nullptr, L"open", L"explorer.exe", arg.toStdWString().c_str(), nullptr, SW_SHOWNORMAL); }
        else QDesktopServices::openUrl(QUrl::fromLocalFile(folderEd_->text()));
    });
    connect(playBtn_, &QPushButton::clicked, this, [this] { if (!lastPath_.isEmpty()) QDesktopServices::openUrl(QUrl::fromLocalFile(lastPath_)); });
    connect(&timer_, &QTimer::timeout, this, &MainWindow::onTick);
    timer_.setInterval(250);

    if (QSystemTrayIcon::isSystemTrayAvailable()) {
        tray_ = new QSystemTrayIcon(windowIcon(), this); tray_->setToolTip("Bizzux Screen Recorder");
        auto* m = new QMenu(this);
        m->addAction("Show window", this, [this] { showNormal(); raise(); activateWindow(); });
        m->addAction("Start / stop recording", this, &MainWindow::onRecordClicked);
        m->addSeparator(); m->addAction("Quit", this, &QWidget::close);
        tray_->setContextMenu(m);
        connect(tray_, &QSystemTrayIcon::activated, this, [this](QSystemTrayIcon::ActivationReason r) { if (r == QSystemTrayIcon::Trigger) { showNormal(); raise(); activateWindow(); } });
        tray_->show();
    }
    updateUi();
    adjustSize();
}

void MainWindow::SetFolder(const QString& f) { folderEd_->setText(QDir::toNativeSeparators(f)); }

MainWindow::~MainWindow() {
    if (hotkeysTried_) { UnregisterHotKey(reinterpret_cast<HWND>(winId()), 1); UnregisterHotKey(reinterpret_cast<HWND>(winId()), 2); }
}

void MainWindow::showEvent(QShowEvent* e) {
    QWidget::showEvent(e);
    if (!hotkeysTried_) {
        hotkeysTried_ = true; HWND h = reinterpret_cast<HWND>(winId());
        bool a = RegisterHotKey(h, 1, MOD_CONTROL | MOD_ALT | MOD_NOREPEAT, 'R'), b = RegisterHotKey(h, 2, MOD_CONTROL | MOD_ALT | MOD_NOREPEAT, 'P');
        if (!a || !b) { hintLbl_->setText("Shortcuts unavailable: another program already uses Ctrl+Alt+R or Ctrl+Alt+P. Use the buttons."); bz::Log("Hotkey registration failed"); }
    }
}

bool MainWindow::nativeEvent(const QByteArray& type, void* message, qintptr* result) {
    if (type == "windows_generic_MSG") {
        MSG* m = static_cast<MSG*>(message);
        if (m->message == WM_HOTKEY) {
            if (m->wParam == 1) QMetaObject::invokeMethod(this, "onRecordClicked", Qt::QueuedConnection);
            else if (m->wParam == 2) QMetaObject::invokeMethod(this, "onPauseClicked", Qt::QueuedConnection);
            return true;
        }
    }
    return QWidget::nativeEvent(type, message, result);
}

void MainWindow::saveSettings() {
    QSettings s; s.setValue("folder", folderEd_->text()); s.setValue("sys", sysCb_->isChecked()); s.setValue("mic", micCb_->isChecked());
    s.setValue("fps", fpsCb_->currentData()); s.setValue("quality", qualCb_->currentIndex()); s.setValue("region", regionRb_->isChecked());
}

void MainWindow::closeEvent(QCloseEvent* e) {
    if (selecting_) { e->ignore(); return; }
    if (rec_.Running()) {
        if (QMessageBox::question(this, "Recording in progress", "A recording is running. Stop it, save the file and exit?") != QMessageBox::Yes) { e->ignore(); return; }
        stopRecording();
    }
    saveSettings();
    e->accept();
    QApplication::quit();
}

void MainWindow::refreshDisplays() {
    displayCb_->blockSignals(true); displayCb_->clear();
    auto mons = bz::ListMonitors(); int n = 1;
    for (auto& m : mons) { displayCb_->addItem(QString("Display %1%2  (%3 × %4)").arg(n++).arg(m.primary ? ", main" : "").arg(m.width).arg(m.height)); }
    displayCb_->blockSignals(false);
}

QScreen* MainWindow::ScreenFor(int idx) const {
    auto mons = bz::ListMonitors();
    if (idx >= 0 && size_t(idx) < mons.size()) {
        QString name = QString::fromStdWString(mons[size_t(idx)].name);
        for (QScreen* s : QGuiApplication::screens()) if (s->name() == name) return s;
        for (QScreen* s : QGuiApplication::screens()) {   // fall back to matching the top-left corner in physical pixels
            QRect g = s->geometry(); qreal d = s->devicePixelRatio();
            if (qRound(g.x() * d) == mons[size_t(idx)].left && qRound(g.y() * d) == mons[size_t(idx)].top) return s;
        }
    }
    return QGuiApplication::primaryScreen();
}

void MainWindow::browseFolder() {
    QString d = QFileDialog::getExistingDirectory(this, "Choose where to save recordings", folderEd_->text());
    if (!d.isEmpty()) folderEd_->setText(QDir::toNativeSeparators(d));
}

void MainWindow::pickRegion() {
    int idx = displayCb_->currentIndex(); QScreen* sc = ScreenFor(idx); if (!sc) return;
    selecting_ = true; hide();
    QTimer::singleShot(250, this, [this, sc, idx] {
        auto* sel = new RegionSelector(sc);
        connect(sel, &RegionSelector::selected, this, [this, sc, idx](QRect r) {
            qreal d = sc->devicePixelRatio();
            rx_ = qRound(r.x() * d); ry_ = qRound(r.y() * d); rw_ = qRound(r.width() * d) & ~1; rh_ = qRound(r.height() * d) & ~1;
            haveRegion_ = true; regionMonitor_ = idx; regionRb_->setChecked(true);
        });
        connect(sel, &RegionSelector::destroyed, this, [this] { selecting_ = false; show(); raise(); activateWindow(); updateUi(); });
        sel->show(); sel->raise(); sel->activateWindow(); sel->setFocus();
    });
}

void MainWindow::updateUi() {
    bool run = rec_.Running(), paused = rec_.Paused();
    bool regionMode = regionRb_->isChecked();
    pickBtn_->setEnabled(regionMode && !run);
    regionLbl_->setText(regionMode ? (haveRegion_ && regionMonitor_ == displayCb_->currentIndex() ? QString("Area: %1 × %2 pixels").arg(rw_).arg(rh_) : "No area chosen yet") : "The whole display is recorded");
    for (QWidget* w : std::initializer_list<QWidget*>{displayCb_, fullRb_, regionRb_, sysCb_, micCb_, fpsCb_, qualCb_, folderEd_, browseBtn_}) w->setEnabled(!run);
    recBtn_->setText(run ? "Stop recording" : "Start recording"); recBtn_->setProperty("recording", run); recBtn_->style()->unpolish(recBtn_); recBtn_->style()->polish(recBtn_);
    pauseBtn_->setEnabled(run); pauseBtn_->setText(paused ? "Resume" : "Pause");
    bool have = !lastPath_.isEmpty() && QFileInfo::exists(lastPath_);
    playBtn_->setEnabled(have && !run); openBtn_->setEnabled(!run);
}

void MainWindow::updateLicenseUi() {
    const bz::LicStatus st = lic_.status();
    licLbl_->setText(st.summary);
    licLbl_->setStyleSheet(st.canRecord ? "color:#5b6478;font-size:9pt;" : "color:#b42318;font-size:9pt;font-weight:600;");
}

void MainWindow::openLicenseDialog() {
    LicenseDialog dlg(&lic_, this);
    dlg.exec();
    updateLicenseUi();
}

void MainWindow::onPauseClicked() {
    if (!rec_.Running()) return;
    if (rec_.Paused()) { rec_.Resume(); statusLbl_->setText("Recording…"); } else { rec_.Pause(); statusLbl_->setText("Paused. Nothing is being recorded."); }
    updateUi();
}

void MainWindow::onRecordClicked() {
    bz::Log(std::string("UI: record button, running=") + (rec_.Running() ? "yes" : "no") + ", selecting=" + (selecting_ ? "yes" : "no"));
    if (selecting_) return;
    if (rec_.Running()) stopRecording(); else startRecording();
}

void MainWindow::startRecording() {
    if (!lic_.status().canRecord) {
        bz::Log("UI: recording blocked by licence state");
        QMessageBox::information(this, "Licence needed", lic_.status().summary + "\n\nEnter your licence key, or buy one, to keep recording.");
        openLicenseDialog();
        if (!lic_.status().canRecord) return;
    }
    int idx = displayCb_->currentIndex(); auto mons = bz::ListMonitors();
    if (idx < 0 || size_t(idx) >= mons.size()) { QMessageBox::warning(this, "No display", "The selected display is not available. Reconnect it or choose another."); refreshDisplays(); return; }
    bz::RecordConfig c; c.monitorIndex = idx; c.fps = fpsCb_->currentData().toInt(); c.quality = qualCb_->currentIndex(); c.systemAudio = sysCb_->isChecked(); c.microphone = micCb_->isChecked();
    if (regionRb_->isChecked()) {
        if (!haveRegion_ || regionMonitor_ != idx) { QMessageBox::information(this, "Choose an area", "Choose the part of the screen to record first."); pickRegion(); return; }
        c.region = true; c.rx = rx_; c.ry = ry_; c.rw = rw_; c.rh = rh_;
    }
    bz::Log("UI: starting, region mode " + std::string(regionRb_->isChecked() ? "yes" : "no") + ", folder " + folderEd_->text().toStdString());
    QString folder = folderEd_->text().trimmed(); if (folder.isEmpty()) { QMessageBox::warning(this, "Save to", "Choose a folder to save the recording in."); return; }
    QDir().mkpath(folder);
    currentPath_ = QDir::toNativeSeparators(QDir(folder).filePath("Bizzux-" + QDateTime::currentDateTime().toString("yyyy-MM-dd_HH-mm-ss") + ".mp4"));
    c.outputPath = currentPath_.toStdWString();
    statusLbl_->setText("Starting…"); QApplication::processEvents();
    std::string err;
    if (!rec_.Start(c, err)) {
        QMessageBox::critical(this, "Cannot start recording", QString::fromStdString(err) + "\n\nTechnical details are saved in:\n" + QString::fromStdWString(bz::LogDirectory()));
        statusLbl_->setText("Ready."); updateUi(); return;
    }
    // Keep this window out of the recording; if Windows cannot do that, get out of the way instead.
    if (!SetWindowDisplayAffinity(reinterpret_cast<HWND>(winId()), WDA_EXCLUDEFROMCAPTURE)) showMinimized();
    shownWarnings_.clear(); saveSettings(); timer_.start();
    statusLbl_->setText(QString("Recording…  saving to %1").arg(currentPath_));
    if (tray_) tray_->setToolTip("Bizzux Screen Recorder — recording");
    updateUi();
}

void MainWindow::stopRecording() {
    timer_.stop(); std::string err; bz::RecordStats st;
    bool ok = rec_.Stop(err, &st);
    SetWindowDisplayAffinity(reinterpret_cast<HWND>(winId()), 0);
    if (isMinimized()) showNormal();
    if (tray_) tray_->setToolTip("Bizzux Screen Recorder");
    bool exists = QFileInfo::exists(currentPath_) && QFileInfo(currentPath_).size() > 0;
    if (exists) lastPath_ = currentPath_;
    timeLbl_->setText(FmtTime(st.seconds));
    if (ok) statusLbl_->setText(QString("Saved: %1 recorded, %2 MB.\n%3").arg(FmtTime(st.seconds)).arg(st.fileBytes / 1048576.0, 0, 'f', 1).arg(currentPath_));
    else {
        statusLbl_->setText("The recording stopped with a problem: " + QString::fromStdString(err) + (exists ? "\nWhat was recorded before the problem is saved at:\n" + currentPath_ : QString()));
        QMessageBox::warning(this, "Recording problem", QString::fromStdString(err) + (exists ? "\n\nWhat was recorded before this is saved." : ""));
    }
    raise(); activateWindow(); updateUi();
}

void MainWindow::onTick() {
    if (!rec_.Running()) return;
    timeLbl_->setText(FmtTime(rec_.ElapsedSeconds()));
    std::string ae = rec_.AsyncError();
    if (!ae.empty()) { stopRecording(); return; }
    auto w = rec_.Warnings(); QString j; for (auto& x : w) j += QString::fromStdString(x) + "\n";
    if (j != shownWarnings_) { shownWarnings_ = j; if (!j.isEmpty()) statusLbl_->setText("Recording…\n" + j.trimmed()); }
    if (!rec_.Paused() && j.isEmpty()) statusLbl_->setText(QString("Recording…  %1 MB so far").arg(rec_.FileBytes() / 1048576.0, 0, 'f', 1));
}
