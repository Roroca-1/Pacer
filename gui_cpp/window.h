#pragma once

#include <QMainWindow>
#include <QSet>
#include <QVector>
#include <memory>
#include <functional>

#include "config.h"
#include "live.h"
#include "names.h"
#include "updater.h"

class QComboBox;
class QFileSystemWatcher;
class QListWidget;
class QListWidgetItem;
class QPushButton;
class QSplitter;
class QStackedWidget;
class QSystemTrayIcon;
class QTimer;

namespace pacer {

class ToastBanner;
class UpdatePopover;
class PresetPage;
class SettingsPage;

class MainWindow : public QMainWindow {
    Q_OBJECT
public:
    explicit MainWindow(QWidget *parent = nullptr);
    ~MainWindow() override;

    SettingsMap &settingsData() { return settingsData_; }
    const SettingsMap &settingsData() const { return settingsData_; }
    void setSettingsData(const SettingsMap &s) { settingsData_ = s; }

    NameResolver *resolver() { return &resolver_; }
    const LiveStatus *liveFor(const QString &key) const;

    double refreshHz() const;
    QVector<double> hotkeyValues() const;
    void settingsChanged();
    void setGraphRate(int rate, bool save = true);

    void refresh(bool force = false, bool scanProcs = true);
    void tick(bool drawGraph = true);
    void selectItem(QListWidgetItem *it, QListWidget *other);
    void selectKey(const QString &key);
    void openSettings();
    void addProgram();
    void updateNames();
    void showWindow();
    void showToast(const QString &text, const QString &actionLabel = {},
                   std::function<void()> onAction = {}, int timeoutMs = 3500);
    void quitApp();
    void restartUpdatedApp();
    Updater *updater() { return &updater_; }

    bool hasTray() const { return tray_ != nullptr; }

    // Accessors for headless tests
    QSplitter *splitter() const { return splitter_; }
    QStackedWidget *stack() const { return stack_; }
    PresetPage *presetPage() const { return page_; }
    SettingsPage *settingsPage() const { return settings_; }
    QListWidget *runList() const { return runList_; }
    QListWidget *presetList() const { return presetList_; }
    QComboBox *filterCombo() const { return filter_; }
    QTimer *fastTimer() const { return fast_; }
    QTimer *slowTimer() const { return slow_; }

protected:
    void resizeEvent(QResizeEvent *ev) override;
    void showEvent(QShowEvent *ev) override;
    void hideEvent(QHideEvent *ev) override;
    void changeEvent(QEvent *ev) override;
    void moveEvent(QMoveEvent *ev) override;
    void closeEvent(QCloseEvent *ev) override;

private:
    struct RowEntry {
        QString key, name, detail, color, exe;
        bool operator==(const RowEntry &o) const {
            return key == o.key && name == o.name && detail == o.detail && color == o.color && exe == o.exe;
        }
    };

    bool isActive() const;
    void syncTimers();
    void setupTray();
    void setupWatcher();
    void saveSidebarWidth();
    void fillList(QListWidget *lw, const QVector<RowEntry> &rows, const QString &emptyText);
    void showRunMenu(const QPoint &pos);
    QSet<QString> keyset(const QString &name) const;
    void setKeyset(const QString &name, const QSet<QString> &keys);

    SettingsMap settingsData_;
    Updater updater_;
    UpdatePopover *updatePopover_ = nullptr;
    NameResolver resolver_;
    ProcessScanner scanner_;
    LiveRegistry registry_;
    QVector<LiveStatus> live_;
    QVector<ProcInfo> procs_;
    QHash<QString, Preset> presets_;
    bool presetsDirty_ = true;
    QVector<RowEntry> lastRunRows_;
    QVector<RowEntry> lastPresetRows_;
    QString current_;
    int graphRateHz_ = 20;
    uint32_t lastTickHb_ = 0;
    bool hasTickHb_ = false;

    ToastBanner *toast_ = nullptr;
    QSplitter *splitter_ = nullptr;
    QComboBox *filter_ = nullptr;
    QListWidget *runList_ = nullptr;
    QListWidget *presetList_ = nullptr;
    QPushButton *navSettings_ = nullptr;
    QStackedWidget *stack_ = nullptr;
    QWidget *welcome_ = nullptr;
    PresetPage *page_ = nullptr;
    SettingsPage *settings_ = nullptr;

    QTimer *slow_ = nullptr;
    QTimer *fast_ = nullptr;
    QTimer *splitSave_ = nullptr;
    QFileSystemWatcher *watcher_ = nullptr;
    QSystemTrayIcon *tray_ = nullptr;
};

} // namespace pacer
