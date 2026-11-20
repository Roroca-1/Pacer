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

namespace pacer {

SettingsPage::SettingsPage(MainWindow *win, QWidget *parent) : QWidget(parent), win_(win) {
    const auto &s = win_->settingsData();

    auto *outer = new QVBoxLayout(this);
    outer->setContentsMargins(16, 12, 16, 12);
    outer->setSpacing(8);
    outer->addWidget(makeLabel(QStringLiteral("Settings"), QStringLiteral("title")));

    tabs_ = new QTabWidget();
    tabs_->setDocumentMode(true);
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
        g->setColumnMinimumWidth(0, 170);
        g->setColumnStretch(2, 1);
        cl->addLayout(g);
        return g;
    };

    auto addRow = [](QGridLayout *g, int r, const QString &text, QWidget *w, const QString &hint = {}) {
        g->addWidget(makeLabel(text, QStringLiteral("formlabel")), r, 0);
        g->addWidget(w, r, 1);
        if (!hint.isEmpty()) g->addWidget(makeLabel(hint, QStringLiteral("muted")), r, 2);
    };

    QVBoxLayout *tGeneral = makeTab(QStringLiteral("General"));
    QVBoxLayout *tHotkeys = makeTab(QStringLiteral("Hotkeys"));
    QVBoxLayout *tDisplay = makeTab(QStringLiteral("Display && OSD"));
    QVBoxLayout *tBg      = makeTab(QStringLiteral("Background"));
    QVBoxLayout *tApp     = makeTab(QStringLiteral("Application"));

