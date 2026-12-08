#include "core/imaging/CloneStampEngine.h"

#include <QRgb>

#include <algorithm>
#include <cmath>
#include <cstring>
#include <numbers>

#include "core/imaging/SelectionMask.h"

namespace xuandu {

namespace {

QImage ensurePremultipliedArgb32(const QImage& input) {
  if (input.isNull()) {
    return {};
  }
  if (input.format() == QImage::Format_ARGB32_Premultiplied) {
    return input;
  }
  return input.convertToFormat(QImage::Format_ARGB32_Premultiplied);
}

inline std::uint32_t clampByte(float v) {
  return static_cast<std::uint32_t>(std::clamp(static_cast<int>(std::lround(v)), 0, 255));
}

inline QRgb blendPremulOver(QRgb dstPremul, QRgb srcPremul, float effAlpha) {
  const float sa = (qAlpha(srcPremul) / 255.0f) * effAlpha;
  if (sa <= 0.0001f) {
    return dstPremul;
  }

  const float sr = qRed(srcPremul) * effAlpha;
  const float sg = qGreen(srcPremul) * effAlpha;
  const float sb = qBlue(srcPremul) * effAlpha;

  const float invSa = 1.0f - sa;
  const float outA = sa * 255.0f + qAlpha(dstPremul) * invSa;
  const float outR = sr + qRed(dstPremul) * invSa;
  const float outG = sg + qGreen(dstPremul) * invSa;
  const float outB = sb + qBlue(dstPremul) * invSa;

  return qRgba(clampByte(outR), clampByte(outG), clampByte(outB), clampByte(outA));
}

}  // namespace

int clampCloneBrushSize(int sizePx) {
  return std::clamp(sizePx, kMinCloneBrushSizePx, kMaxCloneBrushSizePx);
}

int stepCloneBrushSize(int currentSizePx, bool increase) {
  const int cur = clampCloneBrushSize(currentSizePx);
  int step = 1;
  if (increase) {
    if (cur < 10) {
      step = 1;
    } else if (cur < 50) {
      step = 5;
    } else if (cur < 100) {
      step = 10;
    } else {
      step = 25;
    }
    return clampCloneBrushSize(cur + step);
  }

  if (cur <= 10) {
    step = 1;
  } else if (cur <= 50) {
    step = 5;
  } else if (cur <= 100) {
    step = 10;
  } else {
    step = 25;
  }
  return clampCloneBrushSize(cur - step);
}

int stepCloneBrushHardness(int currentHardness, bool increase) {
  const int cur = std::clamp(currentHardness, 0, 100);
  const int next = increase ? ((cur / 25) * 25 + 25) : (((cur - 1) / 25) * 25);
  return std::clamp(next, 0, 100);
}

void CloneStampEngine::setOptions(const CloneStampUiOptions& options) {
  const bool wasAligned = options_.aligned;
  options_ = options;
  options_.sizePx = clampCloneBrushSize(options_.sizePx);
  options_.hardness = std::clamp(options_.hardness, 0, 100);
  options_.opacity = std::clamp(options_.opacity, 1, 100);
  options_.flow = std::clamp(options_.flow, 1, 100);

  if (wasAligned && !options_.aligned) {
    lockedOffset_.reset();
  }
}

void CloneStampEngine::setSamplePoint(const QPointF& imagePoint) {
  samplePoint_ = imagePoint;
  lockedOffset_.reset();
}

void CloneStampEngine::clearSample() {
  samplePoint_.reset();
  lockedOffset_.reset();
}

std::optional<QPointF> CloneStampEngine::previewSourcePoint(const QPointF& destPoint) const {
  if (!samplePoint_.has_value()) {
    return std::nullopt;
  }
  if (strokeActive_) {
    return destPoint + strokeOffset_;
  }
  if (options_.aligned && lockedOffset_.has_value()) {
    return destPoint + *lockedOffset_;
  }
  return *samplePoint_;
}

void CloneStampEngine::ensureDabKernel() {
  if (cachedKernelSize_ == options_.sizePx && cachedKernelHardness_ == options_.hardness &&
      !kernelAlpha_.empty()) {
    return;
  }

  cachedKernelSize_ = options_.sizePx;
  cachedKernelHardness_ = options_.hardness;

  const double radius = options_.sizePx * 0.5;
  const int halfSpan = static_cast<int>(std::ceil(radius)) + 1;
  kernelDim_ = halfSpan * 2 + 1;
  kernelAlpha_.assign(static_cast<std::size_t>(kernelDim_) * kernelDim_, 0.0f);

  const double hardnessRatio = options_.hardness / 100.0;
  const double innerRadius = radius * hardnessRatio;
  const double featherSpan = std::max(1.0, radius - innerRadius);

  for (int ky = 0; ky < kernelDim_; ++ky) {
    const double dy = static_cast<double>(ky - halfSpan);
    for (int kx = 0; kx < kernelDim_; ++kx) {
      const double dx = static_cast<double>(kx - halfSpan);
      const double dist = std::hypot(dx, dy);

      float alpha = 0.0f;
      if (options_.sizePx <= 1) {
        alpha = (kx == halfSpan && ky == halfSpan) ? 1.0f : 0.0f;
      } else if (dist <= innerRadius) {
        alpha = 1.0f;
      } else if (dist < radius + 0.5) {
        if (options_.hardness >= 100) {
          alpha = static_cast<float>(std::clamp(radius + 0.5 - dist, 0.0, 1.0));
        } else {
          const double t = std::clamp((dist - innerRadius) / featherSpan, 0.0, 1.0);
          const double falloff = 0.5 * (1.0 + std::cos(std::numbers::pi * t));
          alpha = static_cast<float>(std::pow(falloff, 1.25));
        }
      }
      kernelAlpha_[static_cast<std::size_t>(ky) * kernelDim_ + kx] = alpha;
    }
  }
}

CloneStampEngine::StrokeTile& CloneStampEngine::getOrCreateTile(int tx, int ty) {
  const std::uint64_t key = makeTileKey(tx, ty);
  if (auto it = tiles_.find(key); it != tiles_.end()) {
    return it->second;
  }

  StrokeTile tile;
  tile.originX = tx * kCloneTileSize;
  tile.originY = ty * kCloneTileSize;
  tile.width = std::min(kCloneTileSize, canvasWidth_ - tile.originX);
  tile.height = std::min(kCloneTileSize, canvasHeight_ - tile.originY);

  const std::size_t count = static_cast<std::size_t>(tile.width) * tile.height;
  tile.origPixels.assign(count, 0u);
  tile.pixels.assign(count, 0u);
  tile.coverage.assign(count, 0);

  if (!baseImage_.isNull()) {
    for (int row = 0; row < tile.height; ++row) {
      const auto* srcRow =
          reinterpret_cast<const std::uint32_t*>(baseImage_.constScanLine(tile.originY + row)) +
          tile.originX;
      std::memcpy(
          &tile.origPixels[static_cast<std::size_t>(row) * tile.width],
          srcRow,
          static_cast<std::size_t>(tile.width) * sizeof(std::uint32_t));
    }
  } else if (targetReader_) {
    const QImage fetched =
        ensurePremultipliedArgb32(targetReader_(QRect(tile.originX, tile.originY, tile.width, tile.height)));
    if (!fetched.isNull() && fetched.width() == tile.width && fetched.height() == tile.height) {
      for (int row = 0; row < tile.height; ++row) {
        const auto* srcRow = reinterpret_cast<const std::uint32_t*>(fetched.constScanLine(row));
        std::memcpy(
            &tile.origPixels[static_cast<std::size_t>(row) * tile.width],
            srcRow,
            static_cast<std::size_t>(tile.width) * sizeof(std::uint32_t));
      }
    }
  }
  tile.pixels = tile.origPixels;

  auto [insertedIt, _] = tiles_.emplace(key, std::move(tile));
  return insertedIt->second;
}

const CloneStampEngine::SourceTile& CloneStampEngine::getOrCreateSourceTile(int tx, int ty) const {
  const std::uint64_t key = makeTileKey(tx, ty);
  if (auto it = sourceTiles_.find(key); it != sourceTiles_.end()) {
    return it->second;
  }

  SourceTile tile;
  tile.originX = tx * kCloneTileSize;
  tile.originY = ty * kCloneTileSize;
  tile.width = std::min(kCloneTileSize, canvasWidth_ - tile.originX);
  tile.height = std::min(kCloneTileSize, canvasHeight_ - tile.originY);
  const std::size_t count = static_cast<std::size_t>(tile.width) * tile.height;
  tile.pixels.assign(count, 0u);

  if (sourceReader_ && tile.width > 0 && tile.height > 0) {
    const QImage fetched =
        ensurePremultipliedArgb32(sourceReader_(QRect(tile.originX, tile.originY, tile.width, tile.height)));
    if (!fetched.isNull() && fetched.width() == tile.width && fetched.height() == tile.height) {
      for (int row = 0; row < tile.height; ++row) {
        const auto* srcRow = reinterpret_cast<const std::uint32_t*>(fetched.constScanLine(row));
        std::memcpy(
            &tile.pixels[static_cast<std::size_t>(row) * tile.width],
            srcRow,
            static_cast<std::size_t>(tile.width) * sizeof(std::uint32_t));
      }
    }
  }

  auto [insertedIt, _] = sourceTiles_.emplace(key, std::move(tile));
  return insertedIt->second;
}

QRect CloneStampEngine::beginStroke(
    const QImage& targetBase,
    const QImage& sourceImage,
    const QPointF& startDestPoint,
    const QImage& selectionMask) {
  if (!samplePoint_.has_value() || targetBase.isNull() || sourceImage.isNull()) {
    return {};
  }

  ensureDabKernel();

  // O(1) implicit sharing — ZERO full-image allocation or copy!
  baseImage_ = ensurePremultipliedArgb32(targetBase);
  sourceImage_ = ensurePremultipliedArgb32(sourceImage);
  canvasWidth_ = baseImage_.width();
  canvasHeight_ = baseImage_.height();
  targetReader_ = {};
  sourceReader_ = {};
  selectionMaskObj_.reset();
  if (!selectionMask.isNull() && selectionMask.size() == baseImage_.size()) {
    selectionMask_ = (selectionMask.format() == QImage::Format_Grayscale8)
                         ? selectionMask
                         : selectionMask.convertToFormat(QImage::Format_Grayscale8);
  } else {
    selectionMask_ = {};
  }
  tiles_.clear();
  sourceTiles_.clear();
  strokeDirtyBounds_ = QRect();

  if (options_.aligned && lockedOffset_.has_value()) {
    strokeOffset_ = *lockedOffset_;
  } else {
    strokeOffset_ = *samplePoint_ - startDestPoint;
    if (options_.aligned) {
      lockedOffset_ = strokeOffset_;
    }
  }

  strokeActive_ = true;
  lastDabPos_ = startDestPoint;
  spacingCarry_ = 0.0;

  return stampDab(startDestPoint);
}

QRect CloneStampEngine::beginStrokeTiled(
    int canvasWidth,
    int canvasHeight,
    PixelRegionReader targetReader,
    PixelRegionReader sourceReader,
    const QPointF& startDestPoint,
    std::shared_ptr<const SelectionMask> selectionMask) {
  if (!samplePoint_.has_value() || canvasWidth <= 0 || canvasHeight <= 0 || !targetReader ||
      !sourceReader) {
    return {};
  }

  ensureDabKernel();

  baseImage_ = {};
  sourceImage_ = {};
  selectionMask_ = {};
  canvasWidth_ = canvasWidth;
  canvasHeight_ = canvasHeight;
  targetReader_ = std::move(targetReader);
  sourceReader_ = std::move(sourceReader);
  selectionMaskObj_ = std::move(selectionMask);
  tiles_.clear();
  sourceTiles_.clear();
  strokeDirtyBounds_ = QRect();

  if (options_.aligned && lockedOffset_.has_value()) {
    strokeOffset_ = *lockedOffset_;
  } else {
    strokeOffset_ = *samplePoint_ - startDestPoint;
    if (options_.aligned) {
      lockedOffset_ = strokeOffset_;
    }
  }

  strokeActive_ = true;
  lastDabPos_ = startDestPoint;
  spacingCarry_ = 0.0;

  return stampDab(startDestPoint);
}

QRect CloneStampEngine::continueStroke(const QPointF& nextDestPoint) {
  if (!strokeActive_) {
    return {};
  }

  const double dx = nextDestPoint.x() - lastDabPos_.x();
  const double dy = nextDestPoint.y() - lastDabPos_.y();
  const double dist = std::hypot(dx, dy);
  if (dist < 0.25) {
    return {};
  }

  const double spacing = std::max(1.0, options_.sizePx * 0.15);
  const double stepX = dx / dist;
  const double stepY = dy / dist;

  QRect dirty;
  double traveled = spacing - spacingCarry_;
  while (traveled <= dist) {
    const QPointF pos(lastDabPos_.x() + stepX * traveled, lastDabPos_.y() + stepY * traveled);
    const QRect dabDirty = stampDab(pos);
    if (!dabDirty.isEmpty()) {
      dirty = dirty.isEmpty() ? dabDirty : dirty.united(dabDirty);
    }
    traveled += spacing;
  }

  spacingCarry_ = dist - (traveled - spacing);
  lastDabPos_ = nextDestPoint;
  return dirty;
}

QImage CloneStampEngine::extractRegion(const QRect& region) const {
  if (canvasWidth_ <= 0 || canvasHeight_ <= 0 || (baseImage_.isNull() && !targetReader_)) {
    return {};
  }
  const QRect clipped = region.intersected(QRect(0, 0, canvasWidth_, canvasHeight_));
  if (clipped.isEmpty()) {
    return {};
  }

  QImage out(clipped.width(), clipped.height(), QImage::Format_ARGB32_Premultiplied);
  out.fill(Qt::transparent);
  const int txMin = clipped.left() / kCloneTileSize;
  const int txMax = clipped.right() / kCloneTileSize;
  const int tyMin = clipped.top() / kCloneTileSize;
  const int tyMax = clipped.bottom() / kCloneTileSize;

  for (int ty = tyMin; ty <= tyMax; ++ty) {
    const int tileY0 = ty * kCloneTileSize;
    const int yStart = std::max(clipped.top(), tileY0);
    const int yEnd = std::min(clipped.bottom(), tileY0 + kCloneTileSize - 1);

    for (int tx = txMin; tx <= txMax; ++tx) {
      const int tileX0 = tx * kCloneTileSize;
      const int xStart = std::max(clipped.left(), tileX0);
      const int xEnd = std::min(clipped.right(), tileX0 + kCloneTileSize - 1);
      const int spanW = xEnd - xStart + 1;
      const int spanH = yEnd - yStart + 1;

      const auto it = tiles_.find(makeTileKey(tx, ty));
      if (it != tiles_.end()) {
        const StrokeTile& tile = it->second;
        for (int y = yStart; y <= yEnd; ++y) {
          const auto* src = &tile.pixels[static_cast<std::size_t>(y - tile.originY) * tile.width +
                                         (xStart - tile.originX)];
          auto* dst = reinterpret_cast<std::uint32_t*>(out.scanLine(y - clipped.top())) +
                      (xStart - clipped.left());
          std::memcpy(dst, src, static_cast<std::size_t>(spanW) * sizeof(std::uint32_t));
        }
      } else if (!baseImage_.isNull()) {
        for (int y = yStart; y <= yEnd; ++y) {
          const auto* src =
              reinterpret_cast<const std::uint32_t*>(baseImage_.constScanLine(y)) + xStart;
          auto* dst = reinterpret_cast<std::uint32_t*>(out.scanLine(y - clipped.top())) +
                      (xStart - clipped.left());
          std::memcpy(dst, src, static_cast<std::size_t>(spanW) * sizeof(std::uint32_t));
        }
      } else if (targetReader_) {
        const QImage fetched =
            ensurePremultipliedArgb32(targetReader_(QRect(xStart, yStart, spanW, spanH)));
        if (!fetched.isNull() && fetched.width() == spanW && fetched.height() == spanH) {
          for (int row = 0; row < spanH; ++row) {
            const auto* src = reinterpret_cast<const std::uint32_t*>(fetched.constScanLine(row));
            auto* dst = reinterpret_cast<std::uint32_t*>(out.scanLine(yStart + row - clipped.top())) +
                        (xStart - clipped.left());
            std::memcpy(dst, src, static_cast<std::size_t>(spanW) * sizeof(std::uint32_t));
          }
        }
      }
    }
  }

  return out;
}

CloneStrokePatch CloneStampEngine::endStrokePatch() {
  if (!strokeActive_) {
    return {};
  }
  strokeActive_ = false;

  CloneStrokePatch patch;
  if (!strokeDirtyBounds_.isEmpty()) {
    patch.dirtyRect = strokeDirtyBounds_;
    patch.patchedRegion = extractRegion(strokeDirtyBounds_);
  }

  baseImage_ = {};
  sourceImage_ = {};
  selectionMask_ = {};
  targetReader_ = {};
  sourceReader_ = {};
  selectionMaskObj_.reset();
  canvasWidth_ = 0;
  canvasHeight_ = 0;
  tiles_.clear();
  sourceTiles_.clear();
  strokeDirtyBounds_ = QRect();
  return patch;
}

QImage CloneStampEngine::endStroke() {
  if (!strokeActive_) {
    return {};
  }
  QImage fullBase = baseImage_;
  const CloneStrokePatch patch = endStrokePatch();
  if (patch.isEmpty()) {
    return {};
  }

  QImage result = fullBase.copy();
  const int w = patch.dirtyRect.width();
  const int h = patch.dirtyRect.height();
  for (int row = 0; row < h; ++row) {
    const auto* src = reinterpret_cast<const std::uint32_t*>(patch.patchedRegion.constScanLine(row));
    auto* dst =
        reinterpret_cast<std::uint32_t*>(result.scanLine(patch.dirtyRect.top() + row)) +
        patch.dirtyRect.left();
    std::memcpy(dst, src, static_cast<std::size_t>(w) * sizeof(std::uint32_t));
  }
  return result;
}

QColor CloneStampEngine::sampleWorkingPixel(int x, int y) const {
  if (x < 0 || y < 0 || x >= canvasWidth_ || y >= canvasHeight_) {
    return {};
  }
  const int tx = x / kCloneTileSize;
  const int ty = y / kCloneTileSize;
  if (const auto it = tiles_.find(makeTileKey(tx, ty)); it != tiles_.end()) {
    const StrokeTile& tile = it->second;
    const QRgb premul =
        tile.pixels[static_cast<std::size_t>(y - tile.originY) * tile.width + (x - tile.originX)];
    return QColor::fromRgba(qUnpremultiply(premul));
  }
  if (!baseImage_.isNull()) {
    return baseImage_.pixelColor(x, y);
  }
  if (targetReader_) {
    const QImage px = ensurePremultipliedArgb32(targetReader_(QRect(x, y, 1, 1)));
    if (!px.isNull()) {
      return QColor::fromRgba(qUnpremultiply(px.pixel(0, 0)));
    }
  }
  return {};
}

QRect CloneStampEngine::stampDab(const QPointF& destCenter) {
  const int w = canvasWidth_;
  const int h = canvasHeight_;
  const int srcW = !sourceImage_.isNull() ? sourceImage_.width() : canvasWidth_;
  const int srcH = !sourceImage_.isNull() ? sourceImage_.height() : canvasHeight_;
  if (w <= 0 || h <= 0 || srcW <= 0 || srcH <= 0) {
    return {};
  }

  const int cx = static_cast<int>(std::lround(destCenter.x()));
  const int cy = static_cast<int>(std::lround(destCenter.y()));
  const int offX = static_cast<int>(std::lround(strokeOffset_.x()));
  const int offY = static_cast<int>(std::lround(strokeOffset_.y()));
  const int halfSpan = kernelDim_ / 2;

  const int minX = std::max(0, cx - halfSpan);
  const int maxX = std::min(w - 1, cx + halfSpan);
  const int minY = std::max(0, cy - halfSpan);
  const int maxY = std::min(h - 1, cy + halfSpan);
  if (minX > maxX || minY > maxY) {
    return {};
  }

  const float flowScale = options_.flow / 100.0f;
  const float opacityScale = options_.opacity / 100.0f;
  const bool directSource = !sourceImage_.isNull();
  const bool hasSelImg = !selectionMask_.isNull();
  const bool hasSelObj = (selectionMaskObj_ != nullptr && !selectionMaskObj_->isEmpty());

  bool touched = false;
  int dirtyMinX = maxX;
  int dirtyMinY = maxY;
  int dirtyMaxX = minX;
  int dirtyMaxY = minY;

  const int txMin = minX / kCloneTileSize;
  const int txMax = maxX / kCloneTileSize;
  const int tyMin = minY / kCloneTileSize;
  const int tyMax = maxY / kCloneTileSize;

  for (int ty = tyMin; ty <= tyMax; ++ty) {
    const int tileY0 = ty * kCloneTileSize;
    const int y0 = std::max(minY, tileY0);
    const int y1 = std::min(maxY, tileY0 + kCloneTileSize - 1);

    for (int tx = txMin; tx <= txMax; ++tx) {
      const int tileX0 = tx * kCloneTileSize;
      const int x0 = std::max(minX, tileX0);
      const int x1 = std::min(maxX, tileX0 + kCloneTileSize - 1);

      StrokeTile& tile = getOrCreateTile(tx, ty);

      for (int y = y0; y <= y1; ++y) {
        const int sy = y + offY;
        if (sy < 0 || sy >= srcH) {
          continue;
        }

        const int ky = y - (cy - halfSpan);
        const float* kernelRow = &kernelAlpha_[static_cast<std::size_t>(ky) * kernelDim_];
        const auto* srcDirectRow =
            directSource ? reinterpret_cast<const QRgb*>(sourceImage_.constScanLine(sy)) : nullptr;
        const std::uint8_t* maskRow = hasSelImg ? selectionMask_.constScanLine(y) : nullptr;
        const std::size_t tileRowOffset = static_cast<std::size_t>(y - tile.originY) * tile.width;
        const std::uint32_t* origRow = &tile.origPixels[tileRowOffset];
        std::uint32_t* workRow = &tile.pixels[tileRowOffset];
        std::uint8_t* covRow = &tile.coverage[tileRowOffset];

        int cachedSrcTx = -1;
        const int srcTy = sy / kCloneTileSize;
        const SourceTile* cachedSrcTile = nullptr;

        for (int x = x0; x <= x1; ++x) {
          const int sx = x + offX;
          if (sx < 0 || sx >= srcW) {
            continue;
          }

          float selScale = 1.0f;
          if (maskRow) {
            const std::uint8_t m = maskRow[x];
            if (m == 0) {
              continue;
            }
            selScale = m / 255.0f;
          } else if (hasSelObj) {
            const std::uint8_t m = selectionMaskObj_->alphaAt(x, y);
            if (m == 0) {
              continue;
            }
            selScale = m / 255.0f;
          }

          const int kx = x - (cx - halfSpan);
          const float dabFlow = kernelRow[kx] * flowScale;
          if (dabFlow <= 0.0005f) {
            continue;
          }

          const int lx = x - tile.originX;
          const float oldCov = covRow[lx] / 255.0f;
          const float newCov = std::min(1.0f, oldCov + dabFlow * (1.0f - oldCov));
          const auto newCovByte = static_cast<std::uint8_t>(std::lround(newCov * 255.0f));
          if (newCovByte == covRow[lx] && oldCov > 0.0f) {
            continue;
          }
          covRow[lx] = newCovByte;

          QRgb srcPx = 0;
          if (srcDirectRow) {
            srcPx = srcDirectRow[sx];
          } else {
            const int stx = sx / kCloneTileSize;
            if (stx != cachedSrcTx || !cachedSrcTile) {
              cachedSrcTx = stx;
              cachedSrcTile = &getOrCreateSourceTile(stx, srcTy);
            }
            srcPx = cachedSrcTile->pixels
                [static_cast<std::size_t>(sy - cachedSrcTile->originY) * cachedSrcTile->width +
                 (sx - cachedSrcTile->originX)];
          }

          const float effAlpha = (newCovByte / 255.0f) * opacityScale * selScale;
          workRow[lx] = blendPremulOver(origRow[lx], srcPx, effAlpha);

          touched = true;
          dirtyMinX = std::min(dirtyMinX, x);
          dirtyMinY = std::min(dirtyMinY, y);
          dirtyMaxX = std::max(dirtyMaxX, x);
          dirtyMaxY = std::max(dirtyMaxY, y);
        }
      }
    }
  }

  if (!touched) {
    return {};
  }

  const QRect dabDirty(dirtyMinX, dirtyMinY, dirtyMaxX - dirtyMinX + 1, dirtyMaxY - dirtyMinY + 1);
  strokeDirtyBounds_ =
      strokeDirtyBounds_.isEmpty() ? dabDirty : strokeDirtyBounds_.united(dabDirty);
  return dabDirty;
}

}  // namespace xuandu
