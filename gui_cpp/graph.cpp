#include "graph.h"
#include "widgets.h"

#include <QGuiApplication>
#include <QMouseEvent>
#include <QPainter>
#include <QPainterPath>

#include <algorithm>
#include <cmath>
#include <cstring>

namespace pacer {

FrameGraph::FrameGraph(QWidget *parent) : QWidget(parent) {
    setMinimumHeight(124);
    setMouseTracking(true);
    setSizePolicy(QSizePolicy::Expanding, QSizePolicy::Expanding);
    setAttribute(Qt::WA_OpaquePaintEvent, true);
}

void FrameGraph::clear() {
    if (count_ == 0 && targetMs_ == 0.0f) return; // zero redundant repaints
    hoverX_ = -1;
    count_ = 0;
    targetMs_ = 0.0f;
    update();
}

void FrameGraph::setData(const float *ft, const float *waits, int count, float targetMs) {
    if (count < 0) count = 0;
    if (count > kMaxPoints) {
        ft += (count - kMaxPoints);
        if (waits) waits += (count - kMaxPoints);
        count = kMaxPoints;
    }
    if (count == 0 && count_ == 0 && targetMs_ == targetMs) return;
    count_ = count;
    targetMs_ = targetMs;
    if (count > 0) {
        std::memcpy(ft_.data(), ft, size_t(count) * sizeof(float));
        if (waits) std::memcpy(waits_.data(), waits, size_t(count) * sizeof(float));
        else std::memset(waits_.data(), 0, size_t(count) * sizeof(float));
    }
    update();
}

static QFont graphFont() {
    QFont f = QGuiApplication::font();
    f.setPixelSize(11);
    applyTabularNums(f);
    return f;
}

void FrameGraph::rebuildBackdrop(float top) {
    cachedSize_ = size();
    cachedTop_ = top;
    const qreal dpr = devicePixelRatioF();
    backdrop_ = QPixmap(qCeil(width()*dpr), qCeil(height()*dpr));
    backdrop_.setDevicePixelRatio(dpr);
    backdrop_.fill(QColor("#0d1116"));
    QPainter p(&backdrop_);
    p.setFont(graphFont());
    p.setRenderHint(QPainter::Antialiasing);
    p.setBrush(QColor("#07090c"));
    p.setPen(QColor("#1b2029"));
    p.drawRoundedRect(QRectF(rect()).adjusted(.5,.5,-.5,-.5), 8, 8);
    p.setRenderHint(QPainter::Antialiasing, false);
    int gutter = p.fontMetrics().horizontalAdvance("100.0") + 16;
    plot_ = QRectF(rect()).adjusted(gutter, 13, -10, -13);
    for (int i = 0; i <= 4; ++i) {
        int y = qRound(plot_.bottom() - i * plot_.height()/4);
        p.setPen(QColor("#1b2029"));
        p.drawLine(gutter, y, width()-10, y);
        p.setPen(QColor("#748192"));
        p.drawText(2, y-9, gutter-10, 18, Qt::AlignVCenter | Qt::AlignRight,
                   QString::number(top*i/4, 'f', 1));
    }
}

void FrameGraph::mouseMoveEvent(QMouseEvent *ev) {
    int x = ev->pos().x();
    if (hoverX_ == x) return;
    hoverX_ = x;
    update();
}

void FrameGraph::leaveEvent(QEvent *) {
    if (hoverX_ < 0) return;
    hoverX_ = -1;
    update();
}

void FrameGraph::hideEvent(QHideEvent *) { hoverX_ = -1; }

void FrameGraph::paintEvent(QPaintEvent *) {
    if (width() <= 0 || height() <= 0) return;
    float maxMs = std::max(2.f, targetMs_ * 1.5f);
    for (int i = 0; i < count_; ++i) maxMs = std::max(maxMs, ft_[i] * 1.15f);
    // Quantize the range so small fluctuations don't invalidate the grid.
    float step = maxMs < 10 ? 1 : 4;
    float top = std::min(100.f, std::ceil(maxMs/step)*step);
    if (cachedSize_ != size() || backdrop_.devicePixelRatio() != devicePixelRatioF() || cachedTop_ != top)
        rebuildBackdrop(top);
    QPainter p(this);
    p.drawPixmap(0, 0, backdrop_);
    if (plot_.width() < 1) return;
    p.setFont(graphFont());
    if (!count_) {
        p.setPen(QColor("#748192"));
        p.drawText(plot_, Qt::AlignCenter, "Waiting for frames");
        return;
    }

    const double dx = plot_.width()/(kMaxPoints-1);
    const double x0 = plot_.right() - (count_-1)*dx;
    auto yOf = [&](float v) {
        return plot_.bottom() - plot_.height() * (std::isfinite(v) ? std::clamp(v/top, 0.f, 1.f) : 0.f);
    };
    p.setRenderHint(QPainter::Antialiasing);
    QPainterPath trace, wait;
    trace.moveTo(x0, yOf(ft_[0]));
    wait.moveTo(x0, plot_.bottom());
    for (int i = 0; i < count_; ++i) {
        double x = x0+i*dx;
        if (i) trace.lineTo(x, yOf(ft_[i]));
        wait.lineTo(x, yOf(waits_[i]));
    }
    wait.lineTo(plot_.bottomRight());
    p.fillPath(wait, QColor(84,166,232,24));
    QPainterPath area = trace;
    area.lineTo(plot_.bottomRight());
    area.lineTo(x0, plot_.bottom());
    QLinearGradient fade(plot_.topLeft(), plot_.bottomLeft());
    fade.setColorAt(0, QColor(43,212,124,88));
    fade.setColorAt(1, QColor(43,212,124,3));
    p.fillPath(area, fade);
    p.setPen(QPen(QColor("#2bd47c"), 1.75, Qt::SolidLine, Qt::RoundCap, Qt::RoundJoin));
    p.drawPath(trace);

    auto tag = [&](QString text, int x, int y, bool hover) {
        int w = std::min(width()-10, p.fontMetrics().horizontalAdvance(text)+16);
        int h = p.fontMetrics().height()+6;
        QRect box(std::clamp(x, 5, width()-w-5), std::clamp(y, 5, height()-h-5), w, h);
        p.setPen(QColor(hover ? "#40524b" : "#283d35"));
        p.setBrush(QColor("#10191b"));
        p.drawRoundedRect(box, 6, 6);
        p.setPen(QColor(hover ? "#f2f5fa" : "#98cdb3"));
        p.drawText(box, Qt::AlignCenter, p.fontMetrics().elidedText(text, Qt::ElideRight, w-8));
    };
    if (targetMs_ > 0 && targetMs_ <= top) {
        int y = qRound(yOf(targetMs_));
        p.setRenderHint(QPainter::Antialiasing, false);
        p.setPen(QPen(QColor(190,240,214,155), 1, Qt::DashLine));
        p.drawLine(int(plot_.left()), y, int(plot_.right()), y);
        p.setRenderHint(QPainter::Antialiasing);
        tag(QString("Target  %1 ms").arg(targetMs_, 0, 'f', 2), width(), y-26, false);
    }
    if (hoverX_ < x0-dx/2 || hoverX_ > plot_.right()+dx/2) return;
    int i = std::clamp(qRound((hoverX_-x0)/dx), 0, count_-1);
    QPointF point(x0+i*dx, yOf(ft_[i]));
    p.setPen(QPen(QColor("#9aa3b2"), 1));
    p.drawLine(QPointF(point.x(), plot_.top()), QPointF(point.x(), plot_.bottom()));
    p.setPen(QPen(QColor("#f2f5fa"), 1.5));
    p.setBrush(QColor(kAccent));
    p.drawEllipse(point, 4, 4);
    QString text = QString("%1 ms · wait %2 ms").arg(ft_[i], 0, 'f', 2).arg(waits_[i], 0, 'f', 1);
    tag(text, hoverX_-p.fontMetrics().horizontalAdvance(text)/2-8,
        point.y() < height()/2 ? height()-32 : 10, true);
}

} // namespace pacer
