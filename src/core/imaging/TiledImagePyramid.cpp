#include "core/imaging/TiledImagePyramid.h"

#include <QFileInfo>
#include <QMutexLocker>
#include <QRunnable>
#include <QThreadPool>

#include <tiffio.h>

#include <algorithm>
#include <cmath>
#include <cstring>

#include "core/config/MemoryBudget.h"
#include "core/imaging/ViewportResampler.h"

namespace xuandu {

namespace {

std::atomic<std::uint64_t> gNextPyramidId{1};

// Silence libtiff stderr warnings (e.g., proprietary Adobe/Photoshop private tags) cleanly
void silentTiffWarningHandler(const char* /*module*/, const char* /*fmt*/, va_list /*ap*/) {}

void ensureTiffHandlersConfigured() {
  static bool sConfigured = false;
  if (!sConfigured) {
    TIFFSetWarningHandler(silentTiffWarningHandler);
    sConfigured = true;
  }
}

TIFF* openTiffUnicode(const QString& filePath) {
  ensureTiffHandlersConfigured();
#ifdef Q_OS_WIN
  const std::wstring widePath = filePath.toStdWString();
  return TIFFOpenW(widePath.c_str(), "r");
#else
  const QByteArray utf8 = filePath.toUtf8();
  return TIFFOpen(utf8.constData(), "r");
#endif
}

QByteArray extractTiffIccProfile(TIFF* tif) {
  if (!tif) {
    return {};
  }
  uint32_t iccLen = 0;
  void* iccData = nullptr;
  if (TIFFGetField(tif, TIFFTAG_ICCPROFILE, &iccLen, &iccData) && iccData && iccLen > 0 &&
      iccLen < 32u * 1024u * 1024u) {
    return QByteArray(reinterpret_cast<const char*>(iccData), static_cast<qsizetype>(iccLen));
  }
  return {};
}

inline void premultiplyBgraRow(std::uint32_t* row, int width) {
  for (int x = 0; x < width; ++x) {
    const std::uint32_t px = row[x];
    const std::uint32_t a = px >> 24;
    if (a == 255) {
      continue;
    }
    if (a == 0) {
      row[x] = 0;
      continue;
    }
    const std::uint32_t r = (((px >> 16) & 0xffu) * a + 127u) / 255u;
    const std::uint32_t g = (((px >> 8) & 0xffu) * a + 127u) / 255u;
    const std::uint32_t b = ((px & 0xffu) * a + 127u) / 255u;
    row[x] = (a << 24) | (r << 16) | (g << 8) | b;
  }
}

inline std::uint8_t u16ToU8(std::uint16_t v) {
  return static_cast<std::uint8_t>((static_cast<std::uint32_t>(v) * 255u + 32768u) / 65535u);
}

int computeOverviewLevel(int width, int height) {
  int level = 0;
  int w = std::max(1, width);
  int h = std::max(1, height);
  while (static_cast<std::int64_t>(w) * static_cast<std::int64_t>(h) > kOverviewMaxPixels ||
         std::max(w, h) > 8192) {
    w = std::max(1, (w + 1) / 2);
    h = std::max(1, (h + 1) / 2);
    ++level;
    if (level >= 10) {
      break;
    }
  }
  return level;
}

QThreadPool* tileWorkerPool() {
  static QThreadPool* sPool = []() {
    auto* pool = new QThreadPool();
    pool->setMaxThreadCount(std::clamp(QThread::idealThreadCount() / 2, 2, 4));
    return pool;
  }();
  return sPool;
}

}  // namespace

TiledImagePyramid::~TiledImagePyramid() {
  QMutexLocker lock(&ioMutex_);
  if (tiffHandle_) {
    TIFFClose(static_cast<TIFF*>(tiffHandle_));
    tiffHandle_ = nullptr;
  }
}

bool TiledImagePyramid::probeTiffDimensions(
    const QString& filePath,
    int& outWidth,
    int& outHeight,
    QByteArray* outIccProfile) {
  outWidth = 0;
  outHeight = 0;
  TIFF* tif = openTiffUnicode(filePath);
  if (!tif) {
    return false;
  }
  uint32_t w = 0;
  uint32_t h = 0;
  const bool ok =
      TIFFGetField(tif, TIFFTAG_IMAGEWIDTH, &w) && TIFFGetField(tif, TIFFTAG_IMAGELENGTH, &h) &&
      w > 0 && h > 0;
  if (ok) {
    outWidth = static_cast<int>(w);
    outHeight = static_cast<int>(h);
    if (outIccProfile) {
      *outIccProfile = extractTiffIccProfile(tif);
    }
  }
  TIFFClose(tif);
  return ok;
}

int TiledImagePyramid::levelWidth(int level) const {
  if (level <= 0) {
    return width_;
  }
  const int shift = std::min(level, 16);
  return std::max(1, (width_ + (1 << shift) - 1) >> shift);
}

int TiledImagePyramid::levelHeight(int level) const {
  if (level <= 0) {
    return height_;
  }
  const int shift = std::min(level, 16);
  return std::max(1, (height_ + (1 << shift) - 1) >> shift);
}

int TiledImagePyramid::tileCols(int level) const {
  return (levelWidth(level) + kPyramidTileSize - 1) / kPyramidTileSize;
}

int TiledImagePyramid::tileRows(int level) const {
  return (levelHeight(level) + kPyramidTileSize - 1) / kPyramidTileSize;
}

QRect TiledImagePyramid::tileRectInLevel(int level, int tx, int ty) const {
  const int lw = levelWidth(level);
  const int lh = levelHeight(level);
  const int x0 = tx * kPyramidTileSize;
  const int y0 = ty * kPyramidTileSize;
  if (x0 < 0 || y0 < 0 || x0 >= lw || y0 >= lh) {
    return {};
  }
  return QRect(x0, y0, std::min(kPyramidTileSize, lw - x0), std::min(kPyramidTileSize, lh - y0));
}

QRect TiledImagePyramid::tileRectInLevel0(int level, int tx, int ty) const {
  const QRect lr = tileRectInLevel(level, tx, ty);
  if (lr.isEmpty()) {
    return {};
  }
  const int scale = 1 << std::min(level, 16);
  const int x0 = lr.left() * scale;
  const int y0 = lr.top() * scale;
  const int x1 = std::min(width_, (lr.left() + lr.width()) * scale);
  const int y1 = std::min(height_, (lr.top() + lr.height()) * scale);
  return QRect(x0, y0, std::max(1, x1 - x0), std::max(1, y1 - y0));
}

std::shared_ptr<TiledImagePyramid> TiledImagePyramid::openTiff(
    const QString& filePath,
    const TiledProgressCallback& onProgress,
    QString* outError) {
  auto report = [&](const QString& stage, double frac) {
    if (onProgress) {
      onProgress({stage, frac});
    }
  };

  report(QStringLiteral("正在打开超大图 TIFF 索引"), 0.06);

  TIFF* tif = openTiffUnicode(filePath);
  if (!tif) {
    if (outError) {
      *outError = QStringLiteral("无法使用 libtiff 打开该 TIFF 文件。");
    }
    return nullptr;
  }

  uint32_t w = 0;
  uint32_t h = 0;
  if (!TIFFGetField(tif, TIFFTAG_IMAGEWIDTH, &w) || !TIFFGetField(tif, TIFFTAG_IMAGELENGTH, &h) ||
      w == 0 || h == 0) {
    TIFFClose(tif);
    if (outError) {
      *outError = QStringLiteral("TIFF 缺少有效的图像宽高头信息。");
    }
    return nullptr;
  }

  auto pyr = std::shared_ptr<TiledImagePyramid>(new TiledImagePyramid());
  pyr->pyramidId_ = gNextPyramidId.fetch_add(1, std::memory_order_relaxed);
  pyr->filePath_ = filePath;
  pyr->fileSizeBytes_ = QFileInfo(filePath).size();
  pyr->width_ = static_cast<int>(w);
  pyr->height_ = static_cast<int>(h);
  pyr->overviewLevel_ = computeOverviewLevel(pyr->width_, pyr->height_);
  pyr->tiffHandle_ = tif;

  TIFFGetFieldDefaulted(tif, TIFFTAG_BITSPERSAMPLE, &pyr->bitsPerSample_);
  TIFFGetFieldDefaulted(tif, TIFFTAG_SAMPLESPERPIXEL, &pyr->samplesPerPixel_);
  TIFFGetFieldDefaulted(tif, TIFFTAG_PHOTOMETRIC, &pyr->photometric_);
  TIFFGetFieldDefaulted(tif, TIFFTAG_PLANARCONFIG, &pyr->planarConfig_);
  TIFFGetFieldDefaulted(tif, TIFFTAG_COMPRESSION, &pyr->compression_);

  uint16_t extraCount = 0;
  uint16_t* extraTypes = nullptr;
  if (TIFFGetField(tif, TIFFTAG_EXTRASAMPLES, &extraCount, &extraTypes) && extraCount > 0 &&
      extraTypes != nullptr) {
    if (extraTypes[0] == EXTRASAMPLE_ASSOCALPHA) {
      pyr->hasAlpha_ = true;
      pyr->alphaPremultiplied_ = true;
    } else if (extraTypes[0] == EXTRASAMPLE_UNASSALPHA) {
      pyr->hasAlpha_ = true;
      pyr->alphaPremultiplied_ = false;
    }
  } else if (pyr->photometric_ == PHOTOMETRIC_RGB && pyr->samplesPerPixel_ == 4) {
    pyr->hasAlpha_ = true;
    pyr->alphaPremultiplied_ = false;
  }

  pyr->isTiledTiff_ = (TIFFIsTiled(tif) != 0);
  if (pyr->isTiledTiff_) {
    uint32_t tw = 0;
    uint32_t th = 0;
    TIFFGetField(tif, TIFFTAG_TILEWIDTH, &tw);
    TIFFGetField(tif, TIFFTAG_TILELENGTH, &th);
    pyr->tiffTileW_ = std::max(1, static_cast<int>(tw));
    pyr->tiffTileH_ = std::max(1, static_cast<int>(th));
  } else {
    uint32_t rps = 0;
    TIFFGetFieldDefaulted(tif, TIFFTAG_ROWSPERSTRIP, &rps);
    pyr->rowsPerStrip_ = std::clamp(static_cast<int>(rps), 1, pyr->height_);
  }

  pyr->iccProfile_ = extractTiffIccProfile(tif);
  pyr->iccDescription_ = describeIccProfile(pyr->iccProfile_);

  // Determine whether we can use our fast native direct-band decoder + LittleCMS 2 pipeline
  const bool fastSupportedBitDepth = (pyr->bitsPerSample_ == 8 || pyr->bitsPerSample_ == 16);
  const bool fastSupportedPlanar = (pyr->planarConfig_ == PLANARCONFIG_CONTIG);
  const bool fastSupportedPhotometric =
      (pyr->photometric_ == PHOTOMETRIC_RGB && pyr->samplesPerPixel_ >= 3) ||
      (pyr->photometric_ == PHOTOMETRIC_SEPARATED && pyr->samplesPerPixel_ >= 4) ||
      ((pyr->photometric_ == PHOTOMETRIC_MINISBLACK ||
        pyr->photometric_ == PHOTOMETRIC_MINISWHITE) &&
       pyr->samplesPerPixel_ >= 1) ||
      ((pyr->photometric_ == PHOTOMETRIC_CIELAB || pyr->photometric_ == PHOTOMETRIC_ICCLAB) &&
       pyr->samplesPerPixel_ >= 3);

  pyr->useRgbaFallback_ =
      !(fastSupportedBitDepth && fastSupportedPlanar && fastSupportedPhotometric);

  if (pyr->useRgbaFallback_) {
    if (!pyr->iccProfile_.isEmpty()) {
      pyr->colorTransform_ =
          ColorTransform::createToWorkingSrgb(pyr->iccProfile_, ColorPixelLayout::Bgra8);
    }
  } else {
    ColorPixelLayout layout = ColorPixelLayout::Rgb8;
    if (pyr->photometric_ == PHOTOMETRIC_RGB) {
      if (pyr->bitsPerSample_ == 16) {
        layout = pyr->hasAlpha_ ? ColorPixelLayout::Rgba16 : ColorPixelLayout::Rgb16;
      } else {
        layout = pyr->hasAlpha_ ? ColorPixelLayout::Rgba8 : ColorPixelLayout::Rgb8;
      }
    } else if (pyr->photometric_ == PHOTOMETRIC_SEPARATED) {
      layout = (pyr->bitsPerSample_ == 16) ? ColorPixelLayout::Cmyk16 : ColorPixelLayout::Cmyk8;
    } else if (pyr->photometric_ == PHOTOMETRIC_CIELAB || pyr->photometric_ == PHOTOMETRIC_ICCLAB) {
      layout = (pyr->bitsPerSample_ == 16) ? ColorPixelLayout::Lab16 : ColorPixelLayout::Lab8;
    } else {
      layout = (pyr->bitsPerSample_ == 16) ? ColorPixelLayout::Gray16 : ColorPixelLayout::Gray8;
    }
    pyr->colorTransform_ = ColorTransform::createToWorkingSrgb(pyr->iccProfile_, layout);
  }

  // Build resident overview image cleanly by streaming downsampled bands (bounded < 100 MB RAM!)
  const int ovW = pyr->levelWidth(pyr->overviewLevel_);
  const int ovH = pyr->levelHeight(pyr->overviewLevel_);
  const int step = 1 << pyr->overviewLevel_;

  report(
      QStringLiteral("正在构建超大图概览金字塔（%1 × %2 → 1:1 瓦片流式引擎）")
          .arg(pyr->width_)
          .arg(pyr->height_),
      0.16);

  QImage overview(ovW, ovH, QImage::Format_ARGB32_Premultiplied);
  overview.fill(Qt::transparent);

  {
    QMutexLocker lock(&pyr->ioMutex_);
    if (pyr->isTiledTiff_) {
      const int numTx = (pyr->width_ + pyr->tiffTileW_ - 1) / pyr->tiffTileW_;
      const int numTy = (pyr->height_ + pyr->tiffTileH_ - 1) / pyr->tiffTileH_;
      const int totalTiles = std::max(1, numTx * numTy);
      int doneTiles = 0;

      for (int ty = 0; ty < numTy; ++ty) {
        for (int tx = 0; tx < numTx; ++tx) {
          const QImage band = pyr->decodeNativeTiffTileLocked(tif, tx, ty);
          if (!band.isNull()) {
            const int baseX = tx * pyr->tiffTileW_;
            const int baseY = ty * pyr->tiffTileH_;
            const int ovY0 = baseY / step;
            const int ovY1 = std::min(ovH - 1, (baseY + band.height() - 1) / step);
            const int ovX0 = baseX / step;
            const int ovX1 = std::min(ovW - 1, (baseX + band.width() - 1) / step);
            for (int oy = ovY0; oy <= ovY1; ++oy) {
              const int sy = std::clamp(oy * step + step / 2 - baseY, 0, band.height() - 1);
              const auto* sRow = reinterpret_cast<const std::uint32_t*>(band.constScanLine(sy));
              auto* dRow = reinterpret_cast<std::uint32_t*>(overview.scanLine(oy));
              for (int ox = ovX0; ox <= ovX1; ++ox) {
                const int sx = std::clamp(ox * step + step / 2 - baseX, 0, band.width() - 1);
                dRow[ox] = sRow[sx];
              }
            }
          }
          ++doneTiles;
          if ((doneTiles & 15) == 0 || doneTiles == totalTiles) {
            report(
                QStringLiteral("正在构建概览金字塔（%1%）")
                    .arg(static_cast<int>(100.0 * doneTiles / totalTiles)),
                0.18 + 0.74 * (static_cast<double>(doneTiles) / totalTiles));
          }
        }
      }
    } else {
      // Striped TIFF: ONLY decode strips that contain overview sample rows!
      // On 10GB striped TIFFs with rowsPerStrip <= step, this skips 75%-87% of disk reads!
      const int numStrips = (pyr->height_ + pyr->rowsPerStrip_ - 1) / pyr->rowsPerStrip_;
      int lastReportedPct = -1;

      for (int oy = 0; oy < ovH; ++oy) {
        const int syL0 = std::min(pyr->height_ - 1, oy * step + step / 2);
        const int stripIdx = std::clamp(syL0 / pyr->rowsPerStrip_, 0, std::max(0, numStrips - 1));
        const QImage stripImg = pyr->decodeStripLocked(tif, stripIdx);
        if (!stripImg.isNull()) {
          const int localY = std::clamp(syL0 - stripIdx * pyr->rowsPerStrip_, 0, stripImg.height() - 1);
          const auto* sRow = reinterpret_cast<const std::uint32_t*>(stripImg.constScanLine(localY));
          auto* dRow = reinterpret_cast<std::uint32_t*>(overview.scanLine(oy));
          // Box-average horizontally across the step window for clean anti-aliased overview
          for (int ox = 0; ox < ovW; ++ox) {
            const int x0 = ox * step;
            const int x1 = std::min(pyr->width_, x0 + step);
            const int count = std::max(1, x1 - x0);
            std::uint64_t sa = 0, sr = 0, sg = 0, sb = 0;
            for (int x = x0; x < x1; ++x) {
              const std::uint32_t px = sRow[x];
              sa += (px >> 24) & 0xffu;
              sr += (px >> 16) & 0xffu;
              sg += (px >> 8) & 0xffu;
              sb += px & 0xffu;
            }
            const std::uint32_t a = static_cast<std::uint32_t>((sa + count / 2) / count);
            const std::uint32_t r = static_cast<std::uint32_t>((sr + count / 2) / count);
            const std::uint32_t g = static_cast<std::uint32_t>((sg + count / 2) / count);
            const std::uint32_t b = static_cast<std::uint32_t>((sb + count / 2) / count);
            dRow[ox] = (a << 24) | (r << 16) | (g << 8) | b;
          }
        }
        const int pct = static_cast<int>(100.0 * (oy + 1) / std::max(1, ovH));
        if (pct >= lastReportedPct + 4 || oy + 1 == ovH) {
          lastReportedPct = pct;
          report(
              QStringLiteral("正在构建概览金字塔（%1%）").arg(pct),
              0.18 + 0.74 * (static_cast<double>(oy + 1) / std::max(1, ovH)));
        }
      }
    }
  }

  pyr->overviewImage_ = std::move(overview);
  report(QStringLiteral("瓦片金字塔就绪"), 0.96);
  return pyr;
}

std::shared_ptr<TiledImagePyramid> TiledImagePyramid::createDerived(
    int width,
    int height,
    int overviewLevel,
    QImage overviewImage,
    Level0TileProducer level0Producer,
    QString sourceLabel,
    std::int64_t fileSizeBytes) {
  if (width <= 0 || height <= 0 || overviewImage.isNull() || !level0Producer) {
    return nullptr;
  }
  if (overviewImage.format() != QImage::Format_ARGB32_Premultiplied) {
    overviewImage = overviewImage.convertToFormat(QImage::Format_ARGB32_Premultiplied);
  }

  auto pyr = std::shared_ptr<TiledImagePyramid>(new TiledImagePyramid());
  pyr->pyramidId_ = gNextPyramidId.fetch_add(1, std::memory_order_relaxed);
  pyr->width_ = width;
  pyr->height_ = height;
  pyr->overviewLevel_ = std::max(0, overviewLevel);
  pyr->overviewImage_ = std::move(overviewImage);
  pyr->customLevel0Producer_ = std::move(level0Producer);
  pyr->filePath_ = std::move(sourceLabel);
  pyr->fileSizeBytes_ = std::max<std::int64_t>(0, fileSizeBytes);
  return pyr;
}

std::shared_ptr<TiledImagePyramid> TiledImagePyramid::openYunhuaTiles(
    std::shared_ptr<const YunhuaTileStoreReader> storeReader,
    std::unordered_map<std::uint64_t, YunhuaChunkRef> tileMap,
    int width,
    int height,
    int overviewLevel,
    QImage overviewImage,
    QString sourceLabel,
    std::int64_t fileSizeBytes) {
  if (!storeReader || !storeReader->isOpen() || width <= 0 || height <= 0 ||
      overviewImage.isNull()) {
    return nullptr;
  }

  auto sharedMap = std::make_shared<const std::unordered_map<std::uint64_t, YunhuaChunkRef>>(
      std::move(tileMap));

  auto producer = [storeReader, sharedMap, width, height](int tx, int ty) -> QImage {
    const int x0 = tx * kPyramidTileSize;
    const int y0 = ty * kPyramidTileSize;
    if (x0 < 0 || y0 < 0 || x0 >= width || y0 >= height) {
      return {};
    }
    const int tw = std::min(kPyramidTileSize, width - x0);
    const int th = std::min(kPyramidTileSize, height - y0);

    const std::uint64_t packedKey =
        (static_cast<std::uint64_t>(static_cast<std::uint32_t>(ty)) << 32) |
        static_cast<std::uint64_t>(static_cast<std::uint32_t>(tx));
    const auto it = sharedMap->find(packedKey);
    if (it == sharedMap->end()) {
      // Sparse empty/fully-transparent tile: zero disk I/O!
      QImage emptyTile(tw, th, QImage::Format_ARGB32_Premultiplied);
      emptyTile.fill(Qt::transparent);
      return emptyTile;
    }

    const YunhuaChunkRef& ref = it->second;
    QImage tile(tw, th, QImage::Format_ARGB32_Premultiplied);
    if (ref.width != static_cast<std::uint16_t>(tw) ||
        ref.height != static_cast<std::uint16_t>(th)) {
      tile.fill(Qt::transparent);
      return tile;
    }
    if (!storeReader->readBgraTile(ref, tile.bits(), static_cast<int>(tile.bytesPerLine()))) {
      tile.fill(Qt::transparent);
    }
    return tile;
  };

  return createDerived(
      width,
      height,
      overviewLevel,
      std::move(overviewImage),
      std::move(producer),
      std::move(sourceLabel),
      fileSizeBytes);
}

QImage TiledImagePyramid::decodeRawBandToPremulArgb32(
    const std::uint8_t* rawBuf,
    int bandW,
    int bandH,
    int rowStrideBytes) const {
  if (!rawBuf || bandW <= 0 || bandH <= 0) {
    return {};
  }

  QImage out(bandW, bandH, QImage::Format_ARGB32_Premultiplied);
  const int spp = static_cast<int>(samplesPerPixel_);
  const bool is16 = (bitsPerSample_ == 16);

  // Scratch packed row when extra channels (>3 or >4) must be stripped before lcms2
  std::vector<std::uint8_t> packed8;
  std::vector<std::uint16_t> packed16;

  for (int y = 0; y < bandH; ++y) {
    const std::uint8_t* srcRow = rawBuf + static_cast<std::size_t>(y) * rowStrideBytes;
    auto* dstRow = reinterpret_cast<std::uint32_t*>(out.scanLine(y));

    if (colorTransform_ && colorTransform_->isValid()) {
      const ColorPixelLayout layout = colorTransform_->sourceLayout();
      if (layout == ColorPixelLayout::Rgb8 && spp == 3) {
        colorTransform_->transformScanline(srcRow, dstRow, bandW);
      } else if (layout == ColorPixelLayout::Rgba8 && spp == 4) {
        colorTransform_->transformScanline(srcRow, dstRow, bandW);
        if (!alphaPremultiplied_) {
          premultiplyBgraRow(dstRow, bandW);
        }
      } else if (layout == ColorPixelLayout::Rgb8 && spp > 3) {
        packed8.resize(static_cast<std::size_t>(bandW) * 3);
        for (int x = 0; x < bandW; ++x) {
          packed8[x * 3 + 0] = srcRow[x * spp + 0];
          packed8[x * 3 + 1] = srcRow[x * spp + 1];
          packed8[x * 3 + 2] = srcRow[x * spp + 2];
        }
        colorTransform_->transformScanline(packed8.data(), dstRow, bandW);
      } else if (layout == ColorPixelLayout::Rgba8 && spp > 4) {
        packed8.resize(static_cast<std::size_t>(bandW) * 4);
        for (int x = 0; x < bandW; ++x) {
          packed8[x * 4 + 0] = srcRow[x * spp + 0];
          packed8[x * 4 + 1] = srcRow[x * spp + 1];
          packed8[x * 4 + 2] = srcRow[x * spp + 2];
          packed8[x * 4 + 3] = srcRow[x * spp + 3];
        }
        colorTransform_->transformScanline(packed8.data(), dstRow, bandW);
        if (!alphaPremultiplied_) {
          premultiplyBgraRow(dstRow, bandW);
        }
      } else if (layout == ColorPixelLayout::Rgb16) {
        const auto* src16 = reinterpret_cast<const std::uint16_t*>(srcRow);
        if (spp == 3) {
          colorTransform_->transformScanline(src16, dstRow, bandW);
        } else {
          packed16.resize(static_cast<std::size_t>(bandW) * 3);
          for (int x = 0; x < bandW; ++x) {
            packed16[x * 3 + 0] = src16[x * spp + 0];
            packed16[x * 3 + 1] = src16[x * spp + 1];
            packed16[x * 3 + 2] = src16[x * spp + 2];
          }
          colorTransform_->transformScanline(packed16.data(), dstRow, bandW);
        }
      } else if (layout == ColorPixelLayout::Rgba16) {
        const auto* src16 = reinterpret_cast<const std::uint16_t*>(srcRow);
        if (spp == 4) {
          colorTransform_->transformScanline(src16, dstRow, bandW);
        } else {
          packed16.resize(static_cast<std::size_t>(bandW) * 4);
          for (int x = 0; x < bandW; ++x) {
            packed16[x * 4 + 0] = src16[x * spp + 0];
            packed16[x * 4 + 1] = src16[x * spp + 1];
            packed16[x * 4 + 2] = src16[x * spp + 2];
            packed16[x * 4 + 3] = src16[x * spp + 3];
          }
          colorTransform_->transformScanline(packed16.data(), dstRow, bandW);
        }
        if (!alphaPremultiplied_) {
          premultiplyBgraRow(dstRow, bandW);
        }
      } else if (layout == ColorPixelLayout::Cmyk8) {
        if (spp == 4) {
          colorTransform_->transformScanline(srcRow, dstRow, bandW);
        } else {
          packed8.resize(static_cast<std::size_t>(bandW) * 4);
          for (int x = 0; x < bandW; ++x) {
            std::memcpy(&packed8[x * 4], &srcRow[x * spp], 4);
          }
          colorTransform_->transformScanline(packed8.data(), dstRow, bandW);
        }
      } else if (layout == ColorPixelLayout::Cmyk16) {
        const auto* src16 = reinterpret_cast<const std::uint16_t*>(srcRow);
        if (spp == 4) {
          colorTransform_->transformScanline(src16, dstRow, bandW);
        } else {
          packed16.resize(static_cast<std::size_t>(bandW) * 4);
          for (int x = 0; x < bandW; ++x) {
            std::memcpy(&packed16[x * 4], &src16[x * spp], 8);
          }
          colorTransform_->transformScanline(packed16.data(), dstRow, bandW);
        }
      } else if (layout == ColorPixelLayout::Gray8) {
        packed8.resize(static_cast<std::size_t>(bandW));
        const bool inv = (photometric_ == PHOTOMETRIC_MINISWHITE);
        for (int x = 0; x < bandW; ++x) {
          const std::uint8_t g = srcRow[x * spp];
          packed8[x] = inv ? static_cast<std::uint8_t>(255 - g) : g;
        }
        colorTransform_->transformScanline(packed8.data(), dstRow, bandW);
      } else if (layout == ColorPixelLayout::Gray16) {
        const auto* src16 = reinterpret_cast<const std::uint16_t*>(srcRow);
        packed16.resize(static_cast<std::size_t>(bandW));
        const bool inv = (photometric_ == PHOTOMETRIC_MINISWHITE);
        for (int x = 0; x < bandW; ++x) {
          const std::uint16_t g = src16[x * spp];
          packed16[x] = inv ? static_cast<std::uint16_t>(65535 - g) : g;
        }
        colorTransform_->transformScanline(packed16.data(), dstRow, bandW);
      } else {
        colorTransform_->transformScanline(srcRow, dstRow, bandW);
      }
      continue;
    }

    // Fast identity sRGB / untagged fallback path (zero ICC transform overhead!)
    if (photometric_ == PHOTOMETRIC_RGB) {
      if (!is16) {
        for (int x = 0; x < bandW; ++x) {
          const std::uint8_t* p = srcRow + static_cast<std::size_t>(x) * spp;
          const std::uint32_t r = p[0];
          const std::uint32_t g = p[1];
          const std::uint32_t b = p[2];
          const std::uint32_t a = hasAlpha_ ? p[3] : 255u;
          dstRow[x] = (a << 24) | (r << 16) | (g << 8) | b;
        }
        if (hasAlpha_ && !alphaPremultiplied_) {
          premultiplyBgraRow(dstRow, bandW);
        }
      } else {
        const auto* src16 = reinterpret_cast<const std::uint16_t*>(srcRow);
        for (int x = 0; x < bandW; ++x) {
          const std::uint16_t* p = src16 + static_cast<std::size_t>(x) * spp;
          const std::uint32_t r = u16ToU8(p[0]);
          const std::uint32_t g = u16ToU8(p[1]);
          const std::uint32_t b = u16ToU8(p[2]);
          const std::uint32_t a = hasAlpha_ ? u16ToU8(p[3]) : 255u;
          dstRow[x] = (a << 24) | (r << 16) | (g << 8) | b;
        }
        if (hasAlpha_ && !alphaPremultiplied_) {
          premultiplyBgraRow(dstRow, bandW);
        }
      }
    } else if (photometric_ == PHOTOMETRIC_SEPARATED) {
      // Untagged CMYK fallback
      if (!is16) {
        for (int x = 0; x < bandW; ++x) {
          const std::uint8_t* p = srcRow + static_cast<std::size_t>(x) * spp;
          const int invK = 255 - p[3];
          const std::uint32_t r = static_cast<std::uint32_t>(((255 - p[0]) * invK + 127) / 255);
          const std::uint32_t g = static_cast<std::uint32_t>(((255 - p[1]) * invK + 127) / 255);
          const std::uint32_t b = static_cast<std::uint32_t>(((255 - p[2]) * invK + 127) / 255);
          dstRow[x] = 0xff000000u | (r << 16) | (g << 8) | b;
        }
      } else {
        const auto* src16 = reinterpret_cast<const std::uint16_t*>(srcRow);
        for (int x = 0; x < bandW; ++x) {
          const std::uint16_t* p = src16 + static_cast<std::size_t>(x) * spp;
          const int c = u16ToU8(p[0]);
          const int m = u16ToU8(p[1]);
          const int yv = u16ToU8(p[2]);
          const int invK = 255 - u16ToU8(p[3]);
          const std::uint32_t r = static_cast<std::uint32_t>(((255 - c) * invK + 127) / 255);
          const std::uint32_t g = static_cast<std::uint32_t>(((255 - m) * invK + 127) / 255);
          const std::uint32_t b = static_cast<std::uint32_t>(((255 - yv) * invK + 127) / 255);
          dstRow[x] = 0xff000000u | (r << 16) | (g << 8) | b;
        }
      }
    } else {
      // Grayscale
      const bool inv = (photometric_ == PHOTOMETRIC_MINISWHITE);
      for (int x = 0; x < bandW; ++x) {
        std::uint8_t gv = 0;
        if (!is16) {
          gv = srcRow[x * spp];
        } else {
          gv = u16ToU8(reinterpret_cast<const std::uint16_t*>(srcRow)[x * spp]);
        }
        if (inv) {
          gv = static_cast<std::uint8_t>(255 - gv);
        }
        dstRow[x] = 0xff000000u | (static_cast<std::uint32_t>(gv) << 16) |
                    (static_cast<std::uint32_t>(gv) << 8) | gv;
      }
    }
  }

  return out;
}

QImage TiledImagePyramid::decodeStripLocked(void* tiffPtr, int stripIndex) {
  for (auto it = stripLru_.begin(); it != stripLru_.end(); ++it) {
    if (it->stripIndex == stripIndex) {
      stripLru_.splice(stripLru_.begin(), stripLru_, it);
      return it->stripImage;
    }
  }

  TIFF* tif = static_cast<TIFF*>(tiffPtr);
  if (!tif) {
    return {};
  }

  const int stripY0 = stripIndex * rowsPerStrip_;
  if (stripY0 >= height_) {
    return {};
  }
  const int actualRows = std::min(rowsPerStrip_, height_ - stripY0);
  QImage decoded;

  if (useRgbaFallback_) {
    std::vector<uint32_t> abgr(static_cast<std::size_t>(width_) * rowsPerStrip_, 0);
    if (TIFFReadRGBAStrip(tif, static_cast<uint32_t>(stripY0), abgr.data()) == 0) {
      return {};
    }
    decoded = QImage(width_, actualRows, QImage::Format_ARGB32_Premultiplied);
    // TIFFReadRGBAStrip returns rows bottom-to-top!
    for (int r = 0; r < actualRows; ++r) {
      const uint32_t* srcRow = abgr.data() + static_cast<std::size_t>(actualRows - 1 - r) * width_;
      auto* dstRow = reinterpret_cast<std::uint32_t*>(decoded.scanLine(r));
      for (int x = 0; x < width_; ++x) {
        const uint32_t p = srcRow[x];
        const std::uint32_t rv = TIFFGetR(p);
        const std::uint32_t gv = TIFFGetG(p);
        const std::uint32_t bv = TIFFGetB(p);
        const std::uint32_t av = TIFFGetA(p);
        dstRow[x] = (av << 24) | (rv << 16) | (gv << 8) | bv;
      }
      if (colorTransform_ && colorTransform_->isValid()) {
        colorTransform_->transformScanline(dstRow, dstRow, width_);
      }
      premultiplyBgraRow(dstRow, width_);
    }
  } else {
    const tmsize_t stripBytes = TIFFStripSize(tif);
    if (stripBytes <= 0) {
      return {};
    }
    std::vector<std::uint8_t> raw(static_cast<std::size_t>(stripBytes), 0);
    const tmsize_t readBytes =
        TIFFReadEncodedStrip(tif, static_cast<tstrip_t>(stripIndex), raw.data(), stripBytes);
    if (readBytes <= 0) {
      return {};
    }
    const int rowStride = static_cast<int>(TIFFScanlineSize(tif));
    decoded = decodeRawBandToPremulArgb32(raw.data(), width_, actualRows, rowStride);
  }

  if (!decoded.isNull()) {
    stripLru_.push_front({stripIndex, decoded});
    if (stripLru_.size() > kMaxCachedStrips) {
      stripLru_.pop_back();
    }
  }
  return decoded;
}

QImage TiledImagePyramid::decodeNativeTiffTileLocked(void* tiffPtr, int tiffTileX, int tiffTileY) {
  TIFF* tif = static_cast<TIFF*>(tiffPtr);
  if (!tif || tiffTileW_ <= 0 || tiffTileH_ <= 0) {
    return {};
  }
  const int x0 = tiffTileX * tiffTileW_;
  const int y0 = tiffTileY * tiffTileH_;
  if (x0 >= width_ || y0 >= height_) {
    return {};
  }
  const int validW = std::min(tiffTileW_, width_ - x0);
  const int validH = std::min(tiffTileH_, height_ - y0);

  if (useRgbaFallback_) {
    std::vector<uint32_t> abgr(static_cast<std::size_t>(tiffTileW_) * tiffTileH_, 0);
    if (TIFFReadRGBATile(tif, static_cast<uint32_t>(x0), static_cast<uint32_t>(y0), abgr.data()) == 0) {
      return {};
    }
    QImage decoded(validW, validH, QImage::Format_ARGB32_Premultiplied);
    for (int r = 0; r < validH; ++r) {
      // TIFFReadRGBATile returns rows bottom-to-top within the tiffTileH_ raster!
      const uint32_t* srcRow =
          abgr.data() + static_cast<std::size_t>(tiffTileH_ - 1 - r) * tiffTileW_;
      auto* dstRow = reinterpret_cast<std::uint32_t*>(decoded.scanLine(r));
      for (int x = 0; x < validW; ++x) {
        const uint32_t p = srcRow[x];
        dstRow[x] = (static_cast<std::uint32_t>(TIFFGetA(p)) << 24) |
                    (static_cast<std::uint32_t>(TIFFGetR(p)) << 16) |
                    (static_cast<std::uint32_t>(TIFFGetG(p)) << 8) |
                    static_cast<std::uint32_t>(TIFFGetB(p));
      }
      if (colorTransform_ && colorTransform_->isValid()) {
        colorTransform_->transformScanline(dstRow, dstRow, validW);
      }
      premultiplyBgraRow(dstRow, validW);
    }
    return decoded;
  }

  const tmsize_t tileBytes = TIFFTileSize(tif);
  if (tileBytes <= 0) {
    return {};
  }
  std::vector<std::uint8_t> raw(static_cast<std::size_t>(tileBytes), 0);
  const ttile_t tileId =
      TIFFComputeTile(tif, static_cast<uint32_t>(x0), static_cast<uint32_t>(y0), 0, 0);
  if (TIFFReadEncodedTile(tif, tileId, raw.data(), tileBytes) <= 0) {
    return {};
  }
  const int rowStride = static_cast<int>(TIFFTileRowSize(tif));
  return decodeRawBandToPremulArgb32(raw.data(), validW, validH, rowStride);
}

QImage TiledImagePyramid::decodeLevel0TileFromDisk(int tx, int ty) {
  const QRect tileRect = tileRectInLevel(0, tx, ty);
  if (tileRect.isEmpty()) {
    return {};
  }

  QImage tile(tileRect.width(), tileRect.height(), QImage::Format_ARGB32_Premultiplied);
  tile.fill(Qt::transparent);

  QMutexLocker lock(&ioMutex_);
  if (!tiffHandle_) {
    return {};
  }

  if (isTiledTiff_) {
    const int ttx0 = tileRect.left() / tiffTileW_;
    const int ttx1 = (tileRect.left() + tileRect.width() - 1) / tiffTileW_;
    const int tty0 = tileRect.top() / tiffTileH_;
    const int tty1 = (tileRect.top() + tileRect.height() - 1) / tiffTileH_;

    for (int tty = tty0; tty <= tty1; ++tty) {
      for (int ttx = ttx0; ttx <= ttx1; ++ttx) {
        const QImage nativeTile = decodeNativeTiffTileLocked(tiffHandle_, ttx, tty);
        if (nativeTile.isNull()) {
          continue;
        }
        const QRect nativeRect(ttx * tiffTileW_, tty * tiffTileH_, nativeTile.width(), nativeTile.height());
        const QRect overlap = tileRect.intersected(nativeRect);
        if (overlap.isEmpty()) {
          continue;
        }
        const int srcX = overlap.left() - nativeRect.left();
        const int srcY = overlap.top() - nativeRect.top();
        const int dstX = overlap.left() - tileRect.left();
        const int dstY = overlap.top() - tileRect.top();
        for (int r = 0; r < overlap.height(); ++r) {
          const auto* sRow =
              reinterpret_cast<const std::uint32_t*>(nativeTile.constScanLine(srcY + r)) + srcX;
          auto* dRow = reinterpret_cast<std::uint32_t*>(tile.scanLine(dstY + r)) + dstX;
          std::memcpy(dRow, sRow, static_cast<std::size_t>(overlap.width()) * sizeof(std::uint32_t));
        }
      }
    }
  } else {
    const int s0 = tileRect.top() / rowsPerStrip_;
    const int s1 = (tileRect.top() + tileRect.height() - 1) / rowsPerStrip_;
    for (int s = s0; s <= s1; ++s) {
      const QImage stripImg = decodeStripLocked(tiffHandle_, s);
      if (stripImg.isNull()) {
        continue;
      }
      const QRect stripRect(0, s * rowsPerStrip_, width_, stripImg.height());
      const QRect overlap = tileRect.intersected(stripRect);
      if (overlap.isEmpty()) {
        continue;
      }
      const int srcX = overlap.left();
      const int srcY = overlap.top() - stripRect.top();
      const int dstX = overlap.left() - tileRect.left();
      const int dstY = overlap.top() - tileRect.top();
      for (int r = 0; r < overlap.height(); ++r) {
        const auto* sRow =
            reinterpret_cast<const std::uint32_t*>(stripImg.constScanLine(srcY + r)) + srcX;
        auto* dRow = reinterpret_cast<std::uint32_t*>(tile.scanLine(dstY + r)) + dstX;
        std::memcpy(dRow, sRow, static_cast<std::size_t>(overlap.width()) * sizeof(std::uint32_t));
      }
    }
  }

  return tile;
}

QImage TiledImagePyramid::tryGetCachedTile(const TileKey& key) const {
  QMutexLocker lock(&cacheMutex_);
  auto it = tileIndex_.find(key);
  if (it == tileIndex_.end()) {
    return {};
  }
  return it->second->second;
}

void TiledImagePyramid::insertIntoCache(const TileKey& key, const QImage& tile) {
  if (tile.isNull()) {
    return;
  }
  QMutexLocker lock(&cacheMutex_);
  auto it = tileIndex_.find(key);
  if (it != tileIndex_.end()) {
    it->second->second = tile;
    tileLru_.splice(tileLru_.begin(), tileLru_, it->second);
    return;
  }
  tileLru_.emplace_front(key, tile);
  tileIndex_[key] = tileLru_.begin();
  const std::size_t maxRamTiles = std::max<std::size_t>(16, memoryBudget().maxRamPyramidTiles);
  while (tileLru_.size() > maxRamTiles) {
    const TileKey evictKey = tileLru_.back().first;
    tileIndex_.erase(evictKey);
    tileLru_.pop_back();
  }
}

QImage TiledImagePyramid::getTileSync(const TileKey& key) {
  if (key.level < 0 || key.tx < 0 || key.ty < 0 || key.tx >= tileCols(key.level) ||
      key.ty >= tileRows(key.level)) {
    return {};
  }

  {
    QMutexLocker lock(&cacheMutex_);
    auto it = tileIndex_.find(key);
    if (it != tileIndex_.end()) {
      tileLru_.splice(tileLru_.begin(), tileLru_, it->second);
      return it->second->second;
    }
  }

  QImage tile;
  if (key.level == 0) {
    tile = customLevel0Producer_ ? customLevel0Producer_(key.tx, key.ty)
                                 : decodeLevel0TileFromDisk(key.tx, key.ty);
  } else if (key.level >= overviewLevel_ && !overviewImage_.isNull()) {
    // Slice cleanly from the resident overview image
    const QRect lr = tileRectInLevel(key.level, key.tx, key.ty);
    if (key.level == overviewLevel_) {
      tile = overviewImage_.copy(lr);
    } else {
      QImage cur = overviewImage_;
      for (int l = overviewLevel_; l < key.level; ++l) {
        cur = halveImageBox2x2(cur);
      }
      tile = cur.copy(lr);
    }
  } else {
    // Compose 2x2 child tiles from level - 1 and halve cleanly with exact box-average
    const QRect lr = tileRectInLevel(key.level, key.tx, key.ty);
    const int childW = std::min(levelWidth(key.level - 1) - key.tx * 2 * kPyramidTileSize, lr.width() * 2);
    const int childH = std::min(levelHeight(key.level - 1) - key.ty * 2 * kPyramidTileSize, lr.height() * 2);
    if (childW > 0 && childH > 0) {
      QImage assembled(childW, childH, QImage::Format_ARGB32_Premultiplied);
      assembled.fill(Qt::transparent);
      for (int dy = 0; dy < 2; ++dy) {
        for (int dx = 0; dx < 2; ++dx) {
          const int ctx = key.tx * 2 + dx;
          const int cty = key.ty * 2 + dy;
          if (ctx >= tileCols(key.level - 1) || cty >= tileRows(key.level - 1)) {
            continue;
          }
          const QImage child = getTileSync({key.level - 1, ctx, cty});
          if (child.isNull()) {
            continue;
          }
          const int offX = dx * kPyramidTileSize;
          const int offY = dy * kPyramidTileSize;
          const int copyW = std::min(child.width(), childW - offX);
          const int copyH = std::min(child.height(), childH - offY);
          for (int r = 0; r < copyH; ++r) {
            std::memcpy(
                assembled.scanLine(offY + r) + offX * 4,
                child.constScanLine(r),
                static_cast<std::size_t>(copyW) * 4);
          }
        }
      }
      tile = halveImageBox2x2(assembled);
      if (tile.width() != lr.width() || tile.height() != lr.height()) {
        tile = tile.copy(0, 0, lr.width(), lr.height());
      }
    }
  }

  insertIntoCache(key, tile);
  return tile;
}

QImage TiledImagePyramid::readRegionSync(
    const QRect& regionL0,
    const DirtyTileMap* dirtyOverrides) {
  const QRect clipped = regionL0.intersected(QRect(0, 0, width_, height_));
  if (clipped.isEmpty()) {
    return {};
  }

  QImage out(clipped.width(), clipped.height(), QImage::Format_ARGB32_Premultiplied);
  out.fill(Qt::transparent);

  const int tx0 = clipped.left() / kPyramidTileSize;
  const int tx1 = (clipped.left() + clipped.width() - 1) / kPyramidTileSize;
  const int ty0 = clipped.top() / kPyramidTileSize;
  const int ty1 = (clipped.top() + clipped.height() - 1) / kPyramidTileSize;

  for (int ty = ty0; ty <= ty1; ++ty) {
    for (int tx = tx0; tx <= tx1; ++tx) {
      const TileKey key{0, tx, ty};
      QImage tile;
      if (dirtyOverrides) {
        auto it = dirtyOverrides->find(key);
        if (it != dirtyOverrides->end()) {
          tile = it->second;
        }
      }
      if (tile.isNull()) {
        tile = getTileSync(key);
      }
      if (tile.isNull()) {
        continue;
      }
      const QRect tileRect(tx * kPyramidTileSize, ty * kPyramidTileSize, tile.width(), tile.height());
      const QRect overlap = clipped.intersected(tileRect);
      if (overlap.isEmpty()) {
        continue;
      }
      const int srcX = overlap.left() - tileRect.left();
      const int srcY = overlap.top() - tileRect.top();
      const int dstX = overlap.left() - clipped.left();
      const int dstY = overlap.top() - clipped.top();
      for (int r = 0; r < overlap.height(); ++r) {
        std::memcpy(
            out.scanLine(dstY + r) + dstX * 4,
            tile.constScanLine(srcY + r) + srcX * 4,
            static_cast<std::size_t>(overlap.width()) * 4);
      }
    }
  }

  return out;
}

void TiledImagePyramid::requestTileAsync(
    const TileKey& key,
    std::uint64_t generation,
    std::function<void(const TileKey&)> onTileReady) {
  if (key.level < 0 || key.tx < 0 || key.ty < 0 || key.tx >= tileCols(key.level) ||
      key.ty >= tileRows(key.level)) {
    return;
  }
  if (!tryGetCachedTile(key).isNull()) {
    if (onTileReady && activeRequestGeneration() == generation) {
      onTileReady(key);
    }
    return;
  }

  {
    QMutexLocker lock(&pendingMutex_);
    auto it = pendingTiles_.find(key);
    if (it != pendingTiles_.end()) {
      // Tile is already in flight: promote its generation/callback so rapid zoom bumps never
      // lose the completion repaint notification for still-visible tiles.
      if (generation >= it->second.generation) {
        it->second.generation = generation;
        it->second.onReady = std::move(onTileReady);
      }
      return;
    }
    pendingTiles_.emplace(key, PendingTileRequest{generation, std::move(onTileReady)});
  }

  auto weakSelf = weak_from_this();
  tileWorkerPool()->start([weakSelf, key]() {
    auto self = weakSelf.lock();
    if (!self) {
      return;
    }

    {
      QMutexLocker lock(&self->pendingMutex_);
      auto it = self->pendingTiles_.find(key);
      if (it == self->pendingTiles_.end()) {
        return;
      }
      if (self->activeRequestGeneration() != it->second.generation) {
        // Atomically drop stale request under pendingMutex_ so a concurrent newer request
        // for the same tile cannot be lost between the generation check and erasure.
        self->pendingTiles_.erase(it);
        return;
      }
    }

    const QImage tile = self->getTileSync(key);
    const bool decodedOk = !tile.isNull();

    std::uint64_t finalGen = 0;
    std::function<void(const TileKey&)> readyCb;
    {
      QMutexLocker lock(&self->pendingMutex_);
      auto it = self->pendingTiles_.find(key);
      if (it == self->pendingTiles_.end()) {
        return;
      }
      finalGen = it->second.generation;
      readyCb = std::move(it->second.onReady);
      self->pendingTiles_.erase(it);
    }

    if (decodedOk && readyCb && self->activeRequestGeneration() == finalGen) {
      readyCb(key);
    }
  });
}

}  // namespace xuandu
