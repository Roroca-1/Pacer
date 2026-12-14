#pragma once

#include <QWidget>
#include <QPixmap>
#include <array>

namespace pacer {

class FrameGraph : public QWidget {
    Q_OBJECT
public:
    static constexpr int kMaxPoints = 240;

    explicit FrameGraph(QWidget *parent = nullptr);
    void setData(const float *ft, const float *waits, int count, float targetMs);
    void clear();

protected:
    void mouseMoveEvent(QMouseEvent *ev) override;
    void leaveEvent(QEvent *) override;
    void hideEvent(QHideEvent *) override;
    void paintEvent(QPaintEvent *ev) override;

private:
    std::array<float, kMaxPoints> ft_{};
    std::array<float, kMaxPoints> waits_{};
    int count_ = 0;
    void rebuildBackdrop(float top);
    QPixmap backdrop_;
    QSize cachedSize_;
    float cachedTop_ = 0;
    QRectF plot_;
    int hoverX_ = -1;
    float targetMs_ = 0.0f;
};

} // namespace pacer
