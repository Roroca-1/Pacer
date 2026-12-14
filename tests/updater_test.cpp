// Unit and sandboxed integration tests for Pacer's version & auto-updater module.
#include "../gui_cpp/config.h"
#include "../gui_cpp/updater.h"

#include <QCoreApplication>
#include <QCryptographicHash>
#include <QDateTime>
#include <QDir>
#include <QEventLoop>
#include <QFile>
#include <QFileInfo>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QProcess>
#include <QTimer>
#include <QUrl>

#include <cstdio>
#include <cstdlib>
#include <unistd.h>

using namespace pacer;

namespace {

int gFails = 0;

void expect(bool ok, const char *msg) {
    if (!ok) {
        std::printf("FAIL: %s\n", msg);
        ++gFails;
    }
}

QByteArray sha256Hex(const QString &path) {
    QFile f(path);
    if (!f.open(QIODevice::ReadOnly)) return {};
    QCryptographicHash h(QCryptographicHash::Sha256);
    h.addData(&f);
    return h.result().toHex();
}

bool writeText(const QString &path, const QByteArray &data) {
    QDir().mkpath(QFileInfo(path).absolutePath());
    QFile f(path);
    if (!f.open(QIODevice::WriteOnly | QIODevice::Truncate)) return false;
    return f.write(data) == data.size() && f.flush();
}

bool createTarGz(const QString &archivePath, const QString &cwd, const QString &rootName) {
    QProcess p;
    p.setWorkingDirectory(cwd);
    p.start(QStringLiteral("tar"), {QStringLiteral("-czf"), archivePath, rootName});
    return p.waitForFinished(10000) && p.exitStatus() == QProcess::NormalExit && p.exitCode() == 0;
}

void waitWhile(Updater &u, std::function<bool()> pred, int timeoutMs = 8000) {
    if (!pred()) return;
    QEventLoop loop;
    auto conn = QObject::connect(&u, &Updater::stateChanged, &loop, [&] {
        if (!pred()) loop.quit();
    });
    QTimer::singleShot(timeoutMs, &loop, &QEventLoop::quit);
    if (pred()) loop.exec();
    QObject::disconnect(conn);
}

QByteArray makeReleaseJson(const QString &tag, const QString &archivePath,
                           const QString &archiveName, const QString &checksumPath = {},
                           const QString &checksumName = {}, bool draft = false,
                           bool prerelease = false) {
    QJsonObject root;
    root["tag_name"] = tag;
    root["name"] = "Pacer " + tag;
    root["body"] = "Release notes for " + tag;
    root["html_url"] = "https://github.com/Roroca-1/Pacer/releases/tag/" + tag;
    root["draft"] = draft;
    root["prerelease"] = prerelease;

    QJsonArray assets;
    if (!archivePath.isEmpty()) {
        QJsonObject a;
        a["name"] = archiveName;
        a["browser_download_url"] = QUrl::fromLocalFile(archivePath).toString();
        assets.append(a);
    }
    if (!checksumPath.isEmpty()) {
        QJsonObject c;
        c["name"] = checksumName;
        c["browser_download_url"] = QUrl::fromLocalFile(checksumPath).toString();
        assets.append(c);
    }
    root["assets"] = assets;
    return QJsonDocument(root).toJson(QJsonDocument::Compact);
}

} // namespace

