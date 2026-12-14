#pragma once

#include <QObject>
#include <QTemporaryDir>
#include <QUrl>
#include <functional>
#include <memory>
#include <optional>

class QNetworkAccessManager;
class QNetworkReply;
class QProcess;

namespace pacer {

struct SemVer {
    int major = 0, minor = 0, patch = 0;
    QString prerelease;
    bool valid = false;
};

SemVer parseSemVer(const QString &s);
std::optional<int> compareVersions(const QString &a, const QString &b);
bool isTrustedUpdateUrl(const QUrl &url, bool allowTestOverride = false);
bool validateTarEntries(const QStringList &entries, QString *errOut = nullptr);
bool verifySha256File(const QString &filePath, const QByteArray &checksumContent,
                      const QString &expectedFilename, QString *errOut = nullptr);

enum class InstallKind { UserLocal, SourceCheckout, PackageManaged, Unknown };

struct InstallInfo {
    QString guiVersion = QStringLiteral(PACER_VERSION);
    QString layerManifestPath, layerVersion;
    bool layerInstalled = false, layerMismatch = false;
    InstallKind kind = InstallKind::Unknown;
    QString installPrefix, packageUpdateCommand;
};

struct Release {
    QString version, name, summary, filename;
    QUrl page, archive, checksum;
};

class Updater : public QObject {
    Q_OBJECT
public:
    enum class State { Idle, Checking, UpToDate, Available, Downloading, Installing, RestartRequired, Error };
    Q_ENUM(State)
    explicit Updater(QObject *parent = nullptr);
    ~Updater() override;
    State state() const { return state_; }
    const InstallInfo &installInfo() const { return info_; }
    const Release &release() const { return release_; }
    QString status() const { return status_; }
    int progress() const { return progress_; }
    bool canInstall() const;
    void refreshInstallInfo();
    void checkForUpdates();
    void checkIfDue(bool enabled, qint64 lastCheck);
    void installUpdate();
    void cancel();
    void restartApp(bool startInTray);

signals:
    void stateChanged();
    void progressChanged(int percent);
    void installInfoChanged();
    void checkStarted(qint64 time);

private:
    enum class Download { Metadata, Archive, Checksum };
    void transition(State state, const QString &status);
    void fail(const QString &error);
    void fetch(Download type, const QUrl &url);
    void parseRelease(const QByteArray &data);
    void inspectArchive();
    void extractArchive();
    void run(const QString &tool, const QStringList &args,
             std::function<void(QByteArray)> done, const QString &cwd = {});

    InstallInfo info_;
    Release release_;
    State state_ = State::Idle;
    QString status_ = QStringLiteral("Check GitHub for the latest release.");
    int progress_ = 0;
    bool testUrls_ = false;
    QNetworkAccessManager *network_ = nullptr;
    QNetworkReply *reply_ = nullptr;
    QProcess *process_ = nullptr;
    QProcess *versionProbe_ = nullptr;
    std::unique_ptr<QTemporaryDir> stage_;
};

} // namespace pacer
