#include "pages/painting-restoration/components/ColorWheel.h"

#include <QConicalGradient>
#include <QMouseEvent>
#include <QPainter>
#include <QPainterPath>
#include <QPolygonF>

#include <algorithm>
#include <cmath>

namespace xuandu {

namespace {

constexpr double kPi = 3.14159265358979323846;
constexpr double kDegToRad = kPi / 180.0;

// Maps HSV Hue [0, 360) to standard math angle (degrees CCW from 3 o'clock) on our conic hue ring:
// 120deg Green -> 90deg (top), 0deg Red -> 210deg (bottom-left), 240deg Blue -> 330deg (bottom-right).
double hueToMathDeg(double hueDeg) {
  return 210.0 - hueDeg;
}

double mathDegToHue(double mathDeg) {
  double h = std::fmod(210.0 - mathDeg, 360.0);
  if (h < 0.0) {
    h += 360.0;
  }
  return h;
}

QPointF polarPoint(const QPointF& center, qreal radius, double mathDeg) {
  const double rad = mathDeg * kDegToRad;
  return QPointF(center.x() + radius * std::cos(rad), center.y() - radius * std::sin(rad));
}

}  // namespace

ColorWheel::ColorWheel(QWidget* parent) : QWidget(parent) {
  setObjectName(QStringLiteral("colorWheel"));
  setAccessibleName(QStringLiteral("色轮选择器"));
  setMaximumSize(150, 150);
  setCursor(Qt::PointingHandCursor);
  syncColorFromHsv(false);
}

QSize ColorWheel::sizeHint() const {
  return {150, 150};
}

QSize ColorWheel::minimumSizeHint() const {
  return {96, 96};
}

void ColorWheel::setColor(const QColor& color) {
  if (!color.isValid()) {
    return;
  }
  const QColor opaque(color.red(), color.green(), color.blue());
  if (color_ == opaque) {
    return;
  }

  float h = -1.0f;
  float s = 0.0f;
  float v = 0.0f;
  opaque.getHsvF(&h, &s, &v);
  if (h >= 0.0f) {
    hue_ = std::fmod(static_cast<double>(h) * 360.0, 360.0);
    if (hue_ < 0.0) {
      hue_ += 360.0;
    }
  }
  saturation_ = std::clamp(static_cast<double>(s), 0.0, 1.0);
  value_ = std::clamp(static_cast<double>(v), 0.0, 1.0);
  color_ = opaque;
  setToolTip(QStringLiteral("当前颜色：%1  RGB(%2, %3, %4)")
                 .arg(color_.name(QColor::HexRgb).toUpper())
                 .arg(color_.red())
                 .arg(color_.green())
                 .arg(color_.blue()));
  update();
  emit colorChanged(color_);
}

ColorWheel::WheelGeometry ColorWheel::computeGeometry() const {
  WheelGeometry g;
  g.side = static_cast<qreal>(std::min(width(), height()));
  const qreal ox = (width() - g.side) * 0.5;
  const qreal oy = (height() - g.side) * 0.5;
  g.center = QPointF(ox + g.side * 0.5, oy + g.side * 0.5);
  g.outerRadius = std::max<qreal>(1.0, g.side * 0.5 - 0.5);
  g.innerRadius = g.outerRadius * (1.0 - 0.22);
  g.triRadius = std::max<qreal>(1.0, g.innerRadius - std::max<qreal>(1.5, g.side * 0.025));

  const double hueAngle = hueToMathDeg(hue_);
  g.vHue = polarPoint(g.center, g.triRadius, hueAngle);
  g.vWhite = polarPoint(g.center, g.triRadius, hueAngle - 120.0);
  g.vBlack = polarPoint(g.center, g.triRadius, hueAngle + 120.0);
  return g;
}

void ColorWheel::ensureTriangleCache(const WheelGeometry& geom, qreal dpr) {
  const int sidePx = std::max(8, static_cast<int>(std::ceil(geom.side * dpr)));
  if (!triangleCache_.isNull() && cachedSidePx_ == sidePx &&
      std::abs(cachedHue_ - hue_) < 1e-3) {
    return;
  }

  cachedSidePx_ = sidePx;
  cachedHue_ = hue_;
  triangleCache_ = QImage(sidePx, sidePx, QImage::Format_ARGB32_Premultiplied);
  triangleCache_.fill(0);
  triangleCache_.setDevicePixelRatio(dpr);

  const qreal ox = (width() - geom.side) * 0.5;
  const qreal oy = (height() - geom.side) * 0.5;
  const QPointF pH((geom.vHue.x() - ox) * dpr, (geom.vHue.y() - oy) * dpr);
  const QPointF pW((geom.vWhite.x() - ox) * dpr, (geom.vWhite.y() - oy) * dpr);
  const QPointF pB((geom.vBlack.x() - ox) * dpr, (geom.vBlack.y() - oy) * dpr);

  const double denom =
      (pW.y() - pB.y()) * (pH.x() - pB.x()) + (pB.x() - pW.x()) * (pH.y() - pB.y());
  if (std::abs(denom) < 1e-6) {
    return;
  }
  const double invDenom = 1.0 / denom;

  const QColor pureHue = QColor::fromHsvF(static_cast<float>(hue_ / 360.0), 1.0f, 1.0f);
  const double hr = pureHue.red();
  const double hg = pureHue.green();
  const double hb = pureHue.blue();

  const int minX = std::max(0, static_cast<int>(std::floor(std::min({pH.x(), pW.x(), pB.x()}))) - 1);
  const int maxX =
      std::min(sidePx - 1, static_cast<int>(std::ceil(std::max({pH.x(), pW.x(), pB.x()}))) + 1);
  const int minY = std::max(0, static_cast<int>(std::floor(std::min({pH.y(), pW.y(), pB.y()}))) - 1);
  const int maxY =
      std::min(sidePx - 1, static_cast<int>(std::ceil(std::max({pH.y(), pW.y(), pB.y()}))) + 1);

  for (int y = minY; y <= maxY; ++y) {
    auto* dst = reinterpret_cast<QRgb*>(triangleCache_.scanLine(y));
    const double py = static_cast<double>(y) + 0.5;
    for (int x = minX; x <= maxX; ++x) {
      const double px = static_cast<double>(x) + 0.5;
      const double wH = ((pW.y() - pB.y()) * (px - pB.x()) + (pB.x() - pW.x()) * (py - pB.y())) * invDenom;
      const double wW = ((pB.y() - pH.y()) * (px - pB.x()) + (pH.x() - pB.x()) * (py - pB.y())) * invDenom;
      const double wB = 1.0 - wH - wW;
      // Slight negative tolerance for clean coverage under QPainter antialiasing clip path
      if (wH >= -0.04 && wW >= -0.04 && wB >= -0.04) {
        const double cH = std::max(0.0, wH);
        const double cW = std::max(0.0, wW);
        const double cB = std::max(0.0, wB);
        const double sum = cH + cW + cB;
        const double invSum = (sum > 1e-9) ? (1.0 / sum) : 1.0;
        const double nH = cH * invSum;
        const double nW = cW * invSum;
        const int r = std::clamp(static_cast<int>(std::lround(nH * hr + nW * 255.0)), 0, 255);
        const int g = std::clamp(static_cast<int>(std::lround(nH * hg + nW * 255.0)), 0, 255);
        const int b = std::clamp(static_cast<int>(std::lround(nH * hb + nW * 255.0)), 0, 255);
        dst[x] = qRgba(r, g, b, 255);
      }
    }
  }
}

void ColorWheel::syncColorFromHsv(bool emitSignal) {
  color_ = QColor::fromHsvF(
      static_cast<float>(hue_ / 360.0),
      static_cast<float>(saturation_),
      static_cast<float>(value_));
  setToolTip(QStringLiteral("当前颜色：%1  RGB(%2, %3, %4)")
                 .arg(color_.name(QColor::HexRgb).toUpper())
                 .arg(color_.red())
                 .arg(color_.green())
                 .arg(color_.blue()));
  update();
  if (emitSignal) {
    emit colorChanged(color_);
  }
}

void ColorWheel::updateFromRingPos(const QPointF& pos, const WheelGeometry& geom) {
  const double dx = pos.x() - geom.center.x();
  const double dy = geom.center.y() - pos.y();
  if (std::hypot(dx, dy) < 1e-4) {
    return;
  }
  const double mathDeg = std::atan2(dy, dx) / kDegToRad;
  hue_ = mathDegToHue(mathDeg);
  syncColorFromHsv(true);
}

void ColorWheel::updateFromTrianglePos(const QPointF& pos, const WheelGeometry& geom) {
  const QPointF& pH = geom.vHue;
  const QPointF& pW = geom.vWhite;
  const QPointF& pB = geom.vBlack;
  const double denom =
      (pW.y() - pB.y()) * (pH.x() - pB.x()) + (pB.x() - pW.x()) * (pH.y() - pB.y());
  if (std::abs(denom) < 1e-6) {
    return;
  }
  const double invDenom = 1.0 / denom;
  double wH = ((pW.y() - pB.y()) * (pos.x() - pB.x()) + (pB.x() - pW.x()) * (pos.y() - pB.y())) * invDenom;
  double wW = ((pB.y() - pH.y()) * (pos.x() - pB.x()) + (pH.x() - pB.x()) * (pos.y() - pB.y())) * invDenom;
  double wB = 1.0 - wH - wW;

  wH = std::max(0.0, wH);
  wW = std::max(0.0, wW);
  wB = std::max(0.0, wB);
  const double sum = wH + wW + wB;
  if (sum > 1e-9) {
    wH /= sum;
    wW /= sum;
    wB /= sum;
  }

  value_ = std::clamp(wH + wW, 0.0, 1.0);
  saturation_ = (value_ > 1e-6) ? std::clamp(wH / value_, 0.0, 1.0) : 0.0;
  syncColorFromHsv(true);
}

void ColorWheel::mousePressEvent(QMouseEvent* event) {
  if (event->button() != Qt::LeftButton) {
    QWidget::mousePressEvent(event);
    return;
  }
  const WheelGeometry geom = computeGeometry();
  const double dist = std::hypot(
      event->position().x() - geom.center.x(), event->position().y() - geom.center.y());
  if (dist >= geom.innerRadius - 2.0 && dist <= geom.outerRadius + 2.0) {
    dragTarget_ = DragTarget::Ring;
    updateFromRingPos(event->position(), geom);
    event->accept();
    return;
  }
  const QPolygonF tri({geom.vHue, geom.vWhite, geom.vBlack});
  if (tri.containsPoint(event->position(), Qt::OddEvenFill) || dist < geom.innerRadius) {
    dragTarget_ = DragTarget::Triangle;
    updateFromTrianglePos(event->position(), geom);
    event->accept();
    return;
  }
  QWidget::mousePressEvent(event);
}

void ColorWheel::mouseMoveEvent(QMouseEvent* event) {
  if (dragTarget_ == DragTarget::None || !(event->buttons() & Qt::LeftButton)) {
    QWidget::mouseMoveEvent(event);
    return;
  }
  const WheelGeometry geom = computeGeometry();
  if (dragTarget_ == DragTarget::Ring) {
    updateFromRingPos(event->position(), geom);
  } else if (dragTarget_ == DragTarget::Triangle) {
    updateFromTrianglePos(event->position(), geom);
  }
  event->accept();
}

void ColorWheel::mouseReleaseEvent(QMouseEvent* event) {
  if (event->button() == Qt::LeftButton && dragTarget_ != DragTarget::None) {
    dragTarget_ = DragTarget::None;
    event->accept();
    return;
  }
  QWidget::mouseReleaseEvent(event);
}

void ColorWheel::paintEvent(QPaintEvent* /*event*/) {
  QPainter painter(this);
  painter.setRenderHint(QPainter::Antialiasing, true);

  const WheelGeometry geom = computeGeometry();
  if (geom.side <= 2.0) {
    return;
  }

  // 1. Outer HSV hue ring
  QPainterPath ringPath;
  ringPath.setFillRule(Qt::OddEvenFill);
  ringPath.addEllipse(geom.center, geom.outerRadius, geom.outerRadius);
  ringPath.addEllipse(geom.center, geom.innerRadius, geom.innerRadius);

  QConicalGradient ringGrad(geom.center, 90.0);
  ringGrad.setColorAt(0.0, QColor(0x00, 0xff, 0x00));
  ringGrad.setColorAt(1.0 / 6.0, QColor(0xff, 0xff, 0x00));
  ringGrad.setColorAt(2.0 / 6.0, QColor(0xff, 0x00, 0x00));
  ringGrad.setColorAt(3.0 / 6.0, QColor(0xff, 0x00, 0xff));
  ringGrad.setColorAt(4.0 / 6.0, QColor(0x00, 0x00, 0xff));
  ringGrad.setColorAt(5.0 / 6.0, QColor(0x00, 0xff, 0xff));
  ringGrad.setColorAt(1.0, QColor(0x00, 0xff, 0x00));

  painter.setPen(Qt::NoPen);
  painter.setBrush(ringGrad);
  painter.drawPath(ringPath);

  // 2. Inner exact HSV triangle rotated to align pure-hue vertex with ring marker
  const qreal dpr = std::max<qreal>(1.0, devicePixelRatioF());
  ensureTriangleCache(geom, dpr);

  const qreal ox = (width() - geom.side) * 0.5;
  const qreal oy = (height() - geom.side) * 0.5;
  QPainterPath triPath;
  triPath.moveTo(geom.vHue);
  triPath.lineTo(geom.vWhite);
  triPath.lineTo(geom.vBlack);
  triPath.closeSubpath();

  painter.save();
  painter.setClipPath(triPath);
  painter.drawImage(QPointF(ox, oy), triangleCache_);
  painter.restore();

  // Subtle dark rim around triangle for crisp contrast against dark panel
  painter.setPen(QPen(QColor(0, 0, 0, 120), 0.8));
  painter.setBrush(Qt::NoBrush);
  painter.drawPath(triPath);

  // 3. Outer hue ring indicator circle at exact Hue angle
  const qreal scale = geom.side / 100.0;
  const qreal ringMidR = (geom.outerRadius + geom.innerRadius) * 0.5;
  const QPointF ringMarker = polarPoint(geom.center, ringMidR, hueToMathDeg(hue_));
  const QColor pureHue = QColor::fromHsvF(static_cast<float>(hue_ / 360.0), 1.0f, 1.0f);
  const qreal ringMarkR = std::max<qreal>(3.0, 3.4 * scale);

  painter.setBrush(pureHue);
  painter.setPen(QPen(QColor(0, 0, 0, 190), std::max<qreal>(2.2, 2.4 * scale)));
  painter.drawEllipse(ringMarker, ringMarkR, ringMarkR);
  painter.setBrush(Qt::NoBrush);
  painter.setPen(QPen(Qt::white, std::max<qreal>(1.2, 1.3 * scale)));
  painter.drawEllipse(ringMarker, ringMarkR, ringMarkR);

  // 4. Inner triangle indicator at exact HSV barycentric coordinates, filled with the active color
  const double wH = saturation_ * value_;
  const double wW = (1.0 - saturation_) * value_;
  const double wB = 1.0 - value_;
  const QPointF triMarker = geom.vHue * wH + geom.vWhite * wW + geom.vBlack * wB;
  const qreal triMarkR = std::max<qreal>(3.2, 3.8 * scale);

  painter.setBrush(color_);
  painter.setPen(QPen(QColor(0, 0, 0, 200), std::max<qreal>(2.2, 2.5 * scale)));
  painter.drawEllipse(triMarker, triMarkR, triMarkR);
  painter.setBrush(Qt::NoBrush);
  painter.setPen(QPen(Qt::white, std::max<qreal>(1.2, 1.35 * scale)));
  painter.drawEllipse(triMarker, triMarkR, triMarkR);
}

}  // namespace xuandu
