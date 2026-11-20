#include "names.h"
#include "config.h"
#include "live.h"

#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QNetworkAccessManager>
#include <QNetworkReply>
#include <QNetworkRequest>
#include <QRegularExpression>
#include <QUrl>

#include <algorithm>
#include <cstdio>
#include <cstring>
#include <dlfcn.h>
#include <sys/stat.h>
#include <time.h>
#include <zlib.h>

namespace pacer {

static const char *kDiscordUrl = "https://discord.com/api/v9/applications/detectable";

static double monoSec() {
    struct timespec ts{};
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return double(ts.tv_sec) + double(ts.tv_nsec) * 1e-9;
}

static QString normPath(const QString &p) {
    QString s = p;
    s.replace(QLatin1Char('\\'), QLatin1Char('/'));
    return s.toLower();
}

static const QSet<QString> &genericExes() {
    static const QSet<QString> s = {
        QStringLiteral("game.exe"), QStringLiteral("launcher.exe"), QStringLiteral("client.exe"),
        QStringLiteral("start.exe"), QStringLiteral("main.exe"), QStringLiteral("app.exe"),
        QStringLiteral("run.exe"), QStringLiteral("play.exe"), QStringLiteral("setup.exe"),
        QStringLiteral("engine.exe"), QStringLiteral("unitycrashhandler64.exe"),
        QStringLiteral("nw.exe"), QStringLiteral("electron.exe"), QStringLiteral("python.exe"),
        QStringLiteral("java.exe"), QStringLiteral("javaw.exe"), QStringLiteral("godot.exe"),
        QStringLiteral("love.exe"), QStringLiteral("renpy.exe"), QStringLiteral("rpg_rt.exe"),
        QStringLiteral("game"), QStringLiteral("launcher"), QStringLiteral("main"),
        QStringLiteral("run.sh"), QStringLiteral("start.sh"), QStringLiteral("game.x86_64"),
        QStringLiteral("nw")
    };
    return s;
}

static const QSet<QString> &genericDirs() {
    static const QSet<QString> s = {
        QStringLiteral("bin"), QStringLiteral("bin32"), QStringLiteral("bin64"), QStringLiteral("binaries"),
        QStringLiteral("win64"), QStringLiteral("win32"), QStringLiteral("x64"), QStringLiteral("x86"),
        QStringLiteral("x86_64"), QStringLiteral("game"), QStringLiteral("retail"), QStringLiteral("shipping"),
        QStringLiteral("release"), QStringLiteral("program files"), QStringLiteral("program files (x86)"),
        QStringLiteral("drive_c"), QStringLiteral("common"), QStringLiteral("games"), QStringLiteral("build"),
        QStringLiteral("client"), QStringLiteral("app"), QStringLiteral("data"), QStringLiteral("steamapps"),
        QStringLiteral("pfx"), QStringLiteral("users"), QStringLiteral("usr"), QStringLiteral("lib"),
        QStringLiteral("lib64"), QStringLiteral("opt"), QStringLiteral("local"), QStringLiteral("share"),
        QStringLiteral("tmp"), QStringLiteral("home"), QStringLiteral("sbin"), QStringLiteral("mnt")
    };
    return s;
}

static QString stripExtStem(const QString &exe) {
    QString b = normPath(exe);
    int sl = b.lastIndexOf(QLatin1Char('/'));
    if (sl >= 0) b = b.mid(sl + 1);
    static const char *kExts[] = {".exe", ".x86_64", ".x86", ".bin", ".sh", ".appimage"};
    for (const char *ext : kExts) {
        QLatin1String e(ext);
        if (b.endsWith(e)) b.chop(e.size());
    }
    return b;
}

static QString folderTitle(const QString &exe) {
    QString s = exe;
    s.replace(QLatin1Char('\\'), QLatin1Char('/'));
    QStringList parts = s.split(QLatin1Char('/'), Qt::SkipEmptyParts);
    if (parts.size() < 2) return {};
    parts.removeLast();
    int start = std::max<int>(0, parts.size() - 4);
    for (int i = parts.size() - 1; i >= start; --i) {
        const QString &d = parts[i];
        if (!genericDirs().contains(d.toLower()) && !d.endsWith(QLatin1Char(':')) &&
            d.size() > 2 && !d.startsWith(QLatin1Char('.')))
            return d;
    }
    return {};
}

static QString tidyStem(const QString &stem) {
    static const QRegularExpression reStrip(
        QStringLiteral("([-_ ]?(win64|win32|x64|x86|shipping|dx11|dx12|retail|release))+$"),
        QRegularExpression::CaseInsensitiveOption);
    static const QRegularExpression reSep(QStringLiteral("[_\\-.]+"));
    static const QRegularExpression reCamel(QStringLiteral("(?<=[a-z])(?=[A-Z])"));
    QString s = stem;
    s.remove(reStrip);
    if (s.isEmpty()) s = stem;
    s.replace(reSep, QStringLiteral(" "));
    s = s.trimmed();
    s.replace(reCamel, QStringLiteral(" "));
    if (s.isEmpty()) return stem;
    return s.left(1).toUpper() + s.mid(1);
}

static bool isRoman(const QString &w) {
    static const QRegularExpression re(QStringLiteral("^(?=[ivxlc]+$)c{0,3}(xc|xl|l?x{0,3})(ix|iv|v?i{0,3})$"));
    return re.match(w).hasMatch();
}

static QSet<QString> acronymsOf(const QString &title) {
    static const QRegularExpression reWords(QStringLiteral("[a-z0-9]+"));
    static const QSet<QString> kSmall = {
        QStringLiteral("the"), QStringLiteral("of"), QStringLiteral("a"),
        QStringLiteral("an"), QStringLiteral("and"), QStringLiteral("to"),
        QStringLiteral("in"), QStringLiteral("on")
    };
    QString low = title.toLower();
    low.replace(QLatin1Char('&'), QStringLiteral(" and "));
    QStringList words;
    auto it = reWords.globalMatch(low);
    while (it.hasNext()) words.append(it.next().captured(0));
    if (words.isEmpty()) return {};

    QSet<QString> out;
    for (bool dropSmall : {false, true}) {
        QString acc;
        for (const QString &w : words) {
            if (dropSmall && kSmall.contains(w)) continue;
            bool allDigits = true;
            for (QChar c : w) if (!c.isDigit()) { allDigits = false; break; }
            if (allDigits || isRoman(w)) acc.append(w);
            else acc.append(w[0]);
        }
        if (acc.size() >= 2) out.insert(acc);
    }
    return out;
}

NameResolver::NameResolver(QObject *parent) : QObject(parent) {}
NameResolver::~NameResolver() = default;

QString NameResolver::indexCachePath() {
    return cacheDir() + QStringLiteral("/exe_titles.tsv.gz");
}

std::optional<double> NameResolver::indexAgeDays() {
    struct stat st{};
    if (::stat(indexCachePath().toLocal8Bit().constData(), &st) != 0) return std::nullopt;
    return double(::time(nullptr) - st.st_mtime) / 86400.0;
}

void NameResolver::releaseCache() {
    indexLoaded_ = false;
    std::vector<char>().swap(pool_);
    std::vector<FlatEntry>().swap(entries_);
}

void NameResolver::clearLookupCache() {
    titleCache_.clear();
    knownExes_.clear();
    launchersLoadedAt_ = 0.0;
}

void NameResolver::loadIndex() {
    if (indexLoaded_) return;
    indexLoaded_ = true;
    pool_.clear();
    entries_.clear();

    const QByteArray p = indexCachePath().toLocal8Bit();
    gzFile gz = ::gzopen(p.constData(), "rb");
    if (!gz) return;

    pool_.reserve(1024 * 1024);
    entries_.reserve(28000);

    char line[1024];
    while (::gzgets(gz, line, int(sizeof line)) != nullptr) {
        size_t len = std::strlen(line);
        while (len > 0 && (line[len - 1] == '\n' || line[len - 1] == '\r')) line[--len] = '\0';
        char *tab = std::strchr(line, '\t');
        if (!tab || !tab[1]) continue;
        size_t pathLen = size_t(tab - line);
        const char *titlePtr = tab + 1;
        size_t titleLen = len - pathLen - 1;
        if (pathLen == 0 || pathLen > 65535 || titleLen == 0 || titleLen > 65535) continue;

        const char *slash = static_cast<const char *>(::memrchr(line, '/', pathLen));
        size_t baseRel = slash ? size_t(slash - line + 1) : 0;
        size_t baseLen = pathLen - baseRel;

        FlatEntry e{};
        e.pathOff = uint32_t(pool_.size());
        e.pathLen = uint16_t(pathLen);
        e.baseOff = e.pathOff + uint32_t(baseRel);
        e.baseLen = uint16_t(baseLen);
        pool_.insert(pool_.end(), line, line + pathLen);

        e.titleOff = uint32_t(pool_.size());
        e.titleLen = uint16_t(titleLen);
        pool_.insert(pool_.end(), titlePtr, titlePtr + titleLen);
        entries_.push_back(e);
    }
    ::gzclose(gz);

    const char *basePtr = pool_.data();
    std::sort(entries_.begin(), entries_.end(), [basePtr](const FlatEntry &a, const FlatEntry &b) {
        size_t m = std::min(a.baseLen, b.baseLen);
        int c = std::memcmp(basePtr + a.baseOff, basePtr + b.baseOff, m);
        if (c != 0) return c < 0;
        return a.baseLen < b.baseLen;
    });
    pool_.shrink_to_fit();
    entries_.shrink_to_fit();
}

void NameResolver::loadLaunchers() {
    double now = monoSec();
    if (launchersLoadedAt_ > 0.0 && now - launchersLoadedAt_ < 60.0) return;
    launchersLoadedAt_ = now;
    launchers_.clear();

    const QString home = QDir::homePath();

    // 1. Faugus Launcher
    {
        QFile f(home + QStringLiteral("/.local/share/faugus-launcher/games.json"));
        if (f.open(QIODevice::ReadOnly)) {
            QJsonDocument doc = QJsonDocument::fromJson(f.readAll());
            if (doc.isArray()) {
                for (const QJsonValue &v : doc.array()) {
                    QJsonObject o = v.toObject();
                    QString p = o.value(QStringLiteral("path")).toString();
                    QString t = o.value(QStringLiteral("title")).toString();
                    if (!t.isEmpty() && p.contains(QLatin1Char('/')))
                        launchers_.append({normPath(p), t});
                }
            }
        }
    }

    // 2. Heroic
    const QString hero = home + QStringLiteral("/.config/heroic/");
    static const char *kHeroFiles[] = {
        "sideload_apps/library.json", "store_cache/gog_library.json",
        "store_cache/legendary_library.json", "store_cache/nile_library.json"
    };
    for (const char *hf : kHeroFiles) {
        QFile f(hero + QString::fromLatin1(hf));
        if (!f.open(QIODevice::ReadOnly)) continue;
        QJsonDocument doc = QJsonDocument::fromJson(f.readAll());
        QJsonArray games;
        if (doc.isArray()) games = doc.array();
        else if (doc.isObject()) {
            QJsonObject o = doc.object();
            if (o.value(QStringLiteral("games")).isArray()) games = o.value(QStringLiteral("games")).toArray();
            else if (o.value(QStringLiteral("library")).isArray()) games = o.value(QStringLiteral("library")).toArray();
        }
        for (const QJsonValue &v : games) {
            if (!v.isObject()) continue;
            QJsonObject g = v.toObject();
            QString t = g.value(QStringLiteral("title")).toString();
            QJsonObject inst = g.value(QStringLiteral("install")).toObject();
            QString p = inst.value(QStringLiteral("executable")).toString();
            if (p.isEmpty()) p = inst.value(QStringLiteral("install_path")).toString();
            if (p.isEmpty()) p = g.value(QStringLiteral("folder_name")).toString();
            if (!t.isEmpty() && p.contains(QLatin1Char('/'))) {
                QString np = normPath(p);
                while (np.endsWith(QLatin1Char('/'))) np.chop(1);
                if (!np.endsWith(QStringLiteral(".exe"))) np.append(QLatin1Char('/'));
                launchers_.append({np, t});
            }
        }
    }

    // 3. Lutris pga.db via optional dlopen("libsqlite3.so.0") (zero hard dependency)
    const QString lutrisDb = home + QStringLiteral("/.local/share/lutris/pga.db");
    if (QFileInfo::exists(lutrisDb)) {
        void *lib = ::dlopen("libsqlite3.so.0", RTLD_LAZY | RTLD_LOCAL);
        if (lib) {
            using pfn_open_v2 = int (*)(const char *, void **, int, const char *);
            using pfn_prepare = int (*)(void *, const char *, int, void **, const char **);
            using pfn_step    = int (*)(void *);
            using pfn_text    = const unsigned char *(*)(void *, int);
            using pfn_fin     = int (*)(void *);
            using pfn_close   = int (*)(void *);
            using pfn_busy    = int (*)(void *, int);
            auto fnOpen = reinterpret_cast<pfn_open_v2>(::dlsym(lib, "sqlite3_open_v2"));
            auto fnBusy = reinterpret_cast<pfn_busy>(::dlsym(lib, "sqlite3_busy_timeout"));
            auto fnPrep = reinterpret_cast<pfn_prepare>(::dlsym(lib, "sqlite3_prepare_v2"));
            auto fnStep = reinterpret_cast<pfn_step>(::dlsym(lib, "sqlite3_step"));
            auto fnText = reinterpret_cast<pfn_text>(::dlsym(lib, "sqlite3_column_text"));
            auto fnFin  = reinterpret_cast<pfn_fin>(::dlsym(lib, "sqlite3_finalize"));
            auto fnClose = reinterpret_cast<pfn_close>(::dlsym(lib, "sqlite3_close"));
            if (fnOpen && fnPrep && fnStep && fnText && fnFin && fnClose) {
                void *db = nullptr;
                const QByteArray uri = (QStringLiteral("file:") + lutrisDb + QStringLiteral("?mode=ro")).toUtf8();
                // SQLITE_OPEN_READONLY (1) | SQLITE_OPEN_URI (0x40)
                if (fnOpen(uri.constData(), &db, 1 | 0x40, nullptr) == 0 && db) {
                    if (fnBusy) fnBusy(db, 200);
                    void *stmt = nullptr;
                    if (fnPrep(db, "SELECT name, directory FROM games WHERE directory != ''", -1, &stmt, nullptr) == 0 && stmt) {
                        while (fnStep(stmt) == 100 /* SQLITE_ROW */) {
                            const unsigned char *nm = fnText(stmt, 0);
                            const unsigned char *dr = fnText(stmt, 1);
                            if (nm && dr && *nm && *dr) {
                                QString np = normPath(QString::fromUtf8(reinterpret_cast<const char *>(dr)));
                                while (np.endsWith(QLatin1Char('/'))) np.chop(1);
                                np.append(QLatin1Char('/'));
                                launchers_.append({np, QString::fromUtf8(reinterpret_cast<const char *>(nm))});
                            }
                        }
                        fnFin(stmt);
                    }
                    fnClose(db);
                }
            }
            ::dlclose(lib);
        }
    }
}

bool NameResolver::matchIndex(const QString &low, const QString &base, QString &outTitle) {
    loadIndex();
    if (entries_.empty()) return false;

    const char *pool = pool_.data();
    auto findRange = [&](const QByteArray &key) {
        auto cmpLow = [&](const FlatEntry &e, const QByteArray &k) {
            size_t m = std::min<size_t>(e.baseLen, size_t(k.size()));
            int c = std::memcmp(pool + e.baseOff, k.constData(), m);
            return c != 0 ? c < 0 : e.baseLen < size_t(k.size());
        };
        auto cmpUp = [&](const QByteArray &k, const FlatEntry &e) {
            size_t m = std::min<size_t>(e.baseLen, size_t(k.size()));
            int c = std::memcmp(k.constData(), pool + e.baseOff, m);
            return c != 0 ? c < 0 : size_t(k.size()) < e.baseLen;
        };
        auto first = std::lower_bound(entries_.begin(), entries_.end(), key, cmpLow);
        auto last  = std::upper_bound(first, entries_.end(), key, cmpUp);
        return std::make_pair(first, last);
    };

    const QByteArray lowUtf8 = low.toUtf8();
    const QByteArray baseUtf8 = base.toUtf8();
    auto [first, last] = findRange(baseUtf8);
    bool stripExeSuffix = false;
    if (first == last && !base.contains(QLatin1Char('.')) && base.size() > 3 &&
        !genericExes().contains(base + QStringLiteral(".exe"))) {
        QByteArray alt = baseUtf8 + ".exe";
        auto r = findRange(alt);
        first = r.first;
        last = r.second;
        stripExeSuffix = (first != last);
    }
    if (first == last) return false;

    QString best;
    int bestSlashes = -1;
    QString uniqueTitle;
    bool allSame = true;

    for (auto it = first; it != last; ++it) {
        const char *pp = pool + it->pathOff;
        size_t plen = it->pathLen;
        if (stripExeSuffix && plen > 4) plen -= 4;
        QString title = QString::fromUtf8(pool + it->titleOff, int(it->titleLen));

        if (uniqueTitle.isEmpty()) uniqueTitle = title;
        else if (uniqueTitle != title) allSame = false;

        bool suffixMatch = false;
        if (size_t(lowUtf8.size()) == plen && std::memcmp(lowUtf8.constData(), pp, plen) == 0) {
            suffixMatch = true;
        } else if (size_t(lowUtf8.size()) > plen &&
                   lowUtf8.constData()[size_t(lowUtf8.size()) - plen - 1] == '/' &&
                   std::memcmp(lowUtf8.constData() + size_t(lowUtf8.size()) - plen, pp, plen) == 0) {
            suffixMatch = true;
        }
        if (suffixMatch) {
            int slashes = 0;
            for (size_t i = 0; i < plen; ++i) if (pp[i] == '/') ++slashes;
            if (slashes > bestSlashes) {
                bestSlashes = slashes;
                best = title;
            }
        }
    }

    const bool isGen = genericExes().contains(base);
    if (!best.isEmpty() && (bestSlashes > 0 || !isGen)) {
        outTitle = best;
        return true;
    }
    if (!isGen && allSame && !uniqueTitle.isEmpty()) {
        outTitle = uniqueTitle;
        return true;
    }
    return false;
}

QString NameResolver::title(const QString &exe, const QString &steamTitle, int appid) {
    const QString ck = exe + QLatin1Char('\x1f') + steamTitle + QLatin1Char('\x1f') + QString::number(appid);
    auto it = titleCache_.find(ck);
    if (it != titleCache_.end()) return it.value();
    QString t = !steamTitle.isEmpty() ? steamTitle : lookup(exe);
    titleCache_.insert(ck, t);
    return t;
}

bool NameResolver::known(const QString &exe) {
    title(exe);
    return knownExes_.contains(exe);
}

QString NameResolver::presetTitle(const Preset &pr, const QString &fallback) {
    QString n = pr.name.trimmed();
    static const QRegularExpression reExt(QStringLiteral("\\.(exe|x86_64|x86|sh|bin)$"),
                                          QRegularExpression::CaseInsensitiveOption);
    if (n.isEmpty() || n.compare(pr.key, Qt::CaseInsensitive) == 0 || reExt.match(n).hasMatch()) {
        if (!fallback.isEmpty()) return fallback;
        return title(n.isEmpty() ? pr.key : n);
    }
    return n;
}

QString NameResolver::lookup(const QString &exe) {
    const QString low = normPath(exe);
    int sl = low.lastIndexOf(QLatin1Char('/'));
    const QString base = sl >= 0 ? low.mid(sl + 1) : low;

    // 2. Launchers
    loadLaunchers();
    QString best;
    int bestLen = 0;
    for (const auto &p : launchers_) {
        bool match = (p.first == low) || (p.first.endsWith(QLatin1Char('/')) && low.startsWith(p.first));
        if (match && p.first.size() > bestLen) {
            bestLen = p.first.size();
            best = p.second;
        }
    }
    if (!best.isEmpty()) {
        knownExes_.insert(exe);
        return best;
    }

    // 3. Compact flat-memory Discord index
    QString idxTitle;
    if (matchIndex(low, base, idxTitle)) {
        knownExes_.insert(exe);
        return idxTitle;
    }

    // 4. Acronym/initials matching against installed launchers & Steam titles
    static const QRegularExpression reStrip(
        QStringLiteral("([-_ ]?(win64|win32|x64|x86|64|32|shipping|dx11|dx12|vulkan|vk|gl|steam|epic|"
                       "retail|release|launcher|game|client|demo))+$"),
        QRegularExpression::CaseInsensitiveOption);
    QString stem = stripExtStem(exe);
    QString stripped = stem;
    stripped.remove(reStrip);
    if (!stripped.isEmpty()) stem = stripped;

    bool alnum = (stem.size() >= 2 && stem.size() <= 12);
    for (QChar c : stem) if (!c.isLetterOrNumber()) { alnum = false; break; }
    if (alnum) {
        QSet<QString> pool;
        for (const auto &p : launchers_) pool.insert(p.second);
        if (steam_) {
            steam_->refresh();
            pool.unite(steam_->allTitles());
        }
        QStringList sorted(pool.cbegin(), pool.cend());
        sorted.sort();
        for (const QString &t : sorted) {
            if (acronymsOf(t).contains(stem)) return t;
        }
    }

    // 5. Parent folder / tidied stem
    QString raw = basenameAny(exe);
    static const QRegularExpression reExt(QStringLiteral("\\.(exe|x86_64|x86|bin|sh|appimage)$"),
                                          QRegularExpression::CaseInsensitiveOption);
    raw.remove(reExt);
    QString ft = folderTitle(exe);
    return !ft.isEmpty() ? ft : tidyStem(raw);
}

void NameResolver::updateDatabase() {
    if (updating_) return;
    updating_ = true;
    lastError_.clear();

    if (!nam_) nam_ = new QNetworkAccessManager(this);
    QNetworkRequest req(QUrl(QString::fromLatin1(kDiscordUrl)));
    req.setRawHeader("User-Agent", "pacer");
    req.setTransferTimeout(60000);
    QNetworkReply *reply = nam_->get(req);

    // Streaming top-level JSON object extractor: keeps peak RAM < 3 MB instead of ~100 MB DOM spike!
    struct StreamState {
        std::vector<std::pair<std::string, std::string>> rows;
        QByteArray objBuf;
        int depth = 0;
        bool inStr = false;
        bool esc = false;
    };
    auto state = std::make_shared<StreamState>();
    state->rows.reserve(30000);

    auto processChunk = [state](const QByteArray &chunk) {
        for (char c : chunk) {
            if (state->depth == 0) {
                if (c == '{') {
                    state->depth = 1;
                    state->objBuf.clear();
                    state->objBuf.append(c);
                    state->inStr = false;
                    state->esc = false;
                }
                continue;
            }
            state->objBuf.append(c);
            if (state->inStr) {
                if (state->esc) state->esc = false;
                else if (c == '\\') state->esc = true;
                else if (c == '"') state->inStr = false;
                continue;
            }
            if (c == '"') state->inStr = true;
            else if (c == '{') state->depth++;
            else if (c == '}') {
                state->depth--;
                if (state->depth == 0) {
                    QJsonDocument d = QJsonDocument::fromJson(state->objBuf);
                    state->objBuf.clear();
                    if (!d.isObject()) continue;
                    QJsonObject a = d.object();
                    QString title = a.value(QStringLiteral("name")).toString().simplified();
                    if (title.isEmpty()) continue;
                    const std::string titleStd = title.toUtf8().toStdString();
                    const QJsonArray exes = a.value(QStringLiteral("executables")).toArray();
                    for (const QJsonValue &ev : exes) {
                        QJsonObject e = ev.toObject();
                        if (e.value(QStringLiteral("is_launcher")).toBool()) continue;
                        QString os = e.value(QStringLiteral("os")).toString();
                        if (!os.isEmpty() && os != QLatin1String("win32") && os != QLatin1String("linux")) continue;
                        QString n = e.value(QStringLiteral("name")).toString().trimmed().toLower();
                        n.replace(QLatin1Char('\\'), QLatin1Char('/'));
                        while (n.startsWith(QLatin1Char('>'))) n.remove(0, 1);
                        while (n.startsWith(QLatin1Char('/'))) n.remove(0, 1);
                        while (n.endsWith(QLatin1Char('/'))) n.chop(1);
                        if (!n.isEmpty() && !n.contains(QLatin1Char('\t')))
                            state->rows.emplace_back(n.toUtf8().toStdString(), titleStd);
                    }
                }
            }
        }
    };

    connect(reply, &QNetworkReply::readyRead, this, [reply, processChunk]() {
        processChunk(reply->readAll());
    });

    connect(reply, &QNetworkReply::finished, this, [this, reply, state, processChunk]() {
        reply->deleteLater();
        if (reply->error() != QNetworkReply::NoError) {
            lastError_ = reply->errorString().left(80);
            updating_ = false;
            emit databaseUpdated(false, lastError_);
            return;
        }
        processChunk(reply->readAll());
        if (state->rows.empty()) {
            lastError_ = QStringLiteral("No entries parsed from server");
            updating_ = false;
            emit databaseUpdated(false, lastError_);
            return;
        }

        std::sort(state->rows.begin(), state->rows.end());
        state->rows.erase(std::unique(state->rows.begin(), state->rows.end()), state->rows.end());

        const QString dst = indexCachePath();
        QDir().mkpath(QFileInfo(dst).absolutePath());
        const QString tmp = dst + QStringLiteral(".tmp");
        gzFile gz = ::gzopen(tmp.toLocal8Bit().constData(), "wb9");
        if (!gz) {
            lastError_ = QStringLiteral("Could not write cache file");
            updating_ = false;
            emit databaseUpdated(false, lastError_);
            return;
        }
        bool writeOk = true;
        for (const auto &r : state->rows) {
            if (::gzwrite(gz, r.first.data(), unsigned(r.first.size())) <= 0 ||
                ::gzputc(gz, '\t') < 0 ||
                ::gzwrite(gz, r.second.data(), unsigned(r.second.size())) <= 0 ||
                ::gzputc(gz, '\n') < 0) {
                writeOk = false;
                break;
            }
        }
        bool ok = (::gzclose(gz) == Z_OK) && writeOk;
        if (!ok || ::rename(tmp.toLocal8Bit().constData(), dst.toLocal8Bit().constData()) != 0) {
            QFile::remove(tmp);
            lastError_ = QStringLiteral("Failed saving cache file");
            updating_ = false;
            emit databaseUpdated(false, lastError_);
            return;
        }

        releaseCache();
        clearLookupCache();
        updating_ = false;
        emit databaseUpdated(true, {});
    });
}

} // namespace pacer
