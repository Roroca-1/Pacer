#include "settings_page.h"
#include "config.h"
#include "names.h"
#include "widgets.h"
#include "window.h"

#include <QApplication>
#include <QCheckBox>
#include <QComboBox>
#include <QDate>
#include <QDateTime>
#include <QDoubleSpinBox>
#include <QFileInfo>
#include <QGridLayout>
#include <QGuiApplication>
#include <QHBoxLayout>
#include <QLabel>
#include <QLineEdit>
#include <QMessageBox>
#include <QProcess>
#include <QPushButton>
#include <QScreen>
#include <QScrollArea>
#include <QTabWidget>
#include <QVBoxLayout>
#include <memory>

namespace pacer {

SettingsPage::SettingsPage(MainWindow *win, QWidget *parent) : QWidget(parent), win_(win) {
    const auto &s = win_->settingsData();

    auto *outer = new QVBoxLayout(this);
    outer->setContentsMargins(16, 12, 16, 12);
    outer->setSpacing(8);
    outer->addWidget(makeLabel(QStringLiteral("Settings"), QStringLiteral("title")));

    tabs_ = new QTabWidget();
    tabs_->setDocumentMode(false);
    outer->addWidget(tabs_, 1);

    auto makeTab = [this](const QString &title) -> QVBoxLayout * {
        auto *scroll = new QScrollArea();
        scroll->setWidgetResizable(true);
        scroll->setHorizontalScrollBarPolicy(Qt::ScrollBarAlwaysOff);
        auto *body = new QWidget();
        body->setObjectName(QStringLiteral("root"));
        scroll->setWidget(body);
        auto *tl = new QVBoxLayout(body);
        tl->setContentsMargins(0, 10, 4, 4);
        tl->setSpacing(10);
        tabs_->addTab(scroll, title);
        return tl;
    };

    auto makeForm = [](QVBoxLayout *cl) -> QGridLayout * {
        auto *g = new QGridLayout();
        g->setHorizontalSpacing(12);
        g->setVerticalSpacing(6);
        g->setColumnMinimumWidth(0, 126);
        g->setColumnStretch(2, 1);
        cl->addLayout(g);
        return g;
    };

    auto addRow = [](QGridLayout *g, int r, const QString &text, QWidget *w, const QString &hint = {}) {
        g->addWidget(makeLabel(text, QStringLiteral("formlabel"), true), r, 0);
        g->addWidget(w, r, 1);
        if (!hint.isEmpty()) g->addWidget(makeLabel(hint, QStringLiteral("muted"), true), r, 2);
    };

    QVBoxLayout *tGeneral = makeTab(QStringLiteral("General"));
    QVBoxLayout *tHotkeys = makeTab(QStringLiteral("Hotkeys"));
    QVBoxLayout *tOverlay = makeTab(QStringLiteral("Overlay"));
    QVBoxLayout *tApp     = makeTab(QStringLiteral("App"));

    // --- Installation
    {
        auto [c, cl] = makeCard(QStringLiteral("Vulkan layer"));
        installLbl_ = makeLabel({}, QStringLiteral("muted"), true);
        auto *r = new QHBoxLayout();
        r->addWidget(installLbl_, 1);
        installBtn_ = new TactileButton(QStringLiteral("Install / update"));
        installBtn_->setObjectName(QStringLiteral("primary"));
        connect(installBtn_, &QPushButton::clicked, this, [this]() { runScript(QStringLiteral("install.sh")); });
        uninstallBtn_ = new TactileButton(QStringLiteral("Uninstall"));
        uninstallBtn_->setObjectName(QStringLiteral("danger"));
        connect(uninstallBtn_, &QPushButton::clicked, this, [this]() { runScript(QStringLiteral("uninstall.sh")); });
        r->addWidget(installBtn_);
        r->addWidget(uninstallBtn_);
        cl->addLayout(r);
        if (sourceRootDir().isEmpty()) {
            installBtn_->hide();
            uninstallBtn_->hide();
        }
        cl->addWidget(makeLabel(
            QStringLiteral("Vulkan, DXVK (D3D9–11), VKD3D (D3D12) and Proton games are hooked automatically. "
                           "Native OpenGL games: Steam launch option  pacer-run %command%"),
            QStringLiteral("muted"), true));
        tGeneral->addWidget(c);
        refreshInstall();
    }

    // --- Defaults (General tab)
    {
        auto [c, cl] = makeCard(QStringLiteral("Default for new games"));
        auto *g = makeForm(cl);
        defEn_ = new ToggleSwitch(QStringLiteral("Limit games without a preset"));
        defEn_->setChecked(parseBool(s.value(QStringLiteral("default_enabled")), false));
        defFps_ = new DeckSpin();
        defFps_->setRange(FPS_MIN, FPS_MAX);
        defFps_->setSuffix(QStringLiteral(" fps"));
        {
            bool ok = false;
            double df = s.value(QStringLiteral("default_fps"), QStringLiteral("60")).toDouble(&ok);
            defFps_->setValue(ok && df >= FPS_MIN ? df : 60.0);
        }
        defMode_ = new DeckCombo();
        defMode_->addItems({QStringLiteral("Smooth"), QStringLiteral("Low latency"), QStringLiteral("Balanced")});
        int dmi = kModes.indexOf(normalizeMode(s.value(QStringLiteral("default_mode"), QStringLiteral("smooth"))));
        defMode_->setCurrentIndex(dmi >= 0 ? dmi : 0);
        ignore_ = new QLineEdit(s.value(QStringLiteral("ignore")));
        ignore_->setPlaceholderText(QStringLiteral("Comma-separated keys"));

        connect(defEn_, &QCheckBox::toggled, this, [this](bool) { save(); });
        connect(defFps_, QOverload<double>::of(&QDoubleSpinBox::valueChanged), this, [this](double) { save(); });
        connect(defMode_, QOverload<int>::of(&QComboBox::currentIndexChanged), this, [this](int) { save(); });
        connect(ignore_, &QLineEdit::editingFinished, this, [this]() { save(); });

        addRow(g, 0, QStringLiteral("Default"), defEn_);
        addRow(g, 1, QStringLiteral("Frame cap"), defFps_);
        addRow(g, 2, QStringLiteral("Pacing method"), defMode_);
        addRow(g, 3, QStringLiteral("Ignore these keys"), ignore_);
        tGeneral->addWidget(c);
    }

    // --- Hotkeys
    {
        auto [c, cl] = makeCard(QStringLiteral("In-game hotkeys"));
        cl->addWidget(makeLabel(
            QStringLiteral("Read inside the game via X11/XWayland (Proton and most native games). For native "
                           "Wayland games bind  pacer-ctl up | down | toggle | mode  to a desktop shortcut."),
            QStringLiteral("muted"), true));
        auto *g = makeForm(cl);
        static const QPair<const char *, const char *> kHkSpecs[4] = {
            {"hotkey_up", "Increase limit"}, {"hotkey_down", "Decrease limit"},
            {"hotkey_toggle", "Toggle limiter"}, {"hotkey_mode", "Cycle method"}
        };
        for (int i = 0; i < 4; ++i) {
            QString k = QString::fromLatin1(kHkSpecs[i].first);
            auto *e = new HotkeyEdit(s.value(k));
            e->setMinimumWidth(224);
            connect(e, &HotkeyEdit::changed, this, &SettingsPage::save);
            addRow(g, i, QString::fromUtf8(kHkSpecs[i].second), e);
            hk_.insert(k, e);
        }
        hotkeysOn_ = new ToggleSwitch(QStringLiteral("Enabled"));
        hotkeysOn_->setChecked(parseBool(s.value(QStringLiteral("hotkeys"), QStringLiteral("1")), true));
        connect(hotkeysOn_, &QCheckBox::toggled, this, [this](bool) { save(); });
        addRow(g, 4, QStringLiteral("Hotkeys"), hotkeysOn_);
        tHotkeys->addWidget(c);
    }

    {
        auto [c, cl] = makeCard(QStringLiteral("Cap adjustments"));
        auto *g = makeForm(cl);
        cycle_ = new DeckCombo();
        cycle_->addItem(QStringLiteral("Quick presets"), QStringLiteral("presets"));
        cycle_->addItem(QStringLiteral("Custom list"), QStringLiteral("custom"));
        cycle_->addItem(QStringLiteral("Fixed step"), QStringLiteral("step"));
        int cidx = cycle_->findData(s.value(QStringLiteral("hotkey_cycle"), QStringLiteral("presets")));
        cycle_->setCurrentIndex(cidx >= 0 ? cidx : 0);
        connect(cycle_, QOverload<int>::of(&QComboBox::currentIndexChanged), this, [this](int) { onCycleChanged(true); });
        addRow(g, 0, QStringLiteral("Mode"), cycle_);

        cycleList_ = new QLineEdit(s.value(QStringLiteral("hotkey_custom_values")));
        cycleList_->setPlaceholderText(QStringLiteral("e.g. 30, 45, 60, 90, 120"));
        connect(cycleList_, &QLineEdit::editingFinished, this, &SettingsPage::save);
        addRow(g, 1, QStringLiteral("Custom FPS list"), cycleList_);

        step_ = new DeckSpin();
        step_->setRange(0.5, 1000.0);
        step_->setSuffix(QStringLiteral(" fps"));
        {
            bool ok = false;
            double sv = s.value(QStringLiteral("step"), QStringLiteral("5")).toDouble(&ok);
            step_->setValue(ok && sv >= 0.5 ? sv : 5.0);
        }
        connect(step_, QOverload<double>::of(&QDoubleSpinBox::valueChanged), this, [this](double) { save(); });
        addRow(g, 2, QStringLiteral("Step"), step_);

        cyclePreview_ = makeLabel({}, QStringLiteral("muted"), true);
        cl->addWidget(cyclePreview_);
        tHotkeys->addWidget(c);
    }

    // --- Display & OSD
    {
        auto [c, cl] = makeCard(QStringLiteral("Display"));
        auto *g = makeForm(cl);
        hzCombo_ = new DeckCombo();
        hzCombo_->setSizeAdjustPolicy(QComboBox::AdjustToMinimumContentsLengthWithIcon);
        hzCombo_->setMinimumContentsLength(9);
        hzCombo_->addItem(QStringLiteral("Current screen"), QStringLiteral("auto"));
        for (QScreen *scr : QGuiApplication::screens()) {
            double r = scr->refreshRate();
            hzCombo_->addItem(QStringLiteral("%1 · %2 Hz").arg(scr->name()).arg(r, 0, 'f', 3),
                              QString::number(r, 'f', 3));
        }
        hzCombo_->addItem(QStringLiteral("Custom…"), QStringLiteral("custom"));

        hzCustom_ = new DeckSpin();
        hzCustom_->setRange(20.0, 1000.0);
        hzCustom_->setDecimals(3);
        hzCustom_->setSuffix(QStringLiteral(" Hz"));

        QString cur = s.value(QStringLiteral("refresh_hz"), QStringLiteral("auto"));
        int idx = hzCombo_->findData(cur);
        if (idx < 0 && cur != QLatin1String("auto")) {
            idx = hzCombo_->count() - 1;
            bool ok = false;
            double v = cur.toDouble(&ok);
            if (ok) hzCustom_->setValue(v);
        }
        hzCombo_->setCurrentIndex(idx >= 0 ? idx : 0);
        hzCustom_->setVisible(hzCombo_->currentData().toString() == QLatin1String("custom"));
        connect(hzCombo_, QOverload<int>::of(&QComboBox::currentIndexChanged), this, [this](int) { onHzChanged(); });
        connect(hzCustom_, QOverload<double>::of(&QDoubleSpinBox::valueChanged), this, [this](double) { save(); });

        auto *hzRow = new QWidget();
        auto *hl = new QHBoxLayout(hzRow);
        hl->setContentsMargins(0, 0, 0, 0);
        hl->addWidget(hzCombo_);
        hl->addWidget(hzCustom_);
        addRow(g, 0, QStringLiteral("Refresh rate"), hzRow);
        cl->addWidget(makeLabel(
            QStringLiteral("Quick caps and hotkey steps follow the display refresh rate."),
            QStringLiteral("muted"), true));
        tGeneral->addWidget(c);
    }

    {
        auto [c, cl] = makeCard(QStringLiteral("On-screen display (Vulkan)"));
        auto *g = makeForm(cl);
        osd_ = new ToggleSwitch(QStringLiteral("Show on cap changes"));
        osd_->setChecked(parseBool(s.value(QStringLiteral("osd"), QStringLiteral("1")), true));
        osdAlways_ = new ToggleSwitch(QStringLiteral("Always show"));
        osdAlways_->setChecked(parseBool(s.value(QStringLiteral("osd_always"), QStringLiteral("0")), false));
        osdSecs_ = new DeckSpin();
        osdSecs_->setRange(0.5, 30.0);
        osdSecs_->setSuffix(QStringLiteral(" s"));
        {
            bool ok = false;
            double os = s.value(QStringLiteral("osd_seconds"), QStringLiteral("2.5")).toDouble(&ok);
            osdSecs_->setValue(ok && os >= 0.5 ? os : 2.5);
        }
        connect(osd_, &QCheckBox::toggled, this, [this](bool) { save(); });
        connect(osdAlways_, &QCheckBox::toggled, this, [this](bool) { save(); });
        connect(osdSecs_, QOverload<double>::of(&QDoubleSpinBox::valueChanged), this, [this](double) { save(); });
        addRow(g, 0, QStringLiteral("OSD"), osd_);
        addRow(g, 1, QString(), osdAlways_);
        addRow(g, 2, QStringLiteral("Visible for"), osdSecs_);
        tOverlay->addWidget(c);
    }

    // --- Background
    {
        auto [c, cl] = makeCard(QStringLiteral("Background limit"));
        cl->addWidget(makeLabel(
            QStringLiteral("Reduce power use when a game loses focus. Each preset can override this limit."),
            QStringLiteral("muted"), true));
        auto *g = makeForm(cl);
        double bgv = s.value(QStringLiteral("background_fps"), QStringLiteral("0")).toDouble();
        bgOn_ = new ToggleSwitch(QStringLiteral("Enabled"));
        bgOn_->setChecked(bgv > 0.0);
        bgVal_ = new DeckSpin();
        bgVal_->setRange(1.0, 1000.0);
        bgVal_->setDecimals(0);
        bgVal_->setSuffix(QStringLiteral(" fps"));
        bgVal_->setValue(bgv > 0.0 ? bgv : 30.0);
        bgVal_->setEnabled(bgOn_->isChecked());
        connect(bgOn_, &QCheckBox::toggled, this, [this](bool on) {
            bgVal_->setEnabled(on);
            save();
        });
        connect(bgVal_, QOverload<double>::of(&QDoubleSpinBox::valueChanged), this, [this](double) { save(); });
        auto *limit = new QWidget;
        auto *row = new QHBoxLayout(limit);
        row->setContentsMargins(0, 0, 0, 0);
        row->setSpacing(14);
        row->addWidget(bgOn_);
        row->addWidget(bgVal_);
        addRow(g, 0, QStringLiteral("When unfocused"), limit);
        tGeneral->insertWidget(2, c);
    }

    // --- Application
    {
        auto [c, cl] = makeCard(QStringLiteral("Application"));
        auto *g = makeForm(cl);
        fontSize_ = new DeckSpin();
        fontSize_->setRange(0.0, 24.0);
        fontSize_->setDecimals(1);
        fontSize_->setSingleStep(0.5);
        fontSize_->setSpecialValueText(QStringLiteral("System size"));
        fontSize_->setSuffix(QStringLiteral(" pt"));
        fontSize_->setValue(s.value(QStringLiteral("gui_font_size"), QStringLiteral("0")).toDouble());
        connect(fontSize_, QOverload<double>::of(&QDoubleSpinBox::valueChanged), this, [this](double) { save(); });
        addRow(g, 0, QStringLiteral("UI text scale"), fontSize_,
               QApplication::font().family());

        tray_ = new ToggleSwitch(QStringLiteral("Close to system tray"));
        tray_->setChecked(parseBool(s.value(QStringLiteral("gui_close_to_tray"), QStringLiteral("0")), false));
        connect(tray_, &QCheckBox::toggled, this, [this](bool) { save(); });
        addRow(g, 1, QStringLiteral("Window"), tray_);

        autostart_ = new ToggleSwitch(QStringLiteral("Start in tray on login"));
        autostart_->setChecked(isAutostartEnabled());
        connect(autostart_, &QCheckBox::toggled, this, &SettingsPage::onAutostartToggled);
        addRow(g, 2, QString(), autostart_);

        cl->addWidget(makeLabel(
            QStringLiteral("The GUI does not need to run: presets are applied by the layer itself. Config: ") + configDir(),
            QStringLiteral("muted"), true));
        tApp->addWidget(c);
    }

    {
        auto [c, cl] = makeCard(QStringLiteral("Game names"));
        cl->addWidget(makeLabel(
            QStringLiteral("Titles come from your Steam library, Faugus / Lutris / Heroic, and a list of ~25 000 "
                           "game executables built from Discord's public game list, then initials of installed "
                           "titles (ffxvi → Final Fantasy XVI). Your process list never leaves this PC."),
            QStringLiteral("muted"), true));
        namesAuto_ = new ToggleSwitch(QStringLiteral("Update automatically each month"));
        namesAuto_->setChecked(parseBool(s.value(QStringLiteral("names_auto"), QStringLiteral("1")), true));
        connect(namesAuto_, &QCheckBox::toggled, this, [this](bool) { save(); });
        cl->addWidget(namesAuto_);
        auto *nr = new QHBoxLayout();
        namesBtn_ = new TactileButton(QStringLiteral("Update game list"));
        namesBtn_->setToolTip(QStringLiteral("Downloads the public list from discord.com once (~13 MB, nothing is uploaded)"));
        connect(namesBtn_, &QPushButton::clicked, win_, &MainWindow::updateNames);
        namesLbl_ = makeLabel({}, QStringLiteral("muted"), true);
        nr->addWidget(namesBtn_);
        nr->addWidget(namesLbl_, 1);
        cl->addLayout(nr);
        tApp->addWidget(c);
    }

    {
        auto [card, column] = makeCard("Version & Updates");
        auto *updater = win_->updater();
        auto *grid = makeForm(column);
        auto *gui = makeLabel("v" + updater->installInfo().guiVersion, "chip");
        auto *layer = makeLabel({}, "good");
        auto *mode = makeLabel({}, "formlabel");
        for (auto *label : {gui, layer, mode}) {
            auto f = label->font();
            applyTabularNums(f);
            label->setFont(f);
            label->setTextFormat(Qt::PlainText);
        }
        addRow(grid, 0, "Running GUI", gui);
        addRow(grid, 1, "Installed layer", layer);
        addRow(grid, 2, "Install mode", mode);
        auto refresh = [=] {
            const auto &info = updater->installInfo();
            layer->setText("● " + layerStatus(info));
            repolish(layer, info.layerMismatch || !info.layerInstalled ? "warning" :
                            info.layerVersion.isEmpty() ? "muted" : "good");
            layer->setToolTip(info.layerManifestPath);
            switch (info.kind) {
            case InstallKind::UserLocal: mode->setText("User (~/.local)"); break;
            case InstallKind::PackageManaged: mode->setText("System (" + info.installPrefix + ")"); break;
            case InstallKind::SourceCheckout: mode->setText("Source checkout"); break;
            case InstallKind::Unknown: mode->setText("Unknown"); break;
            }
        };
        connect(updater, &Updater::installInfoChanged, this, refresh);
        refresh();
        updateAuto_ = new ToggleSwitch("Check GitHub Releases daily (no telemetry)");
        updateAuto_->setObjectName("updateAuto");
        updateAuto_->setChecked(parseBool(s.value("update_auto", "1"), true));
        connect(updateAuto_, &QCheckBox::toggled, this, [this] { save(); });
        column->addWidget(updateAuto_);
        column->addWidget(makeUpdateControls(win_));
        tApp->insertWidget(0, card);
    }

    for (QVBoxLayout *t : {tGeneral, tHotkeys, tOverlay, tApp}) t->addStretch(1);
    refreshNamesInfo();
    onCycleChanged(false);
}

void SettingsPage::onCycleChanged(bool doSave) {
    QString m = cycle_->currentData().toString();
    cycleList_->setEnabled(m == QLatin1String("custom"));
    step_->setEnabled(m == QLatin1String("step"));
    if (doSave) {
        save();
        return;
    }
    QVector<double> vals = win_->hotkeyValues();
    if (!vals.isEmpty()) {
        QStringList parts;
        parts.reserve(vals.size());
        for (double v : vals) parts.append(fmtFps(v));
        cyclePreview_->setText(QStringLiteral("Hotkeys step through: ") + parts.join(QStringLiteral("  ")));
    } else {
        cyclePreview_->setText(QStringLiteral("Hotkeys change the limit by %1 fps.")
                                   .arg(QString::number(step_->value(), 'g')));
    }
}

void SettingsPage::onHzChanged() {
    hzCustom_->setVisible(hzCombo_->currentData().toString() == QLatin1String("custom"));
    save();
}

void SettingsPage::refreshNamesInfo() {
    auto *res = win_->resolver();
    if (res->isUpdating()) {
        namesLbl_->setText(QStringLiteral("downloading…"));
        namesBtn_->setEnabled(false);
        return;
    }
    QFileInfo fi(NameResolver::indexCachePath());
    if (fi.exists()) {
        namesLbl_->setText(QStringLiteral("updated ") + fi.lastModified().date().toString(Qt::ISODate));
    } else if (!res->lastError().isEmpty()) {
        namesLbl_->setText(QStringLiteral("failed: ") + res->lastError());
    } else {
        namesLbl_->setText(QStringLiteral("not downloaded"));
    }
    namesBtn_->setEnabled(true);
}

void SettingsPage::save() {
    SettingsMap s = win_->settingsData();
    for (auto it = hk_.cbegin(); it != hk_.cend(); ++it)
        s.insert(it.key(), it.value()->text());
    s.insert(QStringLiteral("step"), QString::number(step_->value(), 'g'));
    s.insert(QStringLiteral("hotkeys"), hotkeysOn_->isChecked() ? QStringLiteral("1") : QStringLiteral("0"));
    s.insert(QStringLiteral("osd"), osd_->isChecked() ? QStringLiteral("1") : QStringLiteral("0"));
    s.insert(QStringLiteral("osd_always"), osdAlways_->isChecked() ? QStringLiteral("1") : QStringLiteral("0"));
    s.insert(QStringLiteral("osd_seconds"), QString::number(osdSecs_->value(), 'g'));
    s.insert(QStringLiteral("default_enabled"), defEn_->isChecked() ? QStringLiteral("1") : QStringLiteral("0"));
    s.insert(QStringLiteral("default_fps"), QString::number(defFps_->value(), 'g'));
    s.insert(QStringLiteral("default_mode"), kModes[std::clamp(defMode_->currentIndex(), 0, 2)]);
    s.insert(QStringLiteral("background_fps"),
             bgOn_->isChecked() ? QString::number(bgVal_->value(), 'g') : QStringLiteral("0"));

    QString hz = hzCombo_->currentData().toString();
    s.insert(QStringLiteral("refresh_hz"),
             hz == QLatin1String("custom") ? QString::number(hzCustom_->value(), 'f', 3) : hz);

    QString ign = ignore_->text().trimmed();
    if (!ign.isEmpty()) s.insert(QStringLiteral("ignore"), ign);
    else s.remove(QStringLiteral("ignore"));

    s.insert(QStringLiteral("gui_close_to_tray"), tray_->isChecked() ? QStringLiteral("1") : QStringLiteral("0"));
    s.insert("update_auto", updateAuto_->isChecked() ? "1" : "0");
    s.insert(QStringLiteral("names_auto"), namesAuto_->isChecked() ? QStringLiteral("1") : QStringLiteral("0"));

    QString oldFont = win_->settingsData().value(QStringLiteral("gui_font_size"), QStringLiteral("0"));
    s.remove(QStringLiteral("gui_font"));
    s.insert(QStringLiteral("gui_font_size"), QString::number(fontSize_->value(), 'g'));
    s.insert(QStringLiteral("hotkey_cycle"), cycle_->currentData().toString());
    s.insert(QStringLiteral("hotkey_custom_values"), cycleList_->text().trimmed());

    win_->setSettingsData(s);
    win_->settingsChanged();
    if (s.value(QStringLiteral("gui_font_size")) != oldFont)
        applyAppearance(qApp, s);
    onCycleChanged(false);
}

void SettingsPage::onAutostartToggled(bool on) {
    QString err;
    if (!setAutostartEnabled(on, &err)) {
        autostart_->blockSignals(true);
        autostart_->setChecked(!on);
        autostart_->blockSignals(false);
        win_->showToast(QStringLiteral("Could not update autostart: ") + err);
    }
}

void SettingsPage::refreshInstall() {
    win_->updater()->refreshInstallInfo();
    QString found = win_->updater()->installInfo().layerManifestPath;
    installLbl_->setToolTip(found);
    if (!found.isEmpty()) {
        installLbl_->setText(QStringLiteral("<span style='color:#4ee898'>● Installed</span>"));
    } else {
        installLbl_->setText(QStringLiteral(
            "<span style='color:#ffc861'>● Not installed</span>"));
    }
}

void SettingsPage::runScript(const QString &name) {
    QString root = sourceRootDir();
    QString script = root + QLatin1Char('/') + name;
    if (root.isEmpty() || !QFileInfo::exists(script)) {
        win_->showToast(name + " not found");
        return;
    }
    if (!installBtn_->isEnabled()) return;
    auto *proc = new QProcess(this);
    proc->setWorkingDirectory(root);
    proc->setProcessChannelMode(QProcess::MergedChannels);
    installBtn_->setEnabled(false);
    uninstallBtn_->setEnabled(false);
    auto *active = name == "install.sh" ? installBtn_ : uninstallBtn_;
    const QString original = active->text();
    active->setText("Running…");
    auto done = std::make_shared<bool>(false);
    auto finish = [this, active, original, proc, done](bool ok) {
        if (*done) return;
        *done = true;
        active->setText(original);
        installBtn_->setEnabled(true);
        uninstallBtn_->setEnabled(true);
        refreshInstall();
        QString log = QString::fromUtf8(proc->readAll()).trimmed().right(3000);
        if (log.isEmpty() && !ok) log = proc->errorString();
        proc->deleteLater();
        QString message = original + (ok ? " completed" : " failed");
        if (log.isEmpty()) {
            win_->showToast(message);
            return;
        }
        win_->showToast(message, "Details", [this, message, log] {
            auto *box = new QMessageBox(QMessageBox::Information, "Pacer", message, QMessageBox::Ok, this);
            box->setDetailedText(log);
            box->setAttribute(Qt::WA_DeleteOnClose);
            box->setWindowModality(Qt::NonModal);
            box->show();
        }, 8000);
    };
    connect(proc, &QProcess::finished, this, [finish](int code, QProcess::ExitStatus status) {
        finish(status == QProcess::NormalExit && code == 0);
    });
    connect(proc, &QProcess::errorOccurred, this, [finish](QProcess::ProcessError error) {
        if (error == QProcess::FailedToStart) finish(false);
    });
    proc->start("sh", {script});
}

} // namespace pacer
