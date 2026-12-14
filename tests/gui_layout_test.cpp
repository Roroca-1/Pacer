// Headless Qt6 GUI layout & functional check (replaces tests/gui_layout.py).
// Runs with QT_QPA_PLATFORM=offscreen in an isolated build/guitest sandbox.
#include "../gui_cpp/config.h"
#include "../gui_cpp/graph.h"
#include "../gui_cpp/preset_page.h"
#include "../gui_cpp/settings_page.h"
#include "../gui_cpp/widgets.h"
#include "../gui_cpp/window.h"

#include "../layer/src/shm.h"
#include <QApplication>
#include <QFile>
#include <QProcess>
#include <QJsonDocument>
#include <QJsonObject>
#include <QTemporaryDir>
#include <cstring>
#include <sys/file.h>
#include <QComboBox>
#include <QDir>
#include <QDoubleSpinBox>
#include <QEvent>
#include <QKeyEvent>
#include <QLabel>
#include <QLineEdit>
#include <QListWidget>
#include <QMouseEvent>
#include <QPushButton>
#include <QScrollArea>
#include <QScrollBar>
#include <QSplitter>
#include <QStackedWidget>
#include <QTabWidget>
#include <QTimer>

#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <unistd.h>

using namespace pacer;

// The application locates scripts relative to its executable. Run a copy alongside
// two harmless fixtures so neither button can run the real installation scripts.
static int checkScripts(const QString &sandbox) {
    if (sourceRootDir() != sandbox || !sandbox.startsWith(QDir::currentPath() + "/build/guitest/scripts-"))
        return 1;
    MainWindow window;
    window.show();
    window.openSettings();
    QApplication::processEvents();
    auto *install = window.settingsPage()->findChild<QPushButton *>("primary");
    auto *uninstall = window.settingsPage()->findChild<QPushButton *>("danger");
    auto *toast = window.findChild<ToastBanner *>();
    if (!install || !uninstall || !toast) return 1;
    for (auto *button : {install, uninstall}) {
        QString title = button->text();
        button->click();
        if (button->text() != "Running…" || install->isEnabled() || uninstall->isEnabled()) return 1;
        auto *process = window.settingsPage()->findChild<QProcess *>();
        if (!process) return 1;
        QEventLoop loop;
        QObject::connect(process, &QProcess::finished, &loop, &QEventLoop::quit);
        QTimer::singleShot(3000, &loop, &QEventLoop::quit);
        loop.exec();
        if (!install->isEnabled() || !uninstall->isEnabled() || button->text() != title ||
            !toast->isVisible() || QApplication::activeModalWidget()) return 1;
        auto *message = toast->findChild<QLabel *>();
        if (!message || message->text() != title + (button == install ? " completed" : " failed")) return 1;
        QApplication::sendPostedEvents(nullptr, QEvent::DeferredDelete);
    }
    return 0;
}

static bool runScriptFixtures(const QString &tmp) {
    QTemporaryDir dir(tmp + "/scripts-XXXXXX");
    if (!dir.isValid()) return false;
    const QString exe = dir.filePath("test");
    if (!QFile::copy(selfExePath(), exe)) return false;
    for (const QString &script : {QString("install.sh"), QString("uninstall.sh")}) {
        QFile file(dir.filePath(script));
        if (!file.open(QFile::WriteOnly | QFile::NewOnly)) return false;
        if (file.write(script == "install.sh" ? "echo installed\nexit 0\n" : "echo failed >&2\nexit 1\n") < 0)
            return false;
    }
    return QProcess::execute(exe, {"--check-scripts", dir.path()}) == 0;
}

