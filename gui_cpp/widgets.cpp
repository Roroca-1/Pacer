#include "widgets.h"
#include "config.h"
#include "names.h"

#include <QApplication>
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
QMainWindow, QWidget#root, QDialog { background: #131519; color: #dfe2e7; }
QWidget { color: #dfe2e7; }
QToolTip { background: #22262d; color: #dfe2e7; border: 1px solid #3a3f49; padding: 3px; }
QFrame#sidebar { background: #17191e; border: none; }
QSplitter#mainSplitter::handle:horizontal {
    width: 7px;
    background: #262931;
    border-left: 3px solid #17191e;
    border-right: 3px solid #131519;
}
QSplitter#mainSplitter::handle:horizontal:hover {
    background: #3d4554;
    border-left: 2px solid #17191e;
    border-right: 2px solid #131519;
}
QSplitter#mainSplitter::handle:horizontal:pressed {
    background: #2bd47c;
    border-left: 2px solid #17191e;
    border-right: 2px solid #131519;
}
QFrame#card { background: #181b20; border: 1px solid #262a31; border-radius: 3px; }
QLabel#title { font-size: %1pt; font-weight: 600; }
QLabel#h2 { font-weight: 600; color: #f0f2f5; }
QLabel#muted { color: #8a919d; font-size: %2pt; }
QLabel#section { color: #7c8390; font-size: %2pt; font-weight: 700; padding: 6px 2px 2px 2px; }
QLabel#formlabel { color: #a3aab5; }
QLabel#chip { background: #22262d; border-radius: 2px; padding: 2px 8px; color: #a3aab5; font-size: %2pt; }
QLabel#chipLive { background: #15382a; border-radius: 2px; padding: 2px 8px; color: #2bd47c; font-size: %2pt; }
QLabel#chipBg { background: #3a3015; border-radius: 2px; padding: 2px 8px; color: #ffc861; font-size: %2pt; }
QLabel#stat { font-size: %3pt; font-weight: 600; }
QListWidget { background: transparent; border: none; outline: 0; }
QListWidget::item { border-radius: 2px; }
QListWidget::item:hover { background: #1f2228; }
QListWidget::item:selected { background: #1d3328; }
QPushButton { background: #23272e; border: 1px solid #30353e; border-radius: 3px; padding: 3px 10px; min-height: 18px; }
QPushButton:hover { background: #2a2f37; border-color: #3a404a; }
QPushButton:pressed { background: #1f2228; }
QPushButton:checked { background: #1b3b2c; border-color: #2bd47c; color: #ffffff; }
QPushButton:disabled { color: #5d636d; }
QPushButton#primary { background: #2bd47c; color: #0b1a12; border: none; font-weight: 600; }
QPushButton#primary:hover { background: #45e290; }
QPushButton#danger { background: transparent; color: #ff7070; border: 1px solid #4d2a2a; }
QPushButton#danger:hover { background: #2a1a1a; }
QPushButton#quick { padding: 3px 7px; min-width: 34px; }
QPushButton#seg { border-radius: 0px; padding: 4px 14px; }
QPushButton#segL { border-top-right-radius: 0; border-bottom-right-radius: 0; padding: 4px 14px; }
QPushButton#segR { border-top-left-radius: 0; border-bottom-left-radius: 0; padding: 4px 14px; }
QPushButton#nav { text-align: left; background: transparent; border: none; padding: 5px 8px; color: #a3aab5; }
QPushButton#nav:hover { color: #ffffff; }
QPushButton#nav:checked { background: #1f2228; color: #ffffff; }
QPushButton#icon { padding: 0px; min-width: 22px; max-width: 22px; min-height: 20px; max-height: 20px; }
QSpinBox, QDoubleSpinBox, QLineEdit, QComboBox { background: #0f1114; border: 1px solid #30353e;
    border-radius: 3px; padding: 2px 6px; min-height: 18px; selection-background-color: #1f5c3f; }
QSpinBox QLineEdit, QDoubleSpinBox QLineEdit { background: transparent; border: none; padding: 0px 3px; min-height: 0px; }
QDoubleSpinBox#fps { font-size: %4pt; font-weight: 600; padding: 2px 6px; min-width: 145px; }
QDoubleSpinBox#fps QLineEdit { padding: 0px 6px; }
QDoubleSpinBox#fps::up-button, QDoubleSpinBox#fps::down-button {
    subcontrol-origin: border; width: 0px; height: 0px; border: none;
}
QSpinBox:focus, QDoubleSpinBox:focus, QLineEdit:focus, QComboBox:focus { border-color: #2bd47c; }
QComboBox QAbstractItemView { background: #181b20; border: 1px solid #30353e; selection-background-color: #1d3328; }
QSlider::groove:horizontal { height: 4px; background: #2a2e36; border-radius: 2px; }
QSlider::sub-page:horizontal { background: #2bd47c; border-radius: 2px; }
QSlider::handle:horizontal { background: #e8eaed; width: 12px; margin: -5px 0; border-radius: 2px; }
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
        .arg(pt + 5.0, 0, 'f', 1)
        .arg(small, 0, 'f', 1)
        .arg(pt + 3.0, 0, 'f', 1)
        .arg(pt + 6.0, 0, 'f', 1);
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
    f.setPointSizeF(size);
    f.setHintingPreference(QFont::PreferFullHinting);
    f.setStyleStrategy(QFont::PreferAntialias);

    // Override QPlatformTheme per-class fonts (e.g. KDE's QAbstractItemView/QComboBox) so every
    // widget and delegate measures and paints with the exact same font.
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
    f->setObjectName(QStringLiteral("card"));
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
    return QSize(100, fm.height() + 10);
}

void RowDelegate::paint(QPainter *g, const QStyleOptionViewItem &option, const QModelIndex &idx) const {
    QStyleOptionViewItem opt = option;
    initStyleOption(&opt, idx);
    opt.text.clear();
    if (opt.widget)
        opt.widget->style()->drawControl(QStyle::CE_ItemViewItem, &opt, g, opt.widget);

    QRect r = opt.rect.adjusted(8, 0, -8, 0);
    g->save();
    g->setRenderHint(QPainter::Antialiasing, true);

    QString col = idx.data(kRoleColor).toString();
    if (!col.isEmpty()) {
        g->setPen(Qt::NoPen);
        g->setBrush(QColor(col));
        g->drawEllipse(QRectF(r.left(), r.center().y() - 3.0, 6.0, 6.0));
        r.setLeft(r.left() + 13);
    }

    const QFont baseFont = QApplication::font();
    const double basePt = baseFont.pointSizeF() > 0.0 ? baseFont.pointSizeF() : 10.0;

    QString detail = idx.data(kRoleDetail).toString();
    int dw = 0;
    if (!detail.isEmpty()) {
        QFont df = baseFont;
        df.setPointSizeF(std::max(7.0, basePt - 1.0));
        g->setFont(df);
        const QFontMetrics dfm = g->fontMetrics();
        int maxDw = r.width() / 2;
        QString elided = dfm.elidedText(detail, Qt::ElideRight, maxDw);
        dw = std::min(maxDw, std::max(dfm.horizontalAdvance(elided), dfm.boundingRect(elided).width()) + 2);
        QRect dRect(r.x() + r.width() - dw, r.top(), dw, r.height());
        g->setPen(QColor(QStringLiteral("#7c8390")));
        g->drawText(dRect, Qt::AlignVCenter | Qt::AlignRight, elided);
    }

    g->setFont(baseFont);
    const QFontMetrics fm = g->fontMetrics();
    bool sel = (opt.state & QStyle::State_Selected) != 0;
    bool en = (idx.flags() & Qt::ItemIsEnabled) != 0;
    g->setPen(en ? QColor(sel ? QStringLiteral("#ffffff") : QStringLiteral("#dfe2e7"))
                 : QColor(QStringLiteral("#5d636d")));
    int tw = std::max(0, r.width() - dw - (dw > 0 ? 10 : 0));
    g->drawText(QRect(r.left(), r.top(), tw, r.height()),
                Qt::AlignVCenter | Qt::AlignLeft,
                fm.elidedText(idx.data(Qt::DisplayRole).toString(), Qt::ElideRight, tw));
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

    btn_ = new QPushButton(QStringLiteral("Record"));
    btn_->setCheckable(true);
    btn_->setFixedWidth(84);
    connect(btn_, &QPushButton::toggled, this, &HotkeyEdit::onToggle);

    auto *clr = new QPushButton(QStringLiteral("✕"));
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

} // namespace pacer
