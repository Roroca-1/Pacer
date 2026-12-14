#include "window.h"
#include "preset_page.h"
#include "settings_page.h"
#include "widgets.h"

#include <QAction>
#include <QApplication>
#include <QComboBox>
#include <QDir>
#include <QEvent>
#include <QFileSystemWatcher>
#include <QFrame>
#include <QGuiApplication>
#include <QHBoxLayout>
#include <QLabel>
#include <QListWidget>
#include <QMenu>
#include <QPainter>
#include <QPushButton>
#include <QScreen>
#include <QShortcut>
#include <QTabWidget>
#include <QSplitter>
#include <QStackedWidget>
#include <QSystemTrayIcon>
#include <QTimer>
#include <QVBoxLayout>
#include <QCloseEvent>

#include <algorithm>
#include <cmath>
#include <cstdlib>

namespace pacer {

static const QPair<const char *, const char *> kFilters[3] = {
    {"Games", "games"}, {"Graphics apps", "graphics"}, {"All processes", "all"}
};

MainWindow::MainWindow(QWidget *parent)
    : QMainWindow(parent),
      settingsData_(loadSettings()),
      resolver_(this),
      scanner_(&resolver_) {
    resolver_.setSteamLibrary(&scanner_.steam());

    setWindowTitle(QStringLiteral("Pacer"));
    setWindowIcon(appIcon());
    resize(1020, 680);
    setMinimumSize(900, 560);

    auto *root = new QWidget();
    root->setObjectName(QStringLiteral("root"));
    setCentralWidget(root);

    auto *h = new QHBoxLayout(root);
    h->setContentsMargins(0, 0, 0, 0);
    h->setSpacing(0);

    splitter_ = new QSplitter(Qt::Horizontal);
    splitter_->setObjectName(QStringLiteral("mainSplitter"));
    splitter_->setChildrenCollapsible(false);
    splitter_->setOpaqueResize(true);
    splitter_->setHandleWidth(5);
    h->addWidget(splitter_);

    // Sidebar
    constexpr int kSideMin = 196;
    constexpr int kSideMax = 440;
    constexpr int kSideDefault = 220;
    constexpr int kStackMin = 450;

    auto *side = new QFrame();
    side->setObjectName(QStringLiteral("sidebar"));
    side->setMinimumWidth(kSideMin);
    side->setMaximumWidth(kSideMax);
    auto *sl = new QVBoxLayout(side);
    sl->setContentsMargins(10, 14, 10, 12);
    sl->setSpacing(8);

    auto *brand = new QHBoxLayout();
    auto *ic = new QLabel();
    ic->setPixmap(appIcon().pixmap(20, 20));
    brand->addWidget(ic);
    brand->addWidget(makeLabel("PACER", "brand"));
    brand->addStretch(1);
    auto *addBtn = new TactileButton("+");
    addBtn->setObjectName("icon");
    addBtn->setAccessibleName("Add program");
    addBtn->setToolTip("Add program");
    connect(addBtn, &QPushButton::clicked, this, &MainWindow::addProgram);
    brand->addWidget(addBtn);
    brand->setContentsMargins(4, 0, 0, 8);
    sl->addLayout(brand);

    auto *rhdr = new QHBoxLayout();
    rhdr->addWidget(makeLabel(QStringLiteral("LIVE"), QStringLiteral("section")));
    rhdr->addStretch(1);
    rhdr->setSpacing(3);
    filter_ = new DeckCombo();
    filter_->setObjectName("filter");
    for (const auto &f : kFilters)
        filter_->addItem(QString::fromUtf8(f.first), QString::fromLatin1(f.second));
    int fidx = filter_->findData(settingsData_.value(QStringLiteral("list_filter"), QStringLiteral("games")));
    filter_->setCurrentIndex(fidx >= 0 ? fidx : 0);
    filter_->setToolTip(QStringLiteral("Games: detected games, programs with a preset and pinned programs.\n"
                                       "Right-click a program to pin or hide it."));
    connect(filter_, QOverload<int>::of(&QComboBox::currentIndexChanged), this, [this](int) {
        settingsData_.insert(QStringLiteral("list_filter"), filter_->currentData().toString());
        saveSettings(settingsData_);
        refresh(true, true);
    });
    rhdr->addWidget(filter_);
    sl->addLayout(rhdr);

    runList_ = new QListWidget();
    runList_->setItemDelegate(new RowDelegate(runList_));
    runList_->setContextMenuPolicy(Qt::CustomContextMenu);
    connect(runList_, &QListWidget::customContextMenuRequested, this, &MainWindow::showRunMenu);
    sl->addWidget(runList_, 3);

    auto *phdr = new QHBoxLayout();
    phdr->addWidget(makeLabel(QStringLiteral("PRESETS"), QStringLiteral("section")));
    phdr->addStretch(1);
    sl->addLayout(phdr);

    presetList_ = new QListWidget();
    presetList_->setItemDelegate(new RowDelegate(presetList_));
    sl->addWidget(presetList_, 2);

    for (auto *list : {runList_, presetList_}) {
        list->setMouseTracking(true);
        list->setHorizontalScrollBarPolicy(Qt::ScrollBarAlwaysOff);
    }
    navSettings_ = new TactileButton("Settings");
    auto *navLayout = new QHBoxLayout(navSettings_);
    navLayout->setContentsMargins(0, 0, 9, 0);
    navLayout->addStretch();
    auto *shortcut = makeLabel("Ctrl+,", "muted");
    shortcut->setAttribute(Qt::WA_TransparentForMouseEvents);
    navLayout->addWidget(shortcut);
    new QShortcut(QKeySequence(Qt::CTRL | Qt::Key_Comma), this, [this] { openSettings(); });
    navSettings_->setObjectName(QStringLiteral("nav"));
    navSettings_->setCheckable(true);
    connect(navSettings_, &QPushButton::clicked, this, &MainWindow::openSettings);
    sl->addWidget(navSettings_);
    auto *version = new TactileButton(QStringLiteral("v" PACER_VERSION));
    version->setObjectName("version");
    version->setToolTip("Pacer Updates");
    auto versionFont = version->font();
    applyTabularNums(versionFont);
    version->setFont(versionFont);
    auto *footer = new QHBoxLayout(version);
    footer->setContentsMargins(0, 0, 10, 0);
    footer->addStretch();
    auto *badge = makeLabel("Check", "versionStatus");
    badge->setAttribute(Qt::WA_TransparentForMouseEvents);
    footer->addWidget(badge);
    sl->addWidget(version);
    connect(&updater_, &Updater::stateChanged, this, [this, version, badge] {
        using State = Updater::State;
        State state = updater_.state();
        bool highlight = state == State::Available || state == State::RestartRequired;
        switch (state) {
        case State::UpToDate: badge->setText("● Current"); break;
        case State::Checking: badge->setText("Checking…"); break;
        case State::Available: badge->setText("Update ●"); break;
        case State::Downloading:
        case State::Installing: badge->setText("Updating…"); break;
        case State::RestartRequired: badge->setText("Restart ↻"); break;
        default: badge->setText("Check");
        }
        version->setAccessibleName(version->text() + " · " + badge->text());
        version->setProperty("update", highlight);
        for (QWidget *w : {static_cast<QWidget *>(version), static_cast<QWidget *>(badge)}) {
            w->style()->unpolish(w);
            w->style()->polish(w);
            w->update();
        }
    });
    connect(&updater_, &Updater::checkStarted, this, [this](qint64 when) {
        settingsData_["update_last_check"] = QString::number(when);
        saveSettings(settingsData_);
    });
    splitter_->addWidget(side);

    // Stacked pages
    stack_ = new QStackedWidget();
    stack_->setMinimumWidth(kStackMin);
    welcome_ = new QWidget();
    auto *wl = new QVBoxLayout(welcome_);
    wl->addStretch(1);
    wl->setSpacing(14);
    auto *mark = new QLabel;
    mark->setPixmap(makePacerIcon().pixmap(64, 64));
    wl->addWidget(mark, 0, Qt::AlignCenter);
    wl->addWidget(makeLabel("Select a game", "title"), 0, Qt::AlignCenter);
    auto *help = makeLabel("Pick a running game or add a program to set its frame cap. "
                           "Pacer applies your preset every time the game starts.", "formlabel", true);
    help->setAlignment(Qt::AlignCenter);
    help->setMaximumWidth(360);
    wl->addWidget(help, 0, Qt::AlignCenter);
    auto *add = new TactileButton("+  Add program");
    add->setObjectName("primary");
    connect(add, &QPushButton::clicked, this, &MainWindow::addProgram);
    wl->addWidget(add, 0, Qt::AlignCenter);
    wl->addStretch(1);

    page_ = new PresetPage(this);
    settings_ = new SettingsPage(this);
    stack_->addWidget(welcome_);
    stack_->addWidget(page_);
    stack_->addWidget(settings_);
    splitter_->addWidget(stack_);
    splitter_->setStretchFactor(0, 0);
    splitter_->setStretchFactor(1, 1);

    bool okSide = false;
    int sideW = settingsData_.value(QStringLiteral("gui_sidebar_width"), QString::number(kSideDefault)).toInt(&okSide);
    sideW = okSide ? std::clamp(sideW, kSideMin, kSideMax) : kSideDefault;
    splitter_->setSizes({sideW, std::max(kStackMin, width() - sideW - splitter_->handleWidth())});

    splitSave_ = new QTimer(this);
    splitSave_->setSingleShot(true);
    splitSave_->setInterval(300);
    connect(splitSave_, &QTimer::timeout, this, &MainWindow::saveSidebarWidth);
    connect(splitter_, &QSplitter::splitterMoved, this, [this](int, int) { splitSave_->start(); });

    connect(runList_, &QListWidget::itemClicked, this, [this](QListWidgetItem *it) { selectItem(it, presetList_); });
    connect(presetList_, &QListWidget::itemClicked, this, [this](QListWidgetItem *it) { selectItem(it, runList_); });
    connect(page_, &PresetPage::changed, this, [this]() { presetsDirty_ = true; refresh(true, false); });

    connect(&resolver_, &NameResolver::databaseUpdated, this, [this](bool ok, const QString &) {
        if (ok) {
            scanner_.clearCache();
            if (isActive()) refresh(true, true);
        }
        settings_->refreshNamesInfo();
    });

    // Lean timers: 2s /proc scan only while visible; fast timer ONLY when viewing a live running game!
    slow_ = new QTimer(this);
    slow_->setInterval(2000);
    connect(slow_, &QTimer::timeout, this, [this] {
        refresh(false, true);
        if (isActive()) updater_.checkIfDue(parseBool(settingsData_.value("update_auto", "1"), true),
                                            settingsData_.value("update_last_check").toLongLong());
    });

    fast_ = new QTimer(this);
    connect(fast_, &QTimer::timeout, this, [this]() { tick(true); });

    graphRateHz_ = settingsData_.value(QStringLiteral("graph_rate"), QStringLiteral("20")).toInt();

    updatePopover_ = new UpdatePopover(this, version);
    toast_ = new ToastBanner(this);
    setupWatcher();
    settingsChanged();
    setupTray();

    if (parseBool(settingsData_.value(QStringLiteral("names_auto"), QStringLiteral("1")), true) &&
        !std::getenv("PACER_NO_DOWNLOAD")) {
        auto age = NameResolver::indexAgeDays();
        if (!age.has_value() || *age > 30.0) {
            // Piggyback on the first visible scan rather than waking a tray-only instance.
            connect(slow_, &QTimer::timeout, this, [this] {
                if (parseBool(settingsData_.value("names_auto"), true)) updateNames();
            }, Qt::SingleShotConnection);
        }
    }
}

MainWindow::~MainWindow() = default;

void MainWindow::showToast(const QString &text, const QString &actionLabel,
                           std::function<void()> onAction, int timeoutMs) {
    toast_->present(text, actionLabel, std::move(onAction), timeoutMs);
}

void MainWindow::resizeEvent(QResizeEvent *ev) {
    QMainWindow::resizeEvent(ev);
    if (toast_) toast_->reposition();
    if (updatePopover_) updatePopover_->reposition();
}

void MainWindow::setupWatcher() {
    watcher_ = new QFileSystemWatcher(this);
    QDir().mkpath(presetsDir());
    QDir().mkpath(runDir());
    watcher_->addPath(presetsDir());
    watcher_->addPath(runDir());
    connect(watcher_, &QFileSystemWatcher::directoryChanged, this, [this](const QString &dir) {
        if (dir == presetsDir()) presetsDirty_ = true;
        if (isActive()) {
            if (stack_->currentWidget() == page_) page_->pollExternal();
            refresh(false, false);
        }
    });
}

void MainWindow::setupTray() {
    if (!QSystemTrayIcon::isSystemTrayAvailable()) return;
    tray_ = new QSystemTrayIcon(appIcon(), this);
    auto *m = new QMenu(this);
    m->addAction(QStringLiteral("Show"), this, &MainWindow::showWindow);
    m->addAction(QStringLiteral("Quit"), this, &MainWindow::quitApp);
    tray_->setContextMenu(m);
    connect(tray_, &QSystemTrayIcon::activated, this, [this](QSystemTrayIcon::ActivationReason r) {
        if (r == QSystemTrayIcon::Trigger) showWindow();
    });
    tray_->setToolTip(QStringLiteral("Pacer"));
    tray_->show();
}

bool MainWindow::isActive() const {
    return isVisible() && !isMinimized();
}

void MainWindow::syncTimers() {
    if (!isActive()) {
        // 0 wakeups/sec when hidden to tray or minimized!
        slow_->stop();
        fast_->stop();
        return;
    }
    int scanInterval = isActiveWindow() ? 2000 : 5000;
    if (slow_->interval() != scanInterval) slow_->setInterval(scanInterval);
    if (!slow_->isActive()) slow_->start();

    bool needFast = (graphRateHz_ > 0) &&
                    (stack_->currentWidget() == page_) &&
                    !current_.isEmpty() &&
                    (liveFor(current_) != nullptr);
    if (needFast) {
        int iv = std::max(isActiveWindow() ? 16 : 100, 1000 / graphRateHz_);
        if (fast_->interval() != iv) fast_->setInterval(iv);
        if (!fast_->isActive()) fast_->start();
    } else {
        fast_->stop();
    }
}

void MainWindow::showEvent(QShowEvent *ev) {
    QMainWindow::showEvent(ev);
    refresh(true, true);
    syncTimers();
}

void MainWindow::hideEvent(QHideEvent *ev) {
    updatePopover_->hide();
    QMainWindow::hideEvent(ev);
    page_->flushSave();
    if (splitSave_ && splitSave_->isActive()) {
        splitSave_->stop();
        saveSidebarWidth();
    }
    syncTimers();
    resolver_.releaseCache(); // drop Discord index RAM while hidden in tray
}

void MainWindow::changeEvent(QEvent *ev) {
    if (ev->type() == QEvent::ActivationChange || ev->type() == QEvent::WindowActivate ||
        ev->type() == QEvent::WindowDeactivate) syncTimers();
    if (ev->type() == QEvent::WindowStateChange) {
        syncTimers();
        if (isActive()) refresh(true, true);
    }
    QMainWindow::changeEvent(ev);
}

void MainWindow::moveEvent(QMoveEvent *ev) {
    QMainWindow::moveEvent(ev);
    if (settingsData_.value(QStringLiteral("refresh_hz"), QStringLiteral("auto")) == QLatin1String("auto")) {
        double hz = refreshHz();
        if (std::fabs(hz - page_->currentHz()) > 0.01) settingsChanged();
    }
}

void MainWindow::closeEvent(QCloseEvent *ev) {
    if (tray_ && parseBool(settingsData_.value(QStringLiteral("gui_close_to_tray"), QStringLiteral("0")), false)) {
        ev->ignore();
        hide();
    } else {
        quitApp();
    }
}

void MainWindow::showWindow() {
    showNormal();
    raise();
    activateWindow();
    refresh(true, true);
    syncTimers();
}

void MainWindow::restartUpdatedApp() {
    page_->flushSave();
    saveSidebarWidth();
    updater_.restartApp(!isActive() && hasTray());
}

void MainWindow::quitApp() {
    if (splitSave_ && splitSave_->isActive()) {
        splitSave_->stop();
        saveSidebarWidth();
    }
    page_->flushSave();
    QApplication::quit();
}

void MainWindow::saveSidebarWidth() {
    if (!splitter_) return;
    const QList<int> sz = splitter_->sizes();
    if (sz.isEmpty() || sz[0] <= 0) return;
    const QString val = QString::number(sz[0]);
    if (settingsData_.value(QStringLiteral("gui_sidebar_width")) != val) {
        settingsData_.insert(QStringLiteral("gui_sidebar_width"), val);
        saveSettings(settingsData_);
    }
}

void MainWindow::updateNames() {
    resolver_.updateDatabase();
    settings_->refreshNamesInfo();
}

double MainWindow::refreshHz() const {
    QString v = settingsData_.value(QStringLiteral("refresh_hz"), QStringLiteral("auto"));
    if (!v.isEmpty() && v != QLatin1String("auto")) {
        bool ok = false;
        double f = v.toDouble(&ok);
        if (ok && f >= 20.0 && f <= 2000.0) return f;
    }
    QScreen *scr = screen() ? screen() : QGuiApplication::primaryScreen();
    return (scr && scr->refreshRate() > 1.0) ? scr->refreshRate() : 60.0;
}

QVector<double> MainWindow::hotkeyValues() const {
    return computeHotkeyValues(settingsData_, refreshHz());
}

void MainWindow::settingsChanged() {
    QVector<double> vals = hotkeyValues();
    QStringList parts;
    parts.reserve(vals.size());
    for (double v : vals) parts.append(QString::number(v, 'g'));
    QString joined = parts.join(QStringLiteral(", "));
    settingsData_.insert(QStringLiteral("hotkey_values"), joined);
    double hz = refreshHz();
    settingsData_.insert(QStringLiteral("display_hz"), QString::number(hz, 'f', 3));
    saveSettings(settingsData_);
    page_->updateRefresh(hz);
    if (page_->preset().has_value()) page_->refreshBgWidgets();
}

void MainWindow::setGraphRate(int rate, bool save) {
    graphRateHz_ = rate;
    if (save) {
        settingsData_.insert(QStringLiteral("graph_rate"), QString::number(rate));
        saveSettings(settingsData_);
    }
    hasTickHb_ = false;
    if (rate > 0 && isActive()) tick(true);
    syncTimers();
}

const LiveStatus *MainWindow::liveFor(const QString &key) const {
    const LiveStatus *best = nullptr;
    for (const LiveStatus &s : live_) {
        if (s.key == key && (!best || s.lastPresentNs > best->lastPresentNs)) best = &s;
    }
    return best;
}

QSet<QString> MainWindow::keyset(const QString &name) const {
    QSet<QString> out;
    for (const QString &k : settingsData_.value(name).split(QLatin1Char(','), Qt::SkipEmptyParts)) {
        QString t = k.trimmed();
        if (!t.isEmpty()) out.insert(t);
    }
    return out;
}

void MainWindow::setKeyset(const QString &name, const QSet<QString> &keys) {
    QStringList sorted(keys.cbegin(), keys.cend());
    sorted.sort();
    settingsData_.insert(name, sorted.join(QLatin1Char(',')));
    saveSettings(settingsData_);
}

void MainWindow::refresh(bool force, bool scanProcs) {
    if (!isActive() && !force) return;

    live_ = registry_.poll();

    if (force || presetsDirty_) {
        presetsDirty_ = false;
        QVector<Preset> presetVec = listPresets();
        presets_.clear();
        presets_.reserve(presetVec.size());
        for (const Preset &p : presetVec) presets_.insert(p.key, p);
    }
    const auto &presets = presets_;

    QSet<QString> pinned = keyset(QStringLiteral("pinned"));
    for (auto it = presets.cbegin(); it != presets.cend(); ++it) pinned.insert(it.key());
    QSet<QString> hidden = keyset(QStringLiteral("hidden"));
    QString mode = filter_->currentData().toString();

    if (scanProcs) {
        procs_ = scanner_.scan(mode, pinned, hidden);
    }

    QHash<QString, const ProcInfo *> byKey;
    for (const ProcInfo &p : procs_) {
        auto it = byKey.find(p.key);
        if (it == byKey.end() || p.rssMb > it.value()->rssMb) byKey.insert(p.key, &p);
    }

    auto shouldShow = [&](const QString &key, const ProcInfo *info, const LiveStatus *lv) -> bool {
        if (mode == QLatin1String("all")) return true;
        if (hidden.contains(key)) return false;
        if (pinned.contains(key)) return true;
        if (mode == QLatin1String("graphics"))
            return lv != nullptr || (info && !info->gfx.isEmpty() && !isNotGameKey(key));
        return info && info->game && (!info->gfx.isEmpty() || lv != nullptr);
    };

    QVector<RowEntry> runRows;
    QSet<QString> seen;

    QVector<const LiveStatus *> sortedLive;
    sortedLive.reserve(live_.size());
    for (const LiveStatus &s : live_) sortedLive.append(&s);
    std::sort(sortedLive.begin(), sortedLive.end(),
              [](const LiveStatus *a, const LiveStatus *b) { return a->lastPresentNs > b->lastPresentNs; });

    for (const LiveStatus *s : sortedLive) {
        if (seen.contains(s->key)) continue;
        const ProcInfo *info = byKey.value(s->key, nullptr);
        if (!shouldShow(s->key, info, s)) continue;
        seen.insert(s->key);
        auto pit = presets.find(s->key);
        QString nm = (pit != presets.end())
                         ? resolver_.presetTitle(pit.value(), info ? info->name : QString())
                         : (info ? info->name : resolver_.title(!s->exe.isEmpty() ? s->exe : s->key));
        QString det, col;
        if (s->background()) {
            det = QStringLiteral("BG");
            col = QStringLiteral("#ffc861");
        } else if (s->enabled) {
            det = fmtFps(s->fpsTarget);
            col = QString::fromLatin1(kAccent);
        } else {
            det = QStringLiteral("OFF");
            col = QStringLiteral("#5aa9ff");
        }
        runRows.append({s->key, nm, det, col, s->exe});
    }

    QVector<const ProcInfo *> sortedProcs;
    sortedProcs.reserve(byKey.size());
    for (auto it = byKey.cbegin(); it != byKey.cend(); ++it) sortedProcs.append(it.value());
    std::sort(sortedProcs.begin(), sortedProcs.end(), [](const ProcInfo *a, const ProcInfo *b) {
        if (a->game != b->game) return a->game > b->game;
        return a->name.compare(b->name, Qt::CaseInsensitive) < 0;
    });
    for (const ProcInfo *p : sortedProcs) {
        if (seen.contains(p->key) || !shouldShow(p->key, p, nullptr)) continue;
        seen.insert(p->key);
        auto pit = presets.find(p->key);
        QString det = QStringLiteral("—");
        QString nm = (pit != presets.end()) ? resolver_.presetTitle(pit.value(), p->name) : p->name;
        runRows.append({p->key, nm, det, QStringLiteral("#4a505b"), p->exe});
    }

    QVector<const Preset *> sortedPresets;
    sortedPresets.reserve(presets.size());
    for (auto it = presets.cbegin(); it != presets.cend(); ++it) sortedPresets.append(&it.value());
    std::sort(sortedPresets.begin(), sortedPresets.end(), [](const Preset *a, const Preset *b) {
        return a->name.compare(b->name, Qt::CaseInsensitive) < 0;
    });

    QVector<RowEntry> presetRows;
    presetRows.reserve(sortedPresets.size());
    for (const Preset *pr : sortedPresets) {
        if (seen.contains(pr->key)) continue;
        QString col = QStringLiteral("#454d58");
        QString det = pr->enabled ? fmtFps(pr->fps) : QStringLiteral("OFF");
        const ProcInfo *pi = byKey.value(pr->key, nullptr);
        presetRows.append({pr->key, resolver_.presetTitle(*pr, pi ? pi->name : QString()), det, col, {}});
    }

    if (force || runRows != lastRunRows_) {
        lastRunRows_ = runRows;
        fillList(runList_, runRows, QStringLiteral("no games running"));
    }
    if (force || presetRows != lastPresetRows_) {
        lastPresetRows_ = presetRows;
        fillList(presetList_, presetRows, QStringLiteral("no presets yet"));
    }

    if (stack_->currentWidget() == page_) {
        page_->pollExternal();
        if (!fast_->isActive() || !liveFor(current_)) tick(graphRateHz_ > 0);
    }
    syncTimers();
}

void MainWindow::fillList(QListWidget *lw, const QVector<RowEntry> &rows, const QString &emptyText) {
    lw->blockSignals(true);
    QString sel = current_;
    lw->clear();
    for (const RowEntry &r : rows) {
        auto *it = new QListWidgetItem(r.name);
        it->setData(kRoleKey, r.key);
        it->setData(kRoleExe, r.exe);
        it->setData(kRoleName, r.name);
        it->setData(kRoleDetail, r.detail);
        it->setData(kRoleColor, r.color);
        QString tip = r.name + QLatin1Char('\n') + r.key;
        if (!r.exe.isEmpty()) tip += QLatin1Char('\n') + r.exe;
        it->setToolTip(tip);
        lw->addItem(it);
        if (!sel.isEmpty() && r.key == sel) {
            it->setSelected(true);
            lw->setCurrentItem(it);
        }
    }
    if (lw->count() == 0) {
        auto *it = new QListWidgetItem(emptyText);
        it->setFlags(Qt::NoItemFlags);
        lw->addItem(it);
    }
    lw->blockSignals(false);
}

void MainWindow::showRunMenu(const QPoint &pos) {
    QListWidgetItem *it = runList_->itemAt(pos);
    if (!it || it->data(kRoleKey).toString().isEmpty()) return;
    QString key = it->data(kRoleKey).toString();
    QSet<QString> pinned = keyset(QStringLiteral("pinned"));
    QSet<QString> hidden = keyset(QStringLiteral("hidden"));

    QMenu m(this);
    QAction *aPin  = m.addAction(pinned.contains(key) ? QStringLiteral("Unpin from list")
                                                      : QStringLiteral("Always show in list"));
    QAction *aHide = m.addAction(hidden.contains(key) ? QStringLiteral("Show again")
                                                      : QStringLiteral("Hide from list"));
    QAction *chosen = m.exec(runList_->viewport()->mapToGlobal(pos));
    if (chosen == aPin) {
        if (pinned.contains(key)) pinned.remove(key); else pinned.insert(key);
        setKeyset(QStringLiteral("pinned"), pinned);
    } else if (chosen == aHide) {
        if (hidden.contains(key)) hidden.remove(key); else hidden.insert(key);
        setKeyset(QStringLiteral("hidden"), hidden);
    } else {
        return;
    }
    refresh(true, false);
}

void MainWindow::selectItem(QListWidgetItem *it, QListWidget *other) {
    QString key = it->data(kRoleKey).toString();
    if (key.isEmpty()) return;
    other->clearSelection();
    QString exe = it->data(kRoleExe).toString();
    QString name = it->data(kRoleName).toString();
    current_ = key;
    hasTickHb_ = false;
    lastTickHb_ = 0;
    navSettings_->setChecked(false);
    page_->showKey(key, name, exe);
    stack_->setCurrentWidget(page_);
    tick(true);
    syncTimers();
}

void MainWindow::selectKey(const QString &key) {
    for (QListWidget *lw : {runList_, presetList_}) {
        for (int i = 0; i < lw->count(); ++i) {
            if (lw->item(i)->data(kRoleKey).toString() == key) {
                lw->setCurrentItem(lw->item(i));
                lw->item(i)->setSelected(true);
                selectItem(lw->item(i), lw == runList_ ? presetList_ : runList_);
                return;
            }
        }
    }
}

void MainWindow::openSettings() {
    navSettings_->setChecked(true);
    runList_->clearSelection();
    presetList_->clearSelection();
    current_.clear();
    settings_->refreshInstall();
    stack_->setCurrentWidget(settings_);
    syncTimers();
}

void MainWindow::addProgram() {
    PickProcessDialog dlg(this, scanner_.scan(QStringLiteral("all")), &resolver_);
    if (dlg.exec() != QDialog::Accepted || dlg.resultKey().isEmpty()) return;
    QString key = dlg.resultKey();
    QString name = dlg.resultName();
    if (!Preset::load(key).has_value()) {
        Preset pr;
        pr.key = key;
        pr.name = name;
        pr.fps = settingsData_.value(QStringLiteral("default_fps"), QStringLiteral("60")).toDouble();
        pr.mode = settingsData_.value(QStringLiteral("default_mode"), QStringLiteral("smooth"));
        pr.save();
        presetsDirty_ = true;
    }
    QSet<QString> hidden = keyset(QStringLiteral("hidden"));
    hidden.remove(key);
    setKeyset(QStringLiteral("hidden"), hidden);
    navSettings_->setChecked(false);
    refresh(true, false);
    selectKey(key);
}

void MainWindow::tick(bool drawGraph) {
    if (stack_->currentWidget() != page_ || current_.isEmpty() || !isActive()) return;
    const LiveStatus *base = liveFor(current_);
    if (!base) {
        hasTickHb_ = false;
        page_->updateLive(nullptr, drawGraph);
        return;
    }
    LiveStatus fresh;
    if (registry_.readByPath(base->path, fresh, &lastTickHb_, &hasTickHb_)) {
        page_->updateLive(&fresh, drawGraph);
    } else if (!hasTickHb_) {
        lastTickHb_ = base->heartbeat;
        hasTickHb_ = true;
        page_->updateLive(base, drawGraph);
    }
}

} // namespace pacer
