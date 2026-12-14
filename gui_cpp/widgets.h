#pragma once

#include <QCheckBox>
#include <QComboBox>
#include <QDoubleSpinBox>
#include <QDialog>
#include <QElapsedTimer>
#include <QFrame>
#include <QPointer>
#include <QPushButton>
#include <QTimer>
#include <QVariantAnimation>
#include <functional>
#include <QIcon>
#include <QLayout>
#include <QMap>
#include <QPair>
#include <QProxyStyle>
#include <QStyledItemDelegate>
#include <QWidget>

#include "live.h"

class QApplication;
class QFrame;
class QKeyEvent;
class QLabel;
class QLineEdit;
class QListWidget;
class QPushButton;
class QTimer;
class QVBoxLayout;

namespace pacer {

class NameResolver;
class MainWindow;
struct InstallInfo;

QString layerStatus(const InstallInfo &info);
QWidget *makeUpdateControls(MainWindow *win, QFrame *popover = nullptr);

class UpdatePopover : public QFrame {
    Q_OBJECT
public:
    UpdatePopover(MainWindow *win, QPushButton *anchor);
    void reposition();
protected:
    bool eventFilter(QObject *watched, QEvent *event) override;
    void hideEvent(QHideEvent *event) override;
private:
    QPushButton *anchor_;
    QVariantAnimation entrance_;
    QPoint origin_;
};

constexpr const char *kAccent = "#2bd47c";

constexpr int kRoleKey    = Qt::UserRole;
constexpr int kRoleExe    = Qt::UserRole + 1;
constexpr int kRoleName   = Qt::UserRole + 2;
constexpr int kRoleDetail = Qt::UserRole + 3;
constexpr int kRoleColor  = Qt::UserRole + 4;

class PacerStyle : public QProxyStyle {
    Q_OBJECT
public:
    explicit PacerStyle(QStyle *base = nullptr);
    void drawPrimitive(PrimitiveElement elem, const QStyleOption *opt,
                       QPainter *p, const QWidget *w = nullptr) const override;
    int pixelMetric(PixelMetric metric, const QStyleOption *opt = nullptr,
                    const QWidget *w = nullptr) const override;
};

QIcon makePacerIcon();
QIcon appIcon();
QString buildStyleSheet(double pt);
void applyAppearance(QApplication *app, const QMap<QString, QString> &settings);

QLabel *makeLabel(const QString &text, const QString &objName = {}, bool wrap = false);
QPair<QFrame *, QVBoxLayout *> makeCard(const QString &title = {});
void repolish(QWidget *w, const QString &objName);

void applyTabularNums(QFont &font);
bool motionEnabled();
int animDuration(int ms);
QEasingCurve easeOutCurve();

class DeckCombo : public QComboBox {
protected:
    void paintEvent(QPaintEvent *) override;
};

class DeckSpin : public QDoubleSpinBox {
protected:
    void paintEvent(QPaintEvent *) override;
};

class ToggleSwitch : public QCheckBox {
    Q_OBJECT
public:
    explicit ToggleSwitch(const QString &text = {}, QWidget *parent = nullptr);
    QSize sizeHint() const override;
protected:
    bool hitButton(const QPoint &p) const override;
    void paintEvent(QPaintEvent *) override;
    void hideEvent(QHideEvent *) override;
private:
    QVariantAnimation slide_;
};

class TactileButton : public QPushButton {
    Q_OBJECT
public:
    explicit TactileButton(const QString &text, QWidget *parent = nullptr);
protected:
    void paintEvent(QPaintEvent *) override;
    void focusInEvent(QFocusEvent *) override;
    void hideEvent(QHideEvent *) override;
    virtual void paintFace(QPainter &p);
    double pressScale_ = 0.97;
    void resetPress();
private:
    bool keyboardFocus_ = false;
    QVariantAnimation press_;
};

class MethodCard : public TactileButton {
    Q_OBJECT
public:
    MethodCard(const QString &title, const QString &subtitle, const QString &tag);
    QSize sizeHint() const override;
protected:
    void paintFace(QPainter &p) override;
    void enterEvent(QEnterEvent *) override;
    void leaveEvent(QEvent *) override;
    void hideEvent(QHideEvent *) override;
private:
    void transition();
    QString subtitle_, tag_;
    QVariantAnimation wash_;
};

class HoldDeleteButton : public TactileButton {
    Q_OBJECT
public:
    HoldDeleteButton();
    void cancel();
signals:
    void confirmed();
protected:
    void paintFace(QPainter &p) override;
    void keyPressEvent(QKeyEvent *) override;
    void keyReleaseEvent(QKeyEvent *) override;
    void hideEvent(QHideEvent *) override;
    void focusOutEvent(QFocusEvent *) override;
    void changeEvent(QEvent *) override;
private:
    QTimer deadline_;
    QVariantAnimation fill_;
    int heldKey_ = 0;
};

class WarmToolTip : public QObject {
public:
    explicit WarmToolTip(QObject *parent);
    void add(QWidget *w);
protected:
    bool eventFilter(QObject *obj, QEvent *ev) override;
private:
    void reveal();
    QPointer<QWidget> target_;
    QTimer delay_;
    QElapsedTimer warm_;
    bool shown_ = false;
};

class ToastBanner : public QFrame {
    Q_OBJECT
public:
    explicit ToastBanner(QWidget *parent);
    void present(const QString &text, const QString &actionLabel,
                 std::function<void()> action, int timeoutMs);
    void reposition();
protected:
    void enterEvent(QEnterEvent *) override;
    void leaveEvent(QEvent *) override;
    void hideEvent(QHideEvent *) override;
    void showEvent(QShowEvent *) override;
private:
    void pause();
    void resume();
    int remaining_ = 0;
    QLabel *text_;
    QPushButton *actionButton_;
    std::function<void()> action_;
    QVariantAnimation entrance_;
    QTimer dismiss_;
};

class RowDelegate : public QStyledItemDelegate {
    Q_OBJECT
public:
    explicit RowDelegate(QObject *parent = nullptr);
    QSize sizeHint(const QStyleOptionViewItem &opt, const QModelIndex &idx) const override;
    void paint(QPainter *p, const QStyleOptionViewItem &opt, const QModelIndex &idx) const override;
};

class FlowLayout : public QLayout {
public:
    explicit FlowLayout(QWidget *parent = nullptr, int hSpacing = 4, int vSpacing = 4);
    ~FlowLayout() override;

