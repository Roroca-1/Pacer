#pragma once

#include <QHash>
#include <QSet>
#include <QString>
#include <QVector>
#include <array>
#include <cstdint>
#include <map>
#include <memory>

namespace pacer {

class NameResolver;

struct RawStats {
    bool valid = false;
    uint64_t n = 0;
    double sum = 0.0;
    double sumsq = 0.0;
    double absDev = 0.0;
    double sSum = 0.0;
    double sSumsq = 0.0;
    int64_t resetNs = 0;
    float targetMs = 0.0f;
    uint32_t hitches = 0;
    uint32_t sN = 0;
};

struct LongStats {
    uint64_t n = 0;
    double mean = 0.0;
    double sigma = 0.0;
    double absDev = 0.0;
    double startSigma = 0.0;
    double target = 0.0;
    uint32_t hitches = 0;
    int64_t resetNs = 0;

    static LongStats fromDelta(const RawStats *base, const RawStats &cur);
};

struct LiveStatus {
    QString path;
    uint32_t pid = 0;
    uint32_t api = 0;
    QString key;
    QString exe;
    int64_t startNs = 0;
    bool enabled = false;
    uint32_t mode = 0;
    float fpsTarget = 0.0f;
    bool hasPreset = false;
    uint32_t presentMode = 0xffffffffu;
    uint32_t width = 0;
    uint32_t height = 0;
    uint32_t heartbeat = 0;
    uint64_t frames = 0;
    int64_t lastPresentNs = 0;
    uint32_t ringHead = 0;
    uint32_t flags = 0;
    std::array<float, 256> frametimes{};
    std::array<float, 256> waits{};
    RawStats rawStats;

    bool background() const { return (flags & 1u) != 0; }
    QString apiName() const;
    QString presentModeName() const;
    QString modeName() const;

    // Extract up to n recent non-zero frametimes and aligned waits into caller buffers
    int recentFrames(int maxN, float *ftOut, float *waitOut) const;
};

class StatusFile {
public:
    explicit StatusFile(const QString &path);
    ~StatusFile();
    StatusFile(const StatusFile &) = delete;
    StatusFile &operator=(const StatusFile &) = delete;

    bool isOpen() const { return mm_ != nullptr; }
    bool alive() const;
    bool matchesInode(uint64_t dev, uint64_t ino) const { return dev_ == dev && ino_ == ino; }
    uint32_t peekHeartbeat() const;
    bool read(LiveStatus &out) const;

private:
    QString path_;
    int fd_ = -1;
    size_t size_ = 0;
    void *mm_ = nullptr;
    uint64_t dev_ = 0;
    uint64_t ino_ = 0;
};

class LiveRegistry {
public:
    LiveRegistry();
    ~LiveRegistry();

    QVector<LiveStatus> poll();
    bool readByPath(const QString &path, LiveStatus &out, uint32_t *lastHeartbeat = nullptr,
                    bool *hasHeartbeat = nullptr);

private:
    std::map<QString, std::unique_ptr<StatusFile>> files_;
};

struct ProcInfo {
    int pid = 0;
    QString key;
    QString name;
    QString exe;
    QString gfx;
    bool wine = false;
    double rssMb = 0.0;
    int appid = 0;
    bool game = false;
    double inspectedAt = 0.0;
};

class SteamLibrary {
public:
    void refresh(bool force = false);
    QString titleFor(int appid, const QString &exe) const;
    QSet<QString> allTitles() const;

private:
    QHash<int, QString> names_;
    QHash<QString, QString> dirs_;
    double loadedAt_ = 0.0;
};

class ProcessScanner {
public:
    explicit ProcessScanner(NameResolver *resolver);
    QVector<ProcInfo> scan(const QString &mode = QStringLiteral("games"),
                           const QSet<QString> &pinned = {},
                           const QSet<QString> &hidden = {});
    void clearCache();
    SteamLibrary &steam() { return steam_; }

private:
    struct CacheKey {
        int pid;
        uint64_t startTime;
        bool operator==(const CacheKey &o) const { return pid == o.pid && startTime == o.startTime; }
    };
    friend size_t qHash(const CacheKey &k, size_t seed = 0) noexcept {
        return ::qHash((uint64_t(uint32_t(k.pid)) << 32) ^ k.startTime, seed);
    }

    bool inspect(int pid, ProcInfo &out);

    NameResolver *resolver_;
    uint32_t uid_ = 0;
    SteamLibrary steam_;
    QHash<CacheKey, ProcInfo> cache_;
    QHash<CacheKey, bool> negativeCache_;
};

bool isNotGameKey(const QString &key);

} // namespace pacer
