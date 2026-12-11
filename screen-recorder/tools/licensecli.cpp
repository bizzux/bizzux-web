// Developer tool (not shipped): drives the real LicenseManager against a server over HTTP.
//   licensecli --store <file> [--device <32 hex>] [--name <pc name>] [--clock-hours N] <status | activate KEY | refresh | deactivate [KEY [DEVICEID]]>
// Server address: environment variable BIZZUX_LICENSE_URL (for example http://localhost:3100).
#include <QCoreApplication>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QDateTime>
#include <QTimer>
#include <cstdio>
#include "../src/license.h"
using namespace bz;

static void Print(const QJsonObject& o) { printf("%s\n", QJsonDocument(o).toJson(QJsonDocument::Compact).constData()); fflush(stdout); }
static QJsonObject Describe(const ActivationResult& r) {
    QJsonArray d; for (auto& x : r.devices) d.append(QJsonObject{{"id", x.id}, {"name", x.name}});
    return {{"ok", r.ok}, {"code", r.code}, {"message", r.message}, {"networkError", r.networkError}, {"devices", d}};
}
static QJsonObject Describe(const LicStatus& s) {
    return {{"state", int(s.state)}, {"canRecord", s.canRecord}, {"trialDaysLeft", s.trialDaysLeft}, {"email", s.email}, {"maskedKey", s.maskedKey}, {"summary", s.summary}};
}

int main(int argc, char** argv) {
    QCoreApplication app(argc, argv);
    LicenseManager::Options o; o.useRegistryMirror = false;
    QStringList rest; const QStringList a = app.arguments();
    for (int i = 1; i < a.size(); ++i) {
        if (a[i] == "--store" && i + 1 < a.size()) o.storePath = a[++i];
        else if (a[i] == "--device" && i + 1 < a.size()) o.deviceId = a[++i];
        else if (a[i] == "--name" && i + 1 < a.size()) o.deviceName = a[++i];
        else if (a[i] == "--clock-hours" && i + 1 < a.size()) { const qint64 off = a[++i].toLongLong() * 3600; o.nowFn = [off] { return QDateTime::currentSecsSinceEpoch() + off; }; }
        else rest << a[i];
    }
    if (o.storePath.isEmpty() || rest.isEmpty()) { fprintf(stderr, "usage: licensecli --store FILE [--device ID] [--name NAME] status|activate KEY|refresh|deactivate [KEY [DEVICEID]]\n"); return 2; }
    LicenseManager m(o);
    const QString cmd = rest[0];
    QObject::connect(&m, &LicenseManager::activationFinished, [&](const ActivationResult& r) { Print(Describe(r)); app.exit(r.ok ? 0 : 1); });
    QObject::connect(&m, &LicenseManager::deactivationFinished, [&](const ActivationResult& r) { Print(Describe(r)); app.exit(r.ok ? 0 : 1); });
    QObject::connect(&m, &LicenseManager::licenceWithdrawn, [&](const QString& msg) { Print({{"withdrawn", msg}}); });
    if (cmd == "status") { Print(Describe(m.status())); return 0; }
    if (cmd == "activate" && rest.size() > 1) m.activate(rest[1]);
    else if (cmd == "deactivate") m.deactivate(rest.value(1), rest.value(2));
    else if (cmd == "refresh") { m.refreshIfDue(); QTimer::singleShot(4000, &app, [&] { Print(Describe(m.status())); app.exit(0); }); QObject::connect(&m, &LicenseManager::statusChanged, [&] { Print(Describe(m.status())); app.exit(0); }); }
    else { fprintf(stderr, "unknown command\n"); return 2; }
    QTimer::singleShot(30000, &app, [&] { fprintf(stderr, "timeout\n"); app.exit(3); });
    return app.exec();
}