    void addItem(QLayoutItem *item) override;
    void insertWidget(int index, QWidget *w);
    int count() const override;
    QLayoutItem *itemAt(int index) const override;
    QLayoutItem *takeAt(int index) override;
    Qt::Orientations expandingDirections() const override { return {}; }
    bool hasHeightForWidth() const override { return true; }
    int heightForWidth(int width) const override;
    void setGeometry(const QRect &rect) override;
    QSize sizeHint() const override;
    QSize minimumSize() const override;

private:
    int doLayout(const QRect &rect, bool testOnly) const;

    QVector<QLayoutItem *> items_;
    int hSpace_ = 4;
    int vSpace_ = 4;
};

QString hotkeyFromEvent(QKeyEvent *ev, bool *isBareModifier = nullptr);

class HotkeyEdit : public QWidget {
    Q_OBJECT
public:
    explicit HotkeyEdit(const QString &text = {}, QWidget *parent = nullptr);
    ~HotkeyEdit() override;

    QString text() const;
    void setHotkeyText(const QString &t);

    QLineEdit *edit() const { return edit_; }
    QPushButton *recordButton() const { return btn_; }
    void commitTyped();

signals:
    void changed();

protected:
    bool eventFilter(QObject *obj, QEvent *ev) override;
    void hideEvent(QHideEvent *ev) override;

private:
    void setVal(const QString &t);
    void onToggle(bool on);

    QLineEdit *edit_ = nullptr;
    QPushButton *btn_ = nullptr;
    QTimer *timeout_ = nullptr;
    QString last_;
    bool recording_ = false;
};

class PickProcessDialog : public QDialog {
    Q_OBJECT
public:
    PickProcessDialog(QWidget *parent, const QVector<ProcInfo> &procs, NameResolver *resolver);

    QString resultKey() const { return resultKey_; }
    QString resultName() const { return resultName_; }

private:
    void onFilter(const QString &t);
    void onAccept();

    NameResolver *resolver_ = nullptr;
    QLineEdit *search_ = nullptr;
    QListWidget *list_ = nullptr;
    QLineEdit *manual_ = nullptr;
    QString resultKey_;
    QString resultName_;
};

} // namespace pacer
