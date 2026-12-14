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
#include <QEvent>
#include <QStyle>
#include <QPushButton>
#include <QScrollArea>
#include <QSlider>
#include <QTimer>
#include <QVBoxLayout>

#include <algorithm>
#include <array>
#include <cmath>

namespace pacer {

struct ModeDesc { const char *key; const char *label; const char *subtitle; const char *tag; const char *summary; const char *desc; };
static const ModeDesc kModeDescs[3] = {
    {"smooth", "Smooth", "Absolute time grid · flattest frametimes", "VRR",
     "Best for single-player games, controllers and VRR.",
     "Releases every frame on a fixed time grid and starts the next one at a constant phase "
     "→ flat frametimes and even animation. Best for single-player, controllers, VRR / V-Sync."},
    {"latency", "Low latency", "Post-present wait · lowest input lag", "FPS",
     "Best for competitive games and fast input.",
     "Waits right after present, so the game samples input as late as possible. "
     "Lowest input lag; for competitive games."},
    {"balanced", "Balanced", "Predictive sleep · flat pacing & low CPU", "AUTO",
     "Adapts to CPU time to keep frame starts even.",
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
    {"Graph off", 0}, {"5 Hz", 5}, {"10 Hz", 10}, {"20 Hz", 20}, {"30 Hz", 30}, {"60 Hz", 60}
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

    auto [scope, scopeLayout] = makeCard();
    liveCard_ = scope;
    scope->setObjectName("scopeCard");
    scope->setProperty("live", false);
    scopeLayout->setContentsMargins(14, 11, 14, 12);
    lay->addWidget(scope);

    header_ = new QHBoxLayout;
    auto *identity = new QHBoxLayout;
    title_ = makeLabel({}, "title");
    title_->setTextFormat(Qt::PlainText);
    chip_ = makeLabel("Offline", "chip");
    identity->addWidget(title_);
    identity->addWidget(chip_);
    identity->addStretch();
    header_->addLayout(identity, 1);
    auto *actions = new QHBoxLayout;
    graphRate_ = new DeckCombo;
    graphRate_->setObjectName("rate");
    for (const auto &gr : kGraphRates) graphRate_->addItem(gr.first, gr.second);
    graphRate_->setToolTip("Graph refresh rate. Turn off to update only the numbers at the slow scan rate.");
    actions->addWidget(graphRate_);
    deleteBtn_ = new HoldDeleteButton;
    connect(deleteBtn_, &HoldDeleteButton::confirmed, this, &PresetPage::deletePreset);
    actions->addWidget(deleteBtn_);
    header_->addLayout(actions);
    scopeLayout->addLayout(header_);
    subtitle_ = makeLabel({}, "muted");
    subtitle_->setTextFormat(Qt::PlainText);
    subtitle_->setTextInteractionFlags(Qt::TextSelectableByMouse);
    scopeLayout->addWidget(subtitle_);

    liveBody_ = new QWidget;
    liveBody_->setObjectName("telemetry");
    liveBody_->hide();
    auto *live = new QVBoxLayout(liveBody_);
    live->setContentsMargins(0, 0, 0, 0);
    live->setSpacing(9);
    scopeLayout->addWidget(liveBody_);
    hud_ = new QHBoxLayout;
    auto *fpsBlock = new QWidget;
    auto *fpsRow = new QHBoxLayout(fpsBlock);
    auto *fpsReadout = makeLabel("–", "hud");
    fpsReadout->ensurePolished();
    fpsReadout->setAlignment(Qt::AlignRight | Qt::AlignVCenter);
    fpsReadout->setMinimumWidth(fpsReadout->fontMetrics().horizontalAdvance("00.0"));
    stat_["fps"] = fpsReadout;
    fpsRow->addWidget(fpsReadout);
    fpsRow->addWidget(makeLabel("fps", "unit"));
    fpsRow->addStretch();
    fpsRow->setContentsMargins(0, 0, 24, 0);
    fpsRow->setSpacing(6);
    fpsBlock->setMinimumWidth(fpsReadout->fontMetrics().horizontalAdvance("0000.0") + 44);
    hud_->addWidget(fpsBlock);
    auto *metrics = new QHBoxLayout;
    metrics->setSpacing(7);
    hud_->addLayout(metrics, 1);
    live->addLayout(hud_);
    auto *session = new QHBoxLayout;
    auto *sessionTips = new WarmToolTip(this);
    auto metric = [&](QHBoxLayout *row, const char *label, const char *tip = nullptr) {
        auto *col = new QVBoxLayout;
        col->setSpacing(1);
        auto *caption = makeLabel(label, "metricLabel");
        auto *value = makeLabel("–", "stat");
        if (tip) {
            for (auto *w : {caption, value}) {
                w->setToolTip(tip);
                sessionTips->add(w);
            }
        }
        col->addWidget(caption);
        col->addWidget(value);
        row->addLayout(col, 1);
        return value;
    };
    stat_["avg"] = metric(metrics, "ft");
    stat_["low"] = metric(metrics, "1% low");
    stat_["sd"] = metric(metrics, "σ");
    stat_["wait"] = metric(metrics, "wait");
    avgReset_ = new TactileButton("Reset σ");
    avgReset_->setToolTip("Start the session averages again from now");
    connect(avgReset_, &QPushButton::clicked, this, &PresetPage::resetAvg);
    metrics->addWidget(avgReset_);
    graph_ = new FrameGraph;
    live->addWidget(graph_);
    auto *line = new QFrame;
    line->setObjectName("hairline");
    line->setFixedHeight(1);
    live->addWidget(line);
    avgStat_["asd"] = metric(session, "Session σ", "Frametime standard deviation since the last cap change, method change or reset.");
    avgStat_["adev"] = metric(session, "|Δ|", "Mean absolute difference from the target frametime.");
    avgStat_["ssd"] = metric(session, "Start σ", "Variation in the interval between frame starts. Lower values mean steadier input sampling.");
    avgStat_["n"] = metric(session, "Frames / hitches", "Counted frames and excluded long frames since the last reset.");
    live->addLayout(session);

    auto [cc, cl] = makeCard();
    createCard_ = cc;
    cc->setObjectName("createCard");
    auto *crow = new QHBoxLayout;
    crow->addWidget(makeLabel("Set a frame cap and pacing method for this program. "
                              "Your preset will apply each time it starts.", "formlabel", true), 1);
    auto *createBtn = new TactileButton("Create preset");
    createBtn->setObjectName("primary");
    connect(createBtn, &QPushButton::clicked, this, &PresetPage::createPreset);
    crow->addWidget(createBtn);
    cl->addLayout(crow);
    lay->addWidget(cc);

    formCard_ = new QFrame;
    deck_ = new QHBoxLayout(formCard_);
    deck_->setContentsMargins(0, 0, 0, 0);
    deck_->setSpacing(12);
    lay->addWidget(formCard_);
    auto [capPanel, cap] = makeCard();
    auto [modePanel, modes] = makeCard();
    deck_->addWidget(capPanel, 12);
    deck_->addWidget(modePanel, 10);
    for (auto *panel : {cap, modes}) {
        panel->setContentsMargins(14, 13, 14, 13);
        panel->setSpacing(9);
    }
    auto *capHeader = new QHBoxLayout;
    capHeader->addWidget(makeLabel("FRAME CAP", "deckTitle"));
    capHeader->addStretch();
    frametimeLbl_ = makeLabel({}, "metricLabel");
    capHeader->addWidget(frametimeLbl_);
    enabled_ = new ToggleSwitch;
    enabled_->setAccessibleName("Enable frame cap");
    enabled_->setToolTip("Enable frame cap");
    capHeader->addWidget(enabled_);
    cap->addLayout(capHeader);
    auto *lrow = new QHBoxLayout;
    lrow->setSpacing(12);
    cap->addLayout(lrow);
    fps_ = new DeckSpin();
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
    quickLbl_ = makeLabel(QStringLiteral("Quick"), QStringLiteral("formlabel"));
    quickLbl_->setContentsMargins(0, 4, 0, 0);
    quickLbl_->setToolTip(QStringLiteral("FPS values that divide evenly into the display refresh rate (Settings → Display)"));
    cap->addWidget(quickLbl_);
    quickTips_ = new WarmToolTip(this);
    quickRow_ = new FlowLayout(nullptr, 5, 5);
    cap->addLayout(quickRow_);
    vrrBtn_ = new TactileButton("VRR");
    vrrBtn_->setObjectName("quick");
    quickTips_->add(vrrBtn_);
    connect(vrrBtn_, &QPushButton::clicked, this, [this] {
        fps_->setValue(vrrBtn_->property("fps").toDouble());
    });
    quickRow_->addWidget(vrrBtn_);
    hzLbl_ = new QLabel(this);
    hzLbl_->hide();
    cap->addStretch();

    controls_ = new QHBoxLayout;
    controls_->setSpacing(10);
    cap->addLayout(controls_);
    auto *bg = new QVBoxLayout;
    auto *pm = new QVBoxLayout;
    controls_->addLayout(bg, 1);
    controls_->addLayout(pm, 1);
    bg->setSpacing(5);
    pm->setSpacing(5);
    bg->addWidget(makeLabel("In background", "formlabel"));
    bgCombo_ = new DeckCombo;
    bgCombo_->addItems({"Use global setting", "Don't change", "Limit to"});
    bgCombo_->setToolTip("Frame cap when the game loses focus. Works with X11, XWayland and Proton.");
    bg->addWidget(bgCombo_);
    bgFps_ = new DeckSpin;
    bgFps_->setRange(1, 1000);
    bgFps_->setDecimals(0);
    bgFps_->setSuffix(" fps");
    bgFps_->setValue(30);
    bg->addWidget(bgFps_);
    bgHint_ = makeLabel({}, "muted");
    bg->addWidget(bgHint_);
    bg->addStretch();
    pm->addWidget(makeLabel("Vulkan present mode", "formlabel"));
    present_ = new DeckCombo();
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
    present_->setToolTip(kPresentDescs[0].tip);
    pm->addWidget(present_);
    pm->addWidget(makeLabel("On swapchain recreation", "muted", true));
    pm->addStretch();

    auto *methodTitle = makeLabel("PACING ENGINE", "deckTitle");
    methodTitle->setMinimumHeight(24);
    modes->addWidget(methodTitle);
    auto *methodTips = new WarmToolTip(this);
    modeGroup_ = new QButtonGroup(this);
    for (int i = 0; i < 3; ++i) {
        const auto &d = kModeDescs[i];
        auto *btn = new MethodCard(d.label, d.subtitle, d.tag);
        btn->setObjectName(d.key);
        btn->setToolTip(d.desc);
        methodTips->add(btn);
        modeGroup_->addButton(btn, i);
        modeButtons_.insert(d.key, btn);
        modes->addWidget(btn);
    }
    modeDesc_ = makeLabel({}, "muted", true);
    modeDesc_->setAlignment(Qt::AlignLeft | Qt::AlignTop);
    modes->addWidget(modeDesc_);
    modes->addStretch();

    footer_ = new QHBoxLayout;
    hint_ = makeLabel({}, "muted", true);
    footer_->addWidget(hint_, 1);
    footer_->addWidget(makeLabel("0 wakeups/s in tray", "muted"));
    lay->addLayout(footer_);
    lay->addStretch(1);
    viewport_ = scroll->viewport();
    viewport_->installEventFilter(this);
    updateLayout();

    connect(enabled_, &QCheckBox::toggled, this, &PresetPage::onEdited);
    connect(fps_, QOverload<double>::of(&QDoubleSpinBox::valueChanged), this, &PresetPage::onFpsChanged);
    connect(slider_, &QSlider::valueChanged, this, &PresetPage::onSliderMoved);
    connect(modeGroup_, &QButtonGroup::idClicked, this, [this](int) { onEdited(); });
    connect(present_, QOverload<int>::of(&QComboBox::currentIndexChanged), this, [this](int) { onEdited(); });
    connect(bgCombo_, QOverload<int>::of(&QComboBox::currentIndexChanged), this, [this](int) { onEdited(); });
    connect(bgFps_, QOverload<double>::of(&QDoubleSpinBox::valueChanged), this, [this](double) { onEdited(); });
    connect(graphRate_, QOverload<int>::of(&QComboBox::currentIndexChanged), this, &PresetPage::onGraphRateChanged);
}

bool PresetPage::eventFilter(QObject *obj, QEvent *ev) {
    if (obj == viewport_ && ev->type() == QEvent::Resize) updateLayout();
    return QWidget::eventFilter(obj, ev);
}

void PresetPage::updateLayout() {
    const int width = viewport_->width();
    const int capMin = bgCombo_->minimumSizeHint().width() + present_->minimumSizeHint().width() + 42;
    const bool compact = width < std::max(690, 46 + capMin * 22 / 12);
    auto direction = [](bool stack) { return stack ? QBoxLayout::TopToBottom : QBoxLayout::LeftToRight; };
    deck_->setDirection(direction(compact));
    deck_->setStretch(0, compact ? 0 : 12);
    deck_->setStretch(1, compact ? 0 : 10);
    controls_->setDirection(direction(compact && width < capMin + 36));
    header_->setDirection(direction(width < 680));
    hud_->setDirection(direction(width < 640));
    footer_->setDirection(direction(width < 610));
    updateHeader();
    updateModeSummary();
}

void PresetPage::updateHeader() {
    int available = std::max(1, viewport_->width()-68);
    if (header_->direction() == QBoxLayout::LeftToRight)
        available -= graphRate_->sizeHint().width() + (preset_ ? deleteBtn_->sizeHint().width() : 0) + 22;
    chip_->setText(chip_->fontMetrics().elidedText(status_, Qt::ElideRight, std::max(80, available - 122)));
    chip_->setToolTip(status_);
    title_->setToolTip(fullTitle_);
    title_->setText(title_->fontMetrics().elidedText(fullTitle_, Qt::ElideRight,
                                                     std::max(50, available - chip_->sizeHint().width() - 12)));
    subtitle_->setToolTip(fullSubtitle_);
    subtitle_->setText(subtitle_->fontMetrics().elidedText(fullSubtitle_, Qt::ElideRight,
                                                           std::max(1, viewport_->width() - 70)));
}

void PresetPage::updateModeSummary() {
    if (!preset_) return;
    modeDesc_->setText(modeDescFor(preset_->mode).summary);
    modeDesc_->setFixedHeight(2 * modeDesc_->fontMetrics().lineSpacing() + 2);
}

void PresetPage::updateQuickSelection() {
    auto highlight = [this](QPushButton *b) {
        double target = b->property("fps").toDouble();
        bool active = std::abs(fps_->value() - target) <= target * .003;
        if (b->property("active").toBool() == active) return;
        b->setProperty("active", active);
        b->style()->unpolish(b);
        b->style()->polish(b);
        b->update();
    };
    for (auto *b : quickBtns_) highlight(b);
    highlight(vrrBtn_);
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
            auto *qb = new TactileButton(fmtFps(v));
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
            quickTips_->add(qb);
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

    updateQuickSelection();
    const auto &s = win_->settingsData();
    hint_->setText(parseBool(s.value("hotkeys"), true)
        ? QString("In game  %1 / %2  cap  ·  %3  toggle  ·  %4  method")
            .arg(s.value("hotkey_up"), s.value("hotkey_down"), s.value("hotkey_toggle"), s.value("hotkey_mode"))
        : QStringLiteral("In-game hotkeys disabled"));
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
    deleteBtn_->cancel();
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
    fullTitle_ = has ? win_->resolver()->presetTitle(*preset_, name_) : name_;
    updateHeader();

    createCard_->setVisible(!has);
    formCard_->setVisible(has);
    deleteBtn_->setVisible(has);

    if (has) {
        enabled_->setChecked(preset_->enabled);
        fps_->setValue(preset_->fps);
        slider_->setValue(std::clamp(int(std::llround(preset_->fps)), slider_->minimum(), slider_->maximum()));
        if (auto *mb = modeButtons_.value(preset_->mode, modeButtons_.value(QStringLiteral("smooth"))))
            mb->setChecked(true);
        updateModeSummary();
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
        updateQuickSelection();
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
    bgHint_->setVisible(i == 0);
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
    updateQuickSelection();
    onEdited();
}

void PresetPage::onEdited() {
    if (loading_ || !preset_) return;
    preset_->enabled = enabled_->isChecked();
    preset_->fps = std::round(fps_->value() * 1000.0) / 1000.0;
    int mid = std::clamp(modeGroup_->checkedId(), 0, 2);
    preset_->mode = kModes[mid];
    updateModeSummary();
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
    graph_->setVisible(v > 0 && !lastWasEmpty_);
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
    const Preset removed = *preset_;
    removed.remove();
    if (fileSig(removed.path()).size >= 0) {
        win_->showToast("Could not delete preset for " + removed.name);
        return;
    }
    saveTimer_->stop();
    preset_.reset();
    loadWidgets();
    emit changed();
    win_->showToast("Deleted preset for " + removed.name, "Undo", [this, removed] {
        if (fileSig(removed.path()).size >= 0) {
            win_->showToast("A new preset already exists for " + removed.name);
            return;
        }
        if (!removed.save()) {
            win_->showToast("Could not restore preset for " + removed.name);
            return;
        }
        if (key_ == removed.key) {
            preset_ = removed;
            loadWidgets();
        }
        emit changed();
    }, 5000);
}

void PresetPage::updateLive(const LiveStatus *st, bool drawGraph) {
    if (!st) {
        if (lastWasEmpty_) return; // zero wasted repaints when viewing a non-running preset!
        lastWasEmpty_ = true;
        hasRenderedHb_ = false;
        lastDrewGraph_ = false;
        lastRenderedHb_ = 0;
        liveBody_->hide();
        liveCard_->setProperty("live", false);
        liveCard_->style()->unpolish(liveCard_);
        liveCard_->style()->polish(liveCard_);
        repolish(chip_, "chip");
        status_ = "Offline";
        fullSubtitle_ = "key: " + key_;
        updateHeader();
        graph_->clear();
        for (auto *v : stat_) v->setText("–");
        updateAvg(nullptr);
        avgBase_ = {};
        return;
    }

    bool graphOn = graphRate_->currentData().toInt() > 0;
    bool wantGraph = drawGraph && graphOn;
    if (hasRenderedHb_ && st->heartbeat == lastRenderedHb_ && (!wantGraph || lastDrewGraph_))
        return;
    if (lastWasEmpty_) {
        liveCard_->setProperty("live", true);
        liveCard_->style()->unpolish(liveCard_);
        liveCard_->style()->polish(liveCard_);
        graph_->setVisible(graphOn);
        liveBody_->show();
    }
    lastWasEmpty_ = false;
    hasRenderedHb_ = true;
    lastRenderedHb_ = st->heartbeat;
    lastDrewGraph_ = wantGraph;

    QString state = st->background() ? "Background" : st->enabled ? "Live" : "Limiter off";
    QString status = state + " · " + st->apiName();
    if (st->width) status += QString(" · %1×%2").arg(st->width).arg(st->height);
    if (st->api == 1 && st->presentMode < 4) {
        static const char *labels[] = {"Immediate", "Mailbox", "FIFO", "FIFO relaxed"};
        status += QString(" · ") + labels[st->presentMode];
    }
    QString sub = QString("%1 · pid %2").arg(st->exe.isEmpty() ? key_ : basenameAny(st->exe)).arg(st->pid);
    if (status_ != status || fullSubtitle_ != sub) {
        repolish(chip_, st->background() ? "chipBg" : st->enabled ? "chipLive" : "chipOff");
        status_ = status;
        fullSubtitle_ = sub;
        updateHeader();
    }

    std::array<float, 256> ftBuf{};
    std::array<float, 256> waitBuf{};
    int n = st->recentFrames(240, ftBuf.data(), waitBuf.data());

    if (wantGraph) {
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

        stat_[QStringLiteral("fps")]->setText(QString::number(avg > 0.0 ? 1000.0 / avg : 0.0, 'f', 1));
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
        avgStat_[QStringLiteral("n")]->setText(QStringLiteral("0 / 0"));
        avgStat_[QStringLiteral("n")]->setToolTip(QStringLiteral("No frames since reset."));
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
    avgStat_["n"]->setText(QString("%1 / %2").arg(a.n).arg(a.hitches));
    avgStat_[QStringLiteral("n")]->setToolTip(
        QStringLiteral("%1 frames over %2. Excluded %3 unusually long frames.")
            .arg(a.n).arg(dur).arg(a.hitches));
}

} // namespace pacer
