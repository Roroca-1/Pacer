#pragma once

#include <QMap>
#include <QVector>
#include <QWidget>
#include <optional>

#include "config.h"
#include "live.h"

class QButtonGroup;
class QCheckBox;
class QComboBox;
class QDoubleSpinBox;
class QFrame;
class QHBoxLayout;
class QLabel;
class QPushButton;
class QSlider;
class QTimer;

namespace pacer {

class FlowLayout;
class WarmToolTip;
class HoldDeleteButton;
class FrameGraph;
class MainWindow;

class PresetPage : public QWidget {
    Q_OBJECT
public:
    explicit PresetPage(MainWindow *win, QWidget *parent = nullptr);

    void updateRefresh(double hz);
    void showKey(const QString &key, const QString &name = {}, const QString &exe = {});
    void pollExternal();
    void updateLive(const LiveStatus *st, bool drawGraph = true);
    void flushSave();
    void refreshBgWidgets();

    // Accessors for layout & integration tests
    double currentHz() const { return hz_; }
    const std::optional<Preset> &preset() const { return preset_; }
    QLabel *titleLabel() const { return title_; }
    QLabel *hzLabel() const { return hzLbl_; }
    const QVector<QPushButton *> &quickButtons() const { return quickBtns_; }
    QPushButton *vrrButton() const { return vrrBtn_; }
    QDoubleSpinBox *fpsSpin() const { return fps_; }
    QComboBox *presentCombo() const { return present_; }
    QComboBox *bgCombo() const { return bgCombo_; }
    QDoubleSpinBox *bgFpsSpin() const { return bgFps_; }
    QComboBox *graphRateCombo() const { return graphRate_; }
    FrameGraph *graphWidget() const { return graph_; }

signals:
    void changed();

private:
    void loadWidgets();
    void updateQuickSelection();
    void updateLayout();
    void updateHeader();
    void updateModeSummary();
    bool eventFilter(QObject *, QEvent *) override;
    void onSliderMoved(int v);
    void onFpsChanged(double v);
    void onEdited();
    void saveNow();
    void onGraphRateChanged(int idx);
    void createPreset();
    void deletePreset();
    void resetAvg();
    void updateAvg(const LiveStatus *st);

    MainWindow *win_ = nullptr;
    QString key_;
    QString name_;
    QString exe_;
    std::optional<Preset> preset_;
    bool loading_ = false;
    double hz_ = 60.0;
    FileSig savedSig_{};
    bool lastWasEmpty_ = false;
    bool hasRenderedHb_ = false;
    bool lastDrewGraph_ = false;
    uint32_t lastRenderedHb_ = 0;

    QTimer *saveTimer_ = nullptr;

    QLabel *title_ = nullptr;
    QLabel *chip_ = nullptr;
    HoldDeleteButton *deleteBtn_ = nullptr;
    QLabel *subtitle_ = nullptr;

    QFrame *createCard_ = nullptr;
    QFrame *formCard_ = nullptr;
    QCheckBox *enabled_ = nullptr;
    QDoubleSpinBox *fps_ = nullptr;
    QSlider *slider_ = nullptr;
    QLabel *frametimeLbl_ = nullptr;
    QLabel *quickLbl_ = nullptr;
    FlowLayout *quickRow_ = nullptr;
    QVector<QPushButton *> quickBtns_;
    QPushButton *vrrBtn_ = nullptr;
    QLabel *hzLbl_ = nullptr;
    QButtonGroup *modeGroup_ = nullptr;
    QMap<QString, QPushButton *> modeButtons_;
    QLabel *modeDesc_ = nullptr;
    QComboBox *bgCombo_ = nullptr;
    QDoubleSpinBox *bgFps_ = nullptr;
    QLabel *bgHint_ = nullptr;
    QComboBox *present_ = nullptr;

    QFrame *liveCard_ = nullptr;
    QWidget *liveBody_ = nullptr;
    QWidget *viewport_ = nullptr;
    QHBoxLayout *deck_ = nullptr;
    QHBoxLayout *header_ = nullptr;
    QHBoxLayout *hud_ = nullptr;
    QHBoxLayout *controls_ = nullptr;
    QHBoxLayout *footer_ = nullptr;
    QString fullTitle_, fullSubtitle_, status_;
    WarmToolTip *quickTips_ = nullptr;
    QComboBox *graphRate_ = nullptr;
    FrameGraph *graph_ = nullptr;
    QMap<QString, QLabel *> stat_;
    QMap<QString, QLabel *> avgStat_;
    QPushButton *avgReset_ = nullptr;
    QLabel *hint_ = nullptr;

    RawStats avgBase_{};
    RawStats lastRaw_{};
};

} // namespace pacer
