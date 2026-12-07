#include "core/imaging/ImageSurface.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <cstring>

#include "core/imaging/ViewportResampler.h"

namespace xuandu {

namespace {

constexpr int kMinMipEdge = 256;

}  // namespace

DisplayDimensions computeDisplayDimensions(int originalWidth, int originalHeight) {
  const int safeW = std::max(1, originalWidth);
  const int safeH = std::max(1, originalHeight);
  const double pixels = static_cast<double>(safeW) * static_cast<double>(safeH);
  const int maxEdge = std::max(safeW, safeH);

  const double scaleByPixels =
      pixels > static_cast<double>(kMaxNativeDisplayPixels)
          ? std::sqrt(static_cast<double>(kMaxNativeDisplayPixels) / pixels)
          : 1.0;
  const double scaleByEdge = maxEdge > kMaxNativeDisplayEdge
                                 ? static_cast<double>(kMaxNativeDisplayEdge) / maxEdge
                                 : 1.0;
  const double scale = std::min({1.0, scaleByPixels, scaleByEdge});

  if (scale >= 1.0) {
    return {safeW, safeH, false};
  }

  return {
      std::max(1, static_cast<int>(std::lround(safeW * scale))),
      std::max(1, static_cast<int>(std::lround(safeH * scale))),
      true,
  };
}

QString formatByteSize(std::int64_t bytes) {
  if (bytes <= 0) {
    return QStringLiteral("0 B");
  }
  static constexpr std::array<const char*, 5> kUnits = {"B", "KB", "MB", "GB", "TB"};
  double value = static_cast<double>(bytes);
  std::size_t unitIndex = 0;
  while (value >= 1024.0 && unitIndex + 1 < kUnits.size()) {
    value /= 1024.0;
    ++unitIndex;
  }
  if (unitIndex == 0 || value >= 100.0) {
    return QStringLiteral("%1 %2")
        .arg(static_cast<std::int64_t>(std::llround(value)))
        .arg(QString::fromLatin1(kUnits[unitIndex]));
  }
  return QStringLiteral("%1 %2")
      .arg(value, 0, 'f', 1)
      .arg(QString::fromLatin1(kUnits[unitIndex]));
}

std::shared_ptr<const ImageSurface> ImageSurface::fromDecodedImage(
    QImage baseImage,
    int originalWidth,
    int originalHeight,
    bool isProxy,
    QString format,
    std::int64_t fileSizeBytes) {
  if (baseImage.isNull()) {
    return nullptr;
  }

  if (baseImage.format() != QImage::Format_ARGB32_Premultiplied) {
    baseImage = baseImage.convertToFormat(QImage::Format_ARGB32_Premultiplied);
  }

  auto surface = std::make_shared<ImageSurface>();
  surface->originalWidth_ = originalWidth > 0 ? originalWidth : baseImage.width();
  surface->originalHeight_ = originalHeight > 0 ? originalHeight : baseImage.height();
  surface->isProxy_ = isProxy;
  surface->format_ = std::move(format);
  surface->fileSizeBytes_ = std::max<std::int64_t>(0, fileSizeBytes);

  surface->mipLevels_.push_back(baseImage);

  // Build exact 2x2 unweighted box-average mipmap pyramid (zero cascaded filter blur)
  QImage current = baseImage;
  while (std::max(current.width(), current.height()) > kMinMipEdge * 2) {
    current = halveImageBox2x2(current);
    surface->mipLevels_.push_back(current);
  }

  // Generate track-panel thumbnail from the smallest suitable mipmap level
  const QImage& thumbSource = surface->mipLevels_.back();
  if (std::max(thumbSource.width(), thumbSource.height()) > kLayerThumbnailMaxEdge) {
    surface->thumbnail_ = thumbSource.scaled(
        kLayerThumbnailMaxEdge,
        kLayerThumbnailMaxEdge,
        Qt::KeepAspectRatio,
        Qt::SmoothTransformation);
  } else {
    surface->thumbnail_ = thumbSource;
  }

  return surface;
}

std::shared_ptr<const ImageSurface> ImageSurface::withPatchedRegion(
    const QRect& dirtyRect,
    const QImage& patchedRegion) const {
  if (!isValid() || dirtyRect.isEmpty() || patchedRegion.isNull()) {
    return nullptr;
  }

  const QRect clipped = dirtyRect.intersected(mipLevels_.front().rect());
  if (clipped.isEmpty()) {
    return nullptr;
  }

  const QImage patch = (patchedRegion.format() == QImage::Format_ARGB32_Premultiplied)
                           ? patchedRegion
                           : patchedRegion.convertToFormat(QImage::Format_ARGB32_Premultiplied);

  auto next = std::make_shared<ImageSurface>(*this);

  // Patch Level 0 in-place on the newly detached copy
  QImage& level0 = next->mipLevels_.front();
  level0.detach();
  const int srcOffsetX = clipped.left() - dirtyRect.left();
  const int srcOffsetY = clipped.top() - dirtyRect.top();
  const int copyW = std::min(clipped.width(), patch.width() - srcOffsetX);
  const int copyH = std::min(clipped.height(), patch.height() - srcOffsetY);
  if (copyW <= 0 || copyH <= 0) {
    return nullptr;
  }

  for (int row = 0; row < copyH; ++row) {
    const auto* src =
        reinterpret_cast<const std::uint32_t*>(patch.constScanLine(srcOffsetY + row)) + srcOffsetX;
    auto* dst =
        reinterpret_cast<std::uint32_t*>(level0.scanLine(clipped.top() + row)) + clipped.left();
    std::memcpy(dst, src, static_cast<std::size_t>(copyW) * sizeof(std::uint32_t));
  }

  // Incrementally update ONLY the affected sub-rect in each mipmap level
  QRect currentDirty(clipped.left(), clipped.top(), copyW, copyH);
  for (std::size_t level = 1; level < next->mipLevels_.size(); ++level) {
    next->mipLevels_[level].detach();
    currentDirty = halveImageBox2x2DirtyRegion(
        next->mipLevels_[level - 1], currentDirty, next->mipLevels_[level]);
  }

  // Refresh the tiny thumbnail from the smallest mip level (< 0.2ms)
  const QImage& thumbSource = next->mipLevels_.back();
  if (std::max(thumbSource.width(), thumbSource.height()) > kLayerThumbnailMaxEdge) {
    next->thumbnail_ = thumbSource.scaled(
        kLayerThumbnailMaxEdge,
        kLayerThumbnailMaxEdge,
        Qt::KeepAspectRatio,
        Qt::SmoothTransformation);
  } else {
    next->thumbnail_ = thumbSource;
  }

  return next;
}

std::size_t ImageSurface::selectMipLevelIndex(
    double targetPhysicalWidth,
    double targetPhysicalHeight) const {
  if (mipLevels_.size() <= 1 || targetPhysicalWidth <= 0.0 || targetPhysicalHeight <= 0.0) {
    return 0;
  }

  // Require >= 1.5x physical oversampling so Lanczos-2 always receives sharp high-frequency detail
  // instead of a soft ~1.05x mip level.
  constexpr double kOversampleFactor = 1.5;
  const double minReqW = targetPhysicalWidth * kOversampleFactor;
  const double minReqH = targetPhysicalHeight * kOversampleFactor;

  std::size_t bestIndex = 0;
  for (std::size_t i = 1; i < mipLevels_.size(); ++i) {
    const QImage& level = mipLevels_[i];
    if (level.width() >= minReqW && level.height() >= minReqH) {
      bestIndex = i;
    } else {
      break;
    }
  }
  return bestIndex;
}

const QImage& ImageSurface::selectMipLevel(
    double targetPhysicalWidth,
    double targetPhysicalHeight) const {
  return mipLevels_[selectMipLevelIndex(targetPhysicalWidth, targetPhysicalHeight)];
}

}  // namespace xuandu
