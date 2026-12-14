#pragma once

#include <QByteArray>
#include <QImage>
#include <QMutex>
#include <QRect>
#include <QSize>
#include <QString>

#include <atomic>
#include <cstdint>
#include <functional>
#include <list>
#include <memory>
#include <unordered_map>
#include <vector>

#include "core/imaging/ColorManagement.h"
#include "core/io/YunhuaTileStore.h"

namespace xuandu {

inline constexpr int kPyramidTileSize = 512;
inline constexpr std::int64_t kOverviewMaxPixels = 16'000'000;  // ~64 MB overview cap
inline constexpr std::size_t kTileRamCacheMaxTiles = 512;      // ~512 MB RAM LRU tile cache

struct TileKey {
  int level = 0;
  int tx = 0;
  int ty = 0;

  bool operator==(const TileKey& other) const noexcept {
    return level == other.level && tx == other.tx && ty == other.ty;
  }
};

struct TileKeyHash {
  std::size_t operator()(const TileKey& k) const noexcept {
    const std::uint64_t a = static_cast<std::uint64_t>(static_cast<std::uint32_t>(k.level));
    const std::uint64_t b = static_cast<std::uint64_t>(static_cast<std::uint32_t>(k.tx));
    const std::uint64_t c = static_cast<std::uint64_t>(static_cast<std::uint32_t>(k.ty));
    return static_cast<std::size_t>((a * 0x9e3779b97f4a7c15ULL) ^ (b * 0xbf58476d1ce4e5b9ULL) ^
                                    (c * 0x94d049bb133111ebULL));
  }
};

using DirtyTileMap = std::unordered_map<TileKey, QImage, TileKeyHash>;

struct TiledOpenProgress {
  QString stage;
  double fraction = 0.0;
};

using TiledProgressCallback = std::function<void(const TiledOpenProgress&)>;

// Out-of-Core BigTIFF Tiled Pyramid Engine (Photoshop-style multi-gigabyte image backend).
// Streams arbitrarily large (10 GB - 100 GB+) tiled or striped TIFF/BigTIFF files directly from
// disk with full LittleCMS 2 ICC color management, bounded RAM LRU tile caching, and async
// viewport-driven 1:1 tile decoding.
class TiledImagePyramid : public std::enable_shared_from_this<TiledImagePyramid> {
 public:
  ~TiledImagePyramid();

  TiledImagePyramid(const TiledImagePyramid&) = delete;
  TiledImagePyramid& operator=(const TiledImagePyramid&) = delete;

  // Inspects a TIFF/BigTIFF file header without decoding pixel data.
  static bool probeTiffDimensions(
      const QString& filePath,
      int& outWidth,
      int& outHeight,
      QByteArray* outIccProfile = nullptr);

  using Level0TileProducer = std::function<QImage(int tx, int ty)>;

  // Opens a TIFF/BigTIFF file as an out-of-core pyramid and builds its resident overview image.
  static std::shared_ptr<TiledImagePyramid> openTiff(
      const QString& filePath,
      const TiledProgressCallback& onProgress = {},
      QString* outError = nullptr);

  // Creates a derived out-of-core pyramid backed by a thread-safe custom Level-0 tile producer
  // and a precomputed resident overview image (e.g., masked/cut layers on ultra-large TIFFs).
  static std::shared_ptr<TiledImagePyramid> createDerived(
      int width,
      int height,
      int overviewLevel,
      QImage overviewImage,
      Level0TileProducer level0Producer,
      QString sourceLabel = {},
      std::int64_t fileSizeBytes = 0);

  // Opens an out-of-core pyramid directly backed by a .yunhua v2 random-access tile store
  // (zero temporary extraction, zero full-image overview scan, instant open).
  static std::shared_ptr<TiledImagePyramid> openYunhuaTiles(
      std::shared_ptr<const YunhuaTileStoreReader> storeReader,
      std::unordered_map<std::uint64_t, YunhuaChunkRef> tileMap,
      int width,
      int height,
      int overviewLevel,
      QImage overviewImage,
      QString sourceLabel = {},
      std::int64_t fileSizeBytes = 0);

  std::uint64_t pyramidId() const { return pyramidId_; }
  int width() const { return width_; }
  int height() const { return height_; }
  int overviewLevel() const { return overviewLevel_; }
  int levelWidth(int level) const;
  int levelHeight(int level) const;
  int tileCols(int level) const;
  int tileRows(int level) const;
  QRect tileRectInLevel(int level, int tx, int ty) const;
  QRect tileRectInLevel0(int level, int tx, int ty) const;

