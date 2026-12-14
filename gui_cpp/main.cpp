#include "config.h"
#include "widgets.h"
#include "window.h"

#include <QApplication>
#include <QFileInfo>
#include <QGuiApplication>
#include <QTimer>

#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <unistd.h>
#include <vector>

#ifndef PACER_VERSION
#define PACER_VERSION "0.3.0"
#endif

static int execCtl(int argc, char **argv) {
    std::vector<char *> args;
    QString sibling = QFileInfo(pacer::selfExePath()).absolutePath() + QStringLiteral("/pacer-ctl");
    QByteArray sibBytes = sibling.toLocal8Bit();
    const char *prog = QFileInfo::exists(sibling) ? sibBytes.constData() : "pacer-ctl";
    args.push_back(const_cast<char *>(prog));
    for (int i = 1; i < argc; ++i) {
        if (std::strcmp(argv[i], "--ctl") == 0) continue;
        args.push_back(argv[i]);
    }
    args.push_back(nullptr);
    ::execvp(prog, args.data());
    std::perror("pacer-ctl");
    return 127;
}

int main(int argc, char **argv) {
    bool startTray = false;
    QString screenshotOut;
    for (int i = 1; i < argc; ++i) {
        if (std::strcmp(argv[i], "--version") == 0) {
            std::printf("pacer %s\n", PACER_VERSION);
            return 0;
        }
        if (std::strcmp(argv[i], "--ctl") == 0) {
            return execCtl(argc, argv);
        }
        if (std::strcmp(argv[i], "--tray") == 0) {
            startTray = true;
        } else if (std::strcmp(argv[i], "--screenshot") == 0 && i + 1 < argc) {
            screenshotOut = QString::fromLocal8Bit(argv[++i]);
        }
    }

    QGuiApplication::setDesktopFileName(QStringLiteral("pacer"));
    QApplication app(argc, argv);
    app.setApplicationName(QStringLiteral("Pacer"));
    app.setApplicationVersion(QStringLiteral(PACER_VERSION));
    app.setStyle(new pacer::PacerStyle());
    app.setQuitOnLastWindowClosed(false);
    pacer::applyAppearance(&app, pacer::loadSettings());

    pacer::MainWindow win;

    if (!screenshotOut.isEmpty()) {
        const char *selEnv = std::getenv("PACER_SELECT");
        const char *setEnv = std::getenv("PACER_SETTINGS");
        QString sel = selEnv ? QString::fromUtf8(selEnv) : QString();
        bool openSet = setEnv && *setEnv && *setEnv != '0';
        QTimer::singleShot(250, &win, [&win, &app, sel, openSet, screenshotOut]() {
            if (!sel.isEmpty()) win.selectKey(sel);
            if (openSet) win.openSettings();
            QTimer::singleShot(600, &win, [&win, &app, screenshotOut]() {
                win.grab().save(screenshotOut);
                app.quit();
            });
        });
    }

    if (!(startTray && win.hasTray())) win.show();
    return app.exec();
}
