#include <QApplication>
#include <QIcon>
#include <QStringList>
#include <QMessageBox>
#include <QTimer>
#include <windows.h>
#include "ui.h"
#include "licensedlg.h"

int main(int argc, char** argv) {
    QApplication app(argc, argv);
    QApplication::setOrganizationName("Bizzux");
    QApplication::setApplicationName("Bizzux Screen Recorder");
    QApplication::setApplicationVersion("0.2.0");
    QApplication::setStyle("Fusion");
    QApplication::setWindowIcon(QIcon(":/icon.png"));

    // One copy at a time: two copies would fight over the global hotkeys and the output device.
    HANDLE mutex = CreateMutexW(nullptr, TRUE, L"Local\\Bizzux.ScreenRecorder.SingleInstance");
    if (GetLastError() == ERROR_ALREADY_EXISTS) {
        QMessageBox::information(nullptr, "Bizzux Screen Recorder", "Bizzux Screen Recorder is already running. Look for it in the taskbar or the system tray.");
        return 0;
    }
    MainWindow w;
    w.show();
    // Developer aid: "--grab out.png" saves a picture of the window and exits (used to check the layout).
    const QStringList args = QApplication::arguments();
    int fo = int(args.indexOf("--folder")); if (fo >= 0 && fo + 1 < args.size()) w.SetFolder(args.at(fo + 1));
    int g = int(args.indexOf("--grab"));
    if (g >= 0 && g + 1 < args.size()) { QString out = args.at(g + 1); QTimer::singleShot(700, [&app, &w, out] { w.grab().save(out); app.quit(); }); }
    // Developer aid: "--grab-licence out.png" saves a picture of the licence dialog and exits.
    int gl = int(args.indexOf("--grab-licence"));
    if (gl >= 0 && gl + 1 < args.size()) {
        QString out = args.at(gl + 1);
        QTimer::singleShot(900, [&app, &w, out] { auto* m = new bz::LicenseManager; auto* d = new LicenseDialog(m, &w); d->show(); QTimer::singleShot(400, [&app, d, out] { d->grab().save(out); app.quit(); }); });
    }
    // Developer aid: "--selftest N" presses Start, records N seconds, presses Stop and exits (same code path as the buttons).
    int t = int(args.indexOf("--selftest"));
    if (t >= 0 && t + 1 < args.size()) {
        int secs = args.at(t + 1).toInt();
        QTimer::singleShot(1500, [&w] { QMetaObject::invokeMethod(&w, "onRecordClicked", Qt::DirectConnection); });
        QTimer::singleShot(1500 + secs * 1000, [&w] { QMetaObject::invokeMethod(&w, "onRecordClicked", Qt::DirectConnection); });
        QTimer::singleShot(1500 + secs * 1000 + 1500, [&app] { app.quit(); });
    }
    int rc = app.exec();
    if (mutex) CloseHandle(mutex);
    return rc;
}