    // --- Installation
    {
        auto [c, cl] = makeCard(QStringLiteral("Installation"));
        installLbl_ = makeLabel({}, QStringLiteral("muted"), true);
        cl->addWidget(installLbl_);
        auto *r = new QHBoxLayout();
        installBtn_ = new QPushButton(QStringLiteral("Install / update"));
        installBtn_->setObjectName(QStringLiteral("primary"));
        connect(installBtn_, &QPushButton::clicked, this, [this]() { runScript(QStringLiteral("install.sh")); });
        uninstallBtn_ = new QPushButton(QStringLiteral("Uninstall"));
        uninstallBtn_->setObjectName(QStringLiteral("danger"));
        connect(uninstallBtn_, &QPushButton::clicked, this, [this]() { runScript(QStringLiteral("uninstall.sh")); });
        r->addWidget(installBtn_);
        r->addWidget(uninstallBtn_);
        r->addStretch(1);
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
        auto [c, cl] = makeCard(QStringLiteral("Programs without a preset"));
        auto *g = makeForm(cl);
        defEn_ = new QCheckBox(QStringLiteral("Limit every game by default"));
        defEn_->setChecked(parseBool(s.value(QStringLiteral("default_enabled")), false));
        defFps_ = new QDoubleSpinBox();
        defFps_->setRange(FPS_MIN, FPS_MAX);
        defFps_->setSuffix(QStringLiteral(" fps"));
        {
            bool ok = false;
            double df = s.value(QStringLiteral("default_fps"), QStringLiteral("60")).toDouble(&ok);
            defFps_->setValue(ok && df >= FPS_MIN ? df : 60.0);
        }
        defMode_ = new QComboBox();
        defMode_->addItems({QStringLiteral("Smooth"), QStringLiteral("Low latency"), QStringLiteral("Balanced")});
        int dmi = kModes.indexOf(normalizeMode(s.value(QStringLiteral("default_mode"), QStringLiteral("smooth"))));
        defMode_->setCurrentIndex(dmi >= 0 ? dmi : 0);
        ignore_ = new QLineEdit(s.value(QStringLiteral("ignore")));
        ignore_->setPlaceholderText(QStringLiteral("built-in: desktop shell, browsers, OBS, Discord…"));

        connect(defEn_, &QCheckBox::toggled, this, [this](bool) { save(); });
        connect(defFps_, QOverload<double>::of(&QDoubleSpinBox::valueChanged), this, [this](double) { save(); });
        connect(defMode_, QOverload<int>::of(&QComboBox::currentIndexChanged), this, [this](int) { save(); });
        connect(ignore_, &QLineEdit::editingFinished, this, [this]() { save(); });

        addRow(g, 0, QStringLiteral("Default"), defEn_);
        addRow(g, 1, QStringLiteral("Default / new preset limit"), defFps_);
        addRow(g, 2, QStringLiteral("Default method"), defMode_);
        addRow(g, 3, QStringLiteral("Never hook (comma-separated keys)"), ignore_);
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
            e->setMinimumWidth(300);
            connect(e, &HotkeyEdit::changed, this, &SettingsPage::save);
            addRow(g, i, QString::fromUtf8(kHkSpecs[i].second), e);
            hk_.insert(k, e);
        }
        hotkeysOn_ = new QCheckBox(QStringLiteral("Enabled"));
        hotkeysOn_->setChecked(parseBool(s.value(QStringLiteral("hotkeys"), QStringLiteral("1")), true));
        connect(hotkeysOn_, &QCheckBox::toggled, this, [this](bool) { save(); });
        addRow(g, 4, QStringLiteral("Hotkeys"), hotkeysOn_);
        tHotkeys->addWidget(c);
    }

    {
        auto [c, cl] = makeCard(QStringLiteral("Increase / decrease steps through"));
        auto *g = makeForm(cl);
        cycle_ = new QComboBox();
        cycle_->addItem(QStringLiteral("Quick presets (from refresh rate)"), QStringLiteral("presets"));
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

        step_ = new QDoubleSpinBox();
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
        hzCombo_ = new QComboBox();
        hzCombo_->addItem(QStringLiteral("Auto (screen of this window)"), QStringLiteral("auto"));
        for (QScreen *scr : QGuiApplication::screens()) {
            double r = scr->refreshRate();
            hzCombo_->addItem(QStringLiteral("%1 · %2 Hz").arg(scr->name()).arg(r, 0, 'f', 3),
                              QString::number(r, 'f', 3));
        }
        hzCombo_->addItem(QStringLiteral("Custom…"), QStringLiteral("custom"));

        hzCustom_ = new QDoubleSpinBox();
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
            QStringLiteral("Quick buttons and hotkey presets are FPS values that divide evenly into this "
                           "refresh rate (plus 2× / 4× for high frame rates)."),
            QStringLiteral("muted"), true));
        tDisplay->addWidget(c);
    }

    {
        auto [c, cl] = makeCard(QStringLiteral("On-screen display (Vulkan)"));
        auto *g = makeForm(cl);
        osd_ = new QCheckBox(QStringLiteral("Show when the limit changes"));
        osd_->setChecked(parseBool(s.value(QStringLiteral("osd"), QStringLiteral("1")), true));
        osdAlways_ = new QCheckBox(QStringLiteral("Always show"));
        osdAlways_->setChecked(parseBool(s.value(QStringLiteral("osd_always"), QStringLiteral("0")), false));
        osdSecs_ = new QDoubleSpinBox();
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
        tDisplay->addWidget(c);
    }

    // --- Background
    {
        auto [c, cl] = makeCard(QStringLiteral("Background limit"));
        cl->addWidget(makeLabel(
            QStringLiteral("Lower the limit while a game window is not focused (alt-tabbed) to save power and "
                           "heat. Applies to programs with a preset; can be overridden per preset. "
                           "X11 / XWayland / Proton games."),
            QStringLiteral("muted"), true));
        auto *g = makeForm(cl);
        double bgv = s.value(QStringLiteral("background_fps"), QStringLiteral("0")).toDouble();
        bgOn_ = new QCheckBox(QStringLiteral("Enabled"));
        bgOn_->setChecked(bgv > 0.0);
        bgVal_ = new QDoubleSpinBox();
        bgVal_->setRange(1.0, 1000.0);
        bgVal_->setDecimals(0);
        bgVal_->setSuffix(QStringLiteral(" fps"));
        bgVal_->setValue(bgv > 0.0 ? bgv : 30.0);
        connect(bgOn_, &QCheckBox::toggled, this, [this](bool) { save(); });
        connect(bgVal_, QOverload<double>::of(&QDoubleSpinBox::valueChanged), this, [this](double) { save(); });
        addRow(g, 0, QStringLiteral("Background limit"), bgOn_);
        addRow(g, 1, QStringLiteral("Limit to"), bgVal_);
        tBg->addWidget(c);
    }

    // --- Application
    {
        auto [c, cl] = makeCard(QStringLiteral("Application"));
        auto *g = makeForm(cl);
        fontSize_ = new QDoubleSpinBox();
        fontSize_->setRange(0.0, 24.0);
        fontSize_->setDecimals(1);
        fontSize_->setSingleStep(0.5);
        fontSize_->setSpecialValueText(QStringLiteral("System size"));
        fontSize_->setSuffix(QStringLiteral(" pt"));
        fontSize_->setValue(s.value(QStringLiteral("gui_font_size"), QStringLiteral("0")).toDouble());
        connect(fontSize_, QOverload<double>::of(&QDoubleSpinBox::valueChanged), this, [this](double) { save(); });
        addRow(g, 0, QStringLiteral("Font size"), fontSize_,
               QStringLiteral("font: ") + QApplication::font().family());

        tray_ = new QCheckBox(QStringLiteral("Close to system tray"));
        tray_->setChecked(parseBool(s.value(QStringLiteral("gui_close_to_tray"), QStringLiteral("0")), false));
        connect(tray_, &QCheckBox::toggled, this, [this](bool) { save(); });
        addRow(g, 1, QStringLiteral("Window"), tray_);

        autostart_ = new QCheckBox(QStringLiteral("Start in tray on login"));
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
        namesAuto_ = new QCheckBox(QStringLiteral("Download the game list automatically (first run, then monthly)"));
        namesAuto_->setChecked(parseBool(s.value(QStringLiteral("names_auto"), QStringLiteral("1")), true));
        connect(namesAuto_, &QCheckBox::toggled, this, [this](bool) { save(); });
        cl->addWidget(namesAuto_);
        auto *nr = new QHBoxLayout();
        namesBtn_ = new QPushButton(QStringLiteral("Update game list"));
        namesBtn_->setToolTip(QStringLiteral("Downloads the public list from discord.com once (~13 MB, nothing is uploaded)"));
        connect(namesBtn_, &QPushButton::clicked, win_, &MainWindow::updateNames);
        namesLbl_ = makeLabel({}, QStringLiteral("muted"));
        nr->addWidget(namesBtn_);
        nr->addWidget(namesLbl_, 1);
        cl->addLayout(nr);
        tApp->addWidget(c);
    }

    for (QVBoxLayout *t : {tGeneral, tHotkeys, tDisplay, tBg, tApp}) t->addStretch(1);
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
        QMessageBox::warning(this, QStringLiteral("Pacer"), QStringLiteral("Could not update autostart: ") + err);
    }
}

