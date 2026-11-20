#pragma once

#include <QWidget>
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
    void paintEvent(QPaintEvent *ev) override;

private:
    std::array<float, kMaxPoints> ft_{};
    std::array<float, kMaxPoints> waits_{};
    int count_ = 0;
    float targetMs_ = 0.0f;
};

} // namespace pacer
