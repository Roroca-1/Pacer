#include "updater.h"
#include "config.h"

#include <QCoreApplication>
#include <QCryptographicHash>
#include <QDateTime>
#include <QDir>
#include <QFile>
#include <QHostAddress>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QNetworkAccessManager>
#include <QNetworkReply>
#include <QProcess>
#include <QRegularExpression>
#include <QStandardPaths>
#include <QTimer>
#include <tuple>

namespace pacer {

static constexpr int MiB = 1024 * 1024;
static const QString releases = QStringLiteral("https://github.com/Roroca-1/Pacer/releases");
static const QString latest = QStringLiteral("https://api.github.com/repos/Roroca-1/Pacer/releases/latest");

static bool numeric(const QString &id) {
    for (QChar ch : id)
        if (!ch.isDigit()) return false;
    return true;
}

SemVer parseSemVer(const QString &s) {
    static const QRegularExpression pattern(
        R"(\A[vV]?(0|[1-9][0-9]*)\.(0|[1-9][0-9]*)\.(0|[1-9][0-9]*))"
        R"((?:-([a-zA-Z0-9-]+(?:\.[a-zA-Z0-9-]+)*))?(?:\+[a-zA-Z0-9-]+(?:\.[a-zA-Z0-9-]+)*)?\z)");
    auto match = pattern.match(s);
    if (!match.hasMatch()) return {};
    SemVer v;
    bool ok;
    v.major = match.captured(1).toInt(&ok);
    if (!ok) return {};
    v.minor = match.captured(2).toInt(&ok);
    if (!ok) return {};
    v.patch = match.captured(3).toInt(&ok);
    if (!ok) return {};
    v.prerelease = match.captured(4);
    for (const auto &id : v.prerelease.split('.'))
        if (id.size() > 1 && id.startsWith('0') && numeric(id)) return {};
    v.valid = true;
    return v;
}

std::optional<int> compareVersions(const QString &a, const QString &b) {
    auto x = parseSemVer(a), y = parseSemVer(b);
    if (!x.valid || !y.valid) return std::nullopt;
    auto left = std::tie(x.major, x.minor, x.patch);
    auto right = std::tie(y.major, y.minor, y.patch);
    if (left != right) return left < right ? -1 : 1;
    if (x.prerelease == y.prerelease) return 0;
    if (x.prerelease.isEmpty() || y.prerelease.isEmpty()) return x.prerelease.isEmpty() ? 1 : -1;
    auto xs = x.prerelease.split('.'), ys = y.prerelease.split('.');
    for (qsizetype i = 0; i < qMin(xs.size(), ys.size()); ++i) {
        if (xs[i] == ys[i]) continue;
        bool num = numeric(xs[i]);
        if (num != numeric(ys[i])) return num ? -1 : 1;
        if (num && xs[i].size() != ys[i].size()) return xs[i].size() < ys[i].size() ? -1 : 1;
        return xs[i] < ys[i] ? -1 : 1;
    }
    return xs.size() < ys.size() ? -1 : 1;
}

bool isTrustedUpdateUrl(const QUrl &url, bool allowTestOverride) {
    if (!url.isValid() || url.authority().contains('@')) return false;
    QString host = url.host();
    if (allowTestOverride) {
        if (url.isLocalFile()) return host.isEmpty() && QDir::isAbsolutePath(url.toLocalFile());
        if (url.scheme() == "http" && (host == "localhost" || QHostAddress(host).isLoopback()))
            return true;
    }
    if (url.scheme() != "https" || url.port(443) != 443) return false;
    for (const QString &domain : {QString("github.com"), QString("objects.githubusercontent.com"),
                                  QString("release-assets.githubusercontent.com")})
        if (host == domain || host.endsWith("." + domain)) return true;
    return false;
}

static bool reject(QString *error, const QString &why) {
    if (error) *error = why;
    return false;
}

bool validateTarEntries(const QStringList &entries, QString *error) {
    if (entries.isEmpty()) return reject(error, "Empty release archive");
    for (const QString &path : entries) {
        // GNU tar escapes embedded newlines and other non-printable bytes with backslashes.
        if (path.isEmpty() || path.startsWith('/') || path.split('/').contains("..") ||
            path.contains('\\') || path.contains(" -> ") || path.contains(" link to "))
            return reject(error, "Unsafe archive path or link");
        for (QChar c : path)
            if (c.category() == QChar::Other_Control) return reject(error, "Unsafe archive character");
    }
    return true;
}

static bool isHex64(const QByteArray &s) {
    if (s.size() != 64) return false;
    for (unsigned char ch : s) {
        bool ok = (ch >= '0' && ch <= '9') || (ch >= 'a' && ch <= 'f') || (ch >= 'A' && ch <= 'F');
        if (!ok) return false;
    }
    return true;
}

bool verifySha256File(const QString &filePath, const QByteArray &checksums,
                      const QString &filename, QString *error) {
    QByteArray expected;
    for (const auto &raw : checksums.split('\n')) {
        const auto line = raw.trimmed();
        if (line.size() < 66 || (line[64] != ' ' && line[64] != '\t')) continue;
        QByteArray digest = line.left(64);
        if (!isHex64(digest)) continue;
        QByteArray rest = line.mid(65).trimmed();
        if (rest.startsWith('*')) rest.remove(0, 1);
        if (rest.startsWith("./")) rest.remove(0, 2);
        if (rest != filename.toUtf8()) continue;
        if (!expected.isEmpty()) return reject(error, "Duplicate SHA-256 checksum");
        expected = digest.toLower();
    }
    if (expected.isEmpty()) return reject(error, "No matching SHA-256 checksum");
    QFile file(filePath);
    QCryptographicHash hash(QCryptographicHash::Sha256);
    if (!file.open(QIODevice::ReadOnly) || !hash.addData(&file))
        return reject(error, "Cannot read update archive");
    if (hash.result().toHex() != expected) return reject(error, "SHA-256 checksum mismatch");
    return true;
}

static QByteArray readSmallFile(const QString &path) {
    QFile file(path);
    return QFileInfo(path).isFile() && file.open(QFile::ReadOnly) ? file.read(65536) : QByteArray();
}

Updater::Updater(QObject *parent) : QObject(parent) {
    release_.page = QUrl(releases);
    refreshInstallInfo();
}

Updater::~Updater() {
    if (reply_) {
        reply_->disconnect(this);
        reply_->abort();
    }
    for (auto *child : {process_, versionProbe_}) {
        if (!child) continue;
        child->disconnect(this);
        child->kill();
        child->waitForFinished(1000);
    }
}

void Updater::refreshInstallInfo() {
    if (versionProbe_) {
        versionProbe_->disconnect(this);
        versionProbe_->kill();
        versionProbe_->deleteLater();
        versionProbe_ = nullptr;
    }
    const QString exe = selfExePath();
    const QString local = QDir::homePath() + "/.local";
    const QString overrideKind = qEnvironmentVariable("PACER_INSTALL_KIND_OVERRIDE");
    InstallInfo info;
    info.installPrefix = qEnvironmentVariable("PACER_UPDATE_PREFIX", local);
    if (overrideKind == "PackageManaged") {
        info.kind = InstallKind::PackageManaged;
        info.installPrefix = exe.startsWith("/opt/") ? "/opt" : "/usr";
    } else if (overrideKind == "UserLocal") {
        info.kind = InstallKind::UserLocal;
    } else if (exe.startsWith("/usr/") || exe.startsWith("/opt/")) {
        info.kind = InstallKind::PackageManaged;
        info.installPrefix = exe.startsWith("/opt/") ? "/opt" : "/usr";
    } else if (!sourceRootDir().isEmpty()) {
        info.kind = InstallKind::SourceCheckout;
    } else if (exe.startsWith(local + "/bin/") && QFileInfo(local + "/bin").isWritable()) {
        info.kind = InstallKind::UserLocal;
    }
    const auto os = readSmallFile("/etc/os-release").toLower();
    info.packageUpdateCommand = "Update pacer via your package manager";
    if (os.contains("id=arch") || os.contains("id=cachyos") || os.contains("id_like=arch"))
        info.packageUpdateCommand = QStandardPaths::findExecutable("paru").isEmpty()
                                    ? "yay -S pacer" : "paru -S pacer";

    info.layerManifestPath = findInstalledLayerManifest();
    info.layerInstalled = !info.layerManifestPath.isEmpty();
    QString ctl;
    if (info.layerInstalled) {
        auto manifest = QJsonDocument::fromJson(readSmallFile(info.layerManifestPath)).object();
        auto library = manifest["layer"].toObject()["library_path"].toString();
        if (!library.isEmpty()) {
            const QDir base = QFileInfo(info.layerManifestPath).absoluteDir();
            const QString dir = QFileInfo(base, library).absolutePath();
            const QString marker = QDir::cleanPath(dir + "/../VERSION");
            auto version = QString::fromUtf8(readSmallFile(marker)).trimmed();
            if (parseSemVer(version).valid) info.layerVersion = version;
            // Never run an arbitrary executable named by a layer manifest.
            if (!QFileInfo::exists(marker)) {
                for (const auto &prefix : {local, QString("/usr"), QString("/usr/local"), info.installPrefix}) {
                    if (marker == prefix + "/lib/pacer/VERSION") ctl = prefix + "/bin/pacer-ctl";
                }
            }
        }
    }
    info.layerMismatch = compareVersions(info.layerVersion, info.guiVersion).value_or(0) != 0;
    info_ = info;
    emit installInfoChanged();
    if (ctl.isEmpty() || !QFileInfo(ctl).isExecutable()) return;
    auto *probe = versionProbe_ = new QProcess(this);
    connect(probe, &QProcess::finished, this, [this, probe](int code, QProcess::ExitStatus status) {
        versionProbe_ = nullptr;
        probe->deleteLater();
        if (code || status != QProcess::NormalExit) return;
        auto output = QString::fromUtf8(probe->read(128)).trimmed();
        if (!output.startsWith("pacer-ctl ") || !parseSemVer(output.mid(10)).valid) return;
        info_.layerVersion = output.mid(10);
        info_.layerMismatch = compareVersions(info_.layerVersion, info_.guiVersion).value_or(0) != 0;
        emit installInfoChanged();
    });
    connect(probe, &QProcess::errorOccurred, this, [this, probe](QProcess::ProcessError err) {
        if (err != QProcess::FailedToStart) return;
        if (versionProbe_ == probe) versionProbe_ = nullptr;
        probe->deleteLater();
    });
    probe->start(ctl, {"--version"});
    QTimer::singleShot(1500, probe, &QProcess::kill);
}

bool Updater::canInstall() const {
    return (info_.kind == InstallKind::UserLocal || info_.kind == InstallKind::SourceCheckout)
           && !release_.archive.isEmpty();
}

void Updater::transition(State state, const QString &status) {
    state_ = state;
    status_ = status;
    emit stateChanged();
}

void Updater::fail(const QString &error) {
    stage_.reset();
    transition(State::Error, error);
}

void Updater::checkIfDue(bool enabled, qint64 lastCheck) {
    if (!enabled || qEnvironmentVariableIsSet("PACER_NO_DOWNLOAD") ||
        qEnvironmentVariableIsSet("PACER_NO_UPDATE_CHECK") ||
        lastCheck > QDateTime::currentSecsSinceEpoch() - 86400) return;
    checkForUpdates();
}

void Updater::checkForUpdates() {
    if (state_ == State::Checking || state_ == State::Downloading ||
        state_ == State::Installing || state_ == State::RestartRequired) return;
    if (qEnvironmentVariableIsSet("PACER_NO_UPDATE_CHECK"))
        return fail("Update checks disabled by environment");
    const QString endpoint = qEnvironmentVariable("PACER_UPDATE_URL");
    testUrls_ = !endpoint.isEmpty();
    release_ = Release{};
    release_.page = QUrl(releases);
    refreshInstallInfo();
    emit checkStarted(QDateTime::currentSecsSinceEpoch());
    transition(State::Checking, "Checking GitHub Releases…");
    fetch(Download::Metadata, QUrl(testUrls_ ? endpoint : latest, QUrl::StrictMode));
}

void Updater::cancel() {
    if (state_ != State::Downloading) return;
    if (reply_) {
        auto *reply = reply_;
        reply_ = nullptr;
        reply->disconnect(this);
        reply->abort();
        reply->deleteLater();
    }
    stage_.reset();
    transition(State::Available, "Download cancelled. You can try again.");
}

void Updater::restartApp(bool startInTray) {
    if (state_ != State::RestartRequired) return;
    QString exe = info_.installPrefix + "/bin/pacer";
    if (!QFileInfo(exe).isExecutable()) exe = selfExePath();
    if (QProcess::startDetached(exe, startInTray ? QStringList{"--tray"} : QStringList{}))
        QCoreApplication::quit();
    else
        transition(State::RestartRequired, "Could not restart Pacer. Please reopen it manually.");
}

void Updater::fetch(Download type, const QUrl &url) {
    if (!isTrustedUpdateUrl(url, testUrls_)) return fail("Untrusted update URL");
    if (!network_) {
        network_ = new QNetworkAccessManager(this);
        network_->setRedirectPolicy(QNetworkRequest::NoLessSafeRedirectPolicy);
    }
    QNetworkRequest req(url);
    req.setTransferTimeout(15000);
    req.setRawHeader("User-Agent", "Pacer/" PACER_VERSION);
    req.setRawHeader("Accept", type == Download::Metadata ? "application/vnd.github+json" : "application/octet-stream");
    // Require approval before every hop so a redirect cannot escape the host allowlist.
    req.setAttribute(QNetworkRequest::RedirectPolicyAttribute, QNetworkRequest::UserVerifiedRedirectPolicy);
    req.setMaximumRedirectsAllowed(5);
    const bool archive = type == Download::Archive;
    const qint64 limit = archive ? 50 * MiB : MiB;
    auto file = std::make_shared<QFile>();
    if (archive) {
        file->setFileName(stage_->filePath("release.tar.gz"));
        if (!file->open(QIODevice::NewOnly | QIODevice::WriteOnly)) return fail("Cannot save archive");
    }
    auto *reply = reply_ = network_->get(req);
    reply->setReadBufferSize(128 * 1024);
    auto error = std::make_shared<QString>();
    connect(reply, &QNetworkReply::redirected, this, [this, reply, error](const QUrl &next) {
        if (!isTrustedUpdateUrl(next, testUrls_) || next.isLocalFile() ||
            (reply->url().scheme() == "https" && next.scheme() != "https")) {
            *error = "Blocked unsafe update redirect";
            reply->abort();
        } else {
            reply->redirectAllowed();
        }
    });
    auto data = std::make_shared<QByteArray>();
    auto consume = [reply, data, file, limit, archive, error]() {
        if (!error->isEmpty()) return;
        qint64 total = reply->header(QNetworkRequest::ContentLengthHeader).toLongLong();
        qint64 bytes = archive ? file->pos() : data->size();
        if (total > limit || reply->bytesAvailable() > limit - bytes) {
            *error = "Update download exceeds the size limit";
            return;
        }
        const auto chunk = reply->read(limit - bytes + 1);
        if (chunk.size() > limit - bytes) *error = "Update download exceeds the size limit";
        else if (!archive) data->append(chunk);
        else if (file->write(chunk) != chunk.size()) *error = "Could not write update archive";
    };
    connect(reply, &QNetworkReply::readyRead, this, [consume, reply, error] {
        consume();
        if (!error->isEmpty()) reply->abort();
    });
    if (archive) {
        connect(reply, &QNetworkReply::downloadProgress, this, [this](qint64 bytes, qint64 total) {
            if (total <= 0) return;
            progress_ = qBound(0, int(100. * bytes / total), 100);
            emit progressChanged(progress_);
        });
    }
    connect(reply, &QNetworkReply::finished, this, [this, type, reply, data, file, error, consume] {
        reply_ = nullptr;
        reply->deleteLater();
        int code = reply->attribute(QNetworkRequest::HttpStatusCodeAttribute).toInt();
        if (code == 404 && type == Download::Metadata)
            return transition(State::UpToDate, "No published GitHub releases yet");
        if (code == 403 || code == 429) return fail("GitHub API rate limit reached — try again later");
        if (!error->isEmpty()) return fail(*error);
        if (reply->error() != QNetworkReply::NoError || (code && code != 200))
            return fail("Download failed. " + reply->errorString());
        consume();
        if (!error->isEmpty()) return fail(*error);
        if (type == Download::Metadata) return parseRelease(*data);
        if (type == Download::Archive) {
            if (!file->flush()) return fail("Could not save update archive");
            file->close();
            if (!release_.checksum.isEmpty()) return fetch(Download::Checksum, release_.checksum);
        } else {
            QString why;
            if (!verifySha256File(stage_->filePath("release.tar.gz"), *data, release_.filename, &why))
                return fail(why);
        }
        inspectArchive();
    });
}

void Updater::parseRelease(const QByteArray &data) {
    const auto json = QJsonDocument::fromJson(data).object();
    const QString tag = json["tag_name"].toString();
    const SemVer version = parseSemVer(tag);
    if (json["draft"].toBool() || json["prerelease"].toBool() || !version.prerelease.isEmpty())
        return transition(State::UpToDate, "No newer stable release");
    const auto order = compareVersions(tag, info_.guiVersion);
    if (!order) return fail("Invalid release version");
    if (*order <= 0) return transition(State::UpToDate, "Pacer is up to date.");
    Release release;
    release.version = tag.startsWith('v', Qt::CaseInsensitive) ? tag.mid(1) : tag;
    release.name = json["name"].toString().simplified();
    release.summary = json["body"].toString().simplified();
    if (release.summary.isEmpty()) release.summary = release.name;
    if (release.summary.size() > 200) {
        release.summary.truncate(199);
        int space = release.summary.lastIndexOf(' ');
        if (space > 150) release.summary.truncate(space);
        release.summary += "…";
    }
    release.page = QUrl(json["html_url"].toString(releases), QUrl::StrictMode);
    if (!isTrustedUpdateUrl(release.page) || release.page.host() != "github.com")
        return fail("Untrusted release page");
    const auto assets = json["assets"].toArray();
    QString archive = json["tarball_url"].toString();
    release.filename = QUrl(archive).fileName();
    for (const QJsonValue asset : assets) {
        auto name = asset["name"].toString();
        if (name.startsWith("pacer-", Qt::CaseInsensitive) && name.endsWith(".tar.gz")) {
            release.filename = name;
            archive = asset["browser_download_url"].toString();
            if (archive.isEmpty()) return fail("Missing archive URL");
            break;
        }
    }
    if (!archive.isEmpty()) {
        release.archive = QUrl(archive, QUrl::StrictMode);
        if (!isTrustedUpdateUrl(release.archive, testUrls_)) return fail("Untrusted archive URL");
        for (const QJsonValue asset : assets) {
            auto name = asset["name"].toString();
            if (name != "SHA256SUMS" && name != "SHA256SUMS.txt" && name != release.filename + ".sha256") continue;
            release.checksum = QUrl(asset["browser_download_url"].toString(), QUrl::StrictMode);
            if (!isTrustedUpdateUrl(release.checksum, testUrls_)) return fail("Untrusted checksum URL");
            if (name == release.filename + ".sha256") break;
        }
    }
    release_ = release;
    transition(State::Available, "Pacer v" + release.version + " is available.");
}

void Updater::installUpdate() {
    if (state_ != State::Available || !canInstall()) return;
    const QString prefix = QDir::cleanPath(info_.installPrefix);
    if (!QDir::isAbsolutePath(prefix) || prefix == "/" || prefix == "/usr" || prefix.startsWith("/usr/") ||
        prefix == "/opt" || prefix.startsWith("/opt/") || prefix == sourceRootDir())
        return fail("Choose a writable user installation prefix");
    for (const auto *tool : {"tar", "sh", "make", "gcc", "g++"})
        if (QStandardPaths::findExecutable(tool).isEmpty())
            return fail(QString("Install %1 and try again.").arg(tool));
    const QString staging = cacheDir() + "/update-staging";
    const auto ownerOnly = QFile::ReadOwner | QFile::WriteOwner | QFile::ExeOwner;
    if (!QDir().mkpath(staging) || QFileInfo(staging).isSymLink() ||
        !QFile::setPermissions(staging, ownerOnly))
        return fail("Cannot create private update directory");
    stage_ = std::make_unique<QTemporaryDir>(staging + "/pacer-XXXXXX");
    if (!stage_->isValid() || !QFile::setPermissions(stage_->path(), ownerOnly))
        return fail("Cannot create temporary update directory");
    progress_ = 0;
    transition(State::Downloading, "Downloading Pacer v" + release_.version + "…");
    if (state_ == State::Downloading) fetch(Download::Archive, release_.archive);
}

void Updater::run(const QString &tool, const QStringList &args,
                  std::function<void(QByteArray)> done, const QString &cwd) {
    auto *p = process_ = new QProcess(this);
    auto env = QProcessEnvironment::systemEnvironment();
    env.remove("TAR_OPTIONS");
    env.remove("DESTDIR");
    env.insert("LC_ALL", "C");
    env.insert("PREFIX", info_.installPrefix);
    env.insert("REBUILD", "1");
    p->setProcessEnvironment(env);
    p->setWorkingDirectory(cwd.isEmpty() ? stage_->path() : cwd);
    auto output = std::make_shared<QByteArray>();
    auto errors = std::make_shared<QByteArray>();
    connect(p, &QProcess::readyReadStandardOutput, this, [p, output, tool] {
        auto chunk = p->readAllStandardOutput();
        if (tool == "sh") return;
        output->append(chunk);
        if (output->size() > 4 * MiB) p->kill();
    });
    connect(p, &QProcess::readyReadStandardError, this, [p, errors] {
        *errors = (*errors + p->readAllStandardError()).right(512);
    });
    connect(p, &QProcess::errorOccurred, this, [this, p, tool](QProcess::ProcessError error) {
        if (error != QProcess::FailedToStart) return;
        process_ = nullptr;
        p->deleteLater();
        fail("Could not start " + tool);
    });
    connect(p, &QProcess::finished, this, [this, p, done, tool, output, errors](int code, QProcess::ExitStatus status) {
        process_ = nullptr;
        p->deleteLater();
        if (output->size() > 4 * MiB) return fail("Archive listing too large");
        if (code || status != QProcess::NormalExit)
            return fail(tool + " failed. " + QString::fromUtf8(*errors).simplified());
        done(*output);
    });
    p->start(tool, args);
}

void Updater::inspectArchive() {
    progress_ = 100;
    transition(State::Installing, "Validating the release archive…");
    run("tar", {"-tzf", "release.tar.gz", "--quoting-style=escape"}, [this](QByteArray list) {
        auto entries = QString::fromUtf8(list).split('\n');
        if (entries.last().isEmpty()) entries.removeLast();
        QString why;
        if (!validateTarEntries(entries, &why)) return fail(why);
        // Only ordinary files and directories are needed. Reject links (including
        // hard links), devices and FIFOs rather than attempting to resolve chains.
        run("tar", {"-tvzf", "release.tar.gz", "--numeric-owner", "--quoting-style=escape"},
            [this, count = entries.size()](QByteArray verbose) {
                qint64 budget = 256 * MiB;
                auto lines = verbose.split('\n');
                if (lines.last().isEmpty()) lines.removeLast();
                if (lines.size() != count) return fail("Inconsistent archive listing");
                for (const auto &line : lines) {
                    if (!line.startsWith('-') && !line.startsWith('d'))
                        return fail("Archive contains links or special files");
                    bool ok;
                    auto size = line.simplified().split(' ').value(2).toLongLong(&ok);
                    if (!ok || size < 0 || size > budget) return fail("Invalid or oversized archive entry");
                    budget -= size;
                }
                extractArchive();
            });
    });
}

void Updater::extractArchive() {
    const QString target = stage_->filePath("source");
    if (!QDir().mkdir(target)) return fail("Cannot create extraction directory");
    run("tar", {"-xzf", "release.tar.gz", "--no-same-owner", "--no-same-permissions", "-C", target},
        [this, target](QByteArray) {
            auto roots = QDir(target).entryInfoList(QDir::AllEntries | QDir::NoDotAndDotDot | QDir::Hidden);
            if (roots.size() != 1 || !roots.first().isDir()) return fail("Expected a single release directory");
            const QString root = roots.first().absoluteFilePath();
            if (!QFileInfo(root + "/install.sh").isFile() || !QFileInfo(root + "/Makefile").isFile())
                return fail("Release is missing install.sh or Makefile");
            transition(State::Installing, "Building and installing Pacer v" + release_.version + "…");
            run("sh", {"install.sh"}, [this](QByteArray) {
                stage_.reset();
                refreshInstallInfo();
                transition(State::RestartRequired, "Restart running games to load the updated layer.");
            }, root);
        });
}

} // namespace pacer
