// Bizzux Screen Recorder: Qt Widgets user interface.
#pragma once
#include <QPoint>
#include <QRect>
#include <QString>
#include <QTimer>
#include <QWidget>
#include "license.h"
#include "recorder.h"

class QCheckBox;
class QComboBox;
class QLabel;
class QLineEdit;
class QPushButton;
class QRadioButton;
class QScreen;
class QSystemTrayIcon;

// Full-screen dimmed overlay on one display; the user drags the area to record.
class RegionSelector : public QWidget {
    Q_OBJECT
public:
    explicit RegionSelector(QScreen* screen);
signals:
    void selected(QRect rectInScreen);   // logical pixels, relative to the screen's top-left
    void cancelled();
protected:
    void paintEvent(QPaintEvent*) override;
    void mousePressEvent(QMouseEvent*) override;
    void mouseMoveEvent(QMouseEvent*) override;
    void mouseReleaseEvent(QMouseEvent*) override;
    void keyPressEvent(QKeyEvent*) override;
    void closeEvent(QCloseEvent*) override;
private:
    QRect Current() const;
    QPoint a_, b_;
    bool dragging_ = false, done_ = false;
};

class MainWindow : public QWidget {
    Q_OBJECT
public:
    MainWindow();
    ~MainWindow() override;
    void SetFolder(const QString& f);
protected:
    void showEvent(QShowEvent*) override;
    void closeEvent(QCloseEvent*) override;
    bool nativeEvent(const QByteArray& type, void* message, qintptr* result) override;
private slots:
    void onRecordClicked();
    void onPauseClicked();
    void onTick();
    void pickRegion();
    void browseFolder();
    void refreshDisplays();
    void updateUi();
    void openLicenseDialog();
    void updateLicenseUi();
private:
    void startRecording();
    void stopRecording();
    QScreen* ScreenFor(int monitorIndex) const;
    void saveSettings();

    bz::Recorder rec_;
    bz::LicenseManager lic_;
    QTimer licTimer_;
    QTimer timer_;
    QComboBox *displayCb_, *fpsCb_, *qualCb_;
    QRadioButton *fullRb_, *regionRb_;
    QPushButton *pickBtn_, *browseBtn_, *recBtn_, *pauseBtn_, *openBtn_, *playBtn_;
    QCheckBox *sysCb_, *micCb_;
    QLineEdit* folderEd_;
    QLabel *regionLbl_, *timeLbl_, *statusLbl_, *hintLbl_, *licLbl_;
    QPushButton* licBtn_;
    QSystemTrayIcon* tray_ = nullptr;
    bool haveRegion_ = false, hotkeysTried_ = false, selecting_ = false;
    int regionMonitor_ = -1, rx_ = 0, ry_ = 0, rw_ = 0, rh_ = 0;
    QString currentPath_, lastPath_, shownWarnings_;
};
