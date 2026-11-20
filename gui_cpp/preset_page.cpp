#include "preset_page.h"
#include "graph.h"
#include "names.h"
#include "widgets.h"
#include "window.h"

#include <QButtonGroup>
#include <QCheckBox>
#include <QComboBox>
#include <QDoubleSpinBox>
#include <QFrame>
#include <QGridLayout>
#include <QHBoxLayout>
#include <QLabel>
#include <QMessageBox>
#include <QPushButton>
#include <QScrollArea>
#include <QSlider>
#include <QTimer>
#include <QVBoxLayout>

#include <algorithm>
#include <array>
#include <cmath>

namespace pacer {

struct ModeDesc { const char *key; const char *label; const char *desc; };
static const ModeDesc kModeDescs[3] = {
    {"smooth", "Smooth",
     "Releases every frame on a fixed time grid and starts the next one at a constant phase "
     "→ flat frametimes and even animation. Best for single-player, controllers, VRR / V-Sync."},
    {"latency", "Low latency",
     "Waits right after present, so the game samples input as late as possible. "
     "Lowest input lag; for competitive games."},
    {"balanced", "Balanced",
     "Learns the frame's CPU time, sleeps spinlessly after present and wakes just in time "
     "for the grid. Near-Smooth pacing with low latency and low CPU usage."},
};

struct PresentDesc { const char *title; const char *tip; };
static const PresentDesc kPresentDescs[5] = {
    {"Keep game setting",
     "Leave the game's own V-Sync choice alone.\nUse this unless you know you want something else."},
    {"FIFO (V-Sync)",
     "Classic V-Sync: frames wait for the display's refresh, no tearing.\n"
     "Smoothest with the Smooth method and a limit at or below the refresh rate; with VRR "
     "(FreeSync/G-Sync) cap a few fps below refresh for tear-free, low-lag play.\n"
     "Adds latency if the game runs faster than the refresh rate."},
    {"Mailbox",
     "Fast V-Sync / triple buffering: the newest finished frame is shown at each refresh, older "
     "ones are dropped. No tearing and less lag than FIFO, but uneven frame pacing when the "
     "frame rate is not a multiple of the refresh rate.\nGood for high fps on a fixed-refresh display."},
    {"Immediate (tearing)",
     "No V-Sync: frames are shown the moment they are ready.\nLowest possible latency, "
     "with visible tearing. Best for competitive games together with the Low latency method."},
    {"FIFO relaxed",
     "Adaptive V-Sync: synced when the game keeps up with the refresh rate, tears instead of "
     "stuttering when a frame is late.\nA compromise for games that hover around the refresh rate."},
};

static const QPair<const char *, int> kGraphRates[6] = {
    {"Off", 0}, {"5 Hz", 5}, {"10 Hz", 10}, {"20 Hz", 20}, {"30 Hz", 30}, {"60 Hz", 60}
};

static const ModeDesc &modeDescFor(const QString &m) {
    for (const auto &d : kModeDescs)
        if (m == QLatin1String(d.key)) return d;
    return kModeDescs[0];
}

PresetPage::PresetPage(MainWindow *win, QWidget *parent) : QWidget(parent), win_(win) {
    saveTimer_ = new QTimer(this);
    saveTimer_->setSingleShot(true);
    saveTimer_->setInterval(150);
    connect(saveTimer_, &QTimer::timeout, this, &PresetPage::saveNow);

    auto *outer = new QVBoxLayout(this);
    outer->setContentsMargins(0, 0, 0, 0);
    auto *scroll = new QScrollArea();
    scroll->setWidgetResizable(true);
    scroll->setHorizontalScrollBarPolicy(Qt::ScrollBarAlwaysOff);
    outer->addWidget(scroll);

    auto *body = new QWidget();
    body->setObjectName(QStringLiteral("root"));
    scroll->setWidget(body);

    auto *lay = new QVBoxLayout(body);
    lay->setContentsMargins(16, 12, 16, 12);
    lay->setSpacing(10);

    // Header
    auto *hdr = new QHBoxLayout();
    hdr->setSpacing(8);
    title_ = makeLabel({}, QStringLiteral("title"));
    hdr->addWidget(title_);
    chip_ = makeLabel({}, QStringLiteral("chip"));
    hdr->addWidget(chip_, 0, Qt::AlignVCenter);
    hdr->addStretch(1);
    deleteBtn_ = new QPushButton(QStringLiteral("Delete preset"));
    deleteBtn_->setObjectName(QStringLiteral("danger"));
    connect(deleteBtn_, &QPushButton::clicked, this, &PresetPage::deletePreset);
    hdr->addWidget(deleteBtn_);
    lay->addLayout(hdr);

    subtitle_ = makeLabel({}, QStringLiteral("muted"));
    subtitle_->setTextInteractionFlags(Qt::TextSelectableByMouse);
    lay->addWidget(subtitle_);

    // Create card
    auto [cc, cl] = makeCard();
    createCard_ = cc;
    auto *crow = new QHBoxLayout();
    crow->addWidget(makeLabel(
        QStringLiteral("No preset for this program. A preset is stored per executable and applied "
                       "automatically every time it starts."),
        QStringLiteral("muted"), true), 1);
    auto *createBtn = new QPushButton(QStringLiteral("Create preset"));
    createBtn->setObjectName(QStringLiteral("primary"));
    connect(createBtn, &QPushButton::clicked, this, &PresetPage::createPreset);
    crow->addWidget(createBtn);
    cl->addLayout(crow);
    lay->addWidget(createCard_);

    // Settings form card
    auto [fc, fl] = makeCard();
    formCard_ = fc;
    auto *grid = new QGridLayout();
    grid->setHorizontalSpacing(12);
    grid->setVerticalSpacing(8);
    grid->setColumnStretch(1, 1);

    int r = 0;
    grid->addWidget(makeLabel(QStringLiteral("Limit"), QStringLiteral("formlabel")), r, 0);
    auto *lrow = new QHBoxLayout();
    lrow->setSpacing(8);
    enabled_ = new QCheckBox(QStringLiteral("Enabled"));
    lrow->addWidget(enabled_);
    fps_ = new QDoubleSpinBox();
    fps_->setObjectName(QStringLiteral("fps"));
    fps_->setRange(FPS_MIN, FPS_MAX);
    fps_->setDecimals(2);
    fps_->setSuffix(QStringLiteral(" fps"));
    // Buttons are hidden via QSS (Qt 6.12 NoButtons + QSS shrinks edit field to 1px)
    fps_->setKeyboardTracking(false);
    fps_->setToolTip(QStringLiteral("1 – 20000 fps. Values above 1000 are supported."));
    lrow->addWidget(fps_);
    slider_ = new QSlider(Qt::Horizontal);
    slider_->setRange(10, 1000);
    lrow->addWidget(slider_, 1);
    frametimeLbl_ = makeLabel({}, QStringLiteral("muted"));
    frametimeLbl_->setMinimumWidth(70);
    lrow->addWidget(frametimeLbl_);
    grid->addLayout(lrow, r++, 1);

    quickLbl_ = makeLabel(QStringLiteral("Quick"), QStringLiteral("formlabel"));
    quickLbl_->setContentsMargins(0, 4, 0, 0);
    quickLbl_->setToolTip(QStringLiteral("FPS values that divide evenly into the display refresh rate (Settings → Display)"));
    grid->addWidget(quickLbl_, r, 0, Qt::AlignTop);
    quickRow_ = new FlowLayout(nullptr, 4, 4);
    vrrBtn_ = new QPushButton(QStringLiteral("VRR"));
    vrrBtn_->setObjectName(QStringLiteral("quick"));
    connect(vrrBtn_, &QPushButton::clicked, this, [this]() {
        fps_->setValue(vrrBtn_->property("fps").toDouble());
    });
    quickRow_->addWidget(vrrBtn_);
    hzLbl_ = makeLabel({}, QStringLiteral("muted"));
    hzLbl_->hide();
    grid->addLayout(quickRow_, r++, 1);

    grid->addWidget(makeLabel(QStringLiteral("Method"), QStringLiteral("formlabel")), r, 0);
    auto *mrow = new QHBoxLayout();
    mrow->setSpacing(0);
    modeGroup_ = new QButtonGroup(this);
    for (int i = 0; i < 3; ++i) {
        auto *btn = new QPushButton(QString::fromUtf8(kModeDescs[i].label));
        btn->setObjectName(i == 0 ? QStringLiteral("segL")
                                  : (i == 2 ? QStringLiteral("segR") : QStringLiteral("seg")));
        btn->setCheckable(true);
        btn->setToolTip(QString::fromUtf8(kModeDescs[i].desc));
        modeGroup_->addButton(btn, i);
        modeButtons_.insert(QString::fromLatin1(kModeDescs[i].key), btn);
        mrow->addWidget(btn);
    }
    mrow->addStretch(1);
    grid->addLayout(mrow, r++, 1);

    modeDesc_ = makeLabel({}, QStringLiteral("muted"), true);
    grid->addWidget(modeDesc_, r++, 1);

    grid->addWidget(makeLabel(QStringLiteral("In background"), QStringLiteral("formlabel")), r, 0);
    auto *brow = new QHBoxLayout();
    brow->setSpacing(6);
    bgCombo_ = new QComboBox();
    bgCombo_->addItems({QStringLiteral("Use global setting"), QStringLiteral("Don't change"), QStringLiteral("Limit to")});
    bgCombo_->setToolTip(QStringLiteral("Frame-rate limit while the game window is not focused (alt-tabbed). "
                                        "Works for X11 / XWayland / Proton games."));
    brow->addWidget(bgCombo_);
    bgFps_ = new QDoubleSpinBox();
    bgFps_->setRange(1, 1000);
    bgFps_->setDecimals(0);
    bgFps_->setSuffix(QStringLiteral(" fps"));
    bgFps_->setValue(30);
    brow->addWidget(bgFps_);
    bgHint_ = makeLabel({}, QStringLiteral("muted"));
    brow->addWidget(bgHint_);
    brow->addStretch(1);
    grid->addLayout(brow, r++, 1);

    grid->addWidget(makeLabel(QStringLiteral("Present mode"), QStringLiteral("formlabel")), r, 0);
    auto *prow = new QHBoxLayout();
    prow->setSpacing(8);
    present_ = new QComboBox();
    for (int i = 0; i < 5; ++i) {
        present_->addItem(QString::fromUtf8(kPresentDescs[i].title));
        present_->setItemData(i, QString::fromUtf8(kPresentDescs[i].tip), Qt::ToolTipRole);
    }
    connect(present_, &QComboBox::currentIndexChanged, this, [this](int i) {
        if (i >= 0 && i < 5) {
            present_->setToolTip(QString::fromUtf8(kPresentDescs[i].tip) +
                QStringLiteral("\n\nVulkan only; applied when the game (re)creates its swapchain "
                               "(restart, resolution or V-Sync change)."));
        }
    });
    prow->addWidget(present_);
    prow->addWidget(makeLabel(QStringLiteral("Vulkan; applies on swapchain re-creation"),
                              QStringLiteral("muted"), true), 1);
    grid->addLayout(prow, r++, 1);

    fl->addLayout(grid);
    lay->addWidget(formCard_);

    // Live card
    auto [lc, lv] = makeCard();
    liveCard_ = lc;
    auto *lvHdr = new QHBoxLayout();
    lvHdr->addWidget(makeLabel(QStringLiteral("Live"), QStringLiteral("h2")));
    liveInfo_ = makeLabel({}, QStringLiteral("muted"));
    lvHdr->addWidget(liveInfo_, 1);
    graphRate_ = new QComboBox();
    for (const auto &gr : kGraphRates) {
        QString txt = gr.second == 0 ? QStringLiteral("Graph off")
                                     : QStringLiteral("Graph ") + QString::fromLatin1(gr.first);
        graphRate_->addItem(txt, gr.second);
    }
    graphRate_->setToolTip(QStringLiteral("Frametime graph refresh rate (Off saves CPU; stats still update slowly)"));
    lvHdr->addWidget(graphRate_);
    lv->addLayout(lvHdr);

    graph_ = new FrameGraph();
    lv->addWidget(graph_);

    auto *statsGrid = new QGridLayout();
    statsGrid->setHorizontalSpacing(16);
    statsGrid->setVerticalSpacing(0);
    static const QPair<const char *, const char *> kShortStats[5] = {
        {"fps", "fps"}, {"avg", "avg frametime"}, {"low", "1% low"},
        {"sd", "frametime σ"}, {"wait", "limiter wait"}
    };
    for (int i = 0; i < 5; ++i) {
        QLabel *v = makeLabel(QStringLiteral("–"), QStringLiteral("stat"));
        statsGrid->addWidget(v, 0, i);
        statsGrid->addWidget(makeLabel(QString::fromUtf8(kShortStats[i].second), QStringLiteral("muted")), 1, i);
        stat_.insert(QString::fromLatin1(kShortStats[i].first), v);
    }
    lv->addLayout(statsGrid);

    auto *avgRow = new QHBoxLayout();
    avgRow->setSpacing(16);
    struct AvgSpec { const char *k; const char *lbl; const char *tip; };
    static const AvgSpec kAvgSpecs[4] = {
        {"asd", "avg frametime σ",
         "Average frametime deviation: standard deviation of every frametime since the limit / method "
         "last changed (or Reset). Lower = more even frame pacing."},
        {"adev", "avg |Δ target|",
         "Mean absolute difference between each frametime and the target frametime."},
        {"ssd", "frame-start σ",
         "σ of the time between frame starts (when the game reads input / advances its simulation). "
         "Uneven frame starts look like judder even when presents are evenly spaced."},
        {"n", "frames",
         "Frames in the averages; hitches = frames over 4× the target (loading screens) left out."}
    };
    for (const auto &sp : kAvgSpecs) {
        auto *col = new QVBoxLayout();
        col->setSpacing(0);
        QLabel *v = makeLabel(QStringLiteral("–"), QStringLiteral("stat"));
        v->setToolTip(QString::fromUtf8(sp.tip));
        col->addWidget(v);
        col->addWidget(makeLabel(QString::fromUtf8(sp.lbl), QStringLiteral("muted")));
        avgRow->addLayout(col);
        avgStat_.insert(QString::fromLatin1(sp.k), v);
    }
    avgRow->addStretch(1);
    avgReset_ = new QPushButton(QStringLiteral("Reset"));
    avgReset_->setToolTip(QStringLiteral("Start the averages again from now"));
    connect(avgReset_, &QPushButton::clicked, this, &PresetPage::resetAvg);
    avgRow->addWidget(avgReset_, 0, Qt::AlignVCenter);
    lv->addLayout(avgRow);

    lay->addWidget(liveCard_);
    hint_ = makeLabel({}, QStringLiteral("muted"), true);
    lay->addWidget(hint_);
    lay->addStretch(1);

    connect(enabled_, &QCheckBox::toggled, this, &PresetPage::onEdited);
    connect(fps_, QOverload<double>::of(&QDoubleSpinBox::valueChanged), this, &PresetPage::onFpsChanged);
    connect(slider_, &QSlider::valueChanged, this, &PresetPage::onSliderMoved);
    connect(modeGroup_, &QButtonGroup::idClicked, this, [this](int) { onEdited(); });
    connect(present_, QOverload<int>::of(&QComboBox::currentIndexChanged), this, [this](int) { onEdited(); });
    connect(bgCombo_, QOverload<int>::of(&QComboBox::currentIndexChanged), this, [this](int) { onEdited(); });
    connect(bgFps_, QOverload<double>::of(&QDoubleSpinBox::valueChanged), this, [this](double) { onEdited(); });
    connect(graphRate_, QOverload<int>::of(&QComboBox::currentIndexChanged), this, &PresetPage::onGraphRateChanged);
}

void PresetPage::updateRefresh(double hz) {
    hz_ = hz;
    QVector<double> vals = refreshPresets(hz);
    bool same = (quickBtns_.size() == vals.size());
    for (int i = 0; same && i < vals.size(); ++i)
        if (std::fabs(quickBtns_[i]->property("fps").toDouble() - vals[i]) > 1e-4) same = false;

    if (!same) {
        for (QPushButton *b : quickBtns_) {
            quickRow_->removeWidget(b);
            b->hide();
            b->setParent(nullptr);
            b->deleteLater();
        }
        quickBtns_.clear();
        for (int i = 0; i < vals.size(); ++i) {
            double v = vals[i];
            auto *qb = new QPushButton(fmtFps(v));
            qb->setObjectName(QStringLiteral("quick"));
            qb->setProperty("fps", v);
            double ratio = v / hz;
            int d = int(std::llround(ratio < 1.0 ? (1.0 / ratio) : ratio));
            if (d < 1) d = 1;
            double exact = ratio < 1.0 ? (hz / d) : (hz * d);
            QString tip = QStringLiteral("%1 fps = refresh %2 %3")
                              .arg(fmtFps(v))
                              .arg(ratio < 1.0 ? QStringLiteral("÷") : QStringLiteral("×"))
                              .arg(d);
            if (std::fabs(exact - v) > 0.0005) {
                tip += QStringLiteral("  (locked to %1 fps on this %2 Hz display)")
                           .arg(exact, 0, 'f', 3)
                           .arg(hz, 0, 'f', 3);
            }
            qb->setToolTip(tip);
            connect(qb, &QPushButton::clicked, this, [this, v]() { fps_->setValue(v); });
            quickRow_->insertWidget(i, qb);
            quickBtns_.append(qb);
        }
    }

    double vrr = std::round((hz - hz * hz / 3600.0) * 10.0) / 10.0;
    vrrBtn_->setProperty("fps", vrr);
    vrrBtn_->setToolTip(QStringLiteral("VRR cap %1 fps (refresh − refresh²/3600): keeps FreeSync / G-Sync engaged")
                            .arg(QString::number(vrr, 'g')));
    hzLbl_->setText(QStringLiteral("display %1 Hz").arg(hz, 0, 'f', 2));
    quickLbl_->setText(std::fabs(hz - std::round(hz)) < 0.05
                           ? QStringLiteral("Quick · %1 Hz").arg(std::llround(hz))
                           : QStringLiteral("Quick · %1 Hz").arg(hz, 0, 'f', 2));

    loading_ = true;
    slider_->setRange(10, int(std::max(1000.0, hz * 4.0)));
    if (preset_) slider_->setValue(std::clamp(int(std::llround(preset_->fps)), slider_->minimum(), slider_->maximum()));
    loading_ = false;
}

void PresetPage::flushSave() {
    if (saveTimer_->isActive()) {
        saveTimer_->stop();
        saveNow();
    }
}

void PresetPage::showKey(const QString &key, const QString &name, const QString &exe) {
    flushSave();
    key_ = key;
    preset_ = Preset::load(key);
    name_ = !name.isEmpty() ? name : win_->resolver()->title(preset_ ? preset_->name : key);
    exe_ = exe;

    int rate = win_->settingsData().value(QStringLiteral("graph_rate"), QStringLiteral("20")).toInt();
    graphRate_->blockSignals(true);
    int ridx = graphRate_->findData(rate);
    graphRate_->setCurrentIndex(ridx >= 0 ? ridx : 3);
    graphRate_->blockSignals(false);
    graph_->setVisible(rate > 0);

    avgBase_ = RawStats{};
    lastWasEmpty_ = false;
    hasRenderedHb_ = false;
    lastDrewGraph_ = false;
    lastRenderedHb_ = 0;
    loadWidgets();
    updateLive(nullptr);
}

void PresetPage::loadWidgets() {
    loading_ = true;
    bool has = preset_.has_value();
    title_->setText(has ? win_->resolver()->presetTitle(*preset_, name_) : name_);
    QString sub = QStringLiteral("key: ") + key_;
    if (!exe_.isEmpty()) sub += QStringLiteral("   ·   ") + exe_;
    subtitle_->setText(sub);

    createCard_->setVisible(!has);
    formCard_->setVisible(has);
    deleteBtn_->setVisible(has);

    if (has) {
        enabled_->setChecked(preset_->enabled);
        fps_->setValue(preset_->fps);
        slider_->setValue(std::clamp(int(std::llround(preset_->fps)), slider_->minimum(), slider_->maximum()));
        if (auto *mb = modeButtons_.value(preset_->mode, modeButtons_.value(QStringLiteral("smooth"))))
            mb->setChecked(true);
        modeDesc_->setText(QString::fromUtf8(modeDescFor(preset_->mode).desc));
        int pidx = kPresentModes.indexOf(preset_->presentMode);
        present_->setCurrentIndex(pidx >= 0 ? pidx : 0);

        QString bg = preset_->extra.value(QStringLiteral("background_fps")).trimmed();
        if (bg.isEmpty() || bg == QLatin1String("global")) {
            bgCombo_->setCurrentIndex(0);
        } else if (bg == QLatin1String("0") || bg == QLatin1String("off")) {
            bgCombo_->setCurrentIndex(1);
        } else {
            bgCombo_->setCurrentIndex(2);
            bool ok = false;
            double bv = bg.toDouble(&ok);
            if (ok) bgFps_->setValue(bv);
        }
        refreshBgWidgets();
        frametimeLbl_->setText(QStringLiteral("%1 ms").arg(1000.0 / preset_->fps, 0, 'f', 3));
        savedSig_ = fileSig(preset_->path());
    } else {
        savedSig_ = FileSig{};
    }
    loading_ = false;
}

void PresetPage::refreshBgWidgets() {
    int i = bgCombo_->currentIndex();
    bgFps_->setVisible(i == 2);
    double g = win_->settingsData().value(QStringLiteral("background_fps"), QStringLiteral("0")).toDouble();
    if (i == 0)
        bgHint_->setText(g > 0.0 ? QStringLiteral("global: %1 fps").arg(QString::number(g, 'g'))
                                 : QStringLiteral("global: off"));
    else
        bgHint_->clear();
}

void PresetPage::pollExternal() {
    if (key_.isEmpty() || saveTimer_->isActive()) return;
    FileSig cur = fileSig(presetsDir() + QLatin1Char('/') + key_ + QStringLiteral(".conf"));
    if (cur != savedSig_) {
        savedSig_ = cur;
        preset_ = Preset::load(key_);
        loadWidgets();
        emit changed();
    }
}

void PresetPage::onSliderMoved(int v) {
    if (!loading_) fps_->setValue(double(v));
}

void PresetPage::onFpsChanged(double v) {
    if (loading_) return;
    loading_ = true;
    slider_->setValue(std::clamp(int(std::llround(v)), slider_->minimum(), slider_->maximum()));
    loading_ = false;
    frametimeLbl_->setText(QStringLiteral("%1 ms").arg(1000.0 / v, 0, 'f', 3));
    onEdited();
}

void PresetPage::onEdited() {
    if (loading_ || !preset_) return;
    preset_->enabled = enabled_->isChecked();
    preset_->fps = std::round(fps_->value() * 1000.0) / 1000.0;
    int mid = std::clamp(modeGroup_->checkedId(), 0, 2);
    preset_->mode = kModes[mid];
    modeDesc_->setText(QString::fromUtf8(modeDescFor(preset_->mode).desc));
    int pidx = std::clamp(present_->currentIndex(), 0, int(kPresentModes.size()) - 1);
    preset_->presentMode = kPresentModes[pidx];
    int bgi = bgCombo_->currentIndex();
    if (bgi == 0) {
        preset_->extra.remove(QStringLiteral("background_fps"));
    } else if (bgi == 1) {
        preset_->extra.insert(QStringLiteral("background_fps"), QStringLiteral("off"));
    } else {
        preset_->extra.insert(QStringLiteral("background_fps"), QString::number(bgFps_->value(), 'g'));
    }
    refreshBgWidgets();
    saveTimer_->start();
}

void PresetPage::saveNow() {
    if (!preset_) return;
    preset_->save();
    savedSig_ = fileSig(preset_->path());
    emit changed();
}

void PresetPage::onGraphRateChanged(int) {
    int v = graphRate_->currentData().toInt();
    graph_->setVisible(v > 0);
    win_->setGraphRate(v, true);
}

void PresetPage::createPreset() {
    const auto &s = win_->settingsData();
    const LiveStatus *lv = win_->liveFor(key_);
    double fps = (lv && lv->enabled && lv->fpsTarget > 0.0f)
                     ? double(lv->fpsTarget)
                     : s.value(QStringLiteral("default_fps"), QStringLiteral("60")).toDouble();
    Preset pr;
    pr.key = key_;
    pr.name = name_;
    pr.enabled = true;
    pr.fps = fps;
    pr.mode = s.value(QStringLiteral("default_mode"), QStringLiteral("smooth"));
    pr.save();
    preset_ = pr;
    loadWidgets();
    emit changed();
}

void PresetPage::deletePreset() {
    if (!preset_) return;
    if (QMessageBox::question(this, QStringLiteral("Delete preset"),
                              QStringLiteral("Delete the preset for “%1”?").arg(preset_->name)) != QMessageBox::Yes)
        return;
    saveTimer_->stop();
    preset_->remove();
    preset_.reset();
    loadWidgets();
    emit changed();
}

void PresetPage::updateLive(const LiveStatus *st, bool drawGraph) {
    if (!st) {
        if (lastWasEmpty_) return; // zero wasted repaints when viewing a non-running preset!
        lastWasEmpty_ = true;
        hasRenderedHb_ = false;
        lastDrewGraph_ = false;
        lastRenderedHb_ = 0;
        repolish(chip_, QStringLiteral("chip"));
        chip_->setText(QStringLiteral("not running"));
        liveInfo_->clear();
        graph_->clear();
        for (auto *v : stat_) v->setText(QStringLiteral("–"));
        updateAvg(nullptr);
        const auto &s = win_->settingsData();
        hint_->setText(QStringLiteral("In game: %1 / %2 change the limit · %3 on/off · %4 method")
                           .arg(s.value(QStringLiteral("hotkey_up")),
                                s.value(QStringLiteral("hotkey_down")),
                                s.value(QStringLiteral("hotkey_toggle")),
                                s.value(QStringLiteral("hotkey_mode"))));
        return;
    }

    bool wantGraph = drawGraph && graph_->isVisible();
    if (!lastWasEmpty_ && hasRenderedHb_ && st->heartbeat == lastRenderedHb_ && (!wantGraph || lastDrewGraph_))
        return; // heartbeat unchanged and graph already up to date -> zero work!
    lastWasEmpty_ = false;
    hasRenderedHb_ = true;
    lastRenderedHb_ = st->heartbeat;
    lastDrewGraph_ = wantGraph;

    if (st->background()) {
        repolish(chip_, QStringLiteral("chipBg"));
        chip_->setText(QStringLiteral("background · ") + st->apiName());
    } else {
        repolish(chip_, QStringLiteral("chipLive"));
        chip_->setText(QStringLiteral("live · ") + st->apiName());
    }

    std::array<float, 256> ftBuf{};
    std::array<float, 256> waitBuf{};
    int n = st->recentFrames(240, ftBuf.data(), waitBuf.data());

    QString res = st->width ? QStringLiteral("%1×%2  ").arg(st->width).arg(st->height) : QString();
    QString pm = (st->api == 1 && st->presentMode != 0xffffffffu)
                     ? (st->presentModeName() + QStringLiteral("  "))
                     : QString();
    QString state = st->enabled
                        ? QStringLiteral("limit %1 · %2").arg(fmtFps(st->fpsTarget), st->modeName())
                        : QStringLiteral("limiter off");
    liveInfo_->setText(QStringLiteral("   pid %1  %2%3%4").arg(st->pid).arg(res, pm, state));

    if (drawGraph && graph_->isVisible()) {
        float tgt = (st->enabled && st->fpsTarget > 0.0f) ? (1000.0f / st->fpsTarget) : 0.0f;
        graph_->setData(ftBuf.data(), waitBuf.data(), n, tgt);
    }

    if (n >= 10) {
        int start = std::max(0, n - 120);
        int cnt = n - start;
        double sum = 0.0, sq = 0.0, wsum = 0.0;
        std::array<float, 120> sorted{};
        for (int i = 0; i < cnt; ++i) {
            float f = ftBuf[size_t(start + i)];
            sorted[size_t(i)] = f;
            sum += f;
            sq += double(f) * double(f);
            wsum += waitBuf[size_t(start + i)];
        }
        double avg = sum / cnt;
        double var = sq / cnt - avg * avg;
        double sd = var > 0.0 ? std::sqrt(var) : 0.0;
        std::sort(sorted.begin(), sorted.begin() + cnt);
        float p99 = sorted[size_t(std::min(cnt - 1, int(cnt * 0.99)))];

        stat_[QStringLiteral("fps")]->setText(QString::number(1000.0 / avg, 'f', 1));
        stat_[QStringLiteral("avg")]->setText(QStringLiteral("%1 ms").arg(avg, 0, 'f', 2));
        stat_[QStringLiteral("low")]->setText(QString::number(p99 > 0.0f ? 1000.0 / p99 : 0.0, 'f', 1));
        stat_[QStringLiteral("sd")]->setText(QStringLiteral("%1 ms").arg(sd, 0, 'f', 2));
        stat_[QStringLiteral("wait")]->setText(QStringLiteral("%1 ms").arg(wsum / cnt, 0, 'f', 2));
    }
    updateAvg(st);
}

void PresetPage::resetAvg() {
    avgBase_ = lastRaw_;
    if (lastRaw_.valid) {
        avgStat_[QStringLiteral("asd")]->setText(QStringLiteral("–"));
        avgStat_[QStringLiteral("adev")]->setText(QStringLiteral("–"));
        avgStat_[QStringLiteral("ssd")]->setText(QStringLiteral("–"));
        avgStat_[QStringLiteral("n")]->setText(QStringLiteral("0"));
        avgStat_[QStringLiteral("n")]->setToolTip(QStringLiteral("0 frames over 0 s; 0 hitch(es) > 4× target excluded"));
    }
}

void PresetPage::updateAvg(const LiveStatus *st) {
    bool hasRaw = st && st->rawStats.valid;
    lastRaw_ = hasRaw ? st->rawStats : RawStats{};
    avgReset_->setEnabled(hasRaw);
    if (!hasRaw) {
        for (auto *v : avgStat_) v->setText(QStringLiteral("–"));
        if (st) {
            avgStat_[QStringLiteral("n")]->setToolTip(
                QStringLiteral("Needs the updated layer: re-run install and restart the game"));
        }
        return;
    }
    LongStats a = LongStats::fromDelta(avgBase_.valid ? &avgBase_ : nullptr, st->rawStats);
    if (a.n < 2) {
        avgStat_[QStringLiteral("asd")]->setText(QStringLiteral("–"));
        avgStat_[QStringLiteral("adev")]->setText(QStringLiteral("–"));
        avgStat_[QStringLiteral("ssd")]->setText(QStringLiteral("–"));
    } else {
        avgStat_[QStringLiteral("asd")]->setText(QStringLiteral("%1 ms").arg(a.sigma, 0, 'f', 3));
        avgStat_[QStringLiteral("adev")]->setText(a.target > 0.0 ? QStringLiteral("%1 ms").arg(a.absDev, 0, 'f', 3)
                                                                 : QStringLiteral("–"));
        avgStat_[QStringLiteral("ssd")]->setText(a.startSigma > 0.0 ? QStringLiteral("%1 ms").arg(a.startSigma, 0, 'f', 3)
                                                                    : QStringLiteral("–"));
    }
    double secs = std::max(0.0, double(a.n) * a.mean / 1000.0);
    QString dur = secs < 120.0 ? QStringLiteral("%1 s").arg(std::llround(secs))
                               : QStringLiteral("%1 min").arg(std::llround(secs / 60.0));
    avgStat_[QStringLiteral("n")]->setText(a.n > 1 ? QStringLiteral("%1 · %2").arg(a.n).arg(dur)
                                                   : QString::number(a.n));
    avgStat_[QStringLiteral("n")]->setToolTip(
        QStringLiteral("%1 frames over %2; %3 hitch(es) > 4× target excluded")
            .arg(a.n).arg(dur).arg(a.hitches));
}

} // namespace pacer
