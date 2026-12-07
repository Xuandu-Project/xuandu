#include "core/imaging/SelectionMask.h"

#include <QPainter>
#include <QPainterPath>
#include <QPolygonF>
#include <QTransform>

#include <algorithm>
#include <array>
#include <cmath>
#include <cstring>

namespace xuandu {

namespace {

// Computes 3 box-blur widths approximating a Gaussian of sigma = featherPx (Peter Kovesi).
std::array<int, 3> computeGaussianBoxRadii(int featherPx) {
  const double sigma = static_cast<double>(std::max(1, featherPx));
  const double wIdeal = std::sqrt((12.0 * sigma * sigma) / 3.0 + 1.0);
  int wl = static_cast<int>(std::floor(wIdeal));
  if ((wl & 1) == 0) {
    --wl;
  }
  wl = std::max(1, wl);
  const int wu = wl + 2;

  const double mIdeal =
      (12.0 * sigma * sigma - 3.0 * wl * wl - 12.0 * wl - 9.0) / (-4.0 * wl - 4.0);
  const int m = std::clamp(static_cast<int>(std::lround(mIdeal)), 0, 3);

  std::array<int, 3> radii{};
  for (int i = 0; i < 3; ++i) {
    const int width = (i < m) ? wl : wu;
    radii[static_cast<std::size_t>(i)] = (width - 1) / 2;
  }
  return radii;
}

void boxBlurHorizontal(
    const std::vector<std::uint8_t>& src,
    std::vector<std::uint8_t>& dst,
    int w,
    int h,
    int radius) {
  if (radius <= 0) {
    dst = src;
    return;
  }
  const int window = radius * 2 + 1;
  const int half = window / 2;
  for (int y = 0; y < h; ++y) {
    const std::uint8_t* row = src.data() + static_cast<std::size_t>(y) * w;
    std::uint8_t* out = dst.data() + static_cast<std::size_t>(y) * w;

    int sum = 0;
    // Pixels outside the padded tile are 0 (background outside polygon)
    const int initEnd = std::min(w - 1, radius);
    for (int x = 0; x <= initEnd; ++x) {
      sum += row[x];
    }

    for (int x = 0; x < w; ++x) {
      out[x] = static_cast<std::uint8_t>((sum + half) / window);
      const int addX = x + radius + 1;
      const int remX = x - radius;
      if (addX < w) {
        sum += row[addX];
      }
      if (remX >= 0) {
        sum -= row[remX];
      }
    }
  }
}

void boxBlurVertical(
    const std::vector<std::uint8_t>& src,
    std::vector<std::uint8_t>& dst,
    int w,
    int h,
    int radius) {
  if (radius <= 0) {
    dst = src;
    return;
  }
  const int window = radius * 2 + 1;
  const int half = window / 2;
  std::vector<int> colSums(static_cast<std::size_t>(w), 0);

  const int initEnd = std::min(h - 1, radius);
  for (int y = 0; y <= initEnd; ++y) {
    const std::uint8_t* row = src.data() + static_cast<std::size_t>(y) * w;
    for (int x = 0; x < w; ++x) {
      colSums[static_cast<std::size_t>(x)] += row[x];
    }
  }

  for (int y = 0; y < h; ++y) {
    std::uint8_t* out = dst.data() + static_cast<std::size_t>(y) * w;
    for (int x = 0; x < w; ++x) {
      out[x] = static_cast<std::uint8_t>((colSums[static_cast<std::size_t>(x)] + half) / window);
    }

    const int addY = y + radius + 1;
    const int remY = y - radius;
    if (addY < h) {
      const std::uint8_t* addRow = src.data() + static_cast<std::size_t>(addY) * w;
      for (int x = 0; x < w; ++x) {
        colSums[static_cast<std::size_t>(x)] += addRow[x];
      }
    }
    if (remY >= 0) {
      const std::uint8_t* remRow = src.data() + static_cast<std::size_t>(remY) * w;
      for (int x = 0; x < w; ++x) {
        colSums[static_cast<std::size_t>(x)] -= remRow[x];
      }
    }
  }
}

void applyGaussianFeatherInPlace(QImage& mask, const QRect& region, int featherPx) {
  const int clampedFeather = clampLassoFeatherPx(featherPx);
  if (clampedFeather <= 0 || mask.isNull() || region.isEmpty()) {
    return;
  }

  const QRect clipped = region.intersected(mask.rect());
  if (clipped.isEmpty()) {
    return;
  }

  const int w = clipped.width();
  const int h = clipped.height();
  std::vector<std::uint8_t> bufA(static_cast<std::size_t>(w) * h);
  std::vector<std::uint8_t> bufB(static_cast<std::size_t>(w) * h);

  for (int row = 0; row < h; ++row) {
    const std::uint8_t* src = mask.constScanLine(clipped.top() + row) + clipped.left();
    std::memcpy(bufA.data() + static_cast<std::size_t>(row) * w, src, static_cast<std::size_t>(w));
  }

  const auto radii = computeGaussianBoxRadii(clampedFeather);
  for (int radius : radii) {
    if (radius <= 0) {
      continue;
    }
    boxBlurHorizontal(bufA, bufB, w, h, radius);
    boxBlurVertical(bufB, bufA, w, h, radius);
  }

  for (int row = 0; row < h; ++row) {
    std::uint8_t* dst = mask.scanLine(clipped.top() + row) + clipped.left();
    std::memcpy(dst, bufA.data() + static_cast<std::size_t>(row) * w, static_cast<std::size_t>(w));
  }
}

struct MaskScanStats {
  QRect bounds;
  bool hasVisibleContour = false;  // True when at least one pixel reaches >= 50% (>= 128)
};

MaskScanStats scanMaskBoundsAndVisibility(const QImage& mask) {
  MaskScanStats stats;
  if (mask.isNull()) {
    return stats;
  }
  const int w = mask.width();
  const int h = mask.height();
  int minX = w;
  int minY = h;
  int maxX = -1;
  int maxY = -1;

  for (int y = 0; y < h; ++y) {
    const std::uint8_t* row = mask.constScanLine(y);
    int rowFirst = -1;
    int rowLast = -1;
    for (int x = 0; x < w; ++x) {
      const std::uint8_t v = row[x];
      if (v != 0) {
        if (rowFirst < 0) {
          rowFirst = x;
        }
        rowLast = x;
        if (v >= 128) {
          stats.hasVisibleContour = true;
        }
      }
    }
    if (rowFirst < 0) {
      continue;
    }
    minX = std::min(minX, rowFirst);
    maxX = std::max(maxX, rowLast);
    minY = std::min(minY, y);
    maxY = std::max(maxY, y);
  }

  if (maxX >= minX && maxY >= minY) {
    stats.bounds = QRect(minX, minY, maxX - minX + 1, maxY - minY + 1);
  }
  return stats;
}

QImage rasterizePolygonMask(
    int width,
    int height,
    const std::vector<QPointF>& points,
    bool antiAlias,
    int featherPx) {
  if (width <= 0 || height <= 0 || points.size() < 3) {
    return {};
  }

  QImage mask(width, height, QImage::Format_Grayscale8);
  mask.fill(0);

  QPainterPath path;
  path.setFillRule(Qt::WindingFill);
  path.moveTo(points[0]);
  for (std::size_t i = 1; i < points.size(); ++i) {
    path.lineTo(points[i]);
  }
  path.closeSubpath();

  {
    QPainter painter(&mask);
    painter.setRenderHint(QPainter::Antialiasing, antiAlias);
    painter.setPen(Qt::NoPen);
    painter.setBrush(Qt::white);
    painter.drawPath(path);
  }

  const int clampedFeather = clampLassoFeatherPx(featherPx);
  if (clampedFeather > 0) {
    const QRectF polyBoundsF = path.boundingRect();
    const int pad = clampedFeather * 3 + 4;
    const QRect featherRegion(
        static_cast<int>(std::floor(polyBoundsF.left())) - pad,
        static_cast<int>(std::floor(polyBoundsF.top())) - pad,
        static_cast<int>(std::ceil(polyBoundsF.width())) + 2 * pad + 2,
        static_cast<int>(std::ceil(polyBoundsF.height())) + 2 * pad + 2);
    applyGaussianFeatherInPlace(mask, featherRegion, clampedFeather);
  }

  return mask;
}

}  // namespace

int clampLassoFeatherPx(int featherPx) {
  return std::clamp(featherPx, kMinLassoFeatherPx, kMaxLassoFeatherPx);
}

std::shared_ptr<const SelectionMask> SelectionMask::finalizeFromGrayscale(
    QImage grayscale,
    const QPoint& origin,
    int canvasWidth,
    int canvasHeight) {
  if (grayscale.isNull()) {
    return nullptr;
  }
  if (grayscale.format() != QImage::Format_Grayscale8) {
    grayscale = grayscale.convertToFormat(QImage::Format_Grayscale8);
  }
  const MaskScanStats stats = scanMaskBoundsAndVisibility(grayscale);
  if (stats.bounds.isEmpty()) {
    return nullptr;
  }
  auto result = std::make_shared<SelectionMask>();
  result->mask_ = std::move(grayscale);
  result->origin_ = origin;
  result->canvasWidth_ = canvasWidth > 0 ? canvasWidth : result->mask_.width();
  result->canvasHeight_ = canvasHeight > 0 ? canvasHeight : result->mask_.height();
  result->bounds_ = stats.bounds.translated(origin);
  result->hasVisibleContour_ = stats.hasVisibleContour;
  return result;
}

std::shared_ptr<const SelectionMask> SelectionMask::createEmpty(int /*width*/, int /*height*/) {
  return nullptr;
}

std::shared_ptr<const SelectionMask> SelectionMask::createAll(int width, int height) {
  if (width <= 0 || height <= 0) {
    return nullptr;
  }
  QImage full(width, height, QImage::Format_Grayscale8);
  full.fill(255);

  auto result = std::make_shared<SelectionMask>();
  result->mask_ = std::move(full);
  result->origin_ = QPoint(0, 0);
  result->canvasWidth_ = width;
  result->canvasHeight_ = height;
  result->bounds_ = QRect(0, 0, width, height);
  result->hasVisibleContour_ = true;
  return result;
}

std::shared_ptr<const SelectionMask> SelectionMask::fromGrayscaleMask(
    QImage grayscale,
    const QPoint& origin,
    int canvasWidth,
    int canvasHeight) {
  return finalizeFromGrayscale(std::move(grayscale), origin, canvasWidth, canvasHeight);
}

std::shared_ptr<const SelectionMask> SelectionMask::fromPolygon(
    int width,
    int height,
    const std::vector<QPointF>& points,
    bool antiAlias,
    int featherPx) {
  QImage raw = rasterizePolygonMask(width, height, points, antiAlias, featherPx);
  return finalizeFromGrayscale(std::move(raw), QPoint(0, 0), width, height);
}

std::shared_ptr<const SelectionMask> SelectionMask::combineWithPolygon(
    const std::shared_ptr<const SelectionMask>& existing,
    int width,
    int height,
    const std::vector<QPointF>& points,
    LassoSelectionMode mode,
    bool antiAlias,
    int featherPx) {
  if (width <= 0 || height <= 0) {
    return nullptr;
  }

  const bool hasExisting = existing != nullptr && !existing->isEmpty() &&
                           existing->width() == width && existing->height() == height;

  if (mode == LassoSelectionMode::Replace || !hasExisting) {
    if (mode == LassoSelectionMode::Subtract || mode == LassoSelectionMode::Intersect) {
      return nullptr;
    }
    return fromPolygon(width, height, points, antiAlias, featherPx);
  }

  QImage incoming = rasterizePolygonMask(width, height, points, antiAlias, featherPx);
  if (incoming.isNull()) {
    return (mode == LassoSelectionMode::Intersect) ? nullptr : existing;
  }

  const QImage base = existing->toCanvasAlignedImage(width, height);
  QImage combined(width, height, QImage::Format_Grayscale8);

  for (int y = 0; y < height; ++y) {
    const std::uint8_t* aRow = base.constScanLine(y);
    const std::uint8_t* bRow = incoming.constScanLine(y);
    std::uint8_t* outRow = combined.scanLine(y);

    switch (mode) {
      case LassoSelectionMode::Add:
        for (int x = 0; x < width; ++x) {
          outRow[x] = static_cast<std::uint8_t>(std::min(255, int(aRow[x]) + int(bRow[x])));
        }
        break;
      case LassoSelectionMode::Subtract:
        for (int x = 0; x < width; ++x) {
          outRow[x] = static_cast<std::uint8_t>(std::max(0, int(aRow[x]) - int(bRow[x])));
        }
        break;
      case LassoSelectionMode::Intersect:
        for (int x = 0; x < width; ++x) {
          outRow[x] = static_cast<std::uint8_t>((int(aRow[x]) * int(bRow[x]) + 127) / 255);
        }
        break;
      case LassoSelectionMode::Replace:
        std::memcpy(outRow, bRow, static_cast<std::size_t>(width));
        break;
    }
  }

  return finalizeFromGrayscale(std::move(combined), QPoint(0, 0), width, height);
}

std::shared_ptr<const SelectionMask> SelectionMask::inverted() const {
  if (mask_.isNull()) {
    return nullptr;
  }
  const int w = width();
  const int h = height();
  const QImage aligned = toCanvasAlignedImage(w, h);
  QImage inv(w, h, QImage::Format_Grayscale8);
  for (int y = 0; y < h; ++y) {
    const std::uint8_t* src = aligned.constScanLine(y);
    std::uint8_t* dst = inv.scanLine(y);
    for (int x = 0; x < w; ++x) {
      dst[x] = static_cast<std::uint8_t>(255 - src[x]);
    }
  }
  return finalizeFromGrayscale(std::move(inv), QPoint(0, 0), w, h);
}

std::shared_ptr<const SelectionMask> SelectionMask::translated(int dx, int dy) const {
  if (isEmpty()) {
    return nullptr;
  }
  if (dx == 0 && dy == 0) {
    return std::make_shared<SelectionMask>(*this);
  }
  // O(1) non-destructive translation: never crops off-canvas selection pixels!
  auto moved = std::make_shared<SelectionMask>(*this);
  moved->origin_ += QPoint(dx, dy);
  moved->bounds_.translate(dx, dy);
  return moved;
}

std::shared_ptr<const SelectionMask> SelectionMask::transformedByQuad(
    const std::array<QPointF, 4>& destQuad) const {
  if (isEmpty() || bounds_.isEmpty()) {
    return nullptr;
  }

  const QRect srcRect = bounds_;
  const std::array<QPointF, 4> srcQuad = {
      QPointF(srcRect.left(), srcRect.top()),
      QPointF(srcRect.left() + srcRect.width(), srcRect.top()),
      QPointF(srcRect.left() + srcRect.width(), srcRect.top() + srcRect.height()),
      QPointF(srcRect.left(), srcRect.top() + srcRect.height()),
  };

  // Fast-path: pure integer translation preserves exact bits in O(1)
  const QPointF d0 = destQuad[0] - srcQuad[0];
  bool pureTranslation = true;
  for (int i = 1; i < 4; ++i) {
    const QPointF di = destQuad[static_cast<std::size_t>(i)] - srcQuad[static_cast<std::size_t>(i)];
    if (std::abs(di.x() - d0.x()) > 1e-3 || std::abs(di.y() - d0.y()) > 1e-3) {
      pureTranslation = false;
      break;
    }
  }
  if (pureTranslation) {
    const int idx = static_cast<int>(std::lround(d0.x()));
    const int idy = static_cast<int>(std::lround(d0.y()));
    if (std::abs(d0.x() - idx) < 1e-3 && std::abs(d0.y() - idy) < 1e-3) {
      return translated(idx, idy);
    }
  }

  QPolygonF srcPoly;
  QPolygonF dstPoly;
  srcPoly.reserve(4);
  dstPoly.reserve(4);
  for (int i = 0; i < 4; ++i) {
    srcPoly.push_back(srcQuad[static_cast<std::size_t>(i)]);
    dstPoly.push_back(destQuad[static_cast<std::size_t>(i)]);
  }

  // Exact 2D projective inverse homography mapping destination canvas coords -> source canvas coords
  QTransform invH;
  if (!QTransform::quadToQuad(dstPoly, srcPoly, invH)) {
    return nullptr;
  }

  double minX = destQuad[0].x();
  double maxX = destQuad[0].x();
  double minY = destQuad[0].y();
  double maxY = destQuad[0].y();
  for (int i = 1; i < 4; ++i) {
    minX = std::min(minX, destQuad[static_cast<std::size_t>(i)].x());
    maxX = std::max(maxX, destQuad[static_cast<std::size_t>(i)].x());
    minY = std::min(minY, destQuad[static_cast<std::size_t>(i)].y());
    maxY = std::max(maxY, destQuad[static_cast<std::size_t>(i)].y());
  }

  const int outLeft = static_cast<int>(std::floor(minX)) - 1;
  const int outTop = static_cast<int>(std::floor(minY)) - 1;
  const int outRight = static_cast<int>(std::ceil(maxX)) + 1;
  const int outBottom = static_cast<int>(std::ceil(maxY)) + 1;
  const int outW = outRight - outLeft;
  const int outH = outBottom - outTop;
  constexpr int kMaxWarpedDim = 16384;
  if (outW <= 0 || outH <= 0 || outW > kMaxWarpedDim || outH > kMaxWarpedDim) {
    return nullptr;
  }

  const QPointF dstCenter = (destQuad[0] + destQuad[1] + destQuad[2] + destQuad[3]) * 0.25;
  const double m11 = invH.m11();
  const double m12 = invH.m12();
  const double m13 = invH.m13();
  const double m21 = invH.m21();
  const double m22 = invH.m22();
  const double m23 = invH.m23();
  const double m31 = invH.m31();
  const double m32 = invH.m32();
  const double m33 = invH.m33();

  const double wCenter = m13 * dstCenter.x() + m23 * dstCenter.y() + m33;
  const double wSign = (wCenter >= 0.0) ? 1.0 : -1.0;

  const int srcW = mask_.width();
  const int srcH = mask_.height();
  const double srcOrigX = static_cast<double>(origin_.x());
  const double srcOrigY = static_cast<double>(origin_.y());
  const double srcBoundMinX = static_cast<double>(srcRect.left()) - 1.0;
  const double srcBoundMaxX = static_cast<double>(srcRect.left() + srcRect.width()) + 1.0;
  const double srcBoundMinY = static_cast<double>(srcRect.top()) - 1.0;
  const double srcBoundMaxY = static_cast<double>(srcRect.top() + srcRect.height()) + 1.0;

  QImage warped(outW, outH, QImage::Format_Grayscale8);
  warped.fill(0);

  auto sampleBilinear = [&](double lu, double lv) -> std::uint8_t {
    if (lu < -1.0 || lv < -1.0 || lu >= srcW || lv >= srcH) {
      return 0;
    }
    const int x0 = static_cast<int>(std::floor(lu));
    const int y0 = static_cast<int>(std::floor(lv));
    const int x1 = x0 + 1;
    const int y1 = y0 + 1;
    const double fx = lu - x0;
    const double fy = lv - y0;

    auto fetch = [&](int x, int y) -> double {
      if (x < 0 || x >= srcW || y < 0 || y >= srcH) {
        return 0.0;
      }
      return static_cast<double>(mask_.constScanLine(y)[x]);
    };

    const double v00 = fetch(x0, y0);
    const double v10 = fetch(x1, y0);
    const double v01 = fetch(x0, y1);
    const double v11 = fetch(x1, y1);
    const double top = v00 + (v10 - v00) * fx;
    const double bot = v01 + (v11 - v01) * fx;
    const int val = static_cast<int>(std::lround(top + (bot - top) * fy));
    return static_cast<std::uint8_t>(std::clamp(val, 0, 255));
  };

  for (int row = 0; row < outH; ++row) {
    const double cy = static_cast<double>(outTop + row) + 0.5;
    auto* dstRow = warped.scanLine(row);

    const double baseCx = static_cast<double>(outLeft) + 0.5;
    double hx = m11 * baseCx + m21 * cy + m31;
    double hy = m12 * baseCx + m22 * cy + m32;
    double hw = m13 * baseCx + m23 * cy + m33;

    for (int col = 0; col < outW; ++col) {
      if (hw * wSign > 1e-6) {
        const double invW = 1.0 / hw;
        const double u = hx * invW;
        const double v = hy * invW;
        if (u >= srcBoundMinX && u <= srcBoundMaxX && v >= srcBoundMinY && v <= srcBoundMaxY) {
          dstRow[col] = sampleBilinear(u - srcOrigX - 0.5, v - srcOrigY - 0.5);
        }
      }
      hx += m11;
      hy += m12;
      hw += m13;
    }
  }

  return finalizeFromGrayscale(std::move(warped), QPoint(outLeft, outTop), width(), height());
}

QImage SelectionMask::toCanvasAlignedImage(int targetWidth, int targetHeight) const {
  if (mask_.isNull()) {
    return {};
  }
  const int w = targetWidth > 0 ? targetWidth : width();
  const int h = targetHeight > 0 ? targetHeight : height();
  if (origin_.isNull() && mask_.width() == w && mask_.height() == h) {
    return mask_;
  }
  QImage aligned(w, h, QImage::Format_Grayscale8);
  aligned.fill(0);

  const QRect srcCanvasRect(origin_.x(), origin_.y(), mask_.width(), mask_.height());
  const QRect dstRect = srcCanvasRect.intersected(QRect(0, 0, w, h));
  if (dstRect.isEmpty()) {
    return aligned;
  }
  const int srcOffX = dstRect.left() - origin_.x();
  const int srcOffY = dstRect.top() - origin_.y();
  const int copyW = dstRect.width();
  for (int row = 0; row < dstRect.height(); ++row) {
    const std::uint8_t* src = mask_.constScanLine(srcOffY + row) + srcOffX;
    std::uint8_t* dst = aligned.scanLine(dstRect.top() + row) + dstRect.left();
    std::memcpy(dst, src, static_cast<std::size_t>(copyW));
  }
  return aligned;
}

std::uint8_t SelectionMask::alphaAt(int x, int y) const {
  if (mask_.isNull()) {
    return 0;
  }
  const int lx = x - origin_.x();
  const int ly = y - origin_.y();
  if (lx < 0 || ly < 0 || lx >= mask_.width() || ly >= mask_.height()) {
    return 0;
  }
  return mask_.constScanLine(ly)[lx];
}

bool SelectionMask::containsPoint(const QPointF& imagePoint) const {
  if (isEmpty()) {
    return false;
  }
  const int x = static_cast<int>(std::floor(imagePoint.x()));
  const int y = static_cast<int>(std::floor(imagePoint.y()));
  const std::uint8_t a = alphaAt(x, y);
  return hasVisibleContour() ? (a >= 128) : (a > 0);
}

}  // namespace xuandu
