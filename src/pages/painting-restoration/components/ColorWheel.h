#pragma once

#include <QColor>
#include <QImage>
#include <QPointF>
#include <QWidget>

class QMouseEvent;
class QPaintEvent;

namespace xuandu {

class ColorWheel : public QWidget {
  Q_OBJECT

 public:
  explicit ColorWheel(QWidget* parent = nullptr);

  QColor color() const { return color_; }
  void setColor(const QColor& color);
  double hueDegrees() const { return hue_; }
  double saturation() const { return saturation_; }
  double value() const { return value_; }

  QSize sizeHint() const override;
  QSize minimumSizeHint() const override;

 signals:
  void colorChanged(const QColor& color);

 protected:
  void paintEvent(QPaintEvent* event) override;
  void mousePressEvent(QMouseEvent* event) override;
  void mouseMoveEvent(QMouseEvent* event) override;
  void mouseReleaseEvent(QMouseEvent* event) override;

 private:
  enum class DragTarget {
    None,
    Ring,
    Triangle,
  };

  struct WheelGeometry {
    qreal side = 0.0;
    QPointF center;
    qreal outerRadius = 0.0;
    qreal innerRadius = 0.0;
    qreal triRadius = 0.0;
    QPointF vHue;
    QPointF vWhite;
    QPointF vBlack;
  };

  WheelGeometry computeGeometry() const;
  void ensureTriangleCache(const WheelGeometry& geom, qreal dpr);
  void updateFromRingPos(const QPointF& pos, const WheelGeometry& geom);
  void updateFromTrianglePos(const QPointF& pos, const WheelGeometry& geom);
  void syncColorFromHsv(bool emitSignal);

  double hue_ = 7.0;         // [0, 360)
  double saturation_ = 0.85; // [0, 1]
  double value_ = 0.72;      // [0, 1]
  QColor color_;
  DragTarget dragTarget_ = DragTarget::None;

  QImage triangleCache_;
  int cachedSidePx_ = 0;
  double cachedHue_ = -1.0;
};

}  // namespace xuandu
