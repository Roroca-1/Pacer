#pragma once

#include <QMap>
#include <QWidget>

class QCheckBox;
class QComboBox;
class QDoubleSpinBox;
class QLabel;
class QLineEdit;
class QPushButton;
class QTabWidget;

namespace pacer {

class HotkeyEdit;
class MainWindow;

class SettingsPage : public QWidget {
    Q_OBJECT
public:
    explicit SettingsPage(MainWindow *win, QWidget *parent = nullptr);

    void refreshInstall();
    void refreshNamesInfo();
    void save();

    // Accessors for headless layout & functional tests
    QTabWidget *tabs() const { return tabs_; }
    QComboBox *cycleCombo() const { return cycle_; }
    QLineEdit *cycleListEdit() const { return cycleList_; }
    QLabel *cyclePreviewLabel() const { return cyclePreview_; }
    QMap<QString, HotkeyEdit *> &hotkeyEdits() { return hk_; }

private:
    void onCycleChanged(bool saveNow = true);
    void onHzChanged();
    void onAutostartToggled(bool on);
    void runScript(const QString &name);

    MainWindow *win_ = nullptr;
    QTabWidget *tabs_ = nullptr;

    QLabel *installLbl_ = nullptr;
    QPushButton *installBtn_ = nullptr;
    QPushButton *uninstallBtn_ = nullptr;

    QMap<QString, HotkeyEdit *> hk_;
    QCheckBox *hotkeysOn_ = nullptr;
    QComboBox *cycle_ = nullptr;
    QLineEdit *cycleList_ = nullptr;
    QDoubleSpinBox *step_ = nullptr;
    QLabel *cyclePreview_ = nullptr;

    QComboBox *hzCombo_ = nullptr;
    QDoubleSpinBox *hzCustom_ = nullptr;

    QCheckBox *bgOn_ = nullptr;
    QDoubleSpinBox *bgVal_ = nullptr;

    QCheckBox *osd_ = nullptr;
    QCheckBox *osdAlways_ = nullptr;
    QDoubleSpinBox *osdSecs_ = nullptr;

    QCheckBox *defEn_ = nullptr;
    QDoubleSpinBox *defFps_ = nullptr;
    QComboBox *defMode_ = nullptr;
    QLineEdit *ignore_ = nullptr;

    QDoubleSpinBox *fontSize_ = nullptr;
    QCheckBox *tray_ = nullptr;
    QCheckBox *autostart_ = nullptr;
    QCheckBox *updateAuto_ = nullptr;
    QCheckBox *namesAuto_ = nullptr;
    QPushButton *namesBtn_ = nullptr;
    QLabel *namesLbl_ = nullptr;
};

} // namespace pacer
