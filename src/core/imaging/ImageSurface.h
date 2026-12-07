#pragma once

#include <QImage>
#include <QSize>
#include <QString>

#include <cstdint>
#include <memory>
#include <vector>

namespace xuandu {

// Native C++ display pixel budget before falling back to stream-scaled display proxy.
// 64 MP RGBA (~256 MB) handles large lossless calligraphy/painting scans natively,
// while preventing OOM on extreme multi-gigapixel scans prior to out-of-core tiling.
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

// Immutable decoded image surface with precomputed mipmap pyramid & thumbnail.
// Shared via std::shared_ptr for O(1) zero-copy layer duplication & history snapshots.
class ImageSurface {
 public:
  ImageSurface() = default;

  static std::shared_ptr<const ImageSurface> fromDecodedImage(
      QImage baseImage,
      int originalWidth,
      int originalHeight,
      bool isProxy,
      QString format,
      std::int64_t fileSizeBytes);

  // Fast incremental update: applies `patchedRegion` into `dirtyRect` and updates ONLY the
  // affected sub-rectangle of every mipmap level (O(dirtyArea) instead of rebuilding whole pyramid).
  std::shared_ptr<const ImageSurface> withPatchedRegion(
      const QRect& dirtyRect,
      const QImage& patchedRegion) const;

  bool isValid() const { return !mipLevels_.empty() && !mipLevels_.front().isNull(); }
  int originalWidth() const { return originalWidth_; }
  int originalHeight() const { return originalHeight_; }
  int displayWidth() const { return isValid() ? mipLevels_.front().width() : 0; }
  int displayHeight() const { return isValid() ? mipLevels_.front().height() : 0; }
  bool isProxy() const { return isProxy_; }
  const QString& format() const { return format_; }
  std::int64_t fileSizeBytes() const { return fileSizeBytes_; }

  const QImage& fullImage() const { return mipLevels_.front(); }
  const QImage& thumbnail() const { return thumbnail_; }
  std::size_t mipLevelCount() const { return mipLevels_.size(); }
  const QImage& mipLevel(std::size_t index) const { return mipLevels_[index]; }

  // Selects the sharpest mipmap level providing >= 1.5x oversampling for crisp Lanczos-2 rendering.
  std::size_t selectMipLevelIndex(double targetPhysicalWidth, double targetPhysicalHeight) const;
  const QImage& selectMipLevel(double targetPhysicalWidth, double targetPhysicalHeight) const;

 private:
  std::vector<QImage> mipLevels_;
  QImage thumbnail_;
  int originalWidth_ = 0;
  int originalHeight_ = 0;
  bool isProxy_ = false;
  QString format_;
  std::int64_t fileSizeBytes_ = 0;
};

}  // namespace xuandu
