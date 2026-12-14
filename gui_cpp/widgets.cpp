#include "widgets.h"
#include "window.h"
#include "settings_page.h"
#include <QClipboard>
#include <QDesktopServices>
#include <QProgressBar>
#include <QTabWidget>
#include "config.h"
#include "names.h"

#include <QApplication>
#include <QDir>
#include <QGraphicsOpacityEffect>
#include <QSettings>
#include <QToolTip>
#include <QDialogButtonBox>
#include <QEvent>
#include <QFontDatabase>
#include <QFrame>
#include <QHBoxLayout>
#include <QKeyEvent>
#include <QLabel>
#include <QLineEdit>
#include <QLinearGradient>
#include <QListWidget>
#include <QPainter>
#include <QPainterPath>
#include <QPushButton>
#include <QStyleFactory>
#include <QStyleOption>
#include <QTimer>
#include <QVBoxLayout>

#include <algorithm>

namespace pacer {

void applyTabularNums(QFont &font) {
#if QT_VERSION >= QT_VERSION_CHECK(6, 7, 0)
    font.setFeature(QFont::Tag("tnum"), 1);
#else
    Q_UNUSED(font);
#endif
}

static double motionFactor() {
    static const double factor = [] {
        if (QGuiApplication::platformName() == "offscreen" ||
            qEnvironmentVariableIntValue("PACER_REDUCED_MOTION") == 1) return 0.0;
        QString cfg = qEnvironmentVariable("XDG_CONFIG_HOME");
        if (cfg.isEmpty()) cfg = QDir::homePath() + "/.config";
        QSettings kde(cfg + "/kdeglobals", QSettings::IniFormat);
        bool ok = false;
        double v = kde.value("KDE/AnimationDurationFactor", 1.).toDouble(&ok);
        return ok ? std::clamp(v, 0., 4.) : 1.0;
    }();
    return factor;
}

bool motionEnabled() { return motionFactor() > 0; }
int animDuration(int ms) { return std::min(299, qRound(ms * motionFactor())); }

QEasingCurve easeOutCurve() {
    QEasingCurve curve(QEasingCurve::BezierSpline);
    curve.addCubicBezierSegment({.23, 1}, {.32, 1}, {1, 1});
    return curve;
}

static void repaintOnChange(QWidget *w, QVariantAnimation &a) {
    QObject::connect(&a, &QVariantAnimation::valueChanged, w, [w] { w->update(); });
}

// Retarget from the current frame, including during a quick press/release.
static void tween(QVariantAnimation &a, double to, int duration, bool linear = false) {
    double from = a.currentValue().toDouble();
    a.stop();
    a.setDuration(duration);
    a.setEasingCurve(linear ? QEasingCurve(QEasingCurve::Linear) : easeOutCurve());
    a.setStartValue(duration ? from : to);
    a.setEndValue(to);
    if (duration && from != to) a.start();
    else a.setCurrentTime(duration);
}

static void chevron(QWidget *w, QPointF center, bool up = false) {
    QPainter p(w);
    p.setRenderHint(QPainter::Antialiasing);
    p.setPen(QPen(QColor(w->isEnabled() ? "#9aa3b2" : "#454d58"),
                  1.4, Qt::SolidLine, Qt::RoundCap, Qt::RoundJoin));
    p.translate(center);
    if (up) p.scale(1, -1);
    const QPointF points[] = {{-3, -1.5}, {0, 1.5}, {3, -1.5}};
    p.drawPolyline(points, 3);
}

void DeckCombo::paintEvent(QPaintEvent *ev) {
    QComboBox::paintEvent(ev);
    chevron(this, {width()-13., height()/2.});
}

void DeckSpin::paintEvent(QPaintEvent *ev) {
    QDoubleSpinBox::paintEvent(ev);
    if (objectName() == "fps") return;
    chevron(this, {width()-11., height()/2.-4}, true);
    chevron(this, {width()-11., height()/2.+4});
}

ToggleSwitch::ToggleSwitch(const QString &text, QWidget *parent) : QCheckBox(text, parent) {
    setCursor(Qt::PointingHandCursor);
    setSizePolicy(QSizePolicy::Maximum, QSizePolicy::Fixed);
    repaintOnChange(this, slide_);
    connect(this, &QCheckBox::toggled, this, [this](bool on) {
        bool kb = hasFocus() && window() && window()->testAttribute(Qt::WA_KeyboardFocusChange);
        tween(slide_, on, isVisible() && !kb ? animDuration(180) : 0);
    });
}

QSize ToggleSwitch::sizeHint() const {
    return {40 + (text().isEmpty() ? 0 : 7 + fontMetrics().horizontalAdvance(text())),
            std::max(24, fontMetrics().height() + 4)};
}

bool ToggleSwitch::hitButton(const QPoint &p) const { return rect().contains(p); }

void ToggleSwitch::hideEvent(QHideEvent *ev) {
    tween(slide_, isChecked(), 0);
    QCheckBox::hideEvent(ev);
}

void ToggleSwitch::paintEvent(QPaintEvent *) {
    QPainter p(this);
    p.setRenderHint(QPainter::Antialiasing);
    if (!isEnabled()) p.setOpacity(.45);
    double t = slide_.state() == QAbstractAnimation::Running ? slide_.currentValue().toDouble() : isChecked();
    double y = height() / 2.;
    p.setPen(Qt::NoPen);
    p.setBrush(QColor(51 - 8*t, 60 + 152*t, 73 + 51*t));
    p.drawRoundedRect(QRectF(3, y-9, 34, 18), 9, 9);
    p.setBrush(underMouse() ? Qt::white : QColor("#edf3f7"));
    p.drawEllipse(QPointF(12 + 16*t, y), isDown() ? 5.5 : 6.5, isDown() ? 5.5 : 6.5);
    p.setPen(QColor("#f2f5fa"));
    p.drawText(rect().adjusted(47, 0, 0, 0), Qt::AlignLeft | Qt::AlignVCenter, text());
    if (hasFocus() && window()->testAttribute(Qt::WA_KeyboardFocusChange)) {
        p.setBrush(Qt::NoBrush);
        p.setPen(QColor("#4ee898"));
        p.drawRoundedRect(QRectF(1, y-11, 38, 22), 11, 11);
    }
}

TactileButton::TactileButton(const QString &text, QWidget *parent) : QPushButton(text, parent) {
    setCursor(Qt::PointingHandCursor);
    repaintOnChange(this, press_);
    auto press = [this](double t) {
        tween(press_, t, isVisible() && !keyboardFocus_ ? animDuration(120) : 0);
    };
    connect(this, &QPushButton::pressed, this, [press] { press(1); });
    connect(this, &QPushButton::released, this, [press] { press(0); });
}

void TactileButton::hideEvent(QHideEvent *ev) {
    resetPress();
    QPushButton::hideEvent(ev);
}

void TactileButton::resetPress() { tween(press_, 0, 0); }

void TactileButton::focusInEvent(QFocusEvent *ev) {
    keyboardFocus_ = ev->reason() == Qt::TabFocusReason || ev->reason() == Qt::BacktabFocusReason;
    QPushButton::focusInEvent(ev);
}

void TactileButton::paintEvent(QPaintEvent *) {
    QPainter p(this);
    p.setRenderHint(QPainter::Antialiasing);
    double scale = 1 - (1 - pressScale_) * press_.currentValue().toDouble();
    p.translate(width() * (1-scale)/2, height() * (1-scale)/2);
    p.scale(scale, scale);
    paintFace(p);
    if (hasFocus() && keyboardFocus_) {
        p.setBrush(Qt::NoBrush);
        p.setPen(QPen(QColor("#87f7bc"), 1.5));
        p.drawRoundedRect(QRectF(rect()).adjusted(1, 1, -1, -1), 6, 6);
    }
}

void TactileButton::paintFace(QPainter &p) {
    QStyleOptionButton opt;
    initStyleOption(&opt);
    opt.state &= ~QStyle::State_HasFocus;
    style()->drawControl(QStyle::CE_PushButton, &opt, &p, this);
}

MethodCard::MethodCard(const QString &title, const QString &subtitle, const QString &tag)
    : TactileButton(title), subtitle_(subtitle), tag_(tag) {
    pressScale_ = .98;
    setCheckable(true);
    setAccessibleDescription(subtitle);
    setSizePolicy(QSizePolicy::Expanding, QSizePolicy::Fixed);
    repaintOnChange(this, wash_);
    connect(this, &QPushButton::toggled, this, &MethodCard::transition);
}

void MethodCard::transition() {
    bool kb = hasFocus() && window() && window()->testAttribute(Qt::WA_KeyboardFocusChange);
    tween(wash_, isChecked() ? 1 : (underMouse() ? .32 : 0),
          isVisible() && !kb ? animDuration(150) : 0);
}

void MethodCard::enterEvent(QEnterEvent *ev) { TactileButton::enterEvent(ev); transition(); }
void MethodCard::leaveEvent(QEvent *ev) { TactileButton::leaveEvent(ev); transition(); }
void MethodCard::hideEvent(QHideEvent *ev) {
    tween(wash_, isChecked(), 0);
    TactileButton::hideEvent(ev);
}

QSize MethodCard::sizeHint() const { return {210, 2 * fontMetrics().height() + 21}; }

void MethodCard::paintFace(QPainter &p) {
    double t = wash_.currentValue().toDouble();
    QRectF face = QRectF(rect()).adjusted(.5, .5, -.5, -.5);
    p.setBrush(QColor("#0c0f13"));
    p.setPen(QColor("#202631"));
    p.drawRoundedRect(face, 8, 8);
    p.setBrush(QColor(43, 212, 124, qRound(t * 31)));
    p.setPen(QColor(43, 212, 124, qRound(t * 112)));
    p.drawRoundedRect(face, 8, 8);
    QFont f = font();
    f.setWeight(QFont::DemiBold);
    p.setFont(f);
    p.setPen(QColor(isChecked() ? "#4ee898" : "#f2f5fa"));
    int h = fontMetrics().height();
    p.drawText(12, 8, width()-78, h, Qt::AlignVCenter, text());
    f.setPointSizeF(std::max(7., font().pointSizeF()-2));
    p.setFont(f);
    QRect tag(width()-55, 8, 43, h);
    p.setBrush(isChecked() ? QColor(43,212,124,40) : QColor("#1c222b"));
    p.setPen(Qt::NoPen);
    p.drawRoundedRect(tag, 5, 5);
    p.setPen(QColor(isChecked() ? "#4ee898" : "#9aa3b2"));
    p.drawText(tag, Qt::AlignCenter, tag_);
    f.setPointSizeF(std::max(7., font().pointSizeF()-1));
    f.setWeight(QFont::Normal);
    p.setFont(f);
    p.setPen(QColor("#9aa3b2"));
    p.drawText(12, 12+h, width()-24, h, Qt::AlignVCenter,
               p.fontMetrics().elidedText(subtitle_, Qt::ElideRight, width()-24));
}

HoldDeleteButton::HoldDeleteButton() : TactileButton("Hold to delete") {
    setObjectName("danger");
    setToolTip("Hold for one second to delete this preset. Release early to cancel.");
    // The safety deadline is independent of animation settings.
    deadline_.setSingleShot(true);
    deadline_.setTimerType(Qt::PreciseTimer);
    connect(this, &QPushButton::pressed, this, [this] {
        if (!isVisible() || !isEnabled()) return;
        deadline_.start(1050);
        tween(fill_, 0, 0);
        if (QGuiApplication::platformName() != "offscreen") tween(fill_, 1, 1050, true);
    });
    connect(this, &QPushButton::released, this, &HoldDeleteButton::cancel);
    connect(&deadline_, &QTimer::timeout, this, [this] {
        if (isDown() && isVisible() && isEnabled() && isActiveWindow()) {
            cancel();
            emit confirmed();
        } else cancel();
    });
    repaintOnChange(this, fill_);
}

void HoldDeleteButton::cancel() {
    deadline_.stop();
    if (isDown()) resetPress();
    heldKey_ = 0;
    setDown(false);
    tween(fill_, 0, isVisible() ? animDuration(180) : 0);
}

void HoldDeleteButton::keyPressEvent(QKeyEvent *ev) {
    if (ev->key() == Qt::Key_Space || ev->key() == Qt::Key_Return || ev->key() == Qt::Key_Enter) {
        if (!ev->isAutoRepeat() && !isDown()) {
            heldKey_ = ev->key();
            setDown(true);
            emit pressed();
        }
    } else TactileButton::keyPressEvent(ev);
}

void HoldDeleteButton::keyReleaseEvent(QKeyEvent *ev) {
    if (heldKey_ == ev->key()) {
        if (!ev->isAutoRepeat()) emit released();
    } else TactileButton::keyReleaseEvent(ev);
}

void HoldDeleteButton::hideEvent(QHideEvent *ev) {
    cancel();
    tween(fill_, 0, 0);
    TactileButton::hideEvent(ev);
}

void HoldDeleteButton::focusOutEvent(QFocusEvent *ev) {
    cancel();
    TactileButton::focusOutEvent(ev);
}

void HoldDeleteButton::changeEvent(QEvent *ev) {
    if (ev->type() == QEvent::ActivationChange && !isActiveWindow()) cancel();
    TactileButton::changeEvent(ev);
}

void HoldDeleteButton::paintFace(QPainter &p) {
    TactileButton::paintFace(p);
    p.save();
    p.setClipRect(QRectF(0, 0, width()*fill_.currentValue().toDouble(), height()));
    p.setPen(Qt::NoPen);
    p.setBrush(QColor("#f06a6a"));
    p.drawRoundedRect(rect(), 7, 7);
    p.setPen(QColor("#240b0b"));
    p.drawText(rect(), Qt::AlignCenter, text());
    p.restore();
}

WarmToolTip::WarmToolTip(QObject *parent) : QObject(parent) {
    delay_.setSingleShot(true);
    connect(&delay_, &QTimer::timeout, this, &WarmToolTip::reveal);
}

void WarmToolTip::add(QWidget *w) { w->installEventFilter(this); }

void WarmToolTip::reveal() {
    if (!target_ || !target_->isVisible() || target_->toolTip().isEmpty()) return;
    QPoint anchor = target_->mapToGlobal(QPoint(target_->width() / 2, target_->height()));
    QToolTip::showText(anchor, target_->toolTip(), target_);
    shown_ = true;
}

bool WarmToolTip::eventFilter(QObject *obj, QEvent *ev) {
    if (ev->type() == QEvent::ToolTip) return true;
    if (ev->type() == QEvent::Enter) {
        target_ = static_cast<QWidget *>(obj);
        if (warm_.isValid() && warm_.elapsed() <= 500) reveal();
        else delay_.start(380);
    } else if (obj == target_ && (ev->type() == QEvent::Leave || ev->type() == QEvent::Hide ||
                                  ev->type() == QEvent::MouseButtonPress)) {
        delay_.stop();
        if (shown_) {
            warm_.start();
            QToolTip::hideText();
        }
        target_.clear();
        shown_ = false;
    }
    return false;
}

ToastBanner::ToastBanner(QWidget *parent) : QFrame(parent) {
    setObjectName("toast");
    auto *row = new QHBoxLayout(this);
    row->setContentsMargins(14, 10, 12, 10);
    row->setSpacing(14);
    text_ = makeLabel({}, {}, true);
    text_->setTextFormat(Qt::PlainText);
    text_->setMaximumWidth(340);
    actionButton_ = new TactileButton("Undo");
    actionButton_->setObjectName("toastAction");
    row->addWidget(text_);
    row->addWidget(actionButton_);
    connect(actionButton_, &QPushButton::clicked, this, [this] {
        auto action = std::move(action_);
        hide();
        if (action) action();
    });
    dismiss_.setSingleShot(true);
    connect(&dismiss_, &QTimer::timeout, this, &QWidget::hide);
    auto *opacity = new QGraphicsOpacityEffect(this);
    setGraphicsEffect(opacity);
    connect(&entrance_, &QVariantAnimation::valueChanged, this, [this, opacity](const QVariant &v) {
        opacity->setOpacity(v.toDouble());
        reposition();
    });
    hide();
}

void ToastBanner::present(const QString &text, const QString &label,
                          std::function<void()> action, int timeoutMs) {
    dismiss_.stop();
    remaining_ = timeoutMs;
    action_ = std::move(action);
    text_->setText(text);
    actionButton_->setText(label);
    actionButton_->setVisible(bool(action_));
    adjustSize();
    tween(entrance_, 0, 0);
    show();
    raise();
    reposition();
    tween(entrance_, 1, isVisible() ? animDuration(180) : 0);
    resume();
}

void ToastBanner::reposition() {
    int shift = qRound(8 * (1 - entrance_.currentValue().toDouble()));
    move(parentWidget()->width()-width()-18, parentWidget()->height()-height()-18+shift);
}

void ToastBanner::pause() {
    if (dismiss_.isActive()) {
        remaining_ = std::max(1, dismiss_.remainingTime());
        dismiss_.stop();
    }
}

void ToastBanner::resume() {
    if (isVisible() && !underMouse() && remaining_ > 0) dismiss_.start(remaining_);
}

void ToastBanner::enterEvent(QEnterEvent *) { pause(); }
void ToastBanner::leaveEvent(QEvent *) { resume(); }
void ToastBanner::showEvent(QShowEvent *) { resume(); }
void ToastBanner::hideEvent(QHideEvent *) {
    pause();
    tween(entrance_, 1, 0);
}

PacerStyle::PacerStyle(QStyle *base)
    : QProxyStyle(base ? base : QStyleFactory::create(QStringLiteral("Fusion"))) {}

int PacerStyle::pixelMetric(PixelMetric metric, const QStyleOption *opt, const QWidget *w) const {
    if (metric == PM_IndicatorWidth || metric == PM_IndicatorHeight) return 14;
    if (metric == PM_CheckBoxLabelSpacing) return 6;
    return QProxyStyle::pixelMetric(metric, opt, w);
}

void PacerStyle::drawPrimitive(PrimitiveElement elem, const QStyleOption *opt,
                               QPainter *p, const QWidget *w) const {
    if (elem == PE_IndicatorCheckBox) {
        p->save();
        p->setRenderHint(QPainter::Antialiasing, true);
        QRectF r = QRectF(opt->rect).adjusted(0.5, 0.5, -0.5, -0.5);
        bool checked = (opt->state & State_On) != 0;
        bool hovered = (opt->state & State_MouseOver) != 0;
        bool enabled = (opt->state & State_Enabled) != 0;

        QColor bg = checked ? QColor(kAccent) : QColor(QStringLiteral("#0f1114"));
        QColor bd = checked ? QColor(kAccent)
                            : (hovered ? QColor(kAccent) : QColor(QStringLiteral("#4a505b")));
        if (!enabled) {
            bg = bg.darker(150);
            bd = QColor(QStringLiteral("#333840"));
        }
        p->setBrush(bg);
        p->setPen(QPen(bd, 1.0));
        p->drawRoundedRect(r, 2.0, 2.0);

        if (checked) {
            QPen cp(QColor(QStringLiteral("#0b1a12")), 2.1, Qt::SolidLine, Qt::RoundCap, Qt::RoundJoin);
            p->setPen(cp);
            QPainterPath path;
            path.moveTo(r.left() + r.width() * 0.22, r.top() + r.height() * 0.52);
            path.lineTo(r.left() + r.width() * 0.42, r.top() + r.height() * 0.72);
            path.lineTo(r.left() + r.width() * 0.78, r.top() + r.height() * 0.28);
            p->drawPath(path);
        }
        p->restore();
        return;
    }
    QProxyStyle::drawPrimitive(elem, opt, p, w);
}

static QPixmap renderPacerPixmap(int sz) {
    QPixmap pm(sz, sz);
    pm.fill(Qt::transparent);
    QPainter g(&pm);
    g.setRenderHint(QPainter::Antialiasing, true);
    double s = sz / 128.0;
    g.scale(s, s);

    QLinearGradient bg(0, 6, 0, 122);
    bg.setColorAt(0.0, QColor(QStringLiteral("#23272e")));
    bg.setColorAt(1.0, QColor(QStringLiteral("#14171b")));
    g.setBrush(bg);
    g.setPen(Qt::NoPen);
    g.drawRoundedRect(QRectF(6, 6, 116, 116), 24, 24);

    QColor border(kAccent);
    border.setAlphaF(0.25);
    g.setBrush(Qt::NoBrush);
    g.setPen(QPen(border, 1.0));
    g.drawRoundedRect(QRectF(6.5, 6.5, 115, 115), 23.5, 23.5);

    QPen tickPen(QColor(kAccent), 7.0, Qt::SolidLine, Qt::RoundCap);
    g.setPen(tickPen);
    for (double x : {30.0, 52.0, 76.0, 98.0})
        g.drawLine(QPointF(x, 44.0), QPointF(x, 70.0));

    QPen linePen(Qt::white, 7.0, Qt::SolidLine, Qt::RoundCap);
    g.setPen(linePen);
    g.drawLine(QPointF(22.0, 88.0), QPointF(106.0, 88.0));
    return pm;
}

QIcon makePacerIcon() {
    static QIcon cached;
    if (cached.isNull()) {
        for (int sz : {16, 20, 24, 32, 48, 64, 128})
            cached.addPixmap(renderPacerPixmap(sz));
    }
    return cached;
}

QIcon appIcon() {
    QIcon theme = QIcon::fromTheme(QStringLiteral("pacer"));
    return theme.isNull() ? makePacerIcon() : theme;
}

QString buildStyleSheet(double pt) {
    double small = std::max(7.0, pt - 1.0);
    return QStringLiteral(R"(
QMainWindow, QWidget#root, QDialog { background: #090b0e; }
QWidget { color: #f2f5fa; }
QToolTip, QFrame#toast { background: #171e25; border: 1px solid #303944; padding: 5px; }
QFrame#toast { border-radius: 10px; padding: 0; }
QFrame#sidebar { background: #0d1015; border-right: 1px solid #1a1e25; }
QSplitter#mainSplitter::handle:horizontal { width: 5px; background: #090b0e; }
QSplitter#mainSplitter::handle:horizontal:hover { background: #26313a; }
QSplitter#mainSplitter::handle:horizontal:pressed { background: #2bd47c; }
QFrame#deckPanel, QFrame#scopeCard, QFrame#createCard {
    background: #11151b; border: 1px solid #1f242d; border-radius: 10px;
}
QFrame#scopeCard { background: #0d1116; }
QFrame#scopeCard[live="true"], QFrame#createCard { border-color: #1a3d2d; }
QFrame#hairline { background: #202631; border: none; }
QLabel#title { font-size: %1pt; font-weight: 700; color: #f4f7fb; }
QLabel#brand { font-size: 14px; font-weight: 800; letter-spacing: 2px; }
QLabel#h2 { font-weight: 600; color: #f2f5fa; }
QLabel#muted, QLabel#metricLabel { color: #748192; font-size: %2pt; }
QLabel#metricLabel { color: #9aa3b2; }
QLabel#section, QLabel#deckTitle { color: #748192; font-size: 10px; font-weight: 700; letter-spacing: 1.3px; }
QLabel#deckTitle { color: #b0bac7; font-size: 11px; }
QLabel#formlabel { color: #9aa3b2; }
QLabel#chip, QLabel#chipLive, QLabel#chipBg, QLabel#chipOff {
    background: #1a2029; border-radius: 9px; padding: 3px 9px; color: #9aa3b2; font-size: %2pt;
}
QLabel#chipLive { background: rgba(43,212,124,0.12); color: #4ee898; }
QLabel#chipBg { background: #322919; color: #ffc861; }
QLabel#chipOff { background: #142439; color: #5aa9ff; }
QLabel#hud { font-size: 24px; font-weight: 700; color: #4ee898; }
QLabel#unit { font-size: 13px; font-weight: 600; color: #4ee898; }
QLabel#stat { font-weight: 600; font-size: %3pt; }
QListWidget { background: transparent; border: none; outline: 0; }
QListWidget::item:selected { background: #141b19; }
QPushButton { background: #191f27; border: 1px solid #29313c; border-radius: 7px; padding: 4px 10px; min-height: 18px; }
QPushButton:hover { background: #212932; border-color: #37434d; }
QPushButton:pressed { background: #10141a; }
QPushButton:checked, QPushButton#quick[active="true"], QPushButton#toastAction {
    background: rgba(43,212,124,0.12); border-color: rgba(43,212,124,0.44); color: #4ee898;
}
QPushButton:disabled { color: #748192; }
QPushButton#primary { background: #2bd47c; color: #08170f; border: 1px solid #2bd47c; font-weight: 600; }
QPushButton#primary:hover { background: #4ee898; }
QPushButton#danger { background: transparent; color: #f06a6a; border-color: #482829; font-size: %2pt; }
QPushButton#danger:hover, QPushButton#danger:pressed { background: #301a1e; }
QPushButton#quick { padding: 3px 8px; min-width: 21px; font-size: %2pt; border-radius: 8px; }
QPushButton#nav { text-align: left; background: transparent; border: none; padding: 7px 9px; color: #9aa3b2; }
QPushButton#nav:hover, QPushButton#nav:checked { background: #191f27; color: white; }
QPushButton#version { text-align: left; color: #b0bac7; font-size: %2pt; padding: 5px 9px; border-radius: 9px; background: #11151b; }
QLabel#versionStatus { color: #9aa3b2; font-size: %2pt; }
QPushButton#version[update="true"] { border-color: #296047; background: #10211c; }
QPushButton#version[update="true"] QLabel#versionStatus, QLabel#good { color: #4ee898; }
QLabel#warning { color: #ffc861; }
QFrame#updatePopover { background: #171e25; border-radius: 12px; border: 1px solid #3a4856; }
QProgressBar#updateProgress { background: #29313c; border: none; border-radius: 2px; }
QProgressBar#updateProgress::chunk { background: #4ee898; border-radius: 2px; }
QPushButton#version:hover { border-color: #426352; color: #4ee898; }
QPushButton#icon { padding: 0px; min-width: 26px; max-width: 26px; min-height: 26px; max-height: 26px; }
QSpinBox, QDoubleSpinBox, QLineEdit, QComboBox { background: #0c0f13; border: 1px solid #202631;
    border-radius: 7px; padding: 4px 6px; min-height: 18px; selection-background-color: #1f5c3f; }
QComboBox#filter, QComboBox#rate { font-size: 11px; color: #b6c0ce; padding: 3px 5px; }
QSpinBox QLineEdit, QDoubleSpinBox QLineEdit { background: transparent; border: none; padding: 0px 3px; min-height: 0px; }
QDoubleSpinBox#fps { font-size: %4pt; font-weight: 600; padding: 6px 7px; min-width: 137px; }
QDoubleSpinBox#fps QLineEdit { padding: 0px 3px; }
QDoubleSpinBox#fps::up-button, QDoubleSpinBox#fps::down-button {
    subcontrol-origin: border; width: 0px; height: 0px; border: none;
}
QSpinBox:focus, QDoubleSpinBox:focus, QLineEdit:focus, QComboBox:focus { border-color: #2bd47c; }
QComboBox::drop-down { border: none; width: 19px; }
QDoubleSpinBox::up-button, QDoubleSpinBox::down-button {
    border: none; width: 17px; background: transparent;
}
QComboBox QAbstractItemView { background: #181b20; border: 1px solid #30353e; selection-background-color: #1d3328; }
QSlider::groove:horizontal { height: 4px; background: #2a2e36; border-radius: 2px; }
QSlider::sub-page:horizontal { background: #2bd47c; border-radius: 2px; }
QSlider::handle:horizontal { background: #4ee898; width: 14px; margin: -5px 0; border-radius: 7px; }
QTabWidget::pane { border: none; border-top: 1px solid #262a31; }
QTabBar::tab { background: transparent; color: #8a919d; padding: 5px 14px; border: none;
    border-bottom: 2px solid transparent; }
QTabBar::tab:hover { color: #dfe2e7; }
QTabBar::tab:selected { color: #ffffff; border-bottom: 2px solid #2bd47c; }
QScrollArea { border: none; background: transparent; }
QScrollBar:vertical { background: transparent; width: 8px; }
QScrollBar::handle:vertical { background: #2c3038; border-radius: 3px; min-height: 30px; }
QScrollBar::add-line, QScrollBar::sub-line { height: 0; }
QMenu { background: #1b1e23; border: 1px solid #30353e; padding: 3px; }
QMenu::item { padding: 4px 18px; }
QMenu::item:selected { background: #1d3328; }
)")
        .arg(pt + 2.5, 0, 'f', 1)
        .arg(small, 0, 'f', 1)
        .arg(pt + 0.5, 0, 'f', 1)
        .arg(pt + 4.0, 0, 'f', 1);
}

void applyAppearance(QApplication *app, const QMap<QString, QString> &s) {
    QFont base = QFontDatabase::systemFont(QFontDatabase::GeneralFont);
    QFont f(base);
    const QStringList fams = QFontDatabase::families();
    static const QStringList kPref = {
        QStringLiteral("A-OTF Shin Go Pr6N"),
        QStringLiteral("A-OTF Shin Go Pro"),
        QStringLiteral("A-OTF Shin Go Pr5")
    };
    for (const QString &fam : kPref) {
        if (fams.contains(fam)) {
            f.setStyleName(QString());
            f.setWeight(QFont::Normal);
            f.setFamilies({fam, base.family()});
            break;
        }
    }
    bool ok = false;
    double size = s.value(QStringLiteral("gui_font_size"), QStringLiteral("0")).toDouble(&ok);
    if (!ok || size <= 0.0) size = base.pointSizeF() > 0.0 ? base.pointSizeF() : 10.0;
    applyTabularNums(f);
    f.setPointSizeF(size);
    f.setHintingPreference(QFont::PreferFullHinting);
    f.setStyleStrategy(QFont::PreferAntialias);

    // Override QPlatformTheme per-class fonts (e.g. KDE's QAbstractItemView/QComboBox) so every
    // widget and delegate measures and paints with the exact same font.
    QPalette palette = app->palette();
    palette.setColor(QPalette::Window, QColor("#090b0e"));
    palette.setColor(QPalette::WindowText, QColor("#f2f5fa"));
    palette.setColor(QPalette::Base, QColor("#0c0f13"));
    palette.setColor(QPalette::Text, QColor("#f2f5fa"));
    palette.setColor(QPalette::Button, QColor("#191f27"));
    palette.setColor(QPalette::ButtonText, QColor("#9aa3b2"));
    palette.setColor(QPalette::Highlight, QColor("#1a3d2d"));
    app->setPalette(palette);
    app->setFont(f);
    for (const char *cls : {"QWidget", "QAbstractItemView", "QListView", "QComboBox",
                            "QMenu", "QLineEdit", "QAbstractSpinBox", "QPushButton", "QLabel"}) {
        app->setFont(f, cls);
    }
    app->setStyleSheet(buildStyleSheet(size));
}

QLabel *makeLabel(const QString &text, const QString &objName, bool wrap) {
    auto *l = new QLabel(text);
    if (!objName.isEmpty()) l->setObjectName(objName);
    l->setWordWrap(wrap);
    return l;
}

QPair<QFrame *, QVBoxLayout *> makeCard(const QString &title) {
    auto *f = new QFrame();
    f->setObjectName(QStringLiteral("deckPanel"));
    auto *lay = new QVBoxLayout(f);
    lay->setContentsMargins(12, 9, 12, 10);
    lay->setSpacing(7);
    if (!title.isEmpty()) lay->addWidget(makeLabel(title, QStringLiteral("h2")));
    return {f, lay};
}

void repolish(QWidget *w, const QString &objName) {
    if (w->objectName() != objName) {
        w->setObjectName(objName);
        w->style()->unpolish(w);
        w->style()->polish(w);
    }
}

// ------------------------------------------------------------------ RowDelegate
RowDelegate::RowDelegate(QObject *parent) : QStyledItemDelegate(parent) {}

QSize RowDelegate::sizeHint(const QStyleOptionViewItem &opt, const QModelIndex &) const {
    const QFontMetrics fm = opt.widget ? opt.widget->fontMetrics() : opt.fontMetrics;
    return QSize(100, fm.height() + 22);
}

void RowDelegate::paint(QPainter *g, const QStyleOptionViewItem &opt, const QModelIndex &idx) const {
    g->save();
    g->setRenderHint(QPainter::Antialiasing);
    bool selected = opt.state & QStyle::State_Selected;
    bool enabled = idx.flags() & Qt::ItemIsEnabled;
    if (selected || (enabled && (opt.state & QStyle::State_MouseOver))) {
        g->setPen(selected ? QColor(43,212,124,87) : QColor(Qt::transparent));
        g->setBrush(selected ? QColor("#141b19") : QColor(255,255,255,10));
        g->drawRoundedRect(QRectF(opt.rect).adjusted(.5, 2.5, -.5, -2.5), 7, 7);
    }

    QRect r = opt.rect.adjusted(10, 0, -10, 0);
    if (enabled) {
        QColor color(idx.data(kRoleColor).toString());
        bool limiting = color == QColor(kAccent);
        QPointF center(r.left()+3, r.center().y()+.5);
        g->setPen(Qt::NoPen);
        if (limiting) {
            g->setBrush(QColor(43,212,124,35));
            g->drawEllipse(center, 6, 6);
        }
        g->setBrush(color);
        g->drawEllipse(center, 3, 3);
        r.adjust(14, 0, 0, 0);
        QString badge = idx.data(kRoleDetail).toString();
        QFont f = opt.font;
        applyTabularNums(f);
        f.setPointSizeF(std::max(7., f.pointSizeF()-1.));
        f.setWeight(QFont::DemiBold);
        g->setFont(f);
        badge = g->fontMetrics().elidedText(badge, Qt::ElideRight, r.width()/2-12);
        int w = std::max(31, g->fontMetrics().horizontalAdvance(badge)+12);
        int h = g->fontMetrics().height()+4;
        QRect pill(r.right()-w+1, r.center().y()-h/2, w, h);
        g->setBrush(limiting ? QColor(43,212,124,31) : QColor("#1a2029"));
        g->drawRoundedRect(pill, 7, 7);
        g->setPen(QColor(limiting ? "#4ee898" : "#9aa3b2"));
        g->drawText(pill, Qt::AlignCenter, badge);
        r.adjust(0, 0, -w-7, 0);
    }
    g->setFont(opt.font);
    g->setPen(QColor(selected ? "#ffffff" : enabled ? "#d6dce5" : "#748192"));
    g->drawText(r, Qt::AlignVCenter, g->fontMetrics().elidedText(idx.data().toString(), Qt::ElideRight, r.width()));
    g->restore();
}

// ------------------------------------------------------------------ FlowLayout
FlowLayout::FlowLayout(QWidget *parent, int hSpacing, int vSpacing)
    : QLayout(parent), hSpace_(hSpacing), vSpace_(vSpacing) {
    setContentsMargins(0, 0, 0, 0);
}

FlowLayout::~FlowLayout() {
    while (QLayoutItem *item = takeAt(0)) delete item;
}

void FlowLayout::addItem(QLayoutItem *item) { items_.append(item); }

void FlowLayout::insertWidget(int index, QWidget *w) {
    addChildWidget(w);
    auto *item = new QWidgetItem(w);
    if (index < 0 || index >= items_.size()) items_.append(item);
    else items_.insert(index, item);
    invalidate();
}

int FlowLayout::count() const { return items_.size(); }

QLayoutItem *FlowLayout::itemAt(int index) const {
    return (index >= 0 && index < items_.size()) ? items_.at(index) : nullptr;
}

QLayoutItem *FlowLayout::takeAt(int index) {
    if (index < 0 || index >= items_.size()) return nullptr;
    return items_.takeAt(index);
}

int FlowLayout::heightForWidth(int width) const {
    return doLayout(QRect(0, 0, width, 0), true);
}

void FlowLayout::setGeometry(const QRect &rect) {
    QLayout::setGeometry(rect);
    doLayout(rect, false);
}

QSize FlowLayout::sizeHint() const { return minimumSize(); }

QSize FlowLayout::minimumSize() const {
    QSize size;
    for (const QLayoutItem *item : items_) size = size.expandedTo(item->minimumSize());
    const QMargins m = contentsMargins();
    size += QSize(m.left() + m.right(), m.top() + m.bottom());
    return size;
}

int FlowLayout::doLayout(const QRect &rect, bool testOnly) const {
    int left, top, right, bottom;
    getContentsMargins(&left, &top, &right, &bottom);
    QRect eff = rect.adjusted(+left, +top, -right, -bottom);
    int x = eff.x();
    int y = eff.y();
    int lineHeight = 0;

    for (QLayoutItem *item : items_) {
        QSize sh = item->sizeHint();
        int nextX = x + sh.width() + hSpace_;
        if (nextX - hSpace_ > eff.right() + 1 && lineHeight > 0) {
            x = eff.x();
            y += lineHeight + vSpace_;
            nextX = x + sh.width() + hSpace_;
            lineHeight = 0;
        }
        if (!testOnly) item->setGeometry(QRect(QPoint(x, y), sh));
        x = nextX;
        lineHeight = std::max(lineHeight, sh.height());
    }
    return y + lineHeight - rect.y() + bottom;
}

// ------------------------------------------------------------------ HotkeyEdit
QString hotkeyFromEvent(QKeyEvent *ev, bool *isBareModifier) {
    if (isBareModifier) *isBareModifier = false;
    int k = ev->key();
    switch (k) {
    case Qt::Key_Control: case Qt::Key_Shift: case Qt::Key_Alt: case Qt::Key_Meta:
    case Qt::Key_AltGr: case Qt::Key_Super_L: case Qt::Key_Super_R:
    case Qt::Key_Hyper_L: case Qt::Key_Hyper_R: case Qt::Key_CapsLock: case Qt::Key_NumLock:
        if (isBareModifier) *isBareModifier = true;
        return {};
    default: break;
    }

    Qt::KeyboardModifiers mods = ev->modifiers();
    QString name;
    switch (k) {
    case Qt::Key_PageUp:       name = QStringLiteral("pgup"); break;
    case Qt::Key_PageDown:     name = QStringLiteral("pgdn"); break;
    case Qt::Key_Home:         name = QStringLiteral("home"); break;
    case Qt::Key_End:          name = QStringLiteral("end"); break;
    case Qt::Key_Insert:       name = QStringLiteral("insert"); break;
    case Qt::Key_Delete:       name = QStringLiteral("delete"); break;
    case Qt::Key_Up:           name = QStringLiteral("up"); break;
    case Qt::Key_Down:         name = QStringLiteral("down"); break;
    case Qt::Key_Left:         name = QStringLiteral("left"); break;
    case Qt::Key_Right:        name = QStringLiteral("right"); break;
    case Qt::Key_Pause:        name = QStringLiteral("pause"); break;
    case Qt::Key_ScrollLock:   name = QStringLiteral("scrolllock"); break;
    case Qt::Key_Space:        name = QStringLiteral("space"); break;
    case Qt::Key_Minus:        name = (mods & Qt::KeypadModifier) ? QStringLiteral("kp_subtract") : QStringLiteral("minus"); break;
    case Qt::Key_Equal:        name = QStringLiteral("equal"); break;
    case Qt::Key_Plus:         name = (mods & Qt::KeypadModifier) ? QStringLiteral("kp_add") : QStringLiteral("plus"); break;
    case Qt::Key_BracketLeft:  name = QStringLiteral("["); break;
    case Qt::Key_BracketRight: name = QStringLiteral("]"); break;
    case Qt::Key_Tab:
    case Qt::Key_Backtab:      name = QStringLiteral("tab"); break;
    case Qt::Key_Backspace:    name = QStringLiteral("backspace"); break;
    default:
        if (k >= Qt::Key_F1 && k <= Qt::Key_F35) {
            name = QStringLiteral("f") + QString::number(k - Qt::Key_F1 + 1);
        } else if ((mods & Qt::KeypadModifier) && (ev->text() == QLatin1String("+") || ev->text() == QLatin1String("-"))) {
            name = ev->text() == QLatin1String("+") ? QStringLiteral("kp_add") : QStringLiteral("kp_subtract");
        } else if (k > 0x20 && k < 0x7f) {
            char ch = char(QChar(k).toLower().toLatin1());
            switch (ch) {
            case '!': name = QStringLiteral("1"); break;
            case '@': name = QStringLiteral("2"); break;
            case '#': name = QStringLiteral("3"); break;
            case '$': name = QStringLiteral("4"); break;
            case '%': name = QStringLiteral("5"); break;
            case '^': name = QStringLiteral("6"); break;
            case '&': name = QStringLiteral("7"); break;
            case '*': name = QStringLiteral("8"); break;
            case '(': name = QStringLiteral("9"); break;
            case ')': name = QStringLiteral("0"); break;
            case '_': name = QStringLiteral("minus"); break;
            case '+': name = QStringLiteral("equal"); break;
            case '{': name = QStringLiteral("bracketleft"); break;
            case '}': name = QStringLiteral("bracketright"); break;
            case ',': case '<': name = QStringLiteral("comma"); break;
            case '.': case '>': name = QStringLiteral("period"); break;
            case '/': case '?': name = QStringLiteral("slash"); break;
            case ';': case ':': name = QStringLiteral("semicolon"); break;
            case '\'': case '"': name = QStringLiteral("apostrophe"); break;
            case '`': case '~': name = QStringLiteral("grave"); break;
            case '\\': case '|': name = QStringLiteral("backslash"); break;
            case '-': name = QStringLiteral("minus"); break;
            case '=': name = QStringLiteral("equal"); break;
            case '[': name = QStringLiteral("bracketleft"); break;
            case ']': name = QStringLiteral("bracketright"); break;
            default:  name = QString(QLatin1Char(ch)); break;
            }
        }
        break;
    }
    if (name.isEmpty()) return {};

    QStringList parts;
    if (mods & Qt::ControlModifier) parts.append(QStringLiteral("ctrl"));
    if (mods & Qt::ShiftModifier)   parts.append(QStringLiteral("shift"));
    if (mods & Qt::AltModifier)     parts.append(QStringLiteral("alt"));
    if (mods & Qt::MetaModifier)    parts.append(QStringLiteral("super"));
    parts.append(name);
    return parts.join(QLatin1Char('+'));
}

HotkeyEdit::HotkeyEdit(const QString &t, QWidget *parent) : QWidget(parent), last_(t) {
    auto *h = new QHBoxLayout(this);
    h->setContentsMargins(0, 0, 0, 0);
    h->setSpacing(4);

    edit_ = new QLineEdit(t);
    edit_->setPlaceholderText(QStringLiteral("none"));
    edit_->setToolTip(QStringLiteral("Type e.g. ctrl+shift+pgup, alt+f5 — or click Record"));
    connect(edit_, &QLineEdit::editingFinished, this, &HotkeyEdit::commitTyped);

    btn_ = new TactileButton(QStringLiteral("Record"));
    btn_->setCheckable(true);
    btn_->setFixedWidth(84);
    connect(btn_, &QPushButton::toggled, this, &HotkeyEdit::onToggle);

    auto *clr = new TactileButton(QStringLiteral("✕"));
    clr->setObjectName(QStringLiteral("icon"));
    clr->setToolTip(QStringLiteral("Clear"));
    connect(clr, &QPushButton::clicked, this, [this]() { setVal(QStringLiteral("none")); });

    h->addWidget(edit_, 1);
    h->addWidget(btn_);
    h->addWidget(clr);

    timeout_ = new QTimer(this);
    timeout_->setSingleShot(true);
    timeout_->setInterval(10000);
    connect(timeout_, &QTimer::timeout, this, [this]() { btn_->setChecked(false); });
}

HotkeyEdit::~HotkeyEdit() {
    if (recording_) {
        if (auto *app = QApplication::instance()) app->removeEventFilter(this);
        if (btn_) btn_->releaseKeyboard();
    }
}

QString HotkeyEdit::text() const {
    QString t = edit_->text().trimmed();
    return t.isEmpty() ? QStringLiteral("none") : t;
}

void HotkeyEdit::setHotkeyText(const QString &t) {
    last_ = t;
    edit_->setText(t);
}

void HotkeyEdit::setVal(const QString &t) {
    edit_->setText(t);
    if (t != last_) {
        last_ = t;
        emit changed();
    }
}

void HotkeyEdit::commitTyped() {
    QString t = edit_->text().trimmed().toLower();
    t.remove(QLatin1Char(' '));
    setVal(t.isEmpty() ? QStringLiteral("none") : t);
}

void HotkeyEdit::onToggle(bool on) {
    auto *app = QApplication::instance();
    if (on) {
        recording_ = true;
        btn_->setText(QStringLiteral("Press…"));
        edit_->clear();
        if (app) app->installEventFilter(this);
        btn_->grabKeyboard();
        timeout_->start();
    } else {
        recording_ = false;
        if (app) app->removeEventFilter(this);
        btn_->releaseKeyboard();
        timeout_->stop();
        btn_->setText(QStringLiteral("Record"));
        if (edit_->text().isEmpty()) edit_->setText(last_);
    }
}

void HotkeyEdit::hideEvent(QHideEvent *ev) {
    if (recording_) btn_->setChecked(false);
    QWidget::hideEvent(ev);
}

bool HotkeyEdit::eventFilter(QObject *, QEvent *ev) {
    if (!recording_) return false;
    if (ev->type() == QEvent::ShortcutOverride) {
        ev->accept();
        return true;
    }
    if (ev->type() == QEvent::KeyPress) {
        auto *ke = static_cast<QKeyEvent *>(ev);
        if (ke->key() == Qt::Key_Escape && ke->modifiers() == Qt::NoModifier) {
            btn_->setChecked(false);
            return true;
        }
        bool bare = false;
        QString spec = hotkeyFromEvent(ke, &bare);
        if (bare) return true;
        if (!spec.isEmpty()) {
            btn_->setChecked(false);
            setVal(spec);
        }
        return true;
    }
    if (ev->type() == QEvent::KeyRelease) return true;
    return false;
}

// ------------------------------------------------------------------ PickProcessDialog
PickProcessDialog::PickProcessDialog(QWidget *parent, const QVector<ProcInfo> &procs, NameResolver *resolver)
    : QDialog(parent), resolver_(resolver) {
    setWindowTitle(QStringLiteral("Add program"));
    resize(520, 480);

    auto *lay = new QVBoxLayout(this);
    lay->setContentsMargins(12, 12, 12, 12);
    lay->addWidget(makeLabel(
        QStringLiteral("Pick a running process to create a preset for it. The program will always be "
                       "shown in the list from now on."),
        QStringLiteral("muted"), true));

    search_ = new QLineEdit();
    search_->setPlaceholderText(QStringLiteral("Search…"));
    connect(search_, &QLineEdit::textChanged, this, &PickProcessDialog::onFilter);
    lay->addWidget(search_);

    list_ = new QListWidget();
    list_->setItemDelegate(new RowDelegate(list_));
    list_->setAlternatingRowColors(false);

    QVector<ProcInfo> sorted = procs;
    std::sort(sorted.begin(), sorted.end(), [](const ProcInfo &a, const ProcInfo &b) {
        if (a.game != b.game) return a.game > b.game;
        if (a.gfx.isEmpty() != b.gfx.isEmpty()) return a.gfx.isEmpty() < b.gfx.isEmpty();
        return a.name.compare(b.name, Qt::CaseInsensitive) < 0;
    });

    for (const ProcInfo &p : sorted) {
        auto *it = new QListWidgetItem(p.name);
        it->setData(kRoleKey, p.key);
        it->setData(kRoleExe, p.exe);
        it->setData(kRoleName, p.name);
        QStringList det;
        if (!p.gfx.isEmpty()) det.append(p.gfx);
        if (p.wine) det.append(QStringLiteral("Wine"));
        det.append(p.key);
        it->setData(kRoleDetail, det.join(QStringLiteral(" · ")));
        it->setData(kRoleColor, p.game ? QString::fromLatin1(kAccent)
                                       : (!p.gfx.isEmpty() ? QStringLiteral("#5aa9ff")
                                                           : QStringLiteral("#3a3f4a")));
        it->setToolTip(p.exe);
        list_->addItem(it);
    }
    connect(list_, &QListWidget::itemDoubleClicked, this, [this](QListWidgetItem *) { onAccept(); });
    lay->addWidget(list_, 1);

    auto *row = new QHBoxLayout();
    row->addWidget(makeLabel(QStringLiteral("…or executable name:"), QStringLiteral("formlabel")));
    manual_ = new QLineEdit();
    manual_->setPlaceholderText(QStringLiteral("e.g. eldenring.exe"));
    row->addWidget(manual_, 1);
    lay->addLayout(row);

    auto *bb = new QDialogButtonBox(QDialogButtonBox::Ok | QDialogButtonBox::Cancel);
    if (auto *okb = bb->button(QDialogButtonBox::Ok)) {
        okb->setText(QStringLiteral("Add"));
        okb->setObjectName(QStringLiteral("primary"));
    }
    connect(bb, &QDialogButtonBox::accepted, this, &PickProcessDialog::onAccept);
    connect(bb, &QDialogButtonBox::rejected, this, &QDialog::reject);
    lay->addWidget(bb);
}

void PickProcessDialog::onFilter(const QString &t) {
    QString q = t.toLower();
    for (int i = 0; i < list_->count(); ++i) {
        QListWidgetItem *it = list_->item(i);
        QString k = it->data(kRoleKey).toString();
        QString exe = it->data(kRoleExe).toString().toLower();
        QString nm = it->data(kRoleName).toString().toLower();
        it->setHidden(!q.isEmpty() && !nm.contains(q) && !k.contains(q) && !exe.contains(q));
    }
}

void PickProcessDialog::onAccept() {
    QString m = manual_->text().trimmed();
    if (!m.isEmpty()) {
        resultKey_ = sanitizeKey(basenameAny(m));
        resultName_ = resolver_ ? resolver_->title(m) : resultKey_;
    } else if (auto *it = list_->currentItem(); it && !it->isHidden()) {
        resultKey_ = it->data(kRoleKey).toString();
        resultName_ = it->data(kRoleName).toString();
    } else {
        return;
    }
    accept();
}

QString layerStatus(const InstallInfo &info) {
    if (!info.layerInstalled) return "not installed";
    if (info.layerVersion.isEmpty()) return "version unknown";
    return "v" + info.layerVersion + (info.layerMismatch ? " mismatch" : "");
}

// The App card and the anchored popover share one set of state-dependent actions.
QWidget *makeUpdateControls(MainWindow *win, QFrame *popover) {
    auto *updater = win->updater();
    auto *controls = new QWidget;
    auto *layout = new QVBoxLayout(controls);
    layout->setContentsMargins(0, 0, 0, 0);
    layout->setSpacing(9);
    auto *status = makeLabel({}, "formlabel", true);
    status->setObjectName("updateMessage");
    status->setTextFormat(Qt::PlainText);
    status->setSizePolicy(QSizePolicy::Ignored, QSizePolicy::Preferred);
    layout->addWidget(status);
    auto *command = makeLabel({}, "chip", true);
    command->setTextFormat(Qt::PlainText);
    command->setTextInteractionFlags(Qt::TextSelectableByMouse);
    layout->addWidget(command);
    auto *bar = new QProgressBar;
    bar->setObjectName("updateProgress");
    bar->setFixedHeight(4);
    bar->setTextVisible(false);
    layout->addWidget(bar);
    auto *buttons = new QHBoxLayout;
    buttons->setSpacing(7);
    auto *action = new TactileButton("");
    auto *view = new TactileButton(popover ? "Releases" : "View releases");
    auto *more = new TactileButton("Settings");
    buttons->addWidget(action);
    buttons->addWidget(view);
    buttons->addStretch();
    buttons->addWidget(more);
    layout->addLayout(buttons);

    using State = Updater::State;
    auto refresh = [=] {
        State state = updater->state();
        const auto &release = updater->release();
        bool available = state == State::Available;
        bool restart = state == State::RestartRequired;
        bool download = state == State::Downloading;
        bool installing = state == State::Installing;
        bool managed = available && !updater->canInstall();
        bool busy = download || installing;
        QString text = updater->status();
        if (available && popover && !release.summary.isEmpty()) text = release.summary;
        // Bound even unbroken text and error output to a few readable lines.
        text = text.simplified();
        if (text.size() > 160) text = text.left(157) + "…";
        status->setText(text);
        command->setText(managed ? updater->installInfo().packageUpdateCommand : QString());
        command->setVisible(managed);
        bar->setVisible(busy);
        bar->setValue(updater->progress());
        QString label = popover ? "Check now" : "Check for updates";
        if (state == State::Checking) label = "Checking…";
        if (available) label = popover ? "Update to v" + release.version : "Update now";
        if (managed) label = "Copy command";
        if (download) label = "Cancel";
        if (restart) label = "Restart Pacer";
        action->setText(label);
        action->setEnabled(state != State::Checking);
        action->setVisible(!installing);
        repolish(action, (available && !managed) || restart ? "primary" : "updateAction");
        view->setVisible(!popover || available);
        more->setText(available || restart ? "Later" : "Settings");
        more->setVisible(popover && !busy);
    };
    QObject::connect(updater, &Updater::stateChanged, controls, refresh);
    QObject::connect(updater, &Updater::installInfoChanged, controls, refresh);
    QObject::connect(updater, &Updater::progressChanged, bar, &QProgressBar::setValue);
    QObject::connect(action, &QPushButton::clicked, controls, [=] {
        switch (updater->state()) {
        case State::Available:
            if (updater->canInstall()) updater->installUpdate();
            else {
                QApplication::clipboard()->setText(updater->installInfo().packageUpdateCommand);
                action->setText("Copied");
                win->showToast("Copied update command");
            }
            break;
        case State::Downloading: updater->cancel(); break;
        case State::RestartRequired: win->restartUpdatedApp(); break;
        default: updater->checkForUpdates();
        }
    });
    QObject::connect(view, &QPushButton::clicked, controls, [updater] {
        QDesktopServices::openUrl(updater->release().page);
    });
    QObject::connect(more, &QPushButton::clicked, controls, [=] {
        if (!popover) return;
        popover->hide();
        if (updater->state() == State::Available || updater->state() == State::RestartRequired) return;
        win->openSettings();
        win->settingsPage()->tabs()->setCurrentIndex(3);
    });
    refresh();
    return controls;
}

UpdatePopover::UpdatePopover(MainWindow *win, QPushButton *anchor) : QFrame(win), anchor_(anchor) {
    setObjectName("updatePopover");
    auto *updater = win->updater();
    auto *column = new QVBoxLayout(this);
    column->setContentsMargins(16, 14, 16, 15);
    column->setSpacing(11);
    auto *header = new QHBoxLayout;
    header->addWidget(makeLabel("Pacer Updates", "h2"));
    header->addStretch();
    auto *pill = makeLabel({}, "chip");
    header->addWidget(pill);
    column->addLayout(header);
    auto *versions = new QHBoxLayout;
    auto *gui = makeLabel("GUI v" + updater->installInfo().guiVersion + "  ·", "metricLabel");
    auto *layer = makeLabel({}, "metricLabel");
    versions->addWidget(gui);
    versions->addWidget(layer);
    versions->addStretch();
    column->addLayout(versions);
    for (auto *label : {pill, gui, layer}) {
        auto f = label->font();
        applyTabularNums(f);
        label->setFont(f);
        label->setTextFormat(Qt::PlainText);
    }
    column->addWidget(makeUpdateControls(win, this));
    auto refresh = [=] {
        const auto &info = updater->installInfo();
        layer->setText("Layer " + layerStatus(info));
        repolish(layer, info.layerMismatch ? "warning" : "metricLabel");
        bool ready = updater->state() == Updater::State::RestartRequired;
        bool available = updater->state() == Updater::State::Available;
        pill->setText(ready ? "Restart ready" : available ? "v" + updater->release().version + " ready"
                                                          : "v" + info.guiVersion);
        repolish(pill, ready || available ? "chipLive" : "chip");
        reposition();
    };
    connect(updater, &Updater::stateChanged, this, refresh);
    connect(updater, &Updater::installInfoChanged, this, refresh);
    auto *opacity = new QGraphicsOpacityEffect(this);
    setGraphicsEffect(opacity);
    connect(&entrance_, &QVariantAnimation::valueChanged, this, [this, opacity](const QVariant &v) {
        opacity->setOpacity(v.toDouble());
        move(origin_ + QPoint(0, qRound(6 * (1 - v.toDouble()))));
    });
    connect(anchor_, &QPushButton::clicked, this, [this] {
        if (isVisible()) return hide();
        bool keyboard = window()->testAttribute(Qt::WA_KeyboardFocusChange);
        tween(entrance_, 0, 0);
        show();
        raise();
        reposition();
        qApp->installEventFilter(this);
        tween(entrance_, 1, keyboard ? 0 : animDuration(160));
        if (keyboard) {
            for (auto *b : findChildren<QPushButton *>()) {
                if (!b->isVisible() || !b->isEnabled()) continue;
                b->setFocus(Qt::TabFocusReason);
                break;
            }
        }
    });
    hide();
    refresh();
}

void UpdatePopover::reposition() {
    if (!isVisible()) return;
    const QPoint pos = anchor_->mapTo(parentWidget(), QPoint());
    layout()->activate();
    int w = qMin(parentWidget()->width() - 20, qMax(392, minimumSizeHint().width()));
    int h = qMin(parentWidget()->height() - 20, layout()->totalHeightForWidth(w));
    resize(w, h > 0 ? h : sizeHint().height());
    origin_ = {qBound(0, pos.x(), parentWidget()->width() - width()), qMax(4, pos.y() - height() - 8)};
    move(origin_);
}

bool UpdatePopover::eventFilter(QObject *watched, QEvent *ev) {
    if (ev->type() == QEvent::KeyPress && static_cast<QKeyEvent *>(ev)->key() == Qt::Key_Escape) {
        hide();
        anchor_->setFocus(Qt::ShortcutFocusReason);
        return true;
    }
    if (ev->type() == QEvent::MouseButtonPress) {
        auto *widget = qobject_cast<QWidget *>(watched);
        if (widget && widget != this && widget != anchor_ &&
            !isAncestorOf(widget) && !anchor_->isAncestorOf(widget))
            hide();
    }
    if ((watched == anchor_ && ev->type() == QEvent::Move) ||
        (watched == this && ev->type() == QEvent::LayoutRequest)) reposition();
    return false;
}

void UpdatePopover::hideEvent(QHideEvent *ev) {
    qApp->removeEventFilter(this);
    entrance_.stop();
    QFrame::hideEvent(ev);
}

} // namespace pacer