  const QImage& overviewImage() const { return overviewImage_; }
  const QString& filePath() const { return filePath_; }
  const QString& iccProfileDescription() const { return iccDescription_; }
  std::int64_t fileSizeBytes() const { return fileSizeBytes_; }

  // Fast non-blocking lookup in RAM LRU cache (returns null QImage if not yet decoded).
  QImage tryGetCachedTile(const TileKey& key) const;

  // Synchronous tile decode (hits RAM cache or decodes from disk via libtiff + lcms2).
  QImage getTileSync(const TileKey& key);

  // Reads an arbitrary Level-0 region directly from cached/disk tiles (for tools & tests).
  QImage readRegionSync(const QRect& regionL0, const DirtyTileMap* dirtyOverrides = nullptr);

  // Asynchronous viewport tile request: invokes `onTileReady` on worker thread once decoded.
  // Requests with outdated `generation` are dropped before disk I/O for 60 FPS pan/zoom.
  void requestTileAsync(
      const TileKey& key,
      std::uint64_t generation,
      std::function<void(const TileKey&)> onTileReady);

  void setActiveRequestGeneration(std::uint64_t generation) {
    activeGeneration_.store(generation, std::memory_order_release);
  }
  std::uint64_t activeRequestGeneration() const {
    return activeGeneration_.load(std::memory_order_acquire);
  }
  bool isDerived() const { return static_cast<bool>(customLevel0Producer_); }
  void attachLifetimeGuard(std::shared_ptr<void> guard) { lifetimeGuard_ = std::move(guard); }

 private:
  TiledImagePyramid() = default;

  struct StripCacheEntry {
    int stripIndex = -1;
    QImage stripImage;  // Already ICC-converted ARGB32_Premultiplied strip band
  };

  struct PendingTileRequest {
    std::uint64_t generation = 0;
    std::function<void(const TileKey&)> onReady;
  };

  QImage decodeLevel0TileFromDisk(int tx, int ty);
  QImage decodeStripLocked(void* tiffPtr, int stripIndex);
  QImage decodeNativeTiffTileLocked(void* tiffPtr, int tiffTileX, int tiffTileY);
  QImage decodeRawBandToPremulArgb32(
      const std::uint8_t* rawBuf,
      int bandW,
      int bandH,
      int rowStrideBytes) const;

  void insertIntoCache(const TileKey& key, const QImage& tile);

  std::uint64_t pyramidId_ = 0;
  QString filePath_;
  QString iccDescription_;
  QByteArray iccProfile_;
  std::int64_t fileSizeBytes_ = 0;

  int width_ = 0;
  int height_ = 0;
  int overviewLevel_ = 0;
  std::uint16_t bitsPerSample_ = 8;
  std::uint16_t samplesPerPixel_ = 3;
  std::uint16_t photometric_ = 2;  // PHOTOMETRIC_RGB
  std::uint16_t planarConfig_ = 1; // PLANARCONFIG_CONTIG
  std::uint16_t compression_ = 1;
  bool hasAlpha_ = false;
  bool alphaPremultiplied_ = false;
  bool useRgbaFallback_ = false;
  bool isTiledTiff_ = false;
  int tiffTileW_ = 0;
  int tiffTileH_ = 0;
  int rowsPerStrip_ = 1;

  std::shared_ptr<const ColorTransform> colorTransform_;
  QImage overviewImage_;
  Level0TileProducer customLevel0Producer_;

  // Thread-safe libtiff handle + small decoded strip/tile band cache (reduces disk I/O 8x on strips)
  mutable QMutex ioMutex_;
  void* tiffHandle_ = nullptr;  // TIFF*
  std::list<StripCacheEntry> stripLru_;
  static constexpr std::size_t kMaxCachedStrips = 24;

  // Thread-safe decoded 512x512 pyramid tile LRU cache
  mutable QMutex cacheMutex_;
  std::list<std::pair<TileKey, QImage>> tileLru_;
  std::unordered_map<TileKey, std::list<std::pair<TileKey, QImage>>::iterator, TileKeyHash>
      tileIndex_;

  // Deduplication of in-flight async tile requests (tracks latest generation & callback so
  // rapid zoom generation bumps never drop an already-queued visible tile's repaint notification)
  mutable QMutex pendingMutex_;
  std::unordered_map<TileKey, PendingTileRequest, TileKeyHash> pendingTiles_;
  std::atomic<std::uint64_t> activeGeneration_{0};
  std::shared_ptr<void> lifetimeGuard_;
};

}  // namespace xuandu
