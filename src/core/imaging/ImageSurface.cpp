#include "core/imaging/ImageSurface.h"

#include <QPainter>

#include <algorithm>
#include <array>
#include <atomic>
#include <cmath>
#include <cstring>

#include "core/imaging/ColorAdjustmentEngine.h"
#include "core/imaging/SelectionMask.h"
#include "core/imaging/ViewportResampler.h"
#include "core/threading/ParallelFor.h"

namespace xuandu {

namespace {

constexpr int kMinMipEdge = 256;
std::atomic<std::uint64_t> gNextDirtyTileRevision{1};
std::atomic<std::uint64_t> gNextSurfaceId{1};

}  // namespace

ImageSurface::ImageSurface()
    : surfaceId_(gNextSurfaceId.fetch_add(1, std::memory_order_relaxed)) {}

ImageSurface::ImageSurface(const ImageSurface& other)
    : surfaceId_(gNextSurfaceId.fetch_add(1, std::memory_order_relaxed)),
      tiledPyramid_(other.tiledPyramid_),
      dirtyTiles_(other.dirtyTiles_),
      dirtyTileRevision_(other.dirtyTileRevision_),
      mipLevels_(other.mipLevels_),
      thumbnail_(other.thumbnail_),
      originalWidth_(other.originalWidth_),
      originalHeight_(other.originalHeight_),
      isProxy_(other.isProxy_),
      format_(other.format_),
      fileSizeBytes_(other.fileSizeBytes_) {}

ImageSurface& ImageSurface::operator=(const ImageSurface& other) {
  if (this == &other) {
    return *this;
  }
  surfaceId_ = gNextSurfaceId.fetch_add(1, std::memory_order_relaxed);
  tiledPyramid_ = other.tiledPyramid_;
  dirtyTiles_ = other.dirtyTiles_;
  dirtyTileRevision_ = other.dirtyTileRevision_;
  mipLevels_ = other.mipLevels_;
  thumbnail_ = other.thumbnail_;
  originalWidth_ = other.originalWidth_;
  originalHeight_ = other.originalHeight_;
  isProxy_ = other.isProxy_;
  format_ = other.format_;
  fileSizeBytes_ = other.fileSizeBytes_;
  return *this;
}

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

std::shared_ptr<const ImageSurface> ImageSurface::fromTiledPyramid(
    std::shared_ptr<TiledImagePyramid> pyramid,
    QString format) {
  if (!pyramid || pyramid->overviewImage().isNull() || pyramid->width() <= 0 ||
      pyramid->height() <= 0) {
    return nullptr;
  }

  QImage overview = pyramid->overviewImage();
  if (overview.format() != QImage::Format_ARGB32_Premultiplied) {
    overview = overview.convertToFormat(QImage::Format_ARGB32_Premultiplied);
  }

  auto surface = std::make_shared<ImageSurface>();
  surface->tiledPyramid_ = std::move(pyramid);
  surface->originalWidth_ = surface->tiledPyramid_->width();
  surface->originalHeight_ = surface->tiledPyramid_->height();
  surface->isProxy_ = false;  // Full 1:1 native resolution via Out-of-Core TiledImagePyramid!
  surface->format_ = std::move(format);
  surface->fileSizeBytes_ = surface->tiledPyramid_->fileSizeBytes();

  surface->mipLevels_.push_back(overview);
  QImage current = overview;
  while (std::max(current.width(), current.height()) > kMinMipEdge * 2) {
    current = halveImageBox2x2(current);
    surface->mipLevels_.push_back(current);
  }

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

std::shared_ptr<const ImageSurface> ImageSurface::fromMaskedTiledSurface(
    std::shared_ptr<const ImageSurface> source,
    std::shared_ptr<const SelectionMask> mask,
    const QPoint& surfaceOffset,
    bool invertMask,
    bool* outAnyAffected) {
  if (outAnyAffected) {
    *outAnyAffected = false;
  }
  if (!source || !source->isValid() || !source->isTiled() || !source->tiledPyramid() ||
      !mask || mask->isEmpty()) {
    return nullptr;
  }

  auto srcPyramid = source->tiledPyramid();
  const int w = source->displayWidth();
  const int h = source->displayHeight();
  const int ovLevel = srcPyramid->overviewLevel();
  const int step = 1 << std::min(ovLevel, 16);

  const QImage& srcOverview = source->overviewImage();
  if (srcOverview.isNull() || w <= 0 || h <= 0) {
    return nullptr;
  }
  const int ovW = srcOverview.width();
  const int ovH = srcOverview.height();

  const QRect maskBounds = mask->bounds();
  const QPoint maskOrigin = mask->origin();
  const QImage maskImg = mask->alphaImage();
  const int maskW = maskImg.width();
  const int maskH = maskImg.height();
  if (maskImg.isNull() || maskW <= 0 || maskH <= 0) {
    return nullptr;
  }

  auto scalePremulPixel = [](QRgb px, int factor) noexcept -> QRgb {
    if (factor <= 0) {
      return 0;
    }
    if (factor >= 255) {
      return px;
    }
    return qRgba(
        (qRed(px) * factor + 127) / 255,
        (qGreen(px) * factor + 127) / 255,
        (qBlue(px) * factor + 127) / 255,
        (qAlpha(px) * factor + 127) / 255);
  };

  QImage newOverview(ovW, ovH, QImage::Format_ARGB32_Premultiplied);
  (void)newOverview.scanLine(0);

  std::atomic<bool> anyAffected{false};
  std::atomic<bool> sawSubPixelOverlap{false};

  const int origX = maskOrigin.x();
  const int origY = maskOrigin.y();
  const int offX = surfaceOffset.x();
  const int offY = surfaceOffset.y();

  parallelForRange(0, ovH, 16, [&](int yBegin, int yEnd, int /*threadId*/) {
    bool localAffected = false;
    bool localSubOverlap = false;
    for (int oy = yBegin; oy < yEnd; ++oy) {
      const auto* srcRow = reinterpret_cast<const QRgb*>(srcOverview.constScanLine(oy));
      auto* dstRow = reinterpret_cast<QRgb*>(newOverview.scanLine(oy));

      const int ly0 = oy * step;
      const int ly1 = std::min(h, ly0 + step);
      const int cy0 = ly0 + offY;
      const int cy1 = ly1 + offY;

      if (cy1 <= maskBounds.top() || cy0 > maskBounds.bottom()) {
        if (invertMask) {
          std::memcpy(dstRow, srcRow, static_cast<std::size_t>(ovW) * sizeof(QRgb));
        } else {
          std::memset(dstRow, 0, static_cast<std::size_t>(ovW) * sizeof(QRgb));
        }
        continue;
      }

      const int myStart = std::max(cy0, origY) - origY;
      const int myEnd = std::min(cy1, origY + maskH) - origY;
      const int cellH = std::max(1, ly1 - ly0);

      for (int ox = 0; ox < ovW; ++ox) {
        const QRgb px = srcRow[ox];
        const int lx0 = ox * step;
        const int lx1 = std::min(w, lx0 + step);
        const int cx0 = lx0 + offX;
        const int cx1 = lx1 + offX;

        if (cx1 <= maskBounds.left() || cx0 > maskBounds.right() || myStart >= myEnd) {
          dstRow[ox] = invertMask ? px : 0;
          continue;
        }

        const int mxStart = std::max(cx0, origX) - origX;
        const int mxEnd = std::min(cx1, origX + maskW) - origX;
        std::uint64_t sum = 0;
        if (mxStart < mxEnd) {
          for (int my = myStart; my < myEnd; ++my) {
            const std::uint8_t* mRow = maskImg.constScanLine(my);
            for (int mx = mxStart; mx < mxEnd; ++mx) {
              sum += mRow[mx];
            }
          }
        }

        const int cellArea = std::max(1, (lx1 - lx0) * cellH);
        const int avgM = static_cast<int>((sum + static_cast<std::uint64_t>(cellArea / 2)) / cellArea);
        if (sum > 0 && qAlpha(px) > 0) {
          localSubOverlap = true;
        }

        const int factor = invertMask ? (255 - avgM) : avgM;
        const QRgb outPx = scalePremulPixel(px, factor);
        dstRow[ox] = outPx;
        if (!invertMask) {
          if (qAlpha(outPx) > 0) {
            localAffected = true;
          }
        } else {
          if (outPx != px) {
            localAffected = true;
          }
        }
      }
    }
    if (localAffected) {
      anyAffected.store(true, std::memory_order_relaxed);
    }
    if (localSubOverlap) {
      sawSubPixelOverlap.store(true, std::memory_order_relaxed);
    }
  });

  bool affected = anyAffected.load(std::memory_order_relaxed);
  if (!affected && sawSubPixelOverlap.load(std::memory_order_relaxed)) {
    const QRect layerRect(offX, offY, w, h);
    const QRect clipped = maskBounds.intersected(layerRect);
    if (!clipped.isEmpty()) {
      const QRect localClipped = clipped.translated(-offX, -offY);
      const int tx0 = localClipped.left() / kPyramidTileSize;
      const int tx1 = (localClipped.left() + localClipped.width() - 1) / kPyramidTileSize;
      const int ty0 = localClipped.top() / kPyramidTileSize;
      const int ty1 = (localClipped.top() + localClipped.height() - 1) / kPyramidTileSize;

      for (int ty = ty0; ty <= ty1 && !affected; ++ty) {
        for (int tx = tx0; tx <= tx1 && !affected; ++tx) {
          const QRect tileRect = srcPyramid->tileRectInLevel(0, tx, ty);
          const QRect overlap = localClipped.intersected(tileRect);
          if (overlap.isEmpty()) {
            continue;
          }
          const QImage srcTile = source->getTileSync(TileKey{0, tx, ty});
          if (srcTile.isNull()) {
            continue;
          }
          for (int row = overlap.top() - tileRect.top();
               row < overlap.top() - tileRect.top() + overlap.height() && !affected;
               ++row) {
            const int cy = tileRect.top() + row + offY;
            const int my = cy - origY;
            if (my < 0 || my >= maskH) {
              continue;
            }
            const auto* srcRow = reinterpret_cast<const QRgb*>(srcTile.constScanLine(row));
            const std::uint8_t* mRow = maskImg.constScanLine(my);
            const int colStart = overlap.left() - tileRect.left();
            const int colEnd = colStart + overlap.width();
            for (int col = colStart; col < colEnd; ++col) {
              const int mx = tileRect.left() + col + offX - origX;
              if (mx < 0 || mx >= maskW) {
                continue;
              }
              const int rawM = mRow[mx];
              if (rawM == 0) {
                continue;
              }
              const QRgb px = srcRow[col];
              const QRgb outPx = scalePremulPixel(px, invertMask ? (255 - rawM) : rawM);
              if ((!invertMask && qAlpha(outPx) > 0) || (invertMask && outPx != px)) {
                affected = true;
                break;
              }
            }
          }
        }
      }
    }
  }

  if (outAnyAffected) {
    *outAnyAffected = affected;
  }
  if (!affected) {
    return nullptr;
  }

  auto level0Producer = [source,
                         mask,
                         maskBounds,
                         maskImg,
                         maskW,
                         maskH,
                         origX,
                         origY,
                         offX,
                         offY,
                         invertMask,
                         scalePremulPixel](int tx, int ty) -> QImage {
    auto parentPyramid = source->tiledPyramid();
    if (!parentPyramid) {
      return {};
    }
    const QRect tileRect = parentPyramid->tileRectInLevel(0, tx, ty);
    if (tileRect.isEmpty()) {
      return {};
    }
    const QRect tileCanvasRect = tileRect.translated(offX, offY);
    if (!tileCanvasRect.intersects(maskBounds)) {
      if (invertMask) {
        return source->getTileSync(TileKey{0, tx, ty});
      }
      QImage emptyTile(tileRect.size(), QImage::Format_ARGB32_Premultiplied);
      emptyTile.fill(Qt::transparent);
      return emptyTile;
    }

    QImage srcTile = source->getTileSync(TileKey{0, tx, ty});
    if (srcTile.isNull()) {
      return {};
    }
    if (srcTile.format() != QImage::Format_ARGB32_Premultiplied) {
      srcTile = srcTile.convertToFormat(QImage::Format_ARGB32_Premultiplied);
    }

    const int tw = srcTile.width();
    const int th = srcTile.height();
    QImage out(tw, th, QImage::Format_ARGB32_Premultiplied);

    const int baseCanvasX = tileRect.left() + offX;
    const int baseCanvasY = tileRect.top() + offY;

    for (int row = 0; row < th; ++row) {
      const auto* srcRow = reinterpret_cast<const QRgb*>(srcTile.constScanLine(row));
      auto* dstRow = reinterpret_cast<QRgb*>(out.scanLine(row));
      const int my = (baseCanvasY + row) - origY;
      if (my < 0 || my >= maskH) {
        if (invertMask) {
          std::memcpy(dstRow, srcRow, static_cast<std::size_t>(tw) * sizeof(QRgb));
        } else {
          std::memset(dstRow, 0, static_cast<std::size_t>(tw) * sizeof(QRgb));
        }
        continue;
      }

      const std::uint8_t* mRow = maskImg.constScanLine(my);
      for (int col = 0; col < tw; ++col) {
        const int mx = (baseCanvasX + col) - origX;
        const int rawM = (mx >= 0 && mx < maskW) ? static_cast<int>(mRow[mx]) : 0;
        const int factor = invertMask ? (255 - rawM) : rawM;
        dstRow[col] = scalePremulPixel(srcRow[col], factor);
      }
    }
    return out;
  };

  auto derivedPyramid = TiledImagePyramid::createDerived(
      w,
      h,
      ovLevel,
      std::move(newOverview),
      std::move(level0Producer),
      srcPyramid->filePath(),
      0);
  if (!derivedPyramid) {
    return nullptr;
  }
  return ImageSurface::fromTiledPyramid(std::move(derivedPyramid), source->format());
}

std::shared_ptr<const ImageSurface> ImageSurface::fromColorAdjustedSurface(
    std::shared_ptr<const ImageSurface> source,
    const ColorAdjustmentStack& stack) {
  if (!source || !source->isValid() || !stack.hasActiveEffect()) {
    return source;
  }

  if (source->isTiled()) {
    auto srcPyramid = source->tiledPyramid();
    if (!srcPyramid) {
      return source;
    }
    QImage newOverview = source->overviewImage().copy();
    applyColorAdjustmentStackToPremulImage(newOverview, stack);

    auto level0Producer = [source, stack](int tx, int ty) -> QImage {
      QImage tile = source->getTileSync(TileKey{0, tx, ty});
      if (tile.isNull()) {
        return {};
      }
      QImage out = tile.copy();
      applyColorAdjustmentStackToPremulImage(out, stack);
      return out;
    };

    auto derivedPyramid = TiledImagePyramid::createDerived(
        srcPyramid->width(),
        srcPyramid->height(),
        srcPyramid->overviewLevel(),
        std::move(newOverview),
        std::move(level0Producer),
        srcPyramid->filePath(),
        source->fileSizeBytes());
    if (!derivedPyramid) {
      return source;
    }
    return ImageSurface::fromTiledPyramid(std::move(derivedPyramid), source->format());
  }

  QImage img = source->fullImage().copy();
  applyColorAdjustmentStackToPremulImage(img, stack);
  return fromDecodedImage(
      std::move(img),
      source->originalWidth(),
      source->originalHeight(),
      source->isProxy(),
      source->format(),
      source->fileSizeBytes());
}

QImage ImageSurface::getTileCached(const TileKey& key) const {
  if (dirtyTiles_) {
    auto it = dirtyTiles_->find(key);
    if (it != dirtyTiles_->end()) {
      return it->second;
    }
  }
  return tiledPyramid_ ? tiledPyramid_->tryGetCachedTile(key) : QImage{};
}

QImage ImageSurface::getTileSync(const TileKey& key) const {
  if (dirtyTiles_) {
    auto it = dirtyTiles_->find(key);
    if (it != dirtyTiles_->end()) {
      return it->second;
    }
  }
  return tiledPyramid_ ? tiledPyramid_->getTileSync(key) : QImage{};
}

QImage ImageSurface::readRegion(const QRect& regionL0) const {
  if (!isValid() || regionL0.isEmpty()) {
    return {};
  }
  if (tiledPyramid_) {
    return tiledPyramid_->readRegionSync(regionL0, dirtyTiles_.get());
  }
  const QImage& full = mipLevels_.front();
  const QRect clipped = regionL0.intersected(full.rect());
  if (clipped.isEmpty()) {
    return {};
  }
  return full.copy(clipped);
}

std::shared_ptr<const ImageSurface> ImageSurface::withPatchedRegion(
    const QRect& dirtyRect,
    const QImage& patchedRegion) const {
  if (!isValid() || dirtyRect.isEmpty() || patchedRegion.isNull()) {
    return nullptr;
  }

  const QImage patch = (patchedRegion.format() == QImage::Format_ARGB32_Premultiplied)
                           ? patchedRegion
                           : patchedRegion.convertToFormat(QImage::Format_ARGB32_Premultiplied);

  // Out-of-Core Tiled path: Copy-on-Write sparse 512x512 dirty tiles + overview patch (~1-4 MB per stroke!)
  if (tiledPyramid_) {
    const QRect clipped = dirtyRect.intersected(QRect(0, 0, displayWidth(), displayHeight()));
    if (clipped.isEmpty()) {
      return nullptr;
    }

    auto next = std::make_shared<ImageSurface>(*this);
    auto nextDirty = dirtyTiles_ ? std::make_shared<DirtyTileMap>(*dirtyTiles_)
                                 : std::make_shared<DirtyTileMap>();
    // Globally monotonic revision prevents GPU tile-cache key collisions after Undo -> new branch edit!
    next->dirtyTileRevision_ = gNextDirtyTileRevision.fetch_add(1, std::memory_order_relaxed);

    const int tx0 = clipped.left() / kPyramidTileSize;
    const int tx1 = (clipped.left() + clipped.width() - 1) / kPyramidTileSize;
    const int ty0 = clipped.top() / kPyramidTileSize;
    const int ty1 = (clipped.top() + clipped.height() - 1) / kPyramidTileSize;

    for (int ty = ty0; ty <= ty1; ++ty) {
      for (int tx = tx0; tx <= tx1; ++tx) {
        const TileKey key{0, tx, ty};
        QImage tile = getTileSync(key);
        if (tile.isNull()) {
          const QRect tr = tiledPyramid_->tileRectInLevel(0, tx, ty);
          tile = QImage(tr.size(), QImage::Format_ARGB32_Premultiplied);
          tile.fill(Qt::transparent);
        } else {
          tile.detach();
        }
        const QRect tileRect(tx * kPyramidTileSize, ty * kPyramidTileSize, tile.width(), tile.height());
        const QRect overlap = clipped.intersected(tileRect);
        if (overlap.isEmpty()) {
          continue;
        }
        const int srcX = overlap.left() - dirtyRect.left();
        const int srcY = overlap.top() - dirtyRect.top();
        const int dstX = overlap.left() - tileRect.left();
        const int dstY = overlap.top() - tileRect.top();
        const int copyW = std::min(overlap.width(), patch.width() - srcX);
        const int copyH = std::min(overlap.height(), patch.height() - srcY);
        for (int r = 0; r < copyH; ++r) {
          std::memcpy(
              tile.scanLine(dstY + r) + dstX * 4,
              patch.constScanLine(srcY + r) + srcX * 4,
              static_cast<std::size_t>(copyW) * 4);
        }
        (*nextDirty)[key] = std::move(tile);
      }
    }

    // Regenerate affected intermediate pyramid levels (1 .. overviewLevel - 1) from updated children
    QRect curRect = clipped;
    for (int lvl = 1; lvl < tiledPyramid_->overviewLevel(); ++lvl) {
      const int x0 = curRect.left() / 2;
      const int y0 = curRect.top() / 2;
      const int x1 = (curRect.left() + curRect.width() + 1) / 2;
      const int y1 = (curRect.top() + curRect.height() + 1) / 2;
      curRect = QRect(x0, y0, std::max(1, x1 - x0), std::max(1, y1 - y0));

      const int ltx0 = curRect.left() / kPyramidTileSize;
      const int ltx1 = (curRect.left() + curRect.width() - 1) / kPyramidTileSize;
      const int lty0 = curRect.top() / kPyramidTileSize;
      const int lty1 = (curRect.top() + curRect.height() - 1) / kPyramidTileSize;
      for (int ty = lty0; ty <= lty1; ++ty) {
        for (int tx = ltx0; tx <= ltx1; ++tx) {
          const QRect lr = tiledPyramid_->tileRectInLevel(lvl, tx, ty);
          const int childW =
              std::min(tiledPyramid_->levelWidth(lvl - 1) - tx * 2 * kPyramidTileSize, lr.width() * 2);
          const int childH =
              std::min(tiledPyramid_->levelHeight(lvl - 1) - ty * 2 * kPyramidTileSize, lr.height() * 2);
          if (childW <= 0 || childH <= 0) {
            continue;
          }
          QImage assembled(childW, childH, QImage::Format_ARGB32_Premultiplied);
          assembled.fill(Qt::transparent);
          for (int dy = 0; dy < 2; ++dy) {
            for (int dx = 0; dx < 2; ++dx) {
              const TileKey cKey{lvl - 1, tx * 2 + dx, ty * 2 + dy};
              if (cKey.tx >= tiledPyramid_->tileCols(lvl - 1) ||
                  cKey.ty >= tiledPyramid_->tileRows(lvl - 1)) {
                continue;
              }
              QImage child;
              if (auto it = nextDirty->find(cKey); it != nextDirty->end()) {
                child = it->second;
              } else {
                child = tiledPyramid_->getTileSync(cKey);
              }
              if (child.isNull()) {
                continue;
              }
              const int ox = dx * kPyramidTileSize;
              const int oy = dy * kPyramidTileSize;
              const int cw = std::min(child.width(), childW - ox);
              const int ch = std::min(child.height(), childH - oy);
              for (int r = 0; r < ch; ++r) {
                std::memcpy(
                    assembled.scanLine(oy + r) + ox * 4,
                    child.constScanLine(r),
                    static_cast<std::size_t>(cw) * 4);
              }
            }
          }
          QImage halved = halveImageBox2x2(assembled);
          if (halved.width() != lr.width() || halved.height() != lr.height()) {
            halved = halved.copy(0, 0, lr.width(), lr.height());
          }
          (*nextDirty)[TileKey{lvl, tx, ty}] = std::move(halved);
        }
      }
    }

    next->dirtyTiles_ = std::move(nextDirty);

    // Also patch the resident overview image & its mipmap chain so zoomed-out view updates immediately
    QImage& ov = next->mipLevels_.front();
    ov.detach();
    const double sx = static_cast<double>(ov.width()) / std::max(1, displayWidth());
    const double sy = static_cast<double>(ov.height()) / std::max(1, displayHeight());
    const QRectF ovDst(
        clipped.left() * sx, clipped.top() * sy, clipped.width() * sx, clipped.height() * sy);
    const QRectF patchSrc(
        clipped.left() - dirtyRect.left(),
        clipped.top() - dirtyRect.top(),
        clipped.width(),
        clipped.height());
    {
      QPainter p(&ov);
      p.setCompositionMode(QPainter::CompositionMode_Source);
      p.setRenderHint(QPainter::SmoothPixmapTransform, true);
      p.drawImage(ovDst, patch, patchSrc);
    }
    QRect ovDirty = ovDst.toAlignedRect().intersected(ov.rect());
    for (std::size_t level = 1; level < next->mipLevels_.size(); ++level) {
      next->mipLevels_[level].detach();
      ovDirty = halveImageBox2x2DirtyRegion(
          next->mipLevels_[level - 1], ovDirty, next->mipLevels_[level]);
    }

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

  const QRect clipped = dirtyRect.intersected(mipLevels_.front().rect());
  if (clipped.isEmpty()) {
    return nullptr;
  }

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
