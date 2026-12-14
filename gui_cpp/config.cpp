#include "config.h"

#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QRegularExpression>

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <set>
#include <sys/stat.h>
#include <unistd.h>

namespace pacer {

static QString envStr(const char *name) {
    const char *v = std::getenv(name);
    return (v && *v) ? QString::fromLocal8Bit(v) : QString();
}

static void copyDirRecursive(const QString &src, const QString &dst) {
    QDir sdir(src);
    if (!sdir.exists()) return;
    QDir().mkpath(dst);
    for (const QFileInfo &fi : sdir.entryInfoList(QDir::NoDotAndDotDot | QDir::AllEntries)) {
        const QString dpath = dst + QLatin1Char('/') + fi.fileName();
        if (fi.isDir()) copyDirRecursive(fi.filePath(), dpath);
        else QFile::copy(fi.filePath(), dpath);
    }
}

QString configDir() {
    if (QString o = envStr("PACER_CONFIG_DIR"); !o.isEmpty()) return o;
    QString base = envStr("XDG_CONFIG_HOME");
    if (base.isEmpty()) base = QDir::homePath() + QStringLiteral("/.config");
    const QString cur = base + QStringLiteral("/pacer");
    const QString old = base + QStringLiteral("/fpslimiter");
    if (!QFileInfo::exists(cur) && QFileInfo(old).isDir()) {
        copyDirRecursive(old, cur);
    }
    return cur;
}

QString stateDir() {
    if (QString o = envStr("PACER_STATE_DIR"); !o.isEmpty()) return o;
    QString base = envStr("XDG_STATE_HOME");
    if (base.isEmpty()) base = QDir::homePath() + QStringLiteral("/.local/state");
    return base + QStringLiteral("/pacer");
}

QString cacheDir() {
    QString base = envStr("XDG_CACHE_HOME");
    if (base.isEmpty()) base = QDir::homePath() + QStringLiteral("/.cache");
    return base + QStringLiteral("/pacer");
}

QString presetsDir() { return configDir() + QStringLiteral("/presets"); }
QString runDir()     { return stateDir() + QStringLiteral("/run"); }

QString autostartPath() {
    QString base = envStr("XDG_CONFIG_HOME");
    if (base.isEmpty()) base = QDir::homePath() + QStringLiteral("/.config");
    return base + QStringLiteral("/autostart/pacer.desktop");
}

QString selfExePath() {
    char buf[4096];
    ssize_t n = ::readlink("/proc/self/exe", buf, sizeof(buf) - 1);
    if (n > 0) {
        buf[n] = '\0';
        QString p = QString::fromLocal8Bit(buf, int(n));
        if (p.endsWith(QStringLiteral(" (deleted)"))) p.chop(10);
        return p;
    }
    return QDir::homePath() + QStringLiteral("/.local/bin/pacer");
}

QString sourceRootDir() {
    QDir d(QFileInfo(selfExePath()).absolutePath());
    for (int i = 0; i < 3; ++i) {
        if (QFileInfo::exists(d.filePath(QStringLiteral("install.sh")))) return d.absolutePath();
        if (!d.cdUp()) break;
    }
    return {};
}

QString sanitizeKey(const QString &s) {
    QString out;
    out.reserve(std::min<int>(s.size(), 60));
    for (QChar ch : s.toLower()) {
        if (out.size() >= 60) break;
        ushort u = ch.unicode();
        bool ok = (u >= 'a' && u <= 'z') || (u >= '0' && u <= '9') ||
                  u == '.' || u == '-' || u == '_' || u == '+';
        out.append(ok ? ch : QLatin1Char('_'));
    }
    return out.isEmpty() ? QStringLiteral("unknown") : out;
}

QString basenameAny(const QString &p) {
    int i1 = p.lastIndexOf(QLatin1Char('/'));
    int i2 = p.lastIndexOf(QLatin1Char('\\'));
    int idx = std::max(i1, i2);
    return idx >= 0 ? p.mid(idx + 1) : p;
}

bool parseBool(const QString &s, bool def) {
    QString t = s.trimmed().toLower();
    if (t.isEmpty()) return def;
    return t == QLatin1String("1") || t == QLatin1String("true") ||
           t == QLatin1String("yes") || t == QLatin1String("on");
}

QString normalizeMode(const QString &s) {
    QString t = s.trimmed().toLower();
    if (t == QLatin1String("latency") || t == QLatin1String("lowlatency") || t == QLatin1String("1"))
        return QStringLiteral("latency");
    if (t == QLatin1String("balanced") || t == QLatin1String("predictive") || t == QLatin1String("2"))
        return QStringLiteral("balanced");
    return QStringLiteral("smooth");
}

QString fmtFps(double v) {
    if (std::fabs(v - std::round(v)) < 0.005)
        return QString::number(std::llround(v));
    return QString::number(v, 'f', 2);
}

QVector<QPair<QString, QString>> readKv(const QString &path) {
    QVector<QPair<QString, QString>> out;
    QFile f(path);
    if (!f.open(QIODevice::ReadOnly | QIODevice::Text)) return out;
    while (!f.atEnd()) {
        QString line = QString::fromUtf8(f.readLine()).trimmed();
        if (line.isEmpty() || line.startsWith(QLatin1Char('#')) ||
            line.startsWith(QLatin1Char(';')) || line.startsWith(QLatin1Char('[')))
            continue;
        int eq = line.indexOf(QLatin1Char('='));
        if (eq < 0) continue;
        QString k = line.left(eq).trimmed();
        QString v = line.mid(eq + 1).trimmed();
        if (!k.isEmpty()) out.append({k, v});
    }
    return out;
}

bool writeKvAtomic(const QString &path, const QVector<QPair<QString, QString>> &kv, const QString &header) {
    QFileInfo fi(path);
    QDir().mkpath(fi.absolutePath());
    const QString tmp = path + QStringLiteral(".tmp.") + QString::number(::getpid());
    QFile f(tmp);
    if (!f.open(QIODevice::WriteOnly | QIODevice::Truncate | QIODevice::Text)) return false;
    QByteArray buf;
    buf.reserve(512);
    if (!header.isEmpty()) {
        buf.append("# ");
        buf.append(header.toUtf8());
        buf.append('\n');
    }
    for (const auto &p : kv) {
        buf.append(p.first.toUtf8());
        buf.append(" = ");
        buf.append(p.second.toUtf8());
        buf.append('\n');
    }
    bool ok = (f.write(buf) == buf.size()) && f.flush();
    f.close();
    if (!ok) {
        QFile::remove(tmp);
        return false;
    }
    if (::rename(tmp.toLocal8Bit().constData(), path.toLocal8Bit().constData()) != 0) {
        QFile::remove(tmp);
        return false;
    }
    return true;
}

QString Preset::path() const {
    return presetsDir() + QLatin1Char('/') + key + QStringLiteral(".conf");
}

std::optional<Preset> Preset::load(const QString &key) {
    const QString p = presetsDir() + QLatin1Char('/') + key + QStringLiteral(".conf");
    if (!QFileInfo::exists(p)) return std::nullopt;
    QMap<QString, QString> d;
    for (const auto &kv : readKv(p)) d.insert(kv.first, kv.second);

    Preset pr;
    pr.key = key;
    pr.name = d.take(QStringLiteral("name"));
    if (pr.name.isEmpty()) pr.name = key;
    bool okFps = false;
    double fps = d.take(QStringLiteral("fps")).toDouble(&okFps);
    pr.fps = (okFps && fps >= FPS_MIN) ? std::min(fps, FPS_MAX) : 60.0;
    QString en = d.take(QStringLiteral("enabled"));
    pr.enabled = en.isEmpty() ? true : parseBool(en, true);
    QString mode = d.take(QStringLiteral("mode"));
    pr.mode = mode.isEmpty() ? QStringLiteral("smooth") : normalizeMode(mode);
    QString pm = d.take(QStringLiteral("present_mode"));
    pr.presentMode = kPresentModes.contains(pm) ? pm : QStringLiteral("keep");
    pr.extra = std::move(d);
    return pr;
}

bool Preset::save() const {
    QVector<QPair<QString, QString>> kv;
    kv.reserve(5 + extra.size());
    kv.append({QStringLiteral("name"), name.isEmpty() ? key : name});
    kv.append({QStringLiteral("enabled"), enabled ? QStringLiteral("1") : QStringLiteral("0")});
    kv.append({QStringLiteral("fps"), QString::number(fps, 'g', 6)});
    kv.append({QStringLiteral("mode"), mode});
    kv.append({QStringLiteral("present_mode"), presentMode});
    for (auto it = extra.cbegin(); it != extra.cend(); ++it)
        kv.append({it.key(), it.value()});
    return writeKvAtomic(path(), kv, QStringLiteral("pacer preset"));
}

void Preset::remove() const {
    QFile::remove(path());
}

SettingsMap defaultSettings() {
    return {
        {QStringLiteral("update_auto"), QStringLiteral("1")},
        {QStringLiteral("update_last_check"), QStringLiteral("0")},
        {QStringLiteral("hotkeys"), QStringLiteral("1")},
        {QStringLiteral("hotkey_up"), QStringLiteral("ctrl+shift+pgup")},
        {QStringLiteral("hotkey_down"), QStringLiteral("ctrl+shift+pgdn")},
        {QStringLiteral("hotkey_toggle"), QStringLiteral("ctrl+shift+end")},
        {QStringLiteral("hotkey_mode"), QStringLiteral("ctrl+shift+home")},
        {QStringLiteral("step"), QStringLiteral("5")},
        {QStringLiteral("osd"), QStringLiteral("1")},
        {QStringLiteral("osd_seconds"), QStringLiteral("2.5")},
        {QStringLiteral("osd_always"), QStringLiteral("0")},
        {QStringLiteral("default_enabled"), QStringLiteral("0")},
        {QStringLiteral("default_fps"), QStringLiteral("60")},
        {QStringLiteral("default_mode"), QStringLiteral("smooth")},
    };
}

SettingsMap loadSettings() {
    SettingsMap s = defaultSettings();
    for (const auto &kv : readKv(configDir() + QStringLiteral("/settings.conf")))
        s.insert(kv.first, kv.second);
    return s;
}

bool saveSettings(const SettingsMap &s) {
    QVector<QPair<QString, QString>> kv;
    kv.reserve(s.size());
    for (auto it = s.cbegin(); it != s.cend(); ++it)
        kv.append({it.key(), it.value()});
    return writeKvAtomic(configDir() + QStringLiteral("/settings.conf"), kv, QStringLiteral("pacer global settings"));
}

QVector<Preset> listPresets() {
    QVector<Preset> out;
    QDir d(presetsDir());
    if (!d.exists()) return out;
    QStringList files = d.entryList({QStringLiteral("*.conf")}, QDir::Files, QDir::Name);
    out.reserve(files.size());
    for (const QString &f : files) {
        QString key = f.left(f.size() - 5);
        if (auto pr = Preset::load(key)) out.append(std::move(*pr));
    }
    return out;
}

QVector<double> refreshPresets(double hz) {
    QVector<double> out;
    int r = int(std::llround(hz));
    if (r < 30 || std::fabs(hz - r) > std::max(0.05, hz * 0.0025)) {
        for (int d : {8, 6, 5, 4, 3, 2}) {
            double v = std::round((hz / d) * 1000.0) / 1000.0;
            if (v >= 30.0) out.append(v);
        }
        for (int m : {1, 2, 4}) {
            double v = std::round((hz * m) * 1000.0) / 1000.0;
            if (v <= 2000.0 || m == 1) out.append(v);
        }
        return out;
    }
    // Include all integer divisors v = r / d >= 30 (e.g. 540 Hz -> 30, 36, 45, 54, 60, 90, 108, 135, 180, 270, 540)
    QVector<int> divs;
    for (int d = r / 30; d >= 1; --d)
        if (r % d == 0) divs.append(r / d);
    if (divs.size() > 14) {
        std::set<int> keep;
        for (int d : {1, 2, 3, 4, 5, 6})
            if (r % d == 0 && r / d >= 30) keep.insert(r / d);
        keep.insert(divs.first());
        QVector<int> ranked = divs;
        std::sort(ranked.begin(), ranked.end(), [](int a, int b) {
            int a15 = (a % 15 != 0), b15 = (b % 15 != 0);
            if (a15 != b15) return a15 < b15;
            int a10 = (a % 10 != 0 && a % 12 != 0), b10 = (b % 10 != 0 && b % 12 != 0);
            if (a10 != b10) return a10 < b10;
            return a > b;
        });
        for (int v : ranked) {
            if (keep.size() >= 14) break;
            keep.insert(v);
        }
        divs.clear();
        for (int v : keep) divs.append(v);
    }
    for (int v : divs) out.append(double(v));
    if (r * 2 <= 2000) out.append(double(r * 2));
    if (r * 4 <= 2000) out.append(double(r * 4));
    return out;
}

QVector<double> computeHotkeyValues(const SettingsMap &s, double hz) {
    const QString m = s.value(QStringLiteral("hotkey_cycle"), QStringLiteral("presets"));
    if (m == QLatin1String("step")) return {};
    if (m == QLatin1String("custom")) {
        const QString raw = s.value(QStringLiteral("hotkey_custom_values"));
        QVector<double> vals;
        static const QRegularExpression re(QStringLiteral("[,\\s]+"));
        for (const QString &tok : raw.split(re, Qt::SkipEmptyParts)) {
            bool ok = false;
            double v = tok.toDouble(&ok);
            if (ok && v >= FPS_MIN && v <= FPS_MAX) vals.append(v);
        }
        std::sort(vals.begin(), vals.end());
        vals.erase(std::unique(vals.begin(), vals.end(),
                               [](double a, double b) { return std::fabs(a - b) < 1e-4; }),
                   vals.end());
        return vals;
    }
    return refreshPresets(hz);
}

FileSig fileSig(const QString &path) {
    struct stat st{};
    if (::stat(path.toLocal8Bit().constData(), &st) != 0) return {};
    return {int64_t(st.st_mtim.tv_sec) * 1000000000LL + st.st_mtim.tv_nsec, int64_t(st.st_size)};
}

QString findInstalledLayerManifest() {
    QStringList cands;
    QString dataHome = envStr("XDG_DATA_HOME");
    if (dataHome.isEmpty()) dataHome = QDir::homePath() + QStringLiteral("/.local/share");
    cands.append(dataHome + QStringLiteral("/vulkan/implicit_layer.d/pacer.x86_64.json"));
    QString dataDirs = envStr("XDG_DATA_DIRS");
    if (dataDirs.isEmpty()) dataDirs = QStringLiteral("/usr/local/share:/usr/share");
    for (const QString &d : dataDirs.split(QLatin1Char(':'), Qt::SkipEmptyParts))
        cands.append(d + QStringLiteral("/vulkan/implicit_layer.d/pacer.x86_64.json"));
    cands.append(QStringLiteral("/etc/vulkan/implicit_layer.d/pacer.x86_64.json"));
    for (const QString &c : cands)
        if (QFileInfo::exists(c)) return c;
    return {};
}

bool isAutostartEnabled() {
    return QFileInfo::exists(autostartPath());
}

bool setAutostartEnabled(bool on, QString *errOut) {
    const QString p = autostartPath();
    if (!on) {
        if (QFileInfo::exists(p) && !QFile::remove(p)) {
            if (errOut) *errOut = QStringLiteral("Failed to remove ") + p;
            return false;
        }
        return true;
    }
    QDir().mkpath(QFileInfo(p).absolutePath());
    QFile f(p);
    if (!f.open(QIODevice::WriteOnly | QIODevice::Truncate | QIODevice::Text)) {
        if (errOut) *errOut = f.errorString();
        return false;
    }
    const QString exe = selfExePath();
    const QByteArray txt =
        "[Desktop Entry]\nType=Application\nName=Pacer\n"
        "Exec=" + exe.toUtf8() + " --tray\n"
        "Icon=pacer\nTerminal=false\nX-GNOME-Autostart-enabled=true\n";
    bool ok = (f.write(txt) == txt.size()) && f.flush();
    f.close();
    if (!ok && errOut) *errOut = f.errorString();
    return ok;
}

} // namespace pacer
