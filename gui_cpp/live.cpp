#include "live.h"
#include "config.h"
#include "names.h"
#include "../layer/src/shm.h"

#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QRegularExpression>

#include <algorithm>
#include <cmath>
#include <cstdlib>
#include <cstring>
#include <dirent.h>
#include <errno.h>
#include <fcntl.h>
#include <sys/file.h>
#include <sys/mman.h>
#include <sys/stat.h>
#include <time.h>
#include <unistd.h>

namespace pacer {

static constexpr size_t kShmSizeV1 = 2320;
static constexpr size_t kShmSizeV2 = sizeof(struct pacer_shm);

static double monoSec() {
    struct timespec ts{};
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return double(ts.tv_sec) + double(ts.tv_nsec) * 1e-9;
}

LongStats LongStats::fromDelta(const RawStats *base, const RawStats &cur) {
    LongStats st;
    if (!cur.valid) return st;
    bool useBase = base && base->valid && base->resetNs == cur.resetNs && cur.n >= base->n;
    uint64_t n      = useBase ? cur.n - base->n : cur.n;
    double sum      = useBase ? cur.sum - base->sum : cur.sum;
    double sumsq    = useBase ? cur.sumsq - base->sumsq : cur.sumsq;
    double absDev   = useBase ? cur.absDev - base->absDev : cur.absDev;
    double sSum     = useBase ? cur.sSum - base->sSum : cur.sSum;
    double sSumsq   = useBase ? cur.sSumsq - base->sSumsq : cur.sSumsq;
    uint32_t hitches = useBase && cur.hitches >= base->hitches ? cur.hitches - base->hitches : cur.hitches;
    uint32_t sN     = useBase && cur.sN >= base->sN ? cur.sN - base->sN : cur.sN;

    st.n = n;
    st.target = cur.targetMs;
    st.hitches = hitches;
    st.resetNs = cur.resetNs;
    if (n > 1) {
        st.mean = sum / double(n);
        double var = sumsq / double(n) - st.mean * st.mean;
        st.sigma = var > 0.0 ? std::sqrt(var) : 0.0;
        st.absDev = absDev / double(n);
    }
    if (sN > 1) {
        double m = sSum / double(sN);
        double var = sSumsq / double(sN) - m * m;
        st.startSigma = var > 0.0 ? std::sqrt(var) : 0.0;
    }
    return st;
}

QString LiveStatus::apiName() const {
    switch (api) {
    case 1: return QStringLiteral("Vulkan");
    case 2: return QStringLiteral("OpenGL");
    case 3: return QStringLiteral("OpenGL (EGL)");
    default: return QStringLiteral("?");
    }
}

QString LiveStatus::presentModeName() const {
    switch (presentMode) {
    case 0: return QStringLiteral("immediate");
    case 1: return QStringLiteral("mailbox");
    case 2: return QStringLiteral("fifo");
    case 3: return QStringLiteral("fifo_relaxed");
    default: return QStringLiteral("-");
    }
}

QString LiveStatus::modeName() const {
    if (mode < uint32_t(kModes.size())) return kModes[int(mode)];
    return QStringLiteral("?");
}

int LiveStatus::recentFrames(int maxN, float *ftOut, float *waitOut) const {
    if (maxN > PACER_RING) maxN = PACER_RING;
    int count = 0;
    uint32_t h = ringHead;
    for (int i = 0; i < maxN; ++i) {
        uint32_t idx = (h + PACER_RING - uint32_t(maxN) + uint32_t(i)) % PACER_RING;
        float ft = frametimes[idx];
        if (ft > 0.0f) {
            ftOut[count] = ft;
            if (waitOut) waitOut[count] = waits[idx];
            ++count;
        }
    }
    return count;
}

StatusFile::StatusFile(const QString &path) : path_(path) {
    const QByteArray bp = path.toLocal8Bit();
    fd_ = ::open(bp.constData(), O_RDONLY | O_CLOEXEC);
    if (fd_ < 0) return;
    struct stat st{};
    if (::fstat(fd_, &st) != 0 || size_t(st.st_size) < kShmSizeV1) {
        ::close(fd_);
        fd_ = -1;
        return;
    }
    dev_ = uint64_t(st.st_dev);
    ino_ = uint64_t(st.st_ino);
    size_ = size_t(st.st_size) >= kShmSizeV2 ? kShmSizeV2 : kShmSizeV1;
    void *p = ::mmap(nullptr, size_, PROT_READ, MAP_SHARED, fd_, 0);
    if (p == MAP_FAILED) {
        ::close(fd_);
        fd_ = -1;
        return;
    }
    mm_ = p;
}

StatusFile::~StatusFile() {
    if (mm_) ::munmap(mm_, size_);
    if (fd_ >= 0) ::close(fd_);
}

bool StatusFile::alive() const {
    if (fd_ < 0) return false;
    if (::flock(fd_, LOCK_SH | LOCK_NB) == 0) {
        ::flock(fd_, LOCK_UN);
        return false;
    }
    return errno == EWOULDBLOCK || errno == EAGAIN;
}

uint32_t StatusFile::peekHeartbeat() const {
    if (!mm_) return 0;
    const auto *shm = static_cast<const struct pacer_shm *>(mm_);
    return __atomic_load_n(&shm->heartbeat, __ATOMIC_RELAXED);
}

bool StatusFile::read(LiveStatus &out) const {
    if (!mm_) return false;
    const auto *shm = static_cast<const struct pacer_shm *>(mm_);
    struct pacer_shm snap{};
    for (int attempt = 0; attempt < 3; ++attempt) {
        uint32_t hb1 = __atomic_load_n(&shm->heartbeat, __ATOMIC_ACQUIRE);
        std::memcpy(&snap, mm_, size_);
        uint32_t hb2 = __atomic_load_n(&shm->heartbeat, __ATOMIC_ACQUIRE);
        if (hb1 == hb2) break;
    }
    if (snap.magic != PACER_SHM_MAGIC) return false;

    out.path = path_;
    out.pid = snap.pid;
    out.api = snap.api;
    out.key = QString::fromUtf8(snap.key, int(::strnlen(snap.key, sizeof(snap.key))));
    out.exe = QString::fromUtf8(snap.exe, int(::strnlen(snap.exe, sizeof(snap.exe))));
    out.startNs = snap.start_ns;
    out.enabled = snap.enabled != 0;
    out.mode = snap.mode;
    out.fpsTarget = snap.fps_target;
    out.hasPreset = snap.has_preset != 0;
    out.presentMode = snap.present_mode;
    out.width = snap.width;
    out.height = snap.height;
    out.heartbeat = snap.heartbeat;
    out.frames = snap.frames;
    out.lastPresentNs = snap.last_present_ns;
    out.ringHead = snap.ring_head;
    out.flags = snap.flags;
    std::memcpy(out.frametimes.data(), snap.frametime_ms, sizeof(snap.frametime_ms));
    std::memcpy(out.waits.data(), snap.wait_ms, sizeof(snap.wait_ms));

    if (size_ >= kShmSizeV2 && snap.version >= 2) {
        out.rawStats.valid = true;
        out.rawStats.n = snap.stat_n;
        out.rawStats.sum = snap.stat_sum;
        out.rawStats.sumsq = snap.stat_sumsq;
        out.rawStats.absDev = snap.stat_abs_dev;
        out.rawStats.sSum = snap.stat_s_sum;
        out.rawStats.sSumsq = snap.stat_s_sumsq;
        out.rawStats.resetNs = snap.stat_reset_ns;
        out.rawStats.targetMs = snap.stat_target_ms;
        out.rawStats.hitches = snap.stat_hitches;
        out.rawStats.sN = snap.stat_s_n;
    } else {
        out.rawStats = RawStats{};
    }
    return true;
}

LiveRegistry::LiveRegistry() = default;
LiveRegistry::~LiveRegistry() = default;

QVector<LiveStatus> LiveRegistry::poll() {
    QVector<LiveStatus> out;
    const QString rdir = runDir();
    const QByteArray rdirBytes = rdir.toLocal8Bit();
    DIR *d = ::opendir(rdirBytes.constData());
    QSet<QString> seen;
    const time_t nowWall = ::time(nullptr);

    if (d) {
        struct dirent *de;
        while ((de = ::readdir(d)) != nullptr) {
            size_t nl = std::strlen(de->d_name);
            if (nl < 5 || std::strcmp(de->d_name + nl - 4, ".shm") != 0) continue;
            const QString path = rdir + QLatin1Char('/') + QString::fromLocal8Bit(de->d_name, int(nl));
            seen.insert(path);

            struct stat st{};
            const QByteArray pbytes = path.toLocal8Bit();
            if (::stat(pbytes.constData(), &st) != 0 || size_t(st.st_size) < kShmSizeV1) continue;

            auto it = files_.find(path);
            if (it != files_.end() && !it->second->matchesInode(uint64_t(st.st_dev), uint64_t(st.st_ino))) {
                files_.erase(it);
                it = files_.end();
            }
            if (it == files_.end()) {
                auto sf = std::make_unique<StatusFile>(path);
                if (!sf->isOpen()) continue;
                if (!sf->alive()) {
                    sf.reset();
                    if (nowWall - st.st_mtime > 5) ::unlink(pbytes.constData());
                    continue;
                }
                it = files_.emplace(path, std::move(sf)).first;
            } else if (!it->second->alive()) {
                files_.erase(it);
                ::unlink(pbytes.constData());
                continue;
            }
            LiveStatus ls;
            if (it->second->read(ls)) out.append(std::move(ls));
        }
        ::closedir(d);
    }

    for (auto it = files_.begin(); it != files_.end(); ) {
        if (!seen.contains(it->first)) it = files_.erase(it);
        else ++it;
    }
    return out;
}

bool LiveRegistry::readByPath(const QString &path, LiveStatus &out, uint32_t *lastHeartbeat,
                              bool *hasHeartbeat) {
    auto it = files_.find(path);
    if (it == files_.end() || !it->second->isOpen()) return false;
    uint32_t hb = it->second->peekHeartbeat();
    if (lastHeartbeat && hasHeartbeat && *hasHeartbeat && *lastHeartbeat == hb) return false;
    if (!it->second->read(out)) return false;
    if (lastHeartbeat) *lastHeartbeat = out.heartbeat;
    if (hasHeartbeat) *hasHeartbeat = true;
    return true;
}

// ------------------------------------------------------------------ ProcessScanner & SteamLibrary

static const QSet<QString> &notGamesSet() {
    static const QSet<QString> s = {
        QStringLiteral("steam"), QStringLiteral("steamwebhelper"), QStringLiteral("steam.exe"),
        QStringLiteral("reaper"), QStringLiteral("pressure-vessel-wrap"), QStringLiteral("pressure-vessel-adverb"),
        QStringLiteral("pv-bwrap"), QStringLiteral("srt-bwrap"),
        QStringLiteral("steam-runtime-launcher-service"), QStringLiteral("steam-runtime-launch-client"),
        QStringLiteral("gameoverlayui"), QStringLiteral("proton"), QStringLiteral("python3"),
        QStringLiteral("python"), QStringLiteral("sh"), QStringLiteral("bash"), QStringLiteral("fish"),
        QStringLiteral("zsh"), QStringLiteral("wineserver"), QStringLiteral("wine"), QStringLiteral("wine64"),
        QStringLiteral("wine-preloader"), QStringLiteral("wine64-preloader"),
        QStringLiteral("services.exe"), QStringLiteral("winedevice.exe"), QStringLiteral("plugplay.exe"),
        QStringLiteral("svchost.exe"), QStringLiteral("explorer.exe"), QStringLiteral("rpcss.exe"),
        QStringLiteral("tabtip.exe"), QStringLiteral("rundll32.exe"), QStringLiteral("conhost.exe"),
        QStringLiteral("start.exe"), QStringLiteral("winemenubuilder.exe"), QStringLiteral("wineboot.exe"),
        QStringLiteral("iexplore.exe"), QStringLiteral("msedgewebview2.exe"),
        QStringLiteral("crashpad_handler"), QStringLiteral("crashreporter"),
        QStringLiteral("unitycrashhandler64.exe"), QStringLiteral("unitycrashhandler32.exe"),
        QStringLiteral("easyanticheat"), QStringLiteral("easyanticheat_eos.exe"),
        QStringLiteral("start_protected_game.exe"), QStringLiteral("battleye"), QStringLiteral("beservice.exe"),
        QStringLiteral("pacer"), QStringLiteral("pacer-gui"), QStringLiteral("gamescope"),
        QStringLiteral("gamescopereaper"), QStringLiteral("mangohud"), QStringLiteral("xdg-desktop-portal"),
        QStringLiteral("systemd"), QStringLiteral("dbus-daemon"), QStringLiteral("dbus-broker"),
        QStringLiteral("pipewire"), QStringLiteral("wireplumber"), QStringLiteral("kwin_wayland"),
        QStringLiteral("kwin_x11"), QStringLiteral("plasmashell"), QStringLiteral("xwayland"),
        QStringLiteral("kded6"), QStringLiteral("krunner"), QStringLiteral("dolphin"),
        QStringLiteral("konsole"), QStringLiteral("baloo_file"), QStringLiteral("kactivitymanagerd")
    };
    return s;
}

bool isNotGameKey(const QString &key) {
    return notGamesSet().contains(key);
}

void SteamLibrary::refresh(bool force) {
    double now = monoSec();
    if (!force && loadedAt_ > 0.0 && now - loadedAt_ < 60.0) return;
    loadedAt_ = now;

    static const char *kRoots[] = {
        "/.local/share/Steam",
        "/.steam/steam",
        "/.var/app/com.valvesoftware.Steam/.local/share/Steam"
    };
    QSet<QString> libs;
    const QString home = QDir::homePath();
    static const QRegularExpression rePath(QStringLiteral("\"path\"\\s+\"([^\"]+)\""));
    for (const char *r : kRoots) {
        QString root = home + QString::fromLatin1(r);
        QFileInfo fi(root);
        if (fi.isDir()) libs.insert(fi.canonicalFilePath());
        QFile vdf(root + QStringLiteral("/steamapps/libraryfolders.vdf"));
        if (vdf.open(QIODevice::ReadOnly | QIODevice::Text)) {
            QString txt = QString::fromUtf8(vdf.readAll());
            auto it = rePath.globalMatch(txt);
            while (it.hasNext()) {
                QString p = it.next().captured(1).replace(QStringLiteral("\\\\"), QStringLiteral("\\"));
                libs.insert(p);
            }
        }
    }

    QHash<int, QString> names;
    QHash<QString, QString> dirs;
    static const QRegularExpression reApp(QStringLiteral("\"appid\"\\s+\"(\\d+)\""));
    static const QRegularExpression reName(QStringLiteral("\"name\"\\s+\"([^\"]*)\""));
    static const QRegularExpression reDir(QStringLiteral("\"installdir\"\\s+\"([^\"]*)\""));

    for (const QString &lib : libs) {
        QDir sa(lib + QStringLiteral("/steamapps"));
        if (!sa.exists()) continue;
        for (const QString &mf : sa.entryList({QStringLiteral("appmanifest_*.acf")}, QDir::Files)) {
            QFile f(sa.filePath(mf));
            if (!f.open(QIODevice::ReadOnly | QIODevice::Text)) continue;
            QString t = QString::fromUtf8(f.readAll());
            auto ma = reApp.match(t);
            auto mn = reName.match(t);
            if (ma.hasMatch() && mn.hasMatch()) {
                int id = ma.captured(1).toInt();
                QString nm = mn.captured(1);
                names.insert(id, nm);
                auto md = reDir.match(t);
                if (md.hasMatch()) dirs.insert(md.captured(1).toLower(), nm);
            }
        }
    }
    names_ = std::move(names);
    dirs_ = std::move(dirs);
}

QString SteamLibrary::titleFor(int appid, const QString &exe) const {
    if (appid) {
        auto it = names_.find(appid);
        if (it != names_.end()) return it.value();
    }
    QString low = exe;
    low.replace(QLatin1Char('\\'), QLatin1Char('/'));
    low = low.toLower();
    int i = low.indexOf(QStringLiteral("/steamapps/common/"));
    if (i >= 0) {
        QString rest = low.mid(i + 18);
        int sl = rest.indexOf(QLatin1Char('/'));
        QString dir = sl >= 0 ? rest.left(sl) : rest;
        return dirs_.value(dir);
    }
    return {};
}

QSet<QString> SteamLibrary::allTitles() const {
    QSet<QString> out;
    out.reserve(names_.size());
    for (auto it = names_.cbegin(); it != names_.cend(); ++it) out.insert(it.value());
    return out;
}

ProcessScanner::ProcessScanner(NameResolver *resolver) : resolver_(resolver), uid_(::getuid()) {}

void ProcessScanner::clearCache() {
    cache_.clear();
    negativeCache_.clear();
}

static bool readSmallFile(const char *path, char *buf, size_t cap, ssize_t *outLen) {
    int fd = ::open(path, O_RDONLY | O_CLOEXEC);
    if (fd < 0) return false;
    ssize_t n;
    do { n = ::read(fd, buf, cap - 1); } while (n < 0 && errno == EINTR);
    ::close(fd);
    if (n <= 0) return false;
    buf[n] = '\0';
    if (outLen) *outLen = n;
    return true;
}

/* Stream /proc/<pid>/maps in 8 KB chunks with 16-byte overlap, stopping as soon as
 * a high-priority game marker (DXVK/VKD3D/WineD3D) is found. */
static QString scanMapsGfx(int pid, bool isWine) {
    char path[64];
    std::snprintf(path, sizeof path, "/proc/%d/maps", pid);
    int fd = ::open(path, O_RDONLY | O_CLOEXEC);
    if (fd < 0) return {};

    // Priority order matches live.py; for Wine we keep scanning past libvulkan/GL to find DXVK/VKD3D/WineD3D
    struct Marker { const char *pat; const char *name; int prio; };
    static const Marker kMarkers[] = {
        {"dxvk",      "DXVK",    3},
        {"vkd3d",     "VKD3D",   3},
        {"d3d12",     "VKD3D",   3},
        {"wined3d",   "WineD3D", 3},
        {"libvulkan", "Vulkan",  2},
        {"libGLX",    "OpenGL",  1},
        {"libGL.so",  "OpenGL",  1},
        {"libEGL",    "OpenGL",  1},
    };
    const int stopPrio = isWine ? 3 : 2;
    int bestPrio = 0;
    const char *bestName = nullptr;

    char buf[8192 + 32];
    size_t carry = 0;
    for (;;) {
        ssize_t n;
        do { n = ::read(fd, buf + carry, 8192); } while (n < 0 && errno == EINTR);
        if (n <= 0) break;
        size_t total = carry + size_t(n);
        buf[total] = '\0';
        for (const auto &m : kMarkers) {
            if (m.prio <= bestPrio) continue;
            if (::memmem(buf, total, m.pat, std::strlen(m.pat)) != nullptr) {
                bestPrio = m.prio;
                bestName = m.name;
                if (bestPrio >= stopPrio) {
                    ::close(fd);
                    return QString::fromLatin1(bestName);
                }
            }
        }
        carry = total > 16 ? 16 : total;
        std::memmove(buf, buf + total - carry, carry);
    }
    ::close(fd);
    return bestName ? QString::fromLatin1(bestName) : QString();
}

/* Stream /proc/<pid>/environ in 8 KB chunks (up to 256 KB) so huge Steam/Proton envs never truncate SteamAppId. */
static int scanSteamAppId(int pid) {
    char path[64];
    std::snprintf(path, sizeof path, "/proc/%d/environ", pid);
    int fd = ::open(path, O_RDONLY | O_CLOEXEC);
    if (fd < 0) return 0;

    static const char *kKeys[] = {"SteamGameId=", "SteamAppId=", "STEAM_COMPAT_APP_ID="};
    char buf[8192 + 128];
    size_t carry = 0;
    size_t totalRead = 0;
    while (totalRead < 256u * 1024u) {
        ssize_t n;
        do { n = ::read(fd, buf + carry, 8192); } while (n < 0 && errno == EINTR);
        if (n <= 0) break;
        totalRead += size_t(n);
        size_t total = carry + size_t(n);

        size_t pos = 0;
        while (pos < total) {
            void *nul = std::memchr(buf + pos, '\0', total - pos);
            if (!nul) break; // incomplete entry at chunk boundary; carry to next chunk
            size_t len = size_t(static_cast<char *>(nul) - (buf + pos));
            for (const char *k : kKeys) {
                size_t kl = std::strlen(k);
                if (len > kl && std::memcmp(buf + pos, k, kl) == 0) {
                    int id = std::atoi(buf + pos + kl);
                    if (id > 0 && id != 769) {
                        ::close(fd);
                        return id;
                    }
                }
            }
            pos += len + 1;
        }
        carry = total - pos;
        if (carry > 128) carry = 0; // overly long single env var (e.g. SDL_GAMECONTROLLERCONFIG)
        else if (carry > 0 && pos > 0) std::memmove(buf, buf + pos, carry);
    }
    ::close(fd);
    return 0;
}

bool ProcessScanner::inspect(int pid, ProcInfo &out) {
    char path[64], linkBuf[4096], cmdBuf[4096];
    std::snprintf(path, sizeof path, "/proc/%d/exe", pid);
    ssize_t ln = ::readlink(path, linkBuf, sizeof(linkBuf) - 1);
    QString selfExe = ln > 0 ? QString::fromLocal8Bit(linkBuf, int(ln)) : QString();

    std::snprintf(path, sizeof path, "/proc/%d/cmdline", pid);
    ssize_t cn = 0;
    QString argv0;
    if (readSmallFile(path, cmdBuf, sizeof cmdBuf, &cn)) {
        size_t a0 = ::strnlen(cmdBuf, size_t(cn));
        argv0 = QString::fromUtf8(cmdBuf, int(a0));
    }

    QString base = basenameAny(selfExe);
    bool wine = base.contains(QStringLiteral("wine"), Qt::CaseInsensitive) ||
                base.contains(QStringLiteral("preloader"), Qt::CaseInsensitive);
    QString key, exe;
    if (wine && !argv0.isEmpty()) {
        key = sanitizeKey(basenameAny(argv0));
        exe = argv0;
    } else {
        exe = !selfExe.isEmpty() ? selfExe : argv0;
        key = sanitizeKey(!base.isEmpty() ? base : basenameAny(argv0));
    }
    if (exe.isEmpty()) return false;

    QString gfx = scanMapsGfx(pid, wine);
    int appid = scanSteamAppId(pid);

    QString low = exe;
    low.replace(QLatin1Char('\\'), QLatin1Char('/'));
    low = low.toLower();

    bool game = false;
    if (!isNotGameKey(key) && !key.startsWith(QStringLiteral("kworker")) && !key.startsWith(QStringLiteral("steam"))) {
        if (gfx == QLatin1String("DXVK") || gfx == QLatin1String("VKD3D") || gfx == QLatin1String("WineD3D")) {
            game = true;
        } else if (appid != 0) {
            game = true;
        } else if (wine && key.endsWith(QStringLiteral(".exe"))) {
            game = true;
        } else {
            static const char *kGameDirs[] = {
                "/steamapps/common/", "/games/", "/heroic/", "/lutris/",
                "/bottles/", "/itch/", "/gog games/", "/epic games/", "/drive_c/"
            };
            for (const char *gd : kGameDirs) {
                if (low.contains(QLatin1String(gd))) { game = true; break; }
            }
            if (!game && !gfx.isEmpty() && resolver_ && resolver_->known(exe)) game = true;
        }
    }

    QString name;
    if (game && resolver_) {
        name = resolver_->title(exe, steam_.titleFor(appid, exe), appid);
    }
    if (name.isEmpty()) {
        name = basenameAny(exe);
        if (name.endsWith(QStringLiteral(".exe"), Qt::CaseInsensitive))
            name.chop(4);
    }

    out.pid = pid;
    out.key = std::move(key);
    out.name = std::move(name);
    out.exe = std::move(exe);
    out.gfx = std::move(gfx);
    out.wine = wine;
    out.rssMb = 0.0;
    out.appid = appid;
    out.game = game;
    out.inspectedAt = monoSec();
    return true;
}

QVector<ProcInfo> ProcessScanner::scan(const QString &mode,
                                       const QSet<QString> &pinned,
                                       const QSet<QString> &hidden) {
    steam_.refresh();
    QVector<ProcInfo> matched;
    QSet<CacheKey> alive;
    const double now = monoSec();
    const double pageMb = double(::sysconf(_SC_PAGESIZE)) / (1024.0 * 1024.0);

    DIR *d = ::opendir("/proc");
    if (!d) return matched;
    struct dirent *de;
    char path[64], statBuf[512];
    while ((de = ::readdir(d)) != nullptr) {
        const char *dn = de->d_name;
        if (dn[0] < '0' || dn[0] > '9') continue;
        char *endp = nullptr;
        long pidL = std::strtol(dn, &endp, 10);
        if (!endp || *endp != '\0' || pidL <= 0) continue;
        int pid = int(pidL);

        std::snprintf(path, sizeof path, "/proc/%d", pid);
        struct stat st{};
        if (::stat(path, &st) != 0 || st.st_uid != uid_) continue;

        std::snprintf(path, sizeof path, "/proc/%d/stat", pid);
        if (!readSmallFile(path, statBuf, sizeof statBuf, nullptr)) continue;
        const char *rp = std::strrchr(statBuf, ')');
        if (!rp || !rp[1]) continue;

        // fields after ") ": field index 19 = starttime, 21 = rss
        uint64_t startTime = 0;
        int64_t rssPages = 0;
        const char *p = rp + 2;
        int fidx = 0;
        while (*p && fidx <= 21) {
            while (*p == ' ') ++p;
            if (!*p) break;
            if (fidx == 19) startTime = std::strtoull(p, nullptr, 10);
            else if (fidx == 21) rssPages = std::strtoll(p, nullptr, 10);
            while (*p && *p != ' ') ++p;
            ++fidx;
        }
        if (fidx <= 21) continue;

        CacheKey ck{pid, startTime};
        alive.insert(ck);

        if (negativeCache_.contains(ck)) continue;
        auto it = cache_.find(ck);
        bool needInspect = (it == cache_.end()) ||
                           (it->gfx.isEmpty() && (it->game || it->wine) && (now - it->inspectedAt > 5.0));
        if (needInspect) {
            ProcInfo pi;
            if (!inspect(pid, pi)) {
                negativeCache_.insert(ck, true);
                cache_.remove(ck);
                continue;
            }
            it = cache_.insert(ck, std::move(pi));
        }

        ProcInfo info = it.value();
        info.rssMb = double(rssPages) * pageMb;

        if (hidden.contains(info.key) && mode != QLatin1String("all")) continue;
        if (mode == QLatin1String("all") || pinned.contains(info.key)) {
            matched.append(std::move(info));
        } else if (mode == QLatin1String("graphics")) {
            if (!info.gfx.isEmpty() && !isNotGameKey(info.key)) matched.append(std::move(info));
        } else {
            if (info.game && !info.gfx.isEmpty()) matched.append(std::move(info));
        }
    }
    ::closedir(d);

    for (auto it = cache_.begin(); it != cache_.end(); ) {
        if (!alive.contains(it.key())) it = cache_.erase(it);
        else ++it;
    }
    for (auto it = negativeCache_.begin(); it != negativeCache_.end(); ) {
        if (!alive.contains(it.key())) it = negativeCache_.erase(it);
        else ++it;
    }

    QHash<QString, ProcInfo> best;
    for (auto &p : matched) {
        auto it = best.find(p.key);
        if (it == best.end() || p.rssMb > it->rssMb) best.insert(p.key, std::move(p));
    }

    QVector<ProcInfo> out;
    out.reserve(best.size());
    for (auto it = best.begin(); it != best.end(); ++it) out.append(std::move(it.value()));
    std::sort(out.begin(), out.end(), [](const ProcInfo &a, const ProcInfo &b) {
        if (a.game != b.game) return a.game > b.game;
        if (a.gfx.isEmpty() != b.gfx.isEmpty()) return a.gfx.isEmpty() < b.gfx.isEmpty();
        return a.name.compare(b.name, Qt::CaseInsensitive) < 0;
    });
    return out;
}

} // namespace pacer
