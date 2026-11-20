// Headless Qt6 GUI layout & functional check (replaces tests/gui_layout.py).
// Runs with QT_QPA_PLATFORM=offscreen in an isolated build/guitest sandbox.
#include "../gui_cpp/config.h"
#include "../gui_cpp/graph.h"
#include "../gui_cpp/preset_page.h"
#include "../gui_cpp/settings_page.h"
#include "../gui_cpp/widgets.h"
#include "../gui_cpp/window.h"

#include <QApplication>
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

int main(int argc, char **argv) {
    char cwd[4096];
    if (!::getcwd(cwd, sizeof cwd)) return 1;
    QString tmp = QString::fromLocal8Bit(cwd) + QStringLiteral("/build/guitest");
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

    QApplication app(argc, argv);
    app.setStyle(new PacerStyle());
    applyAppearance(&app, loadSettings());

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

        // Walk all 5 Settings tabs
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

        // Verify tray/hide stops ALL timers (0 wakeups/sec in tray!)
        w.hide();
        app.processEvents();
        if (w.slowTimer()->isActive() || w.fastTimer()->isActive()) {
            std::printf("FAIL: timers still active while hidden!\n");
            ++fails;
        }
        w.show();
        app.processEvents();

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