int main(int argc, char **argv) {
    QCoreApplication app(argc, argv);

    char cwd[4096];
    if (!::getcwd(cwd, sizeof cwd)) return 1;
    const QString tmp = QString::fromLocal8Bit(cwd) + QStringLiteral("/build/updatertest");
    QDir(tmp).removeRecursively();
    QDir().mkpath(tmp + QStringLiteral("/cfg"));
    QDir().mkpath(tmp + QStringLiteral("/state"));
    QDir().mkpath(tmp + QStringLiteral("/cache"));
    QDir().mkpath(tmp + QStringLiteral("/xdg_data"));
    QDir().mkpath(tmp + QStringLiteral("/prefix"));

    qputenv("PACER_CONFIG_DIR", (tmp + QStringLiteral("/cfg")).toLocal8Bit());
    qputenv("PACER_STATE_DIR", (tmp + QStringLiteral("/state")).toLocal8Bit());
    qputenv("XDG_CACHE_HOME", (tmp + QStringLiteral("/cache")).toLocal8Bit());
    qputenv("XDG_DATA_HOME", (tmp + QStringLiteral("/xdg_data")).toLocal8Bit());
    qputenv("XDG_DATA_DIRS", (tmp + QStringLiteral("/xdg_data")).toLocal8Bit());
    qputenv("PACER_UPDATE_PREFIX", (tmp + QStringLiteral("/prefix")).toLocal8Bit());
    qunsetenv("PACER_NO_DOWNLOAD");
    qunsetenv("PACER_NO_UPDATE_CHECK");

    // 1. SemVer parsing & comparison
    expect(parseSemVer("0.2.0").valid, "semver plain valid");
    expect(parseSemVer("v0.2.0").valid, "semver v prefix valid");
    expect(parseSemVer("V1.2.3-rc.1+build.42").valid, "semver full valid");
    expect(!parseSemVer("").valid, "semver empty invalid");
    expect(!parseSemVer("0.2").valid, "semver missing patch invalid");
    expect(!parseSemVer("01.2.3").valid, "semver leading zero invalid");
    expect(!parseSemVer("0.2.0-01").valid, "semver prerelease leading zero invalid");
    expect(!parseSemVer("v0.2.0.1").valid, "semver 4-part invalid");
    expect(!parseSemVer("not-a-version").valid, "semver garbage invalid");

    expect(compareVersions("0.2.0", "v0.2.0") == 0, "v prefix equality");
    expect(compareVersions("0.2.0+meta", "0.2.0") == 0, "build metadata ignored");
    expect(compareVersions("0.3.0", "0.2.0") == 1, "minor bump newer");
    expect(compareVersions("0.10.0", "0.2.9") == 1, "multi-digit minor");
    expect(compareVersions("1.0.0", "0.99.9") == 1, "major bump newer");
    expect(compareVersions("0.3.0", "0.3.0-rc.1") == 1, "stable > prerelease");
    expect(compareVersions("0.3.0-rc.10", "0.3.0-rc.2") == 1, "numeric prerelease order");
    expect(compareVersions("0.3.0-1", "0.3.0-alpha") == -1, "numeric < alpha prerelease");
    expect(!compareVersions("bad", "0.2.0").has_value(), "invalid compare returns nullopt");

    // 2. Trusted URL validation
    expect(isTrustedUpdateUrl(QUrl("https://api.github.com/repos/Roroca-1/Pacer/releases/latest")), "api.github.com allowed");
    expect(isTrustedUpdateUrl(QUrl("https://github.com/Roroca-1/Pacer/releases")), "github.com allowed");
    expect(isTrustedUpdateUrl(QUrl("https://objects.githubusercontent.com/file.tar.gz")), "objects.githubusercontent allowed");
    expect(isTrustedUpdateUrl(QUrl("https://release-assets.githubusercontent.com/a.tar.gz")), "release-assets allowed");
    expect(isTrustedUpdateUrl(QUrl("https://codeload.github.com/Roroca-1/Pacer/tar.gz/v0.3.0")), "codeload allowed");
    expect(!isTrustedUpdateUrl(QUrl("http://github.com/Roroca-1/Pacer/releases")), "http rejected");
    expect(!isTrustedUpdateUrl(QUrl("https://github.com:8443/Roroca-1/Pacer")), "non-443 port rejected");
    expect(!isTrustedUpdateUrl(QUrl("https://evil-github.com/a.tar.gz")), "suffix spoof rejected");
    expect(!isTrustedUpdateUrl(QUrl("https://github.com.evil.com/a.tar.gz")), "subdomain spoof rejected");
    expect(!isTrustedUpdateUrl(QUrl("https://user@github.com/Roroca-1/Pacer")), "credentials rejected");
    expect(!isTrustedUpdateUrl(QUrl("file:///etc/passwd"), false), "file URL rejected without test override");
    expect(isTrustedUpdateUrl(QUrl("file:///tmp/release.json"), true), "local file allowed with test override");
    expect(isTrustedUpdateUrl(QUrl("http://127.0.0.1:8080/release.json"), true), "loopback allowed with test override");
    expect(!isTrustedUpdateUrl(QUrl("https://evil.example.com/release.json"), true), "untrusted https still rejected in test override");

    // 3. Tar entry validation (path traversal & links)
    QString err;
    expect(validateTarEntries({"pacer-0.3.0/", "pacer-0.3.0/Makefile", "pacer-0.3.0/install.sh"}, &err),
           "clean tar entries accepted");
    expect(!validateTarEntries({}, &err), "empty tar rejected");
    expect(!validateTarEntries({"/etc/passwd"}, &err), "absolute path rejected");
    expect(!validateTarEntries({"../escape"}, &err), "leading traversal rejected");
    expect(!validateTarEntries({"pacer-0.3.0/../../escape"}, &err), "nested traversal rejected");
    expect(!validateTarEntries({"pacer-0.3.0/link -> /etc/passwd"}, &err), "symlink arrow rejected");
    expect(!validateTarEntries({"pacer-0.3.0/h link to other"}, &err), "hardlink rejected");
    expect(!validateTarEntries({"pacer-0.3.0/bad\\nname"}, &err), "escaped control rejected");
    expect(!validateTarEntries({QStringLiteral("pacer-0.3.0/ctrl\x07")}, &err), "control char rejected");

    // 4. SHA-256 verification helper
    const QString sampleFile = tmp + QStringLiteral("/sample.tar.gz");
    expect(writeText(sampleFile, "pacer-release-payload-test"), "write sample file");
    const QByteArray hex = sha256Hex(sampleFile);
    expect(hex.size() == 64, "sha256 hex length");
    expect(verifySha256File(sampleFile, hex + "  sample.tar.gz\n", "sample.tar.gz", &err),
           "sha256 GNU two-space passes");
    expect(verifySha256File(sampleFile, hex.toUpper() + " *./sample.tar.gz\n", "sample.tar.gz", &err),
           "sha256 binary star ./ uppercase passes");
    expect(verifySha256File(sampleFile, hex + " sample.tar.gz\n", "sample.tar.gz", &err),
           "sha256 single-space passes");
    expect(!verifySha256File(sampleFile, QByteArray(64, '0') + "  sample.tar.gz\n", "sample.tar.gz", &err),
           "sha256 mismatch fails");
    expect(!verifySha256File(sampleFile, hex + "  other.tar.gz\n", "sample.tar.gz", &err),
           "sha256 missing filename fails");
    expect(!verifySha256File(sampleFile, hex + "  sample.tar.gz\n" + hex + "  sample.tar.gz\n", "sample.tar.gz", &err),
           "sha256 duplicate entry fails");
    expect(!verifySha256File(sampleFile, QByteArray(64, 'z') + "  sample.tar.gz\n", "sample.tar.gz", &err),
           "sha256 non-hex rejected");

    // 5. Build mock release tarballs (valid + symlink-poisoned)
    const QString goodSrc = tmp + QStringLiteral("/src_good");
    expect(writeText(goodSrc + "/pacer-9.9.9/Makefile", "VERSION := 9.9.9\n"), "write mock Makefile");
    expect(writeText(goodSrc + "/pacer-9.9.9/install.sh",
                     "#!/bin/sh\n"
                     "set -e\n"
                     "mkdir -p \"$PREFIX/bin\" \"$PREFIX/lib/pacer/x86_64\" \"$PREFIX/share/vulkan/implicit_layer.d\"\n"
                     "printf '#!/bin/sh\\necho pacer 9.9.9\\n' > \"$PREFIX/bin/pacer\"\n"
                     "chmod 755 \"$PREFIX/bin/pacer\"\n"
                     "printf '9.9.9\\n' > \"$PREFIX/lib/pacer/VERSION\"\n"
                     "touch \"$PREFIX/lib/pacer/x86_64/libVkLayer_pacer.so\"\n"
                     "cat > \"$PREFIX/share/vulkan/implicit_layer.d/pacer.x86_64.json\" <<EOF\n"
                     "{\"layer\":{\"library_path\":\"$PREFIX/lib/pacer/x86_64/libVkLayer_pacer.so\"}}\n"
                     "EOF\n"),
           "write mock install.sh");
    const QString goodTar = tmp + QStringLiteral("/pacer-9.9.9.tar.gz");
    expect(createTarGz(goodTar, goodSrc, QStringLiteral("pacer-9.9.9")), "create good tarball");
    const QString goodSums = tmp + QStringLiteral("/pacer-9.9.9.tar.gz.sha256");
    expect(writeText(goodSums, sha256Hex(goodTar) + "  pacer-9.9.9.tar.gz\n"), "write good sha256");
    const QString badSums = tmp + QStringLiteral("/bad.sha256");
    expect(writeText(badSums, QByteArray(64, 'a') + "  pacer-9.9.9.tar.gz\n"), "write bad sha256");

    const QString symSrc = tmp + QStringLiteral("/src_sym");
    expect(writeText(symSrc + "/pacer-9.9.9/Makefile", "VERSION := 9.9.9\n"), "write sym Makefile");
    expect(writeText(symSrc + "/pacer-9.9.9/install.sh", "#!/bin/sh\nexit 0\n"), "write sym install.sh");
    expect(::symlink("/etc/passwd", (symSrc + "/pacer-9.9.9/escape").toLocal8Bit().constData()) == 0,
           "create test symlink");
    const QString symTar = tmp + QStringLiteral("/pacer-sym.tar.gz");
    expect(createTarGz(symTar, symSrc, QStringLiteral("pacer-9.9.9")), "create symlink tarball");
    const QString symSums = tmp + QStringLiteral("/pacer-sym.tar.gz.sha256");
    expect(writeText(symSums, sha256Hex(symTar) + "  pacer-sym.tar.gz\n"), "write sym sha256");

    qputenv("PACER_INSTALL_KIND_OVERRIDE", "UserLocal");
    Updater u;

    // 6. UpToDate / draft / prerelease checks
    const QString metaPath = tmp + QStringLiteral("/release.json");
    qputenv("PACER_UPDATE_URL", QUrl::fromLocalFile(metaPath).toEncoded());

    expect(writeText(metaPath, makeReleaseJson("v" PACER_VERSION, goodTar, "pacer-9.9.9.tar.gz")), "write same-version json");
    u.checkForUpdates();
    waitWhile(u, [&] { return u.state() == Updater::State::Checking; });
    expect(u.state() == Updater::State::UpToDate, "same version reports UpToDate");

    expect(writeText(metaPath, makeReleaseJson("v9.9.9-rc.1", goodTar, "pacer-9.9.9.tar.gz", {}, {}, false, true)),
           "write prerelease json");
    u.checkForUpdates();
    waitWhile(u, [&] { return u.state() == Updater::State::Checking; });
    expect(u.state() == Updater::State::UpToDate, "prerelease ignored as UpToDate");

    expect(writeText(metaPath, makeReleaseJson("v9.9.9", goodTar, "pacer-9.9.9.tar.gz", {}, {}, true, false)),
           "write draft json");
    u.checkForUpdates();
    waitWhile(u, [&] { return u.state() == Updater::State::Checking; });
    expect(u.state() == Updater::State::UpToDate, "draft ignored as UpToDate");

    // 7. SHA-256 mismatch aborts before install
    expect(writeText(metaPath, makeReleaseJson("v9.9.9", goodTar, "pacer-9.9.9.tar.gz", badSums, "pacer-9.9.9.tar.gz.sha256")),
           "write bad checksum release");
    u.checkForUpdates();
    waitWhile(u, [&] { return u.state() == Updater::State::Checking; });
    expect(u.state() == Updater::State::Available && u.canInstall(), "bad checksum release available");
    u.installUpdate();
    waitWhile(u, [&] { return u.state() == Updater::State::Downloading || u.state() == Updater::State::Installing; });
    expect(u.state() == Updater::State::Error && u.status().contains("checksum", Qt::CaseInsensitive),
           "checksum mismatch rejected");
    expect(!QFileInfo::exists(tmp + "/prefix/bin/pacer"), "failed checksum did not install");

    // 8. Symlink tarball rejected before extraction
    expect(writeText(metaPath, makeReleaseJson("v9.9.9", symTar, "pacer-sym.tar.gz", symSums, "pacer-sym.tar.gz.sha256")),
           "write symlink release");
    u.checkForUpdates();
    waitWhile(u, [&] { return u.state() == Updater::State::Checking; });
    expect(u.state() == Updater::State::Available, "symlink release available");
    u.installUpdate();
    waitWhile(u, [&] { return u.state() == Updater::State::Downloading || u.state() == Updater::State::Installing; });
    expect(u.state() == Updater::State::Error && u.status().contains("link", Qt::CaseInsensitive),
           "symlink tarball rejected");
    expect(!QFileInfo::exists(tmp + "/prefix/bin/pacer"), "symlink tarball did not install");

    // 9. PackageManaged mode refuses self-install
    qputenv("PACER_INSTALL_KIND_OVERRIDE", "PackageManaged");
    expect(writeText(metaPath, makeReleaseJson("v9.9.9", goodTar, "pacer-9.9.9.tar.gz", goodSums, "pacer-9.9.9.tar.gz.sha256")),
           "write good release");
    u.checkForUpdates();
    waitWhile(u, [&] { return u.state() == Updater::State::Checking; });
    expect(u.state() == Updater::State::Available && !u.canInstall() &&
               u.installInfo().kind == InstallKind::PackageManaged,
           "PackageManaged disables in-app install");
    u.installUpdate();
    expect(u.state() == Updater::State::Available && !QFileInfo::exists(tmp + "/prefix/bin/pacer"),
           "PackageManaged installUpdate is a no-op");

    // 10. Full sandboxed staged download -> SHA-256 -> tar inspect -> async install.sh -> RestartRequired
    qputenv("PACER_INSTALL_KIND_OVERRIDE", "UserLocal");
    qputenv("XDG_DATA_HOME", (tmp + QStringLiteral("/prefix/share")).toLocal8Bit());
    u.checkForUpdates();
    waitWhile(u, [&] { return u.state() == Updater::State::Checking; });
    expect(u.state() == Updater::State::Available && u.canInstall(), "good release available");

    // Test cancel during Downloading (if we catch it before local file finishes, or verify post-install)
    u.installUpdate();
    waitWhile(u, [&] { return u.state() == Updater::State::Downloading || u.state() == Updater::State::Installing; });
    expect(u.state() == Updater::State::RestartRequired, "staged install reached RestartRequired");
    expect(QFileInfo(tmp + "/prefix/bin/pacer").isExecutable(), "installed binary exists");
    expect(QFileInfo::exists(tmp + "/prefix/lib/pacer/VERSION"), "installed VERSION marker exists");
    expect(u.installInfo().layerInstalled && u.installInfo().layerVersion == "9.9.9" && u.installInfo().layerMismatch,
           "layer version 9.9.9 detected as mismatch against running " PACER_VERSION);
    expect(QDir(tmp + "/cache/pacer/update-staging").entryList(QDir::NoDotAndDotDot | QDir::AllEntries).isEmpty(),
           "staging temporary dir cleaned up after install");

    // Matching layer version clears mismatch
    expect(writeText(tmp + "/prefix/lib/pacer/VERSION", PACER_VERSION "\n"), "write matching VERSION");
    u.refreshInstallInfo();
    expect(u.installInfo().layerVersion == QStringLiteral(PACER_VERSION) && !u.installInfo().layerMismatch,
           "matching layer VERSION clears mismatch");

    // 11. Suppression & checkIfDue
    Updater u2;
    qputenv("PACER_NO_UPDATE_CHECK", "1");
    u2.checkIfDue(true, 0);
    expect(u2.state() == Updater::State::Idle, "checkIfDue suppressed by PACER_NO_UPDATE_CHECK");
    u2.checkForUpdates();
    expect(u2.state() == Updater::State::Error, "manual check suppressed by PACER_NO_UPDATE_CHECK");
    qunsetenv("PACER_NO_UPDATE_CHECK");

    Updater u3;
    u3.checkIfDue(false, 0);
    expect(u3.state() == Updater::State::Idle, "checkIfDue skipped when disabled");
    u3.checkIfDue(true, QDateTime::currentSecsSinceEpoch() - 60);
    expect(u3.state() == Updater::State::Idle, "checkIfDue skipped within 24h window");

    std::printf("updater_test: FAILS=%d\n", gFails);
    return gFails ? 1 : 0;
}