int main(int argc, char **argv) {
    char cwd[4096];
    if (!::getcwd(cwd, sizeof cwd)) return 1;
    QString tmp = QString::fromLocal8Bit(cwd) + QStringLiteral("/build/guitest");
    bool fixture = argc == 3 && std::strcmp(argv[1], "--check-scripts") == 0;
    if (fixture) tmp += "/script-test";
    QDir(tmp + QStringLiteral("/cfg")).removeRecursively();
    QDir().mkpath(tmp + QStringLiteral("/cfg/presets"));
    QDir().mkpath(tmp + QStringLiteral("/state/run"));
    QDir().mkpath(tmp + QStringLiteral("/cache"));
    QDir().mkpath(tmp + QStringLiteral("/xdg"));

    qputenv("PACER_CONFIG_DIR", (tmp + QStringLiteral("/cfg")).toLocal8Bit());
    qputenv("PACER_STATE_DIR", (tmp + QStringLiteral("/state")).toLocal8Bit());
    qputenv("XDG_CACHE_HOME", (tmp + QStringLiteral("/cache")).toLocal8Bit());
    qputenv("XDG_CONFIG_HOME", (tmp + QStringLiteral("/xdg")).toLocal8Bit());
    if (!std::getenv("QT_QPA_PLATFORM")) qputenv("QT_QPA_PLATFORM", "offscreen");
    qputenv("PACER_NO_DOWNLOAD", "1");
    qputenv("PACER_NO_UPDATE_CHECK", "1");
    qputenv("XDG_DATA_HOME", (tmp + "/share").toUtf8());
    qputenv("XDG_DATA_DIRS", (tmp + "/share").toUtf8());
    qputenv("PACER_UPDATE_PREFIX", (tmp + "/sandbox").toUtf8());
    const QString manifestDir = tmp + "/share/vulkan/implicit_layer.d";
    QDir().mkpath(manifestDir);
    QDir().mkpath(tmp + "/sandbox/lib/pacer/x86_64");
    QFile manifest(manifestDir + "/pacer.x86_64.json");
    QFile marker(tmp + "/sandbox/lib/pacer/VERSION");
    if (!manifest.open(QFile::WriteOnly) || !marker.open(QFile::WriteOnly)) return 1;
    manifest.write(QJsonDocument(QJsonObject{{"layer", QJsonObject{
        {"library_path", tmp + "/sandbox/lib/pacer/x86_64/libVkLayer_pacer.so"}}}}).toJson());
    manifest.close();
    marker.write(PACER_VERSION);
    marker.close();

    QApplication app(argc, argv);
    app.setStyle(new PacerStyle());
    applyAppearance(&app, loadSettings());
    if (fixture) return checkScripts(QString::fromLocal8Bit(argv[2]));
    if (!runScriptFixtures(tmp)) {
        std::printf("FAIL: async install/uninstall feedback\n");
        return 1;
    }
    std::printf("async script fixtures: success and failure passed\n");

    Preset cs2;
    cs2.key = QStringLiteral("cs2");
    cs2.name = QStringLiteral("Counter-Strike 2");
    cs2.fps = 237.0;
    cs2.mode = QStringLiteral("latency");
    cs2.save();

    MainWindow w;
    w.show();

    int fails = 0;

    auto checkLayout = [&](const QString &tag) {
        app.processEvents();
        int bad = 0;
        QWidget *page = w.stack()->currentWidget();
        for (QWidget *wd : page->findChildren<QWidget *>()) {
            if (!wd->isVisible()) continue;
            auto *lbl = qobject_cast<QLabel *>(wd);
            auto *btn = qobject_cast<QPushButton *>(wd);
            if (!lbl && !btn) continue;
            bool ww = lbl && lbl->wordWrap();
            QSize sh = ww ? wd->minimumSizeHint() : wd->sizeHint();
            QSize g = wd->size();
            if ((sh.width() > g.width() + 2 && !ww) || sh.height() > g.height() + 2) {
                QString txt = lbl ? lbl->text().left(40) : btn->text().left(40);
                std::printf("[%s] CLIPPED %s '%s' hint=%dx%d got=%dx%d\n",
                            tag.toUtf8().constData(),
                            wd->metaObject()->className(),
                            txt.toUtf8().constData(),
                            sh.width(), sh.height(), g.width(), g.height());
                ++bad;
            }
        }
        QScrollArea *sa = nullptr;
        if (page == w.settingsPage())
            sa = qobject_cast<QScrollArea *>(w.settingsPage()->tabs()->currentWidget());
        else
            sa = page->findChild<QScrollArea *>();
        if (sa && sa->widget()) {
            int hscroll = sa->horizontalScrollBar()->maximum();
            std::printf("[%s] content %dx%d viewport %dx%d hscroll=%d\n",
                        tag.toUtf8().constData(),
                        sa->widget()->sizeHint().width(), sa->widget()->sizeHint().height(),
                        sa->viewport()->width(), sa->viewport()->height(), hscroll);
            if (hscroll > 0) {
                std::printf("[%s] FAIL horizontal overflow hscroll=%d\n", tag.toUtf8().constData(), hscroll);
                ++bad;
            }
        }
        std::printf("[%s] clipped=%d\n", tag.toUtf8().constData(), bad);
        fails += bad;
    };

    QTimer::singleShot(100, &app, [&]() {
        checkLayout(QStringLiteral("welcome"));
        w.selectKey(QStringLiteral("cs2"));
        app.processEvents();

        w.presetPage()->updateRefresh(240.0);
        w.settingsData().insert(QStringLiteral("refresh_hz"), QStringLiteral("540.000"));
        w.settingsChanged();
        bool has135 = false;
        for (QPushButton *b : w.presetPage()->quickButtons())
            if (b->text() == QLatin1String("135")) has135 = true;
        if (!has135) {
            std::printf("FAIL: 540Hz quick presets missing 135 FPS!\n");
            ++fails;
        }
        auto *fpsLe = w.presetPage()->fpsSpin()->findChild<QLineEdit *>();
        if (!fpsLe || fpsLe->width() < 100) {
            std::printf("FAIL: fps spinbox internal lineEdit clipped (width=%d)\n", fpsLe ? fpsLe->width() : -1);
            ++fails;
        }
        std::printf("title: %s | quick@540 count=%d (has135=%d) | fps_le_w=%d | vrr=%g\n",
                    w.presetPage()->titleLabel()->text().toUtf8().constData(),
                    int(w.presetPage()->quickButtons().size()), int(has135),
                    fpsLe ? fpsLe->width() : -1,
                    w.presetPage()->vrrButton()->property("fps").toDouble());
        checkLayout(QStringLiteral("preset"));

        auto expect = [&](bool passed, const char *what) {
            if (passed) return;
            std::printf("FAIL: %s\n", what);
            ++fails;
        };
        auto settle = [&] {
            for (int i = 0; i < 4; ++i) app.processEvents();
        };
        auto screenshot = [&](const QString &name) {
            settle();
            expect(w.grab().save(tmp + "/" + name + ".png"), "saving screenshot");
        };
        auto containsKey = [](QListWidget *list, const QString &key) {
            for (int i = 0; i < list->count(); ++i)
                if (list->item(i)->data(kRoleKey).toString() == key) return true;
            return false;
        };
        expect(!motionEnabled() && animDuration(180) == 0, "offscreen motion");
        w.splitter()->setSizes({196,819});
        w.filterCombo()->setCurrentIndex(1);
        settle();
        expect(w.splitter()->sizes().first() == 196 &&
               w.filterCombo()->width() >= w.filterCombo()->sizeHint().width(), "narrow rail filter clipped");
        w.filterCombo()->setCurrentIndex(0);
        w.splitter()->setSizes({220,795});
        settle();
        auto *page = w.presetPage();
        auto activeCaps = [&] {
            QStringList caps;
            for (auto *b : page->quickButtons())
                if (b->property("active").toBool()) caps.append(b->text());
            if (page->vrrButton()->property("active").toBool()) caps.append("VRR");
            return caps;
        };
        page->fpsSpin()->setValue(135.4);
        expect(activeCaps() == QStringList{"135"}, "active cap within tolerance");
        page->fpsSpin()->setValue(135.5);
        expect(activeCaps().isEmpty(), "non-divisor clears active cap");
        page->vrrButton()->click();
        expect(activeCaps() == QStringList{"VRR"}, "VRR cap selection");
        int panelHeight = -1;
        for (const auto &mode : kModes) {
            auto *card = page->findChild<MethodCard *>(mode);
            expect(card, "missing method card");
            if (!card) continue;
            card->click();
            page->flushSave();
            settle();
            auto disk = Preset::load(cs2.key);
            expect(disk && disk->mode == mode && card->isChecked(), "method save");
            int h = card->parentWidget()->height();
            if (panelHeight < 0) panelHeight = h;
            expect(h == panelHeight, "method selection moved panel");
        }

        // Exercise the same file lock, status mapping, and exit path as a game.
        page->fpsSpin()->setValue(60);
        page->presentCombo()->setCurrentIndex(2);
        page->flushSave();
        for (const auto &game : {QString("Hades II"), QString("Hollow Knight"), QString("Portal 2")}) {
            Preset pr;
            pr.key = sanitizeKey(game);
            pr.name = game;
            pr.fps = game == "Portal 2" ? 120 : 90;
            pr.enabled = game != "Hades II";
            expect(pr.save(), "fixture preset");
        }
        pacer_shm shm{};
        shm.magic = PACER_SHM_MAGIC;
        shm.version = PACER_SHM_VERSION;
        shm.pid = 316961;
        shm.api = 1;
        std::strcpy(shm.key, "cs2");
        std::strcpy(shm.exe, "cs2.exe");
        shm.enabled = shm.has_preset = 1;
        shm.fps_target = 60;
        shm.present_mode = 1;
        shm.mode = 2;
        shm.width = 2560;
        shm.height = 1440;
        shm.heartbeat = 42;
        shm.stat_n = shm.stat_s_n = shm.frames = 38720;
        shm.stat_hitches = 2;
        double target = 1000. / 60;
        shm.stat_target_ms = target;
        shm.stat_sum = shm.stat_s_sum = target * shm.stat_n;
        shm.stat_sumsq = (target * target + .31*.31) * shm.stat_n;
        shm.stat_s_sumsq = (target * target + .16*.16) * shm.stat_n;
        shm.stat_abs_dev = .24 * shm.stat_n;
        for (int i = 0; i < PACER_RING; ++i) {
            double noise = .44*std::sin(i*2.5) + .22*std::cos(i*.61);
            double spike = i%57 == 0 ? 3.7 : i%57 == 1 ? -3.7 : 0;
            shm.frametime_ms[i] = target + noise + spike;
            shm.wait_ms[i] = 10 + 2*std::sin(i*.08) + noise;
        }
        QFile game(runDir() + "/fixture.shm");
        if (!game.open(QFile::ReadWrite | QFile::Truncate) ||
            ::flock(game.handle(), LOCK_EX | LOCK_NB) ||
            game.write(reinterpret_cast<const char *>(&shm), sizeof shm) != sizeof shm || !game.flush()) {
            expect(false, "could not publish synthetic status");
            app.quit();
            return;
        }
        w.refresh(true, false);
        settle();
        expect(containsKey(w.runList(), cs2.key) && !containsKey(w.presetList(), cs2.key),
               "live key must appear only in LIVE");
        expect(w.runList()->currentItem() && w.runList()->currentItem()->isSelected(), "live selection");
        const auto *fixture = w.liveFor(cs2.key);
        if (!fixture) {
            expect(false, "synthetic status unreadable");
            app.quit();
            return;
        }
        LiveStatus live = *fixture;
        auto *graph = page->graphWidget();
        auto *scope = page->findChild<QFrame *>("scopeCard");
        auto *hud = page->findChild<QLabel *>("hud");
        auto *telemetry = page->findChild<QWidget *>("telemetry");
        page->updateLive(nullptr);
        page->updateLive(&live);
        settle();
        expect(scope && scope->property("live").toBool() && telemetry && telemetry->isVisible() &&
               hud && hud->text() == "60.0" && graph->isVisible() && graph->height() >= 124, "live HUD");
        expect(w.fastTimer()->isActive(), "live graph timer");
        checkLayout("live");
        screenshot("shot_live");
        auto *footer = w.findChild<QPushButton *>("version");
        auto *pop = w.findChild<UpdatePopover *>("updatePopover");
        auto *updates = w.updater();
        auto checkPopup = [&] {
            settle();
            expect(pop && pop->isVisible() && w.rect().contains(pop->geometry()) &&
                   pop->geometry().bottom() < footer->mapTo(&w, QPoint()).y(), "popover anchored inside window");
            for (auto *child : pop->findChildren<QWidget *>()) {
                if (!child->isVisible()) continue;
                auto *label = qobject_cast<QLabel *>(child);
                if (!label && !qobject_cast<QPushButton *>(child)) continue;
                QSize hint = child->sizeHint();
                if (label && label->wordWrap()) hint = {0, label->heightForWidth(label->width())};
                expect(hint.width() <= child->width() + 2 && hint.height() <= child->height() + 2 &&
                       pop->rect().contains(QRect(child->mapTo(pop, QPoint()), child->size())),
                       "popover label or button clipped");
            }
        };
        if (!pop || !footer) {
            expect(false, "missing update controls");
            return app.quit();
        }
        footer->click();
        checkPopup();
        QKeyEvent esc(QEvent::KeyPress, Qt::Key_Escape, Qt::NoModifier);
        app.sendEvent(&w, &esc);
        expect(!pop->isVisible(), "Escape dismisses updates");
        QFile json(tmp + "/release.json");
        expect(json.open(QFile::WriteOnly), "open sandbox release");
        json.write(R"({"tag_name":"v9.9.9","body":"Improved frame pacing and a clearer live graph for high refresh rate displays.","tarball_url":"https://codeload.github.com/Roroca-1/Pacer/tar.gz/v9.9.9"})");
        json.close();
        qputenv("PACER_UPDATE_URL", QUrl::fromLocalFile(json.fileName()).toEncoded());
        qunsetenv("PACER_NO_UPDATE_CHECK");
        for (auto *kind : {"UserLocal", "PackageManaged"}) {
            bool user = !std::strcmp(kind, "UserLocal");
            qputenv("PACER_INSTALL_KIND_OVERRIDE", kind);
            QEventLoop loop;
            QObject::connect(updates, &Updater::stateChanged, &loop, [&] {
                if (updates->state() != Updater::State::Checking) loop.quit();
            });
            updates->checkForUpdates();
            QTimer::singleShot(3000, &loop, &QEventLoop::quit);
            if (updates->state() == Updater::State::Checking) loop.exec();
            expect(updates->state() == Updater::State::Available && updates->canInstall() == user &&
                   footer->property("update").toBool() &&
                   footer->findChild<QLabel *>("versionStatus")->text() == "Update ●", "update badge and mode");
            footer->click();
            checkPopup();
            auto *primary = pop->findChild<QPushButton *>("primary");
            expect(user ? primary && primary->text() == "Update to v9.9.9" :
                          !primary && pop->findChild<QPushButton *>("updateAction")->text() == "Copy command",
                   "install action matches mode");
            if (user) screenshot("shot_update_popover");
            footer->click();
            expect(!pop->isVisible(), "toggle closes update popover");
            w.openSettings();
            w.settingsPage()->tabs()->setCurrentIndex(3);
            settle();
            checkLayout(QString("updates/") + kind);
            if (user) screenshot("shot_settings_app");
            w.splitter()->setSizes({440,575});
            settle();
            checkLayout(QString("updates/wide/") + kind);
            w.resize(900,560);
            settle();
            checkLayout(QString("updates/minimum/") + kind);
            footer->click();
            checkPopup();
            w.hide();
            settle();
            expect(!pop->isVisible() && !w.slowTimer()->isActive() && !w.fastTimer()->isActive(),
                   "popover and timers stopped on hide");
            for (auto *a : pop->findChildren<QAbstractAnimation *>())
                expect(a->state() == QAbstractAnimation::Stopped, "hidden animation still running");
            w.resize(1020,680);
            w.splitter()->setSizes({220,795});
            w.show();
            w.activateWindow();
            w.selectKey(cs2.key);
            settle();
        }
        qputenv("PACER_NO_UPDATE_CHECK", "1");
        qunsetenv("PACER_INSTALL_KIND_OVERRIDE");
        qunsetenv("PACER_UPDATE_URL");
        updates->checkForUpdates();
        expect(updates->state() == Updater::State::Error, "manual checks suppressed");
        page->updateLive(&live);
        settle();
        auto plain = graph->grab().toImage();
        for (int x : {graph->width()/2, graph->width()-11}) {
            QPoint pos(x, 45);
            QMouseEvent move(QEvent::MouseMove, pos, graph->mapToGlobal(pos),
                             Qt::NoButton, Qt::NoButton, Qt::NoModifier);
            app.sendEvent(graph, &move);
            expect(graph->grab().toImage() != plain, "scrub readout did not paint");
        }
        QEvent leave(QEvent::Leave);
        app.sendEvent(graph, &leave);
        expect(graph->grab().toImage() == plain, "scrub readout persisted after leave");
        page->graphRateCombo()->setCurrentIndex(0);
        expect(!w.fastTimer()->isActive() && !graph->isVisible() && hud && hud->isVisible(), "live graph off");
        page->graphRateCombo()->setCurrentIndex(5);
        QWidget other;
        other.show();
        other.activateWindow();
        settle();
        expect(!w.isActiveWindow() && w.fastTimer()->interval() >= 100 && w.slowTimer()->interval() == 5000,
               "unfocused timer intervals");
        other.hide();
        w.activateWindow();
        settle();
        expect(w.fastTimer()->interval() == 16 && w.slowTimer()->interval() == 2000, "active timer intervals");
        page->graphRateCombo()->setCurrentIndex(3);
        w.showMinimized();
        settle();
        expect(!w.fastTimer()->isActive() && !w.slowTimer()->isActive(), "minimized live timers");
        w.showNormal();
        w.activateWindow();
        settle();
        expect(w.fastTimer()->isActive() && w.slowTimer()->isActive(), "timer restart");
        w.resize(900, 560);
        w.splitter()->setSizes({440,455});
        settle();
        checkLayout("live_minimum");
        expect(fpsLe && fpsLe->width() >= 100, "narrow editor clipped");
        page->updateLive(nullptr);
        settle();
        expect(!graph->isVisible() && telemetry && !telemetry->isVisible() && scope &&
               !scope->property("live").toBool() && scope->height() < 124, "offline collapse");
        game.close();
        w.refresh(false, false);
        expect(!containsKey(w.runList(), cs2.key) && containsKey(w.presetList(), cs2.key) &&
               !w.fastTimer()->isActive(), "exited game returns to presets");
        w.resize(1020,680);
        w.splitter()->setSizes({220,795});
        settle();
        screenshot("shot_offline");

        auto *hold = page->findChild<HoldDeleteButton *>();
        auto *toast = w.findChild<ToastBanner *>();
        auto *undo = w.findChild<QPushButton *>("toastAction");
        expect(hold && toast && undo, "delete and undo controls");
        if (hold && toast && undo) {
            auto before = readKv(cs2.path());
            auto wait = [](int ms) {
                QEventLoop loop;
                QTimer::singleShot(ms, &loop, &QEventLoop::quit);
                loop.exec();
            };
            QPoint center = hold->rect().center();
            QMouseEvent down(QEvent::MouseButtonPress, center, hold->mapToGlobal(center),
                             Qt::LeftButton, Qt::LeftButton, Qt::NoModifier);
            QMouseEvent up(QEvent::MouseButtonRelease, center, hold->mapToGlobal(center),
                           Qt::LeftButton, Qt::NoButton, Qt::NoModifier);
            app.sendEvent(hold, &down);
            wait(80);
            app.sendEvent(hold, &up);
            wait(1080);
            expect(readKv(cs2.path()) == before && !toast->isVisible(), "early release deleted preset");
            hold->setFocus();
            QKeyEvent press(QEvent::KeyPress, Qt::Key_Return, Qt::NoModifier);
            QKeyEvent release(QEvent::KeyRelease, Qt::Key_Return, Qt::NoModifier);
            app.sendEvent(hold, &press);
            wait(1150);
            app.sendEvent(hold, &release);
            settle();
            expect(!Preset::load(cs2.key) && !page->preset() && toast->isVisible() &&
                   undo->isVisible() && undo->text() == "Undo", "confirmed hold");
            checkLayout("deleted");
            expect(w.rect().contains(toast->geometry()), "toast outside window");
            w.hide();
            settle();
            expect(!w.fastTimer()->isActive() && !w.slowTimer()->isActive(), "hidden timers with pending Undo");
            w.show();
            w.activateWindow();
            settle();
            expect(toast->isVisible() && undo->isVisible(), "pending Undo lost on hide");
            undo->click();
            settle();
            expect(readKv(cs2.path()) == before && page->preset() && page->preset()->key == cs2.key &&
                   !toast->isVisible(), "undo did not exactly restore preset");
        }
        QKeyEvent shortcut(QEvent::KeyPress, Qt::Key_Comma, Qt::ControlModifier);
        app.sendEvent(&w, &shortcut);
        settle();
        expect(w.stack()->currentWidget() == w.settingsPage(), "Ctrl+, shortcut");
        screenshot("shot_settings");
        auto *version = w.findChild<QPushButton *>("version");
        if (version) version->click();
        settle();
        auto *popup = w.findChild<UpdatePopover *>("updatePopover");
        expect(popup && popup->isVisible(), "footer opens updates");
        if (popup) {
            for (auto *b : popup->findChildren<QPushButton *>())
                if (b->isVisible() && b->text() == "Settings") b->click();
        }
        auto *settingsTabs = w.settingsPage()->tabs();
        expect(version && version->text() == QStringLiteral("v" PACER_VERSION) &&
               settingsTabs->count() == 4 && settingsTabs->currentIndex() == 3 &&
               settingsTabs->tabText(1) == "Hotkeys", "version and settings navigation");
        w.resize(900,560);
        w.splitter()->setSizes({440,455});
        for (int i = 0; i < settingsTabs->count(); ++i) {
            settingsTabs->setCurrentIndex(i);
            settle();
            checkLayout("minimum/" + settingsTabs->tabText(i));
        }
        w.resize(1020,680);
        w.splitter()->setSizes({220,795});
        w.selectKey(cs2.key);
        settle();

        // Verify FPS > 1000 save
        w.presetPage()->fpsSpin()->setValue(4000.0);
        w.presetPage()->flushSave();
        auto loaded = Preset::load(QStringLiteral("cs2"));
        if (!loaded || std::fabs(loaded->fps - 4000.0) > 0.01) {
            std::printf("FAIL: saved fps != 4000\n");
            ++fails;
        }

        // Verify bg override
        w.presetPage()->bgCombo()->setCurrentIndex(2);
        w.presetPage()->bgFpsSpin()->setValue(40.0);
        w.presetPage()->flushSave();
        loaded = Preset::load(QStringLiteral("cs2"));
        if (!loaded || loaded->extra.value(QStringLiteral("background_fps")) != QLatin1String("40")) {
            std::printf("FAIL: background_fps not saved\n");
            ++fails;
        }

        // Verify zero-wakeup fast timer when non-running / graph off
        w.presetPage()->graphRateCombo()->setCurrentIndex(0);
        if (w.fastTimer()->isActive() || w.presetPage()->graphWidget()->isVisible()) {
            std::printf("FAIL: graph off left fast timer active or graph visible\n");
            ++fails;
        }
        w.presetPage()->graphRateCombo()->setCurrentIndex(3);
        if (w.fastTimer()->isActive()) {
            std::printf("FAIL: fast timer should stay stopped when preset is not running\n");
            ++fails;
        }

        // Walk all Settings tabs
        w.openSettings();
        QTabWidget *tabs = w.settingsPage()->tabs();
        for (int i = 0; i < tabs->count(); ++i) {
            tabs->setCurrentIndex(i);
            app.processEvents();
            checkLayout(QStringLiteral("settings/") + tabs->tabText(i));
        }

        // Verify hotkey cycle custom & step modes
        tabs->setCurrentIndex(1);
        w.settingsPage()->cycleCombo()->setCurrentIndex(1);
        w.settingsPage()->cycleListEdit()->setText(QStringLiteral("45, 30, 90"));
        w.settingsPage()->save();
        if (loadSettings().value(QStringLiteral("hotkey_values")) != QLatin1String("30, 45, 90")) {
            std::printf("FAIL: custom hotkey_values mismatch: %s\n",
                        loadSettings().value(QStringLiteral("hotkey_values")).toUtf8().constData());
            ++fails;
        }
        w.settingsPage()->cycleCombo()->setCurrentIndex(2);
        if (!loadSettings().value(QStringLiteral("hotkey_values")).isEmpty()) {
            std::printf("FAIL: step mode hotkey_values should be empty\n");
            ++fails;
        }
        w.settingsPage()->cycleCombo()->setCurrentIndex(0);

        // Verify HotkeyEdit interactive recording & manual typing
        HotkeyEdit *hk = w.settingsPage()->hotkeyEdits().value(QStringLiteral("hotkey_up"));
        hk->recordButton()->click();
        app.processEvents();
        QWidget *tgt = QApplication::focusWidget() ? QApplication::focusWidget() : static_cast<QWidget *>(&w);
        {
            QKeyEvent e1(QEvent::ShortcutOverride, Qt::Key_Control, Qt::ControlModifier);
            QKeyEvent e2(QEvent::KeyPress, Qt::Key_Control, Qt::ControlModifier);
            app.sendEvent(tgt, &e1);
            app.sendEvent(tgt, &e2);
            QKeyEvent e3(QEvent::ShortcutOverride, Qt::Key_F7, Qt::ControlModifier | Qt::AltModifier);
            QKeyEvent e4(QEvent::KeyPress, Qt::Key_F7, Qt::ControlModifier | Qt::AltModifier);
            app.sendEvent(tgt, &e3);
            app.sendEvent(tgt, &e4);
        }
        app.processEvents();
        if (hk->text() != QLatin1String("ctrl+alt+f7") || hk->recordButton()->isChecked()) {
            std::printf("FAIL: hotkey record got '%s' checked=%d\n",
                        hk->text().toUtf8().constData(), int(hk->recordButton()->isChecked()));
            ++fails;
        }
        hk->edit()->setText(QStringLiteral("shift+f9"));
        hk->commitTyped();
        if (loadSettings().value(QStringLiteral("hotkey_up")) != QLatin1String("shift+f9")) {
            std::printf("FAIL: typed hotkey not saved\n");
            ++fails;
        }

        // Verify draggable sidebar splitter (actual mouse drag + persistence + layout)
        if (!w.splitter() || w.splitter()->count() != 2 || !w.splitter()->handle(1)) {
            std::printf("FAIL: missing horizontal sidebar splitter\n");
            ++fails;
        } else {
            int initSide = w.splitter()->sizes().value(0);
            QSplitterHandle *hdl = w.splitter()->handle(1);
            QPointF center(hdl->width() / 2.0, hdl->height() / 2.0);
            QPointF gStart = hdl->mapToGlobal(center);
            QPointF gEnd = gStart + QPointF(100.0, 0.0);
            QMouseEvent press(QEvent::MouseButtonPress, center, gStart, Qt::LeftButton, Qt::LeftButton, Qt::NoModifier);
            QMouseEvent move(QEvent::MouseMove, center + QPointF(100.0, 0.0), gEnd, Qt::NoButton, Qt::LeftButton, Qt::NoModifier);
            QMouseEvent release(QEvent::MouseButtonRelease, center + QPointF(100.0, 0.0), gEnd, Qt::LeftButton, Qt::NoButton, Qt::NoModifier);
            app.sendEvent(hdl, &press);
            app.sendEvent(hdl, &move);
            app.sendEvent(hdl, &release);
            app.processEvents();
            int draggedSide = w.splitter()->sizes().value(0);
            std::printf("splitter drag: %d -> %d (handleW=%d)\n", initSide, draggedSide, hdl->width());
            if (draggedSide < initSide + 70) {
                std::printf("FAIL: dragging splitter did not resize sidebar (%d -> %d)\n", initSide, draggedSide);
                ++fails;
            }
            // Verify layout stays clean with widened sidebar
            w.selectKey(QStringLiteral("cs2"));
            checkLayout(QStringLiteral("preset_wide_side"));
            w.openSettings();
            for (int i = 0; i < tabs->count(); ++i) {
                tabs->setCurrentIndex(i);
                app.processEvents();
                checkLayout(QStringLiteral("settings_wide_side/") + tabs->tabText(i));
            }
            // Flush via hide() and confirm persistence & restore in a fresh MainWindow
            w.hide();
            app.processEvents();
            int savedW = loadSettings().value(QStringLiteral("gui_sidebar_width")).toInt();
            if (savedW != draggedSide) {
                std::printf("FAIL: gui_sidebar_width not persisted (got %d expected %d)\n", savedW, draggedSide);
                ++fails;
            }
            MainWindow w2;
            w2.show();
            app.processEvents();
            int restoredW = w2.splitter()->sizes().value(0);
            std::printf("splitter restored: %d (saved %d)\n", restoredW, savedW);
            if (std::abs(restoredW - draggedSide) > 2) {
                std::printf("FAIL: restored sidebar width %d != %d\n", restoredW, draggedSide);
                ++fails;
            }
            w2.hide();
            w.show();
            app.processEvents();
        }

        // Minimum size check (900x560)
        w.resize(900, 560);
        w.selectKey(QStringLiteral("cs2"));
        checkLayout(QStringLiteral("small"));

        // Recording must release its keyboard grab and deadline when hidden.
        w.openSettings();
        tabs->setCurrentIndex(1);
        hk->recordButton()->click();
        settle();
        expect(hk->recordButton()->isChecked(), "recording did not start");
        // Verify tray/hide stops ALL timers (0 wakeups/sec in tray!)
        w.hide();
        app.processEvents();
        expect(!hk->recordButton()->isChecked(), "hotkey capture remained active in tray");
        if (w.slowTimer()->isActive() || w.fastTimer()->isActive()) {
            std::printf("FAIL: timers still active while hidden!\n");
            ++fails;
        }
        w.show();
        app.processEvents();

        w.selectKey(cs2.key);
        settle();
        QString shot = QString::fromLocal8Bit(std::getenv("SHOT") ? std::getenv("SHOT")
                                                                  : (tmp + QStringLiteral("/shot.png")).toLocal8Bit().constData());
        if (!w.grab().save(shot)) {
            std::printf("FAIL: could not save screenshot %s\n", shot.toUtf8().constData());
            ++fails;
        }
        std::printf("gui_layout_test: FAILS=%d\n", fails);
        app.quit();
    });

    app.exec();
    return fails ? 1 : 0;
}
