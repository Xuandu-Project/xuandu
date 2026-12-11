#include "pages/painting-restoration/components/CurveEditorWidget.h"

#include <QKeyEvent>
#include <QMouseEvent>
#include <QPainter>
#include <QPainterPath>

#include <algorithm>
#include <cmath>

namespace xuandu {

namespace {

constexpr int kMaxCurvePoints = 16;
constexpr qreal kPlotMargin = 10.0;

QColor channelStrokeColor(CurveChannel ch) {
  switch (ch) {
    case CurveChannel::Rgb:
      return QColor(0xe6, 0xec, 0xf5);
    case CurveChannel::Red:
      return QColor(0xf2, 0x62, 0x62);
    case CurveChannel::Green:
      return QColor(0x52, 0xd1, 0x7c);
    case CurveChannel::Blue:
      return QColor(0x5c, 0xa8, 0xff);
  }
  return QColor(0xe6, 0xec, 0xf5);
}

}  // namespace

CurveEditorWidget::CurveEditorWidget(QWidget* parent) : QWidget(parent) {
  setObjectName(QStringLiteral("curveEditorWidget"));
  setMinimumSize(148, 168);
  setFixedHeight(178);
  setFocusPolicy(Qt::ClickFocus);
  setCursor(Qt::CrossCursor);
}

void CurveEditorWidget::setChannel(CurveChannel channel) {
  if (channel_ == channel) {
    return;
  }
  channel_ = channel;
  update();
}

void CurveEditorWidget::setControlPoints(
    const std::vector<CurvePoint>& points,
    int preserveSelectedIndex) {
  if (points.size() < 2) {
    points_ = {{0, 0}, {255, 255}};
  } else {
    points_ = points;
    std::sort(points_.begin(), points_.end(), [](const CurvePoint& a, const CurvePoint& b) {
      return a.x < b.x;
    });
  }
  if (preserveSelectedIndex >= 0 &&
      preserveSelectedIndex < static_cast<int>(points_.size())) {
    selectedIndex_ = preserveSelectedIndex;
  } else {
    selectedIndex_ = std::clamp(selectedIndex_, 0, static_cast<int>(points_.size()) - 1);
  }
  emitSelectedInfo();
  update();
}

void CurveEditorWidget::setHistogram(const std::array<int, 256>& histogram) {
  histogram_ = histogram;
  update();
}

void CurveEditorWidget::setSelectedPointCoords(int x, int y, bool commit) {
  if (selectedIndex_ < 0 || selectedIndex_ >= static_cast<int>(points_.size())) {
    return;
  }
  const std::vector<CurvePoint> before = points_;
  const int minX = (selectedIndex_ > 0) ? (points_[static_cast<std::size_t>(selectedIndex_ - 1)].x + 1) : 0;
  const int maxX = (selectedIndex_ + 1 < static_cast<int>(points_.size()))
                       ? (points_[static_cast<std::size_t>(selectedIndex_ + 1)].x - 1)
                       : 255;
  points_[static_cast<std::size_t>(selectedIndex_)].x = std::clamp(x, minX, maxX);
  points_[static_cast<std::size_t>(selectedIndex_)].y = std::clamp(y, 0, 255);
  update();
  emitSelectedInfo();
  if (points_ != before) {
    emit pointsPreviewChanged(points_);
    if (commit) {
      emit pointsCommitted(before, points_);
    }
  }
}

bool CurveEditorWidget::removeSelectedPoint() {
  if (points_.size() <= 2 || selectedIndex_ <= 0 ||
      selectedIndex_ >= static_cast<int>(points_.size()) - 1) {
    return false;
  }
  const std::vector<CurvePoint> before = points_;
  points_.erase(points_.begin() + selectedIndex_);
  selectedIndex_ = std::clamp(selectedIndex_ - 1, 0, static_cast<int>(points_.size()) - 1);
  update();
  emitSelectedInfo();
  emit pointsPreviewChanged(points_);
  emit pointsCommitted(before, points_);
  return true;
}

QRectF CurveEditorWidget::plotRect() const {
  return QRectF(
      kPlotMargin,
      kPlotMargin,
      std::max(10.0, width() - 2.0 * kPlotMargin),
      std::max(10.0, height() - 2.0 * kPlotMargin));
}

QPointF CurveEditorWidget::curveToWidget(int x, int y) const {
  const QRectF r = plotRect();
  return {
      r.left() + (static_cast<double>(x) / 255.0) * r.width(),
      r.bottom() - (static_cast<double>(y) / 255.0) * r.height(),
  };
}

CurvePoint CurveEditorWidget::widgetToCurve(const QPointF& pos) const {
  const QRectF r = plotRect();
  const double nx = std::clamp((pos.x() - r.left()) / std::max(1.0, r.width()), 0.0, 1.0);
  const double ny = std::clamp((r.bottom() - pos.y()) / std::max(1.0, r.height()), 0.0, 1.0);
  return {
      static_cast<int>(std::lround(nx * 255.0)),
      static_cast<int>(std::lround(ny * 255.0)),
  };
}

int CurveEditorWidget::hitTestPoint(const QPointF& pos) const {
  constexpr double kHitRadius = 9.0;
  int best = -1;
  double bestDist = kHitRadius;
  for (int i = 0; i < static_cast<int>(points_.size()); ++i) {
    const QPointF p = curveToWidget(points_[static_cast<std::size_t>(i)].x,
                                    points_[static_cast<std::size_t>(i)].y);
    const double d = std::hypot(pos.x() - p.x(), pos.y() - p.y());
    if (d <= bestDist) {
      bestDist = d;
      best = i;
    }
  }
  return best;
}

void CurveEditorWidget::emitSelectedInfo() {
  if (selectedIndex_ < 0 || selectedIndex_ >= static_cast<int>(points_.size())) {
    return;
  }
  const CurvePoint& pt = points_[static_cast<std::size_t>(selectedIndex_)];
  const bool canDel =
      points_.size() > 2 && selectedIndex_ > 0 && selectedIndex_ + 1 < static_cast<int>(points_.size());
  emit selectedPointChanged(selectedIndex_, pt.x, pt.y, canDel);
}

void CurveEditorWidget::paintEvent(QPaintEvent* /*event*/) {
  QPainter p(this);
  p.setRenderHint(QPainter::Antialiasing, true);

  const QRectF r = plotRect();

  // Background
  p.fillRect(rect(), QColor(0x1f, 0x22, 0x27));
  p.fillRect(r, QColor(0x17, 0x1a, 0x1e));

  // Luminance histogram backdrop
  int maxBin = 0;
  for (int v : histogram_) {
    maxBin = std::max(maxBin, v);
  }
  if (maxBin > 0) {
    QPainterPath histPath;
    histPath.moveTo(r.left(), r.bottom());
    const double logMax = std::log1p(static_cast<double>(maxBin));
    for (int i = 0; i < 256; ++i) {
      const double x = r.left() + (static_cast<double>(i) / 255.0) * r.width();
      const double hNorm = std::log1p(static_cast<double>(histogram_[static_cast<std::size_t>(i)])) /
                           std::max(1e-6, logMax);
      const double y = r.bottom() - hNorm * r.height() * 0.88;
      histPath.lineTo(x, y);
    }
    histPath.lineTo(r.right(), r.bottom());
    histPath.closeSubpath();
    p.setPen(Qt::NoPen);
    p.setBrush(QColor(0x64, 0x72, 0x86, 58));
    p.drawPath(histPath);
  }

  // 4x4 grid lines
  p.setPen(QPen(QColor(0x2f, 0x35, 0x3f), 1.0));
  for (int i = 1; i < 4; ++i) {
    const double gx = r.left() + r.width() * (i / 4.0);
    const double gy = r.top() + r.height() * (i / 4.0);
    p.drawLine(QPointF(gx, r.top()), QPointF(gx, r.bottom()));
    p.drawLine(QPointF(r.left(), gy), QPointF(r.right(), gy));
  }

  // Diagonal identity baseline
  p.setPen(QPen(QColor(0x46, 0x4e, 0x5c), 1.0, Qt::DashLine));
  p.drawLine(r.bottomLeft(), r.topRight());

  // Evaluated monotone cubic spline curve
  const std::array<float, 256> lut = evaluateCurveLut(points_);
  QPainterPath curvePath;
  for (int i = 0; i < 256; ++i) {
    const double x = r.left() + (static_cast<double>(i) / 255.0) * r.width();
    const double y = r.bottom() - static_cast<double>(lut[static_cast<std::size_t>(i)]) * r.height();
    if (i == 0) {
      curvePath.moveTo(x, y);
    } else {
      curvePath.lineTo(x, y);
    }
  }
  p.setPen(QPen(channelStrokeColor(channel_), 1.8));
  p.setBrush(Qt::NoBrush);
  p.drawPath(curvePath);

  // Border frame
  p.setPen(QPen(QColor(0x44, 0x4b, 0x57), 1.0));
  p.drawRect(r);

  // Control point handles
  for (int i = 0; i < static_cast<int>(points_.size()); ++i) {
    const QPointF pt = curveToWidget(points_[static_cast<std::size_t>(i)].x,
                                     points_[static_cast<std::size_t>(i)].y);
    const bool sel = (i == selectedIndex_);
    const qreal rad = sel ? 4.5 : 3.5;
    p.setPen(QPen(sel ? QColor(0x4a, 0xa3, 0xff) : QColor(0xd0, 0xd7, 0xe2), 1.5));
    p.setBrush(sel ? QColor(0x2a, 0x76, 0xd2) : QColor(0x1b, 0x1e, 0x24));
    p.drawEllipse(pt, rad, rad);
  }
}

void CurveEditorWidget::mousePressEvent(QMouseEvent* event) {
  if (event->button() == Qt::RightButton) {
    const int hit = hitTestPoint(event->position());
    if (hit > 0 && hit + 1 < static_cast<int>(points_.size())) {
      selectedIndex_ = hit;
      removeSelectedPoint();
    }
    return;
  }

  if (event->button() != Qt::LeftButton) {
    QWidget::mousePressEvent(event);
    return;
  }

  dragStartPoints_ = points_;
  draggedOutRemoved_ = false;
  const int hit = hitTestPoint(event->position());
  if (hit >= 0) {
    selectedIndex_ = hit;
    dragging_ = true;
    emitSelectedInfo();
    update();
    return;
  }

  if (static_cast<int>(points_.size()) >= kMaxCurvePoints) {
    return;
  }

  // Insert a new point at clicked X/Y
  CurvePoint np = widgetToCurve(event->position());
  // Avoid colliding exactly with an existing point X
  for (const CurvePoint& existing : points_) {
    if (existing.x == np.x) {
      np.x = std::clamp(np.x + 1, 1, 254);
    }
  }
  points_.push_back(np);
  std::sort(points_.begin(), points_.end(), [](const CurvePoint& a, const CurvePoint& b) {
    return a.x < b.x;
  });
  for (int i = 0; i < static_cast<int>(points_.size()); ++i) {
    if (points_[static_cast<std::size_t>(i)] == np) {
      selectedIndex_ = i;
      break;
    }
  }
  dragging_ = true;
  emitSelectedInfo();
  emit pointsPreviewChanged(points_);
  update();
}

void CurveEditorWidget::mouseMoveEvent(QMouseEvent* event) {
  if (!dragging_ || selectedIndex_ < 0 || selectedIndex_ >= static_cast<int>(points_.size())) {
    QWidget::mouseMoveEvent(event);
    return;
  }

  const QRectF r = plotRect();
  const bool isInterior =
      points_.size() > 2 && selectedIndex_ > 0 && selectedIndex_ + 1 < static_cast<int>(points_.size());

  // Dragging an interior point far outside the plot removes it (Photoshop behavior)
  if (isInterior && !r.adjusted(-26.0, -26.0, 26.0, 26.0).contains(event->position())) {
    points_.erase(points_.begin() + selectedIndex_);
    selectedIndex_ = std::clamp(selectedIndex_ - 1, 0, static_cast<int>(points_.size()) - 1);
    draggedOutRemoved_ = true;
    dragging_ = false;
    emitSelectedInfo();
    emit pointsPreviewChanged(points_);
    emit pointsCommitted(dragStartPoints_, points_);
    update();
    return;
  }

  const CurvePoint nextPt = widgetToCurve(event->position());
  const int minX =
      (selectedIndex_ > 0) ? (points_[static_cast<std::size_t>(selectedIndex_ - 1)].x + 1) : 0;
  const int maxX = (selectedIndex_ + 1 < static_cast<int>(points_.size()))
                       ? (points_[static_cast<std::size_t>(selectedIndex_ + 1)].x - 1)
                       : 255;
  points_[static_cast<std::size_t>(selectedIndex_)].x = std::clamp(nextPt.x, minX, maxX);
  points_[static_cast<std::size_t>(selectedIndex_)].y = std::clamp(nextPt.y, 0, 255);
  emitSelectedInfo();
  emit pointsPreviewChanged(points_);
  update();
}

void CurveEditorWidget::mouseReleaseEvent(QMouseEvent* event) {
  if (event->button() == Qt::LeftButton && dragging_) {
    dragging_ = false;
    if (!draggedOutRemoved_ && points_ != dragStartPoints_) {
      emit pointsCommitted(dragStartPoints_, points_);
    }
    return;
  }
  QWidget::mouseReleaseEvent(event);
}

void CurveEditorWidget::keyPressEvent(QKeyEvent* event) {
  if (event->key() == Qt::Key_Delete || event->key() == Qt::Key_Backspace) {
    if (removeSelectedPoint()) {
      event->accept();
      return;
    }
  }
  QWidget::keyPressEvent(event);
}

}  // namespace xuandu
