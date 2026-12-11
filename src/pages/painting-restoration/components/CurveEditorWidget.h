#pragma once

#include <QWidget>

#include <array>
#include <vector>

#include "core/imaging/ColorAdjustmentEngine.h"

namespace xuandu {

class CurveEditorWidget : public QWidget {
  Q_OBJECT

 public:
  explicit CurveEditorWidget(QWidget* parent = nullptr);

  void setChannel(CurveChannel channel);
  void setControlPoints(const std::vector<CurvePoint>& points, int preserveSelectedIndex = -1);
  void setHistogram(const std::array<int, 256>& histogram);

  const std::vector<CurvePoint>& controlPoints() const { return points_; }
  int selectedIndex() const { return selectedIndex_; }
  void setSelectedPointCoords(int x, int y, bool commit);
  bool removeSelectedPoint();

 signals:
  void pointsPreviewChanged(const std::vector<xuandu::CurvePoint>& points);
  void pointsCommitted(
      const std::vector<xuandu::CurvePoint>& beforePoints,
      const std::vector<xuandu::CurvePoint>& afterPoints);
  void selectedPointChanged(int index, int x, int y, bool canDelete);

 protected:
  void paintEvent(QPaintEvent* event) override;
  void mousePressEvent(QMouseEvent* event) override;
  void mouseMoveEvent(QMouseEvent* event) override;
  void mouseReleaseEvent(QMouseEvent* event) override;
  void keyPressEvent(QKeyEvent* event) override;

 private:
  QRectF plotRect() const;
  QPointF curveToWidget(int x, int y) const;
  CurvePoint widgetToCurve(const QPointF& pos) const;
  int hitTestPoint(const QPointF& pos) const;
  void emitSelectedInfo();

  CurveChannel channel_ = CurveChannel::Rgb;
  std::vector<CurvePoint> points_ = {{0, 0}, {255, 255}};
  std::vector<CurvePoint> dragStartPoints_;
  std::array<int, 256> histogram_{};
  int selectedIndex_ = 0;
  bool dragging_ = false;
  bool draggedOutRemoved_ = false;
};

}  // namespace xuandu