void SettingsPage::refreshInstall() {
    QString found = findInstalledLayerManifest();
    if (!found.isEmpty()) {
        installLbl_->setText(QStringLiteral("<span style='color:%1'>● Installed</span> — %2")
                                 .arg(QString::fromLatin1(kAccent), found.toHtmlEscaped()));
    } else {
        installLbl_->setText(QStringLiteral(
            "<span style='color:#ffb454'>● Vulkan layer not installed</span> — "
            "games are not limited until it is installed."));
    }
}

void SettingsPage::runScript(const QString &name) {
    QString root = sourceRootDir();
    QString script = root + QLatin1Char('/') + name;
    if (root.isEmpty() || !QFileInfo::exists(script)) {
        QMessageBox::warning(this, QStringLiteral("Pacer"), script + QStringLiteral(" not found"));
        return;
    }
    QProcess proc;
    proc.start(QStringLiteral("sh"), {script});
    proc.waitForFinished(120000);
    refreshInstall();
    QString out = QString::fromUtf8(proc.readAllStandardOutput() + proc.readAllStandardError());
    if (out.size() > 3000) out = out.right(3000);
    if (out.isEmpty()) out = QStringLiteral("done");
    if (proc.exitStatus() == QProcess::NormalExit && proc.exitCode() == 0)
        QMessageBox::information(this, QStringLiteral("Pacer"), out);
    else
        QMessageBox::warning(this, QStringLiteral("Pacer"), out);
}

} // namespace pacer
