#pragma once

#include <QMap>
#include <QSet>
#include <QString>
#include <QStringList>
#include <QVector>
#include <cstdint>
#include <optional>
#include <utility>

namespace pacer {

constexpr double FPS_MIN = 1.0;
constexpr double FPS_MAX = 20000.0;

inline const QStringList kModes = {QStringLiteral("smooth"), QStringLiteral("latency"), QStringLiteral("balanced")};
inline const QStringList kPresentModes = {
    QStringLiteral("keep"), QStringLiteral("fifo"), QStringLiteral("mailbox"),
    QStringLiteral("immediate"), QStringLiteral("fifo_relaxed")
};

struct Preset {
    QString key;
    QString name;
    bool enabled = true;
    double fps = 60.0;
    QString mode = QStringLiteral("smooth");
    QString presentMode = QStringLiteral("keep");
    QMap<QString, QString> extra; // preserves background_fps & unknown keys

    QString path() const;
    static std::optional<Preset> load(const QString &key);
    bool save() const;
    void remove() const;
};

using SettingsMap = QMap<QString, QString>;

QString configDir();
QString stateDir();
QString cacheDir();
QString presetsDir();
QString runDir();
QString autostartPath();
QString selfExePath();
QString sourceRootDir(); // non-empty if running from/near source checkout with install.sh

QString sanitizeKey(const QString &s);
QString basenameAny(const QString &p);
bool parseBool(const QString &s, bool def = false);
QString normalizeMode(const QString &s);
QString fmtFps(double v);

QVector<QPair<QString, QString>> readKv(const QString &path);
bool writeKvAtomic(const QString &path, const QVector<QPair<QString, QString>> &kv, const QString &header = {});

SettingsMap defaultSettings();
SettingsMap loadSettings();
bool saveSettings(const SettingsMap &s);
QVector<Preset> listPresets();

QVector<double> refreshPresets(double hz);
QVector<double> computeHotkeyValues(const SettingsMap &s, double hz);

struct FileSig {
    int64_t mtimeNs = -1;
    int64_t size = -1;
    bool operator==(const FileSig &o) const { return mtimeNs == o.mtimeNs && size == o.size; }
    bool operator!=(const FileSig &o) const { return !(*this == o); }
};
FileSig fileSig(const QString &path);

QString findInstalledLayerManifest();
bool isAutostartEnabled();
bool setAutostartEnabled(bool on, QString *errOut = nullptr);

} // namespace pacer
