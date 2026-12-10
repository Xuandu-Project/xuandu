#include "core/imaging/SpotHealingEngine.h"

#include <QRgb>

#include <algorithm>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <numbers>
#include <vector>

#include "core/imaging/PatchMatchInpainter.h"
#include "core/imaging/PoissonBlender.h"
#include "core/imaging/SelectionMask.h"

namespace xuandu {

namespace {

inline std::uint32_t clampByte(float v) {
  return static_cast<std::uint32_t>(std::clamp(static_cast<int>(std::lround(v)), 0, 255));
}

QImage ensurePremultipliedArgb32(const QImage& input) {
  if (input.isNull()) {
    return {};
  }
  if (input.format() == QImage::Format_ARGB32_Premultiplied) {
    return input;
  }
  return input.convertToFormat(QImage::Format_ARGB32_Premultiplied);
}

inline QRgb blendPremulOver(QRgb dstPremul, float srcR, float srcG, float srcB, float alpha) {
  const float a = std::clamp(alpha, 0.0f, 1.0f);
  if (a <= 0.0005f) {
    return dstPremul;
  }
  const float invA = 1.0f - a;
  const float outA = a * 255.0f + qAlpha(dstPremul) * invA;
  const float outR = srcR * a + qRed(dstPremul) * invA;
  const float outG = srcG * a + qGreen(dstPremul) * invA;
  const float outB = srcB * a + qBlue(dstPremul) * invA;
  return qRgba(clampByte(outR), clampByte(outG), clampByte(outB), clampByte(outA));
}

// Rasterizes the circular brush trail into a soft [0..1] alpha mask inside `roiRect`.
std::vector<float> rasterizeStrokeSoftMask(
    const QRect& roiRect,
    const std::vector<QPointF>& points,
    int sizePx,
    int hardness,
    const QImage& selectionMask,
    const SelectionMask* selectionMaskObj = nullptr) {
  const int w = roiRect.width();
  const int h = roiRect.height();
  std::vector<float> softMask(static_cast<std::size_t>(w) * h, 0.0f);
  if (points.empty() || w <= 0 || h <= 0) {
    return softMask;
  }

  const double radius = std::max(0.5, sizePx * 0.5);
  const int halfSpan = static_cast<int>(std::ceil(radius)) + 1;
  const int kDim = halfSpan * 2 + 1;
  std::vector<float> kernel(static_cast<std::size_t>(kDim) * kDim, 0.0f);

  const double hardnessRatio = std::clamp(hardness, 0, 100) / 100.0;
  const double innerRadius = radius * hardnessRatio;
  const double featherSpan = std::max(1.0, radius - innerRadius);

  for (int ky = 0; ky < kDim; ++ky) {
    const double dy = static_cast<double>(ky - halfSpan);
    for (int kx = 0; kx < kDim; ++kx) {
      const double dx = static_cast<double>(kx - halfSpan);
      const double dist = std::hypot(dx, dy);
      float a = 0.0f;
      if (sizePx <= 1) {
        a = (kx == halfSpan && ky == halfSpan) ? 1.0f : 0.0f;
      } else if (dist <= innerRadius) {
        a = 1.0f;
      } else if (dist < radius + 0.5) {
        if (hardness >= 100) {
          a = static_cast<float>(std::clamp(radius + 0.5 - dist, 0.0, 1.0));
        } else {
          const double t = std::clamp((dist - innerRadius) / featherSpan, 0.0, 1.0);
          a = static_cast<float>(0.5 * (1.0 + std::cos(std::numbers::pi * t)));
        }
      }
      kernel[static_cast<std::size_t>(ky) * kDim + kx] = a;
    }
  }

  auto stampCircle = [&](const QPointF& pt) {
    const int cx = static_cast<int>(std::lround(pt.x())) - roiRect.left();
    const int cy = static_cast<int>(std::lround(pt.y())) - roiRect.top();
    const int y0 = std::max(0, cy - halfSpan);
    const int y1 = std::min(h - 1, cy + halfSpan);
    const int x0 = std::max(0, cx - halfSpan);
    const int x1 = std::min(w - 1, cx + halfSpan);

    for (int y = y0; y <= y1; ++y) {
      const int ky = y - (cy - halfSpan);
      const float* kRow = &kernel[static_cast<std::size_t>(ky) * kDim];
      float* mRow = &softMask[static_cast<std::size_t>(y) * w];
      for (int x = x0; x <= x1; ++x) {
        const int kx = x - (cx - halfSpan);
        const float v = kRow[kx];
        if (v > mRow[x]) {
          mRow[x] = v;
        }
      }
    }
  };

  stampCircle(points[0]);
  const double step = std::max(1.0, sizePx * 0.18);
  for (std::size_t i = 1; i < points.size(); ++i) {
    const QPointF a = points[i - 1];
    const QPointF b = points[i];
    const double dx = b.x() - a.x();
    const double dy = b.y() - a.y();
    const double dist = std::hypot(dx, dy);
    if (dist < 0.25) {
      continue;
    }
    const int count = std::max(1, static_cast<int>(std::ceil(dist / step)));
    for (int s = 1; s <= count; ++s) {
      const double t = static_cast<double>(s) / count;
      stampCircle(QPointF(a.x() + dx * t, a.y() + dy * t));
    }
  }

  if (!selectionMask.isNull()) {
    for (int y = 0; y < h; ++y) {
      const int imgY = roiRect.top() + y;
      const std::uint8_t* selRow =
          (imgY >= 0 && imgY < selectionMask.height()) ? selectionMask.constScanLine(imgY) : nullptr;
      float* mRow = &softMask[static_cast<std::size_t>(y) * w];
      for (int x = 0; x < w; ++x) {
        if (mRow[x] <= 0.0f) {
          continue;
        }
        const int imgX = roiRect.left() + x;
        if (!selRow || imgX < 0 || imgX >= selectionMask.width()) {
          mRow[x] = 0.0f;
        } else {
          mRow[x] *= (selRow[imgX] / 255.0f);
        }
      }
    }
  } else if (selectionMaskObj != nullptr && !selectionMaskObj->isEmpty()) {
    for (int y = 0; y < h; ++y) {
      const int imgY = roiRect.top() + y;
      float* mRow = &softMask[static_cast<std::size_t>(y) * w];
      for (int x = 0; x < w; ++x) {
        if (mRow[x] <= 0.0f) {
          continue;
        }
        const std::uint8_t m = selectionMaskObj->alphaAt(roiRect.left() + x, imgY);
        mRow[x] *= (m / 255.0f);
      }
    }
  }

  return softMask;
}

}  // namespace

void SpotHealingEngine::setOptions(const SpotHealingUiOptions& options) {
  options_ = options;
  options_.sizePx = clampCloneBrushSize(options_.sizePx);
  options_.hardness = std::clamp(options_.hardness, 0, 100);
}

void SpotHealingEngine::beginStroke(
    const QImage& targetBase,
    const QImage& sourceImage,
    const QPointF& startPoint,
    const QImage& selectionMask) {
  if (targetBase.isNull() || sourceImage.isNull()) {
    return;
  }
  targetBase_ = ensurePremultipliedArgb32(targetBase);
  sourceImage_ = ensurePremultipliedArgb32(sourceImage);
  canvasWidth_ = sourceImage_.width();
  canvasHeight_ = sourceImage_.height();
  targetReader_ = {};
  sourceReader_ = {};
  selectionMaskObj_.reset();
  if (!selectionMask.isNull() && selectionMask.size() == targetBase_.size()) {
    selectionMask_ = (selectionMask.format() == QImage::Format_Grayscale8)
                         ? selectionMask
                         : selectionMask.convertToFormat(QImage::Format_Grayscale8);
  } else {
    selectionMask_ = {};
  }
  strokePoints_.clear();
  strokePoints_.push_back(startPoint);
  strokeActive_ = true;
}

void SpotHealingEngine::beginStrokeTiled(
    int canvasWidth,
    int canvasHeight,
    PixelRegionReader targetReader,
    PixelRegionReader sourceReader,
    const QPointF& startPoint,
    std::shared_ptr<const SelectionMask> selectionMask) {
  if (canvasWidth <= 0 || canvasHeight <= 0 || !targetReader || !sourceReader) {
    return;
  }
  targetBase_ = {};
  sourceImage_ = {};
  selectionMask_ = {};
  canvasWidth_ = canvasWidth;
  canvasHeight_ = canvasHeight;
  targetReader_ = std::move(targetReader);
  sourceReader_ = std::move(sourceReader);
  selectionMaskObj_ = std::move(selectionMask);
  strokePoints_.clear();
  strokePoints_.push_back(startPoint);
  strokeActive_ = true;
}

void SpotHealingEngine::continueStroke(const QPointF& nextPoint) {
  if (!strokeActive_) {
    return;
  }
  if (strokePoints_.empty() ||
      std::hypot(
          nextPoint.x() - strokePoints_.back().x(), nextPoint.y() - strokePoints_.back().y()) >=
          0.75) {
    strokePoints_.push_back(nextPoint);
  }
}

void SpotHealingEngine::cancelStroke() {
  strokeActive_ = false;
  canvasWidth_ = 0;
  canvasHeight_ = 0;
  targetBase_ = {};
  sourceImage_ = {};
  selectionMask_ = {};
  targetReader_ = {};
  sourceReader_ = {};
  selectionMaskObj_.reset();
  strokePoints_.clear();
}

CloneStrokePatch SpotHealingEngine::endStrokeAndHeal(const ProgressCallback& onProgress) {
  auto report = [&](const QString& stage, double fraction) {
    if (onProgress) {
      onProgress(stage, fraction);
    }
  };
  const bool hasInMemory = (!targetBase_.isNull() && !sourceImage_.isNull());
  const bool hasTiled = (canvasWidth_ > 0 && canvasHeight_ > 0 && targetReader_ && sourceReader_);
  if (!strokeActive_ || strokePoints_.empty() || (!hasInMemory && !hasTiled)) {
    cancelStroke();
    return {};
  }

  report(QStringLiteral("正在准备修复区域..."), 0.08);

  const int imgW = hasInMemory ? sourceImage_.width() : canvasWidth_;
  const int imgH = hasInMemory ? sourceImage_.height() : canvasHeight_;
  const QImage targetBase = std::move(targetBase_);
  const QImage sourceImage = std::move(sourceImage_);
  const QImage selectionMask = std::move(selectionMask_);
  const PixelRegionReader targetReader = std::move(targetReader_);
  const PixelRegionReader sourceReader = std::move(sourceReader_);
  const std::shared_ptr<const SelectionMask> selectionMaskObj = std::move(selectionMaskObj_);
  const std::vector<QPointF> points = std::move(strokePoints_);
  strokeActive_ = false;
  canvasWidth_ = 0;
  canvasHeight_ = 0;
  strokePoints_.clear();

  const double radius = options_.sizePx * 0.5;
  const int padBrush = static_cast<int>(std::ceil(radius)) + 2;

  double minX = points[0].x();
  double maxX = points[0].x();
  double minY = points[0].y();
  double maxY = points[0].y();
  for (const QPointF& pt : points) {
    minX = std::min(minX, pt.x());
    maxX = std::max(maxX, pt.x());
    minY = std::min(minY, pt.y());
    maxY = std::max(maxY, pt.y());
  }

  const QRect strokeRect = QRect(
                               static_cast<int>(std::floor(minX)) - padBrush,
                               static_cast<int>(std::floor(minY)) - padBrush,
                               static_cast<int>(std::ceil(maxX - minX)) + 2 * padBrush + 2,
                               static_cast<int>(std::ceil(maxY - minY)) + 2 * padBrush + 2)
                               .intersected(QRect(0, 0, imgW, imgH));
  if (strokeRect.isEmpty()) {
    return {};
  }

  // Compact context ROI around the stroke (44..120px provides >100k clean texture samples without bloat)
  const int span = std::max(strokeRect.width(), strokeRect.height());
  const int contextMargin = std::clamp(span, 44, 120);
  const QRect roiRect =
      strokeRect.adjusted(-contextMargin, -contextMargin, contextMargin, contextMargin)
          .intersected(QRect(0, 0, imgW, imgH));

  const int rw = roiRect.width();
  const int rh = roiRect.height();
  report(QStringLiteral("正在生成笔迹蒙版..."), 0.16);
  const std::vector<float> softMask = rasterizeStrokeSoftMask(
      roiRect, points, options_.sizePx, options_.hardness, selectionMask, selectionMaskObj.get());

  QImage roiSourceTile;
  if (!hasInMemory) {
    report(QStringLiteral("正在从大图读取局部瓦片..."), 0.24);
    roiSourceTile = ensurePremultipliedArgb32(sourceReader(roiRect));
    if (roiSourceTile.isNull() || roiSourceTile.width() != rw || roiSourceTile.height() != rh) {
      return {};
    }
  }

  RoiRgb roi;
  roi.w = rw;
  roi.h = rh;
  const std::size_t n = static_cast<std::size_t>(rw) * rh;
  roi.r.resize(n);
  roi.g.resize(n);
  roi.b.resize(n);
  roi.hole.assign(n, 0);
  roi.validSrc.assign(n, 0);

  int dirtyMinX = rw;
  int dirtyMinY = rh;
  int dirtyMaxX = -1;
  int dirtyMaxY = -1;

  for (int y = 0; y < rh; ++y) {
    const auto* srcRow =
        hasInMemory
            ? (reinterpret_cast<const QRgb*>(sourceImage.constScanLine(roiRect.top() + y)) +
               roiRect.left())
            : reinterpret_cast<const QRgb*>(roiSourceTile.constScanLine(y));
    for (int x = 0; x < rw; ++x) {
      const std::size_t idx = static_cast<std::size_t>(y * rw + x);
      const QRgb px = srcRow[x];
      const int a = qAlpha(px);
      if (a > 0) {
        const float invA = 255.0f / static_cast<float>(a);
        roi.r[idx] = std::min(255.0f, qRed(px) * invA);
        roi.g[idx] = std::min(255.0f, qGreen(px) * invA);
        roi.b[idx] = std::min(255.0f, qBlue(px) * invA);
      } else {
        roi.r[idx] = 0.0f;
        roi.g[idx] = 0.0f;
        roi.b[idx] = 0.0f;
      }

      if (softMask[idx] >= 0.02f) {
        roi.hole[idx] = 1;
        dirtyMinX = std::min(dirtyMinX, x);
        dirtyMaxX = std::max(dirtyMaxX, x);
        dirtyMinY = std::min(dirtyMinY, y);
        dirtyMaxY = std::max(dirtyMaxY, y);
      } else if (a >= 128) {
        roi.validSrc[idx] = 1;
      }
    }
  }

  if (dirtyMaxX < dirtyMinX || dirtyMaxY < dirtyMinY) {
    return {};
  }

  const std::vector<float> origR = roi.r;
  const std::vector<float> origG = roi.g;
  const std::vector<float> origB = roi.b;

  switch (options_.type) {
    case SpotHealingType::ContentAware:
      report(QStringLiteral("正在执行内容识别纹理匹配..."), 0.36);
      runMultiScalePatchMatch(roi);
      break;
    case SpotHealingType::ProximityMatch:
      report(QStringLiteral("正在搜索近似纹理区域..."), 0.36);
      if (!runProximityMatch(roi)) {
        runMultiScalePatchMatch(roi);
      }
      break;
    case SpotHealingType::CreateTexture:
      report(QStringLiteral("正在合成局部纹理..."), 0.36);
      runCreateTexture(roi);
      break;
  }

  report(QStringLiteral("正在执行泊松无缝融合..."), 0.72);
  applyPoissonSeamlessBlendMultigrid(roi, origR, origG, origB);

  const QRect dirtyRoi(dirtyMinX, dirtyMinY, dirtyMaxX - dirtyMinX + 1, dirtyMaxY - dirtyMinY + 1);
  const QRect dirtyImg = dirtyRoi.translated(roiRect.topLeft());

  report(QStringLiteral("正在合成修复结果..."), 0.90);
  QImage dirtyBaseTile;
  if (!hasInMemory) {
    dirtyBaseTile = ensurePremultipliedArgb32(targetReader(dirtyImg));
    if (dirtyBaseTile.isNull() || dirtyBaseTile.size() != dirtyImg.size()) {
      return {};
    }
  }

  QImage patched(dirtyImg.size(), QImage::Format_ARGB32_Premultiplied);
  for (int row = 0; row < dirtyImg.height(); ++row) {
    const int ry = dirtyRoi.top() + row;
    const auto* baseRow =
        hasInMemory
            ? (reinterpret_cast<const QRgb*>(targetBase.constScanLine(dirtyImg.top() + row)) +
               dirtyImg.left())
            : reinterpret_cast<const QRgb*>(dirtyBaseTile.constScanLine(row));
    auto* outRow = reinterpret_cast<QRgb*>(patched.scanLine(row));

    for (int col = 0; col < dirtyImg.width(); ++col) {
      const int rx = dirtyRoi.left() + col;
      const std::size_t idx = static_cast<std::size_t>(ry * rw + rx);
      const float alpha = softMask[idx];
      if (alpha <= 0.001f) {
        outRow[col] = baseRow[col];
      } else {
        outRow[col] = blendPremulOver(baseRow[col], roi.r[idx], roi.g[idx], roi.b[idx], alpha);
      }
    }
  }

  CloneStrokePatch patch;
  patch.dirtyRect = dirtyImg;
  patch.patchedRegion = std::move(patched);
  return patch;
}

}  // namespace xuandu
