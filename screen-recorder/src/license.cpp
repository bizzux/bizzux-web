// Bizzux Screen Recorder: licence and trial handling. See license.h.
#include "license.h"
#include "license_pubkey.h"
#include "recorder.h"   // bz::Log

#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QJsonDocument>
#include <QJsonObject>
#include <QJsonArray>
#include <QNetworkReply>
#include <QNetworkRequest>
#include <QStandardPaths>
#include <QUrl>
#include <windows.h>
#include <bcrypt.h>
#include <wincrypt.h>
#include <dpapi.h>

#pragma comment(lib, "bcrypt.lib")
#pragma comment(lib, "crypt32.lib")
#pragma comment(lib, "advapi32.lib")

namespace bz {

// ----------------------------------------------------------------------------- crypto helpers
static QByteArray Sha256(const QByteArray& data) {
    QByteArray out(32, 0);
    BCRYPT_ALG_HANDLE alg = nullptr;
    if (BCryptOpenAlgorithmProvider(&alg, BCRYPT_SHA256_ALGORITHM, nullptr, 0) != 0) return {};
    NTSTATUS st = BCryptHash(alg, nullptr, 0, reinterpret_cast<PUCHAR>(const_cast<char*>(data.constData())), ULONG(data.size()), reinterpret_cast<PUCHAR>(out.data()), 32);
    BCryptCloseAlgorithmProvider(alg, 0);
    return st == 0 ? out : QByteArray();
}

bool VerifyLicenseToken(const QString& token, const unsigned char* pubX, const unsigned char* pubY, LicenseClaims* out) {
    const QStringList parts = token.split('.');
    if (parts.size() != 3 || parts[0] != "BZL1") return false;
    const QByteArray signedPart = parts[1].toLatin1();
    const QByteArray sig = QByteArray::fromBase64(parts[2].toLatin1(), QByteArray::Base64UrlEncoding | QByteArray::AbortOnBase64DecodingErrors);
    if (sig.size() != 64) return false;
    const QByteArray hash = Sha256(signedPart);
    if (hash.size() != 32) return false;

    BCRYPT_ALG_HANDLE alg = nullptr; BCRYPT_KEY_HANDLE key = nullptr;
    if (BCryptOpenAlgorithmProvider(&alg, BCRYPT_ECDSA_P256_ALGORITHM, nullptr, 0) != 0) return false;
    QByteArray blob(int(sizeof(BCRYPT_ECCKEY_BLOB)) + 64, 0);
    auto* h = reinterpret_cast<BCRYPT_ECCKEY_BLOB*>(blob.data()); h->dwMagic = BCRYPT_ECDSA_PUBLIC_P256_MAGIC; h->cbKey = 32;
    memcpy(blob.data() + sizeof(BCRYPT_ECCKEY_BLOB), pubX, 32); memcpy(blob.data() + sizeof(BCRYPT_ECCKEY_BLOB) + 32, pubY, 32);
    bool ok = BCryptImportKeyPair(alg, nullptr, BCRYPT_ECCPUBLIC_BLOB, &key, reinterpret_cast<PUCHAR>(blob.data()), ULONG(blob.size()), 0) == 0 &&
              BCryptVerifySignature(key, nullptr, reinterpret_cast<PUCHAR>(const_cast<char*>(hash.constData())), 32, reinterpret_cast<PUCHAR>(const_cast<char*>(sig.constData())), 64, 0) == 0;
    if (key) BCryptDestroyKey(key);
    BCryptCloseAlgorithmProvider(alg, 0);
    if (!ok) return false;

    const QByteArray json = QByteArray::fromBase64(parts[1].toLatin1(), QByteArray::Base64UrlEncoding);
    const QJsonObject o = QJsonDocument::fromJson(json).object();
    if (o.isEmpty() || o["v"].toInt() != 1) return false;
    if (out) {
        out->key = o["k"].toString(); out->product = o["p"].toString(); out->email = o["e"].toString(); out->deviceId = o["d"].toString();
        out->iat = qint64(o["iat"].toDouble()); out->exp = qint64(o["exp"].toDouble());
    }
    return true;
}

QString MachineDeviceId() {
    wchar_t guid[128] = {}; DWORD sz = sizeof guid;
    if (RegGetValueW(HKEY_LOCAL_MACHINE, L"SOFTWARE\\Microsoft\\Cryptography", L"MachineGuid", RRF_RT_REG_SZ | RRF_SUBKEY_WOW6464KEY, nullptr, guid, &sz) != ERROR_SUCCESS)
        wcscpy_s(guid, L"unknown-machine");
    const QByteArray h = Sha256("bizzux-screen-recorder:" + QString::fromWCharArray(guid).toUtf8());
    return QString::fromLatin1(h.toHex().left(32));
}

QString MachineName() {
    wchar_t name[MAX_COMPUTERNAME_LENGTH + 1] = {}; DWORD n = MAX_COMPUTERNAME_LENGTH + 1;
    return GetComputerNameW(name, &n) ? QString::fromWCharArray(name, int(n)) : QStringLiteral("Windows PC");
}

static QByteArray DpapiProtect(const QByteArray& plain) {
    DATA_BLOB in{DWORD(plain.size()), reinterpret_cast<BYTE*>(const_cast<char*>(plain.constData()))}, ent{12, const_cast<BYTE*>(reinterpret_cast<const BYTE*>("BizzuxSR-v1"))}, out{};
    if (!CryptProtectData(&in, L"Bizzux Screen Recorder", &ent, nullptr, nullptr, CRYPTPROTECT_UI_FORBIDDEN, &out)) return {};
    QByteArray r(reinterpret_cast<char*>(out.pbData), int(out.cbData)); LocalFree(out.pbData); return r;
}
static QByteArray DpapiUnprotect(const QByteArray& blob) {
    DATA_BLOB in{DWORD(blob.size()), reinterpret_cast<BYTE*>(const_cast<char*>(blob.constData()))}, ent{12, const_cast<BYTE*>(reinterpret_cast<const BYTE*>("BizzuxSR-v1"))}, out{};
    if (!CryptUnprotectData(&in, nullptr, &ent, nullptr, nullptr, CRYPTPROTECT_UI_FORBIDDEN, &out)) return {};
    QByteArray r(reinterpret_cast<char*>(out.pbData), int(out.cbData)); LocalFree(out.pbData); return r;
}

static const wchar_t* kRegPath = L"Software\\Bizzux\\ScreenRecorder";
static qint64 ReadRegTrialStart() {
    DWORD sz = 0;
    if (RegGetValueW(HKEY_CURRENT_USER, kRegPath, L"t", RRF_RT_REG_BINARY, nullptr, nullptr, &sz) != ERROR_SUCCESS || sz == 0) return 0;
    QByteArray b(int(sz), 0);
    if (RegGetValueW(HKEY_CURRENT_USER, kRegPath, L"t", RRF_RT_REG_BINARY, nullptr, b.data(), &sz) != ERROR_SUCCESS) return 0;
    return DpapiUnprotect(b).toLongLong();
}
static void WriteRegTrialStart(qint64 t) {
    const QByteArray b = DpapiProtect(QByteArray::number(t)); HKEY k = nullptr;
    if (RegCreateKeyExW(HKEY_CURRENT_USER, kRegPath, 0, nullptr, 0, KEY_SET_VALUE, nullptr, &k, nullptr) != ERROR_SUCCESS) return;
    RegSetValueExW(k, L"t", 0, REG_BINARY, reinterpret_cast<const BYTE*>(b.constData()), DWORD(b.size())); RegCloseKey(k);
}

// ----------------------------------------------------------------------------- manager
LicenseManager::LicenseManager(const Options& o, QObject* parent) : QObject(parent), o_(o) {
    if (o_.storePath.isEmpty()) o_.storePath = QDir::toNativeSeparators(QDir::cleanPath(QString::fromStdWString(LogDirectory()) + "/../license.dat"));
    if (o_.baseUrl.isEmpty()) { o_.baseUrl = qEnvironmentVariable("BIZZUX_LICENSE_URL", "https://bizzux.com"); }
    while (o_.baseUrl.endsWith('/')) o_.baseUrl.chop(1);
    if (!o_.pubX) { o_.pubX = kLicensePubX; o_.pubY = kLicensePubY; }
    if (o_.deviceId.isEmpty()) o_.deviceId = MachineDeviceId();
    if (o_.deviceName.isEmpty()) o_.deviceName = MachineName();
    load();
}

qint64 LicenseManager::now() const { return o_.nowFn ? o_.nowFn() : QDateTime::currentSecsSinceEpoch(); }

bool LicenseManager::seedStoreForTests(const QString& path, qint64 trialStart, qint64 maxSeen, const QString& key, const QString& token) {
    QJsonObject j{{"trialStart", double(trialStart)}, {"maxSeen", double(maxSeen)}, {"lastCheck", 0.0}, {"key", key}, {"token", token}};
    QDir().mkpath(QFileInfo(path).absolutePath()); QFile f(path);
    return f.open(QIODevice::WriteOnly | QIODevice::Truncate) && f.write(DpapiProtect(QJsonDocument(j).toJson(QJsonDocument::Compact))) > 0;
}

void LicenseManager::load() {
    Stored s;
    QFile f(o_.storePath);
    if (f.open(QIODevice::ReadOnly)) {
        const QJsonObject j = QJsonDocument::fromJson(DpapiUnprotect(f.readAll())).object();
        s.trialStart = qint64(j["trialStart"].toDouble()); s.maxSeen = qint64(j["maxSeen"].toDouble()); s.lastCheck = qint64(j["lastCheck"].toDouble());
        s.key = j["key"].toString(); s.token = j["token"].toString();
    }
    const qint64 t = now();
    if (o_.useRegistryMirror) {
        const qint64 r = ReadRegTrialStart();
        if (r > 0 && (s.trialStart == 0 || r < s.trialStart)) s.trialStart = r;   // deleting the file does not restart the trial
    }
    if (s.trialStart == 0) s.trialStart = t;
    // A clock set far back after the app has already seen a later time is treated as tampering.
    clockWrong_ = s.maxSeen > 0 && t < s.maxSeen - 86400;
    if (t > s.maxSeen) s.maxSeen = t;
    s_ = s;
    tokenValid_ = !s_.token.isEmpty() && VerifyLicenseToken(s_.token, o_.pubX, o_.pubY, &claims_) && claims_.deviceId == o_.deviceId && claims_.key == s_.key;
    // The signed token also proves a time the server really saw: a clock more than a day before it is wrong, even in a fresh state file.
    if (tokenValid_ && t < claims_.iat - 86400) clockWrong_ = true;
    save();
}

void LicenseManager::save() {
    QJsonObject j{{"trialStart", double(s_.trialStart)}, {"maxSeen", double(s_.maxSeen)}, {"lastCheck", double(s_.lastCheck)}, {"key", s_.key}, {"token", s_.token}};
    const QByteArray blob = DpapiProtect(QJsonDocument(j).toJson(QJsonDocument::Compact));
    QDir().mkpath(QFileInfo(o_.storePath).absolutePath());
    QFile f(o_.storePath);
    if (f.open(QIODevice::WriteOnly | QIODevice::Truncate)) f.write(blob);
    if (o_.useRegistryMirror) WriteRegTrialStart(s_.trialStart);
}

QString LicenseManager::currentKey() const { return s_.key; }

LicStatus LicenseManager::status() const {
    LicStatus st; const qint64 t = now();
    if (tokenValid_) {
        st.email = claims_.email; st.tokenExpiry = QDateTime::fromSecsSinceEpoch(claims_.exp);
        const QString k = s_.key; st.maskedKey = k.size() == 23 ? k.left(8) + "-••••-••••-" + k.right(4) : k;
        if (clockWrong_) { st.state = LicState::CheckRequired; st.canRecord = false; st.summary = "The PC's clock looks wrong. Connect to the internet and check your licence."; }
        else if (t < claims_.exp) { st.state = LicState::Licensed; st.canRecord = true; st.summary = "Licensed to " + claims_.email; }
        else if (t < claims_.exp + qint64(kGraceDays) * 86400) { st.state = LicState::LicensedOverdue; st.canRecord = true; st.summary = "Licensed. Please connect to the internet soon to renew the licence check."; }
        else { st.state = LicState::CheckRequired; st.canRecord = false; st.summary = "The licence check is overdue. Connect to the internet to continue."; }
        return st;
    }
    const qint64 elapsed = t - s_.trialStart, total = qint64(kTrialDays) * 86400;
    if (clockWrong_ || elapsed < 0 || elapsed >= total) {
        st.state = LicState::TrialEnded; st.canRecord = false;
        st.summary = clockWrong_ ? "The PC's clock looks wrong, so the trial can't continue. Enter a licence key to keep recording." : "Your 7-day trial has ended. Enter a licence key to keep recording.";
        return st;
    }
    st.state = LicState::Trial; st.canRecord = true; st.trialDaysLeft = int((total - elapsed + 86399) / 86400);
    st.summary = st.trialDaysLeft == 1 ? "Free trial: last day" : QString("Free trial: %1 days left").arg(st.trialDaysLeft);
    return st;
}

void LicenseManager::post(const QString& path, const QJsonObject& body, std::function<void(bool, int, const QJsonObject&)> done) {
    QNetworkRequest req{QUrl(o_.baseUrl + path)};
    req.setHeader(QNetworkRequest::ContentTypeHeader, "application/json");
    req.setHeader(QNetworkRequest::UserAgentHeader, "BizzuxScreenRecorder/" + o_.appVersion);
    req.setTransferTimeout(15000);
    QNetworkReply* rep = nam_.post(req, QJsonDocument(body).toJson(QJsonDocument::Compact));
    connect(rep, &QNetworkReply::finished, this, [rep, done = std::move(done)] {
        const int http = rep->attribute(QNetworkRequest::HttpStatusCodeAttribute).toInt();
        const QJsonObject obj = QJsonDocument::fromJson(rep->readAll()).object();
        const bool net = http == 0;   // no HTTP response at all: DNS, offline, timeout, TLS
        if (net) bz::Log("licence server unreachable: " + rep->errorString().toStdString());
        done(net, http, obj); rep->deleteLater();
    });
}

static ActivationResult FromError(bool net, const QJsonObject& obj) {
    ActivationResult r; r.networkError = net;
    r.code = net ? "network" : obj["code"].toString("server_error");
    r.message = net ? "Couldn't reach the licence server. Check your internet connection and try again." : obj["error"].toString("The licence server returned an error. Please try again.");
    for (const QJsonValue& v : obj["devices"].toArray()) { const QJsonObject d = v.toObject(); r.devices.append({d["id"].toString(), d["name"].toString(), d["lastSeen"].toString()}); }
    return r;
}

void LicenseManager::finishActivation(const QString& key, const QJsonObject& reply, ActivationResult& r) {
    const QString token = reply["token"].toString(); LicenseClaims c;
    if (!VerifyLicenseToken(token, o_.pubX, o_.pubY, &c) || c.deviceId != o_.deviceId || c.key != key) {
        r.ok = false; r.code = "bad_token"; r.message = "The licence server's reply could not be verified. Please update the app and try again."; bz::Log("licence token failed verification"); return;
    }
    // The token was issued a moment ago by the server, so its issue time is real time. If this PC's clock is more than a day
    // behind it, the clock is wrong: keep recording locked (winding the clock back must not stretch an expiring token).
    const bool behind = now() < c.iat - 86400;
    clockWrong_ = behind;
    s_.key = key; s_.token = token; s_.lastCheck = now();
    if (!behind) s_.maxSeen = now();   // the clock is not behind the server: forget any earlier "later" reading
    claims_ = c; tokenValid_ = true; save();
    r.ok = true;
}

void LicenseManager::activate(const QString& key) {
    const QString clean = key.trimmed();
    post("/api/licenses/activate", {{"key", clean}, {"deviceId", o_.deviceId}, {"deviceName", o_.deviceName}, {"appVersion", o_.appVersion}},
         [this](bool net, int http, const QJsonObject& obj) {
             ActivationResult r;
             if (net || http != 200) r = FromError(net, obj);
             else { LicenseClaims c;
                    // The server returns the canonical key inside the token; use it so typing variants ("bsr abcd...") still match.
                    if (VerifyLicenseToken(obj["token"].toString(), o_.pubX, o_.pubY, &c)) finishActivation(c.key, obj, r);
                    else { r.code = "bad_token"; r.message = "The licence server's reply could not be verified. Please update the app and try again."; } }
             if (r.ok) { bz::Log("licence activated"); emit statusChanged(); }
             emit activationFinished(r);
         });
}

void LicenseManager::refreshIfDue() {
    if (refreshing_ || s_.key.isEmpty()) return;
    if (tokenValid_ && now() - s_.lastCheck < qint64(kRefreshHours) * 3600 && !clockWrong_) return;
    refreshing_ = true;
    post("/api/licenses/activate", {{"key", s_.key}, {"deviceId", o_.deviceId}, {"deviceName", o_.deviceName}, {"appVersion", o_.appVersion}},
         [this](bool net, int http, const QJsonObject& obj) {
             refreshing_ = false;
             if (net) return;   // offline: keep running on the current token
             if (http == 200) { ActivationResult r; finishActivation(s_.key, obj, r); if (r.ok) emit statusChanged(); return; }
             const QString code = obj["code"].toString();
             // Only a clear "no" from the server removes the licence; a server hiccup never does.
             if (code == "revoked" || code == "refunded" || code == "invalid_key" || code == "device_limit") {
                 const QString msg = obj["error"].toString("This licence is no longer active.");
                 bz::Log("licence withdrawn by server: " + code.toStdString());
                 s_.key.clear(); s_.token.clear(); tokenValid_ = false; save();
                 emit statusChanged(); emit licenceWithdrawn(msg);
             }
         });
}

void LicenseManager::deactivate(const QString& key, const QString& deviceId) {
    const QString useKey = key.isEmpty() ? s_.key : key.trimmed();
    const QString target = deviceId.isEmpty() ? o_.deviceId : deviceId;
    const bool self = target == o_.deviceId;
    post("/api/licenses/deactivate", {{"key", useKey}, {"deviceId", target}},
         [this, self](bool net, int http, const QJsonObject& obj) {
             ActivationResult r;
             if (net || http != 200) r = FromError(net, obj);
             else { r.ok = true; if (self) { s_.key.clear(); s_.token.clear(); tokenValid_ = false; save(); emit statusChanged(); } }
             emit deactivationFinished(r);
         });
}

} // namespace bz
