#pragma once

#include <QImage>
#include <QPoint>
#include <QRect>
#include <QSize>
#include <QString>

#include <cstdint>
#include <memory>
#include <vector>

#include "core/imaging/TiledImagePyramid.h"

namespace xuandu {

class SelectionMask;
struct ColorAdjustmentStack;

// Native in-memory display pixel budget before switching to Out-of-Core TiledImagePyramid
// (for TIFF/BigTIFF) or stream-scaled proxy (for non-TIFF formats).
inline constexpr std::int64_t kMaxNativeDisplayPixels = 64'000'000;
inline constexpr int kMaxNativeDisplayEdge = 32'768;
inline constexpr int kLayerThumbnailMaxEdge = 240;

struct DisplayDimensions {
  int width = 0;
  int height = 0;
  bool isProxy = false;
};

DisplayDimensions computeDisplayDimensions(int originalWidth, int originalHeight);
QString formatByteSize(std::int64_t bytes);

// Immutable image surface supporting BOTH:
//  1) In-memory Mipmap Pyramid (images <= 64 MP)
//  2) Out-of-Core BigTIFF TiledImagePyramid + Copy-on-Write dirty tiles (10 GB - 100 GB+ TIFFs)
// Shared via std::shared_ptr for O(1) zero-copy layer duplication & Undo/Redo history snapshots.
class ImageSurface {
 public:
  ImageSurface();
  ImageSurface(const ImageSurface& other);
  ImageSurface& operator=(const ImageSurface& other);

  static std::shared_ptr<const ImageSurface> fromDecodedImage(
      QImage baseImage,
      int originalWidth,
      int originalHeight,
      bool isProxy,
      QString format,
      std::int64_t fileSizeBytes);

  static std::shared_ptr<const ImageSurface> fromTiledPyramid(
      std::shared_ptr<TiledImagePyramid> pyramid,
      QString format = QStringLiteral("tif"));

  // Creates an out-of-core derived tiled ImageSurface by applying `mask` (in canvas coordinates)
  // to a tiled `source` located at `surfaceOffset` in canvas space.
  // - invertMask == false: extracts selected pixels (Layer via Copy / Cut extracted layer)
  // - invertMask == true:  erases selected pixels (Layer via Cut source / Clear Selected Pixels)
  static std::shared_ptr<const ImageSurface> fromMaskedTiledSurface(
      std::shared_ptr<const ImageSurface> source,
      std::shared_ptr<const SelectionMask> mask,
      const QPoint& surfaceOffset,
      bool invertMask,
      bool* outAnyAffected = nullptr);

  // Bakes a non-destructive ColorAdjustmentStack into a new immutable ImageSurface
  // (works on BOTH in-memory images and out-of-core giant tiled BigTIFF pyramids).
  static std::shared_ptr<const ImageSurface> fromColorAdjustedSurface(
      std::shared_ptr<const ImageSurface> source,
      const ColorAdjustmentStack& stack);

  // Fast incremental update: applies `patchedRegion` into `dirtyRect` and updates ONLY the
  // affected sub-rectangle of every mipmap level (or sparse COW 512x512 tiles when tiled!).
  std::shared_ptr<const ImageSurface> withPatchedRegion(
      const QRect& dirtyRect,
      const QImage& patchedRegion) const;

  std::uint64_t surfaceId() const { return surfaceId_; }
  bool isValid() const {
    return (tiledPyramid_ != nullptr && !mipLevels_.empty() && !mipLevels_.front().isNull()) ||
           (!mipLevels_.empty() && !mipLevels_.front().isNull());
  }
  bool isTiled() const { return tiledPyramid_ != nullptr; }
  std::shared_ptr<TiledImagePyramid> tiledPyramid() const { return tiledPyramid_; }
  const DirtyTileMap* dirtyTiles() const { return dirtyTiles_ ? dirtyTiles_.get() : nullptr; }
  std::uint64_t dirtyTileRevision() const { return dirtyTileRevision_; }

  int originalWidth() const { return originalWidth_; }
  int originalHeight() const { return originalHeight_; }
  int displayWidth() const {
    if (tiledPyramid_) {
      return tiledPyramid_->width();
    }
    return isValid() ? mipLevels_.front().width() : 0;
  }
  int displayHeight() const {
    if (tiledPyramid_) {
      return tiledPyramid_->height();
    }
    return isValid() ? mipLevels_.front().height() : 0;
  }
  bool isProxy() const { return isProxy_; }
  const QString& format() const { return format_; }
  std::int64_t fileSizeBytes() const { return fileSizeBytes_; }

  // Returns full L0 image for in-memory surfaces, or resident overview image for tiled surfaces.
  const QImage& fullImage() const { return mipLevels_.front(); }
  const QImage& overviewImage() const { return mipLevels_.front(); }
  const QImage& thumbnail() const { return thumbnail_; }
  std::size_t mipLevelCount() const { return mipLevels_.size(); }
  const QImage& mipLevel(std::size_t index) const { return mipLevels_[index]; }

  // Tiled-safe non-blocking & blocking tile accessors (checks COW dirty tiles first).
  QImage getTileCached(const TileKey& key) const;
  QImage getTileSync(const TileKey& key) const;

  // Reads an arbitrary Level-0 region at 1:1 native resolution (works for both in-memory & tiled!).
  QImage readRegion(const QRect& regionL0) const;

  // Selects the sharpest resident mipmap level providing >= 1.5x oversampling.
  std::size_t selectMipLevelIndex(double targetPhysicalWidth, double targetPhysicalHeight) const;
  const QImage& selectMipLevel(double targetPhysicalWidth, double targetPhysicalHeight) const;

 private:
  std::uint64_t surfaceId_ = 0;
  std::shared_ptr<TiledImagePyramid> tiledPyramid_;
  std::shared_ptr<const DirtyTileMap> dirtyTiles_;
  std::uint64_t dirtyTileRevision_ = 0;

  std::vector<QImage> mipLevels_;
  QImage thumbnail_;
  int originalWidth_ = 0;
  int originalHeight_ = 0;
  bool isProxy_ = false;
  QString format_;
  std::int64_t fileSizeBytes_ = 0;
};

}  // namespace xuandu
