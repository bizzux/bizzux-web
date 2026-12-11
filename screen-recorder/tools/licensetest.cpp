// Developer tool (not shipped): unit tests for token checking, trial arithmetic and offline licence states.
//   licensetest id                 prints this PC's device id
//   licensetest run <fixtures.json> runs the tests (fixtures come from tools/license_client_test.mjs)
#include <QCoreApplication>
#include <QDir>
#include <QFile>
#include <QJsonDocument>
#include <QJsonObject>
#include <QTemporaryDir>
#include <cstdio>
#include "../src/license.h"
using namespace bz;

static int failures = 0, checks = 0;
#define CHECK(cond) do { ++checks; if (!(cond)) { ++failures; printf("FAIL line %d: %s\n", __LINE__, #cond); } } while (0)
static QByteArray Hex(const QString& h) { return QByteArray::fromHex(h.toLatin1()); }
static const qint64 DAY = 86400;

int main(int argc, char** argv) {
    QCoreApplication app(argc, argv);
    const QStringList a = app.arguments();
    if (a.size() > 1 && a[1] == "id") { printf("%s\n", MachineDeviceId().toLatin1().constData()); return 0; }
    if (a.size() < 3 || a[1] != "run") return 2;
    QFile ff(a[2]); if (!ff.open(QIODevice::ReadOnly)) { printf("cannot read fixtures\n"); return 2; }
    const QJsonObject fx = QJsonDocument::fromJson(ff.readAll()).object();
    const QByteArray X = Hex(fx["x"].toString()), Y = Hex(fx["y"].toString());
    const auto* px = reinterpret_cast<const unsigned char*>(X.constData()); const auto* py = reinterpret_cast<const unsigned char*>(Y.constData());
    const qint64 T0 = qint64(fx["now"].toDouble());
    const QString key = fx["key"].toString(); const QJsonObject tok = fx["tokens"].toObject();
    const QByteArray XO = Hex(fx["otherX"].toString()), YO = Hex(fx["otherY"].toString());

    // --- signature checks
    LicenseClaims c;
    CHECK(VerifyLicenseToken(tok["valid"].toString(), px, py, &c));
    CHECK(c.key == key && c.email == "buyer@example.com" && c.deviceId == MachineDeviceId() && c.exp - c.iat == 30 * DAY);
    CHECK(!VerifyLicenseToken(tok["tampered"].toString(), px, py, nullptr));
    CHECK(!VerifyLicenseToken(tok["valid"].toString(), reinterpret_cast<const unsigned char*>(XO.constData()), reinterpret_cast<const unsigned char*>(YO.constData()), nullptr));
    CHECK(!VerifyLicenseToken("garbage", px, py, nullptr));
    CHECK(!VerifyLicenseToken("", px, py, nullptr));
    CHECK(!VerifyLicenseToken("BZL1.abc.def", px, py, nullptr));

    QTemporaryDir dir; auto path = [&](const char* n) { return dir.filePath(n); };
    qint64 clock = T0;
    auto mk = [&](const QString& store) { LicenseManager::Options o; o.storePath = store; o.useRegistryMirror = false; o.nowFn = [&clock] { return clock; }; o.pubX = px; o.pubY = py; return o; };

    // --- trial
    { LicenseManager m(mk(path("t1.dat"))); auto s = m.status();
      CHECK(s.state == LicState::Trial && s.canRecord && s.trialDaysLeft == 7); }
    clock = T0 + 3 * DAY; { LicenseManager m(mk(path("t1.dat"))); auto s = m.status(); CHECK(s.state == LicState::Trial && s.trialDaysLeft == 4); }   // same store: not restarted
    clock = T0 + 6 * DAY + DAY / 2; { LicenseManager m(mk(path("t1.dat"))); auto s = m.status(); CHECK(s.state == LicState::Trial && s.trialDaysLeft == 1 && s.summary.contains("last day")); }
    clock = T0 + 7 * DAY - 1; { LicenseManager m(mk(path("t1.dat"))); CHECK(m.status().canRecord); }
    clock = T0 + 7 * DAY; { LicenseManager m(mk(path("t1.dat"))); auto s = m.status(); CHECK(s.state == LicState::TrialEnded && !s.canRecord); }
    clock = T0 + 400 * DAY; { LicenseManager m(mk(path("t1.dat"))); CHECK(!m.status().canRecord); }

    // --- clock rolled back after the app saw a later time
    clock = T0; LicenseManager::seedStoreForTests(path("t2.dat"), T0 - DAY, T0 + 5 * DAY, "", "");
    { LicenseManager m(mk(path("t2.dat"))); auto s = m.status(); CHECK(s.state == LicState::TrialEnded && !s.canRecord && s.summary.contains("clock")); }
    LicenseManager::seedStoreForTests(path("t3.dat"), T0 - DAY, T0 + 3600, "", "");           // small drift (an hour) is fine
    { LicenseManager m(mk(path("t3.dat"))); CHECK(m.status().canRecord); }

    // --- unreadable or tampered store: behaves like a first launch, never crashes
    { QFile f(path("t4.dat")); f.open(QIODevice::WriteOnly); f.write("not a dpapi blob"); f.close();
      LicenseManager m(mk(path("t4.dat"))); CHECK(m.status().state == LicState::Trial); }

    // --- licensed states
    const qint64 iat = T0, exp = T0 + 30 * DAY;
    clock = T0 + DAY; LicenseManager::seedStoreForTests(path("l1.dat"), T0 - 30 * DAY, T0, key, tok["valid"].toString());
    { LicenseManager m(mk(path("l1.dat"))); auto s = m.status(); CHECK(s.state == LicState::Licensed && s.canRecord && s.email == "buyer@example.com" && s.summary.contains("buyer@example.com")); CHECK(s.maskedKey.startsWith("BSR-") && s.maskedKey.endsWith(key.right(4)) && !s.maskedKey.contains(key.mid(9, 4))); CHECK(m.currentKey() == key); }
    clock = exp + DAY; { LicenseManager m(mk(path("l1.dat"))); auto s = m.status(); CHECK(s.state == LicState::LicensedOverdue && s.canRecord); }            // inside the 7 day grace
    clock = exp + 8 * DAY; { LicenseManager m(mk(path("l1.dat"))); auto s = m.status(); CHECK(s.state == LicState::CheckRequired && !s.canRecord); }  // beyond grace
    clock = T0 + DAY; LicenseManager::seedStoreForTests(path("l2.dat"), T0 - 30 * DAY, T0, key, tok["otherDevice"].toString());
    { LicenseManager m(mk(path("l2.dat"))); CHECK(m.status().state != LicState::Licensed); }                                       // token for another PC
    LicenseManager::seedStoreForTests(path("l3.dat"), T0 - 30 * DAY, T0, key, tok["otherKeySigned"].toString());
    { LicenseManager m(mk(path("l3.dat"))); CHECK(m.status().state != LicState::Licensed); }                                       // signed by someone else
    LicenseManager::seedStoreForTests(path("l4.dat"), T0 - 30 * DAY, T0, "BSR-AAAA-BBBB-CCCC-DDDD", tok["valid"].toString());
    { LicenseManager m(mk(path("l4.dat"))); CHECK(m.status().state != LicState::Licensed); }                                       // stored key differs from the token's key
    clock = T0 - 5 * DAY; LicenseManager::seedStoreForTests(path("l5.dat"), T0 - 30 * DAY, T0 + 2 * DAY, key, tok["valid"].toString());
    { LicenseManager m(mk(path("l5.dat"))); CHECK(m.status().state == LicState::CheckRequired && !m.status().canRecord); }          // clock wound back while licensed
    clock = T0 - 2 * DAY; LicenseManager::seedStoreForTests(path("l7.dat"), T0 - 30 * DAY, T0 - 2 * DAY, key, tok["valid"].toString());   // consistent store, but the clock is before the token was issued
    { LicenseManager m(mk(path("l7.dat"))); CHECK(m.status().state == LicState::CheckRequired && !m.status().canRecord); }
    clock = T0 - DAY / 2; LicenseManager::seedStoreForTests(path("l8.dat"), T0 - 30 * DAY, T0 - DAY / 2, key, tok["valid"].toString());       // half a day early is tolerated
    { LicenseManager m(mk(path("l8.dat"))); CHECK(m.status().canRecord); }
    clock = T0 + DAY; LicenseManager::seedStoreForTests(path("l6.dat"), T0 - 30 * DAY, T0, key, tok["valid"].toString());
    { LicenseManager m(mk(path("l6.dat"))); CHECK(m.status().canRecord); }
    { QFile f(path("l6.dat")); f.open(QIODevice::ReadWrite); QByteArray b = f.readAll(); b[b.size() / 2] ^= 0x55; f.seek(0); f.write(b); f.close();
      LicenseManager m(mk(path("l6.dat"))); CHECK(m.status().state == LicState::Trial || m.status().state == LicState::TrialEnded); }  // corrupted licensed store never grants a licence
    (void)iat;

    printf("%d checks, %d failures\n", checks, failures);
    return failures ? 1 : 0;
}
