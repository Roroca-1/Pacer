#include "graph.h"
#include "widgets.h"

#include <QPainter>
#include <QPainterPath>

#include <algorithm>
#include <cmath>
#include <cstring>

namespace pacer {

FrameGraph::FrameGraph(QWidget *parent) : QWidget(parent) {
    setMinimumHeight(120);
    setSizePolicy(QSizePolicy::Expanding, QSizePolicy::Expanding);
    setAttribute(Qt::WA_OpaquePaintEvent, true);
}

void FrameGraph::clear() {
    if (count_ == 0 && targetMs_ == 0.0f) return; // zero redundant repaints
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

void FrameGraph::paintEvent(QPaintEvent *) {
    QPainter g(this);
    g.setRenderHint(QPainter::Antialiasing, true);
    g.fillRect(rect(), QColor(QStringLiteral("#0f1114")));

    QFont f = font();
    f.setPointSizeF(std::max(7.0, f.pointSizeF() - 1.5));
    g.setFont(f);
    int lw = g.fontMetrics().horizontalAdvance(QStringLiteral("000.0")) + 8;
    QRect r = rect().adjusted(lw, 6, -6, -6);

    float top = std::max(targetMs_ > 0.0f ? targetMs_ * 2.0f : 0.0f, 2.0f);
    for (int i = 0; i < count_; ++i) top = std::max(top, ft_[size_t(i)] * 1.15f);
    top = std::min(top, 100.0f);

    const QColor gridCol(QStringLiteral("#1f2329"));
    const QColor textCol(QStringLiteral("#5d636d"));
    for (double frac : {0.0, 0.5, 1.0}) {
        int y = int(r.bottom() - frac * r.height());
        g.setPen(QPen(gridCol, 1));
        g.drawLine(r.left(), y, r.right(), y);
        g.setPen(textCol);
        g.drawText(0, y - 7, lw - 5, 14, Qt::AlignRight | Qt::AlignVCenter,
                   QString::number(top * frac, 'f', 1));
    }

    if (count_ == 0) {
        g.setPen(textCol);
        g.drawText(r, Qt::AlignCenter, QStringLiteral("no frames"));
        return;
    }

    const double dx = double(r.width()) / double(kMaxPoints - 1);
    const double x0 = double(r.right()) - double(count_ - 1) * dx;
    auto yOf = [&](float v) -> double {
        double d = std::isfinite(v) ? double(v) : 0.0;
        double clamped = std::clamp(d, 0.0, double(top));
        return double(r.bottom()) - (clamped / double(top)) * double(r.height());
    };

    // Translucent limiter-wait fill
    {
        QPainterPath p;
        p.moveTo(x0, r.bottom());
        for (int i = 0; i < count_; ++i)
            p.lineTo(x0 + double(i) * dx, yOf(waits_[size_t(i)]));
        p.lineTo(x0 + double(count_ - 1) * dx, r.bottom());
        g.fillPath(p, QColor(43, 212, 124, 34));
    }

    // Dashed target line
    if (targetMs_ > 0.0f) {
        g.setPen(QPen(QColor(QStringLiteral("#9aa1ab")), 1, Qt::DashLine));
        int y = int(yOf(targetMs_));
        g.drawLine(r.left(), y, r.right(), y);
    }

    // Frametime polyline
    {
        QPainterPath p;
        p.moveTo(x0, yOf(ft_[0]));
        for (int i = 1; i < count_; ++i)
            p.lineTo(x0 + double(i) * dx, yOf(ft_[size_t(i)]));
        g.setPen(QPen(QColor(kAccent), 1.5));
        g.drawPath(p);
    }
}

} // namespace pacer
