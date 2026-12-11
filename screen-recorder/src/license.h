// Bizzux Screen Recorder: licence and trial handling.
//
// A purchased key is exchanged (once per PC, then renewed daily) for a signed token from the Bizzux server. The app
// checks the token's ES256 signature offline against the public key built into it (license_pubkey.h), so a licensed PC
// keeps working without internet until the token expires (30 days) plus a 7 day grace period. Before any key is entered
// the app runs a 7 day trial counted from the first launch.
//
// State (trial start, key, token) is kept encrypted for the current Windows user (DPAPI) in
// %LOCALAPPDATA%\Bizzux\ScreenRecorder\license.dat, with a copy of the trial start in the registry. This is a
// speed bump against casual tampering, not copy protection: anyone determined enough can defeat any local check.
#pragma once
#include <QDateTime>
#include <QList>
#include <QNetworkAccessManager>
#include <QJsonObject>
#include <QObject>
#include <QString>
#include <functional>

namespace bz {

struct LicenseClaims {
    QString key, product, email, deviceId;
    qint64 iat = 0, exp = 0;
};

// Checks the token's signature with the given P-256 public key (X and Y, 32 bytes each) and decodes its claims.
// Does not check expiry or device; the manager does.
bool VerifyLicenseToken(const QString& token, const unsigned char* pubX, const unsigned char* pubY, LicenseClaims* out);

QString MachineDeviceId();   // 32 lowercase hex characters, stable for this Windows install, not reversible
QString MachineName();

enum class LicState {
    Trial,            // no key yet, trial running
    TrialEnded,       // no key, trial over (or clock tampering): recording locked
    Licensed,         // valid token
    LicensedOverdue,  // token expired but inside the 7 day grace period: works, asks to go online
    CheckRequired,    // token expired beyond grace, or clock looks wrong: recording locked until an online check succeeds
};

struct LicStatus {
    LicState state = LicState::TrialEnded;
    int trialDaysLeft = 0;
    QString email, maskedKey, summary;
    QDateTime tokenExpiry;
    bool canRecord = false;
};

struct ActivationResult {
    struct Device { QString id, name, lastSeen; };
    bool ok = false;
    bool networkError = false;           // could not reach the server (not a verdict on the key)
    QString code, message;
    QList<Device> devices;               // filled for code "device_limit"
};

class LicenseManager : public QObject {
    Q_OBJECT
public:
    struct Options {
        QString storePath;                                   // default: %LOCALAPPDATA%\Bizzux\ScreenRecorder\license.dat
        bool useRegistryMirror = true;
        QString baseUrl;                                     // default: env BIZZUX_LICENSE_URL or https://bizzux.com
        std::function<qint64()> nowFn;                       // seconds since epoch; default system clock (tests inject)
        const unsigned char* pubX = nullptr;                 // default: built-in key
        const unsigned char* pubY = nullptr;
        QString appVersion = "0.2.0";
        QString deviceId, deviceName;                        // default: this PC (tests and the CLI override them)
    };
    explicit LicenseManager(const Options& o = Options(), QObject* parent = nullptr);

    LicStatus status() const;
    QString currentKey() const;                              // empty if none
    static bool seedStoreForTests(const QString& path, qint64 trialStart, qint64 maxSeen, const QString& key, const QString& token);
    static constexpr int kTrialDays = 7, kGraceDays = 7, kRefreshHours = 24;

    void activate(const QString& key);                       // async; emits activationFinished
    void refreshIfDue();                                     // async and silent; emits statusChanged / licenceWithdrawn
    // async; frees a PC's slot. Empty key = the stored key, empty deviceId = this PC. Emits deactivationFinished.
    void deactivate(const QString& key = QString(), const QString& deviceId = QString());
signals:
    void statusChanged();
    void activationFinished(const bz::ActivationResult& r);
    void deactivationFinished(const bz::ActivationResult& r);
    void licenceWithdrawn(const QString& message);           // server says the key was revoked / refunded / removed
private:
    struct Stored { qint64 trialStart = 0, maxSeen = 0, lastCheck = 0; QString key, token; };
    void load();
    void save();
    qint64 now() const;
    void post(const QString& path, const QJsonObject& body, std::function<void(bool net, int http, const QJsonObject&)> done);
    void finishActivation(const QString& key, const QJsonObject& reply, ActivationResult& r);

    Options o_;
    QNetworkAccessManager nam_;
    Stored s_;
    bool clockWrong_ = false, refreshing_ = false;
    LicenseClaims claims_;
    bool tokenValid_ = false;
};

} // namespace bz
