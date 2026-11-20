#pragma once

#include <QHash>
#include <QObject>
#include <QSet>
#include <QString>
#include <QVector>
#include <cstdint>
#include <optional>
#include <vector>

class QNetworkAccessManager;

namespace pacer {

class SteamLibrary;
struct Preset;

class NameResolver : public QObject {
    Q_OBJECT
public:
    explicit NameResolver(QObject *parent = nullptr);
    ~NameResolver() override;

    void setSteamLibrary(SteamLibrary *steam) { steam_ = steam; }

    QString title(const QString &exe, const QString &steamTitle = {}, int appid = 0);
    bool known(const QString &exe);
    QString presetTitle(const Preset &pr, const QString &fallback = {});

    // Drop the Discord index from RAM (e.g. when hidden to tray); reloaded lazily on demand.
    void releaseCache();
    void clearLookupCache();

    static QString indexCachePath();
    static std::optional<double> indexAgeDays();

    bool isUpdating() const { return updating_; }
    QString lastError() const { return lastError_; }
    void updateDatabase();

signals:
    void databaseUpdated(bool ok, const QString &error);

private:
    struct FlatEntry {
        uint32_t baseOff;
        uint16_t baseLen;
        uint32_t pathOff;
        uint16_t pathLen;
        uint32_t titleOff;
        uint16_t titleLen;
    };

    void loadIndex();
    void loadLaunchers();
    QString lookup(const QString &exe);
    bool matchIndex(const QString &low, const QString &base, QString &outTitle);

    SteamLibrary *steam_ = nullptr;
    bool indexLoaded_ = false;
    std::vector<char> pool_;
    std::vector<FlatEntry> entries_;

    QVector<QPair<QString, QString>> launchers_;
    double launchersLoadedAt_ = 0.0;

    QHash<QString, QString> titleCache_;
    QSet<QString> knownExes_;

    QNetworkAccessManager *nam_ = nullptr;
    bool updating_ = false;
    QString lastError_;
};

} // namespace pacer
