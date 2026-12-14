#include "core/imaging/ImageExporter.h"

#include <QColor>
#include <QDir>
#include <QFileInfo>
#include <QImageWriter>
#include <QPainter>

#include <tiffio.h>

#include <algorithm>
#include <cstdint>
#include <vector>

#include "core/config/MemoryBudget.h"

namespace xuandu {

namespace {

TIFF* openTiffWriteUnicode(const QString& filePath, bool bigTiff) {
  const char* mode = bigTiff ? "w8" : "w";
#ifdef _WIN32
  const std::wstring wpath = filePath.toStdWString();
  return TIFFOpenW(wpath.c_str(), mode);
#else
  const QByteArray utf8 = filePath.toUtf8();
  return TIFFOpen(utf8.constData(), mode);
#endif
}

QImage flattenPremulOverWhite(const QImage& src) {
  QImage rgb(src.size(), QImage::Format_RGB888);
  rgb.fill(Qt::white);
  QPainter p(&rgb);
  p.setCompositionMode(QPainter::CompositionMode_SourceOver);
  p.drawImage(0, 0, src);
  return rgb;
}

}  // namespace

bool writeImageSurfaceToTiledTiff(
    const ImageSurface& surface,
    const QString& destFilePath,
    bool includeAlpha,
    const ColorAdjustmentStack* optionalAdjustments,
    const ExportProgressCallback& onProgress,
    QString* outError) {
  auto report = [&](const QString& stage, double frac) {
    if (onProgress) {
      onProgress(stage, frac);
    }
  };

  if (!surface.isValid()) {
    if (outError) {
      *outError = QStringLiteral("没有可导出的有效图像数据。");
    }
    return false;
  }

  const int w = surface.displayWidth();
  const int h = surface.displayHeight();
  if (w <= 0 || h <= 0) {
    if (outError) {
      *outError = QStringLiteral("图像尺寸无效。");
    }
    return false;
  }

  const QFileInfo fi(destFilePath);
  if (!fi.dir().exists()) {
    fi.dir().mkpath(QStringLiteral("."));
  }

  const int spp = includeAlpha ? 4 : 3;
  const std::int64_t rawBytes = static_cast<std::int64_t>(w) * h * spp;
  const bool useBigTiff = (rawBytes >= 2'500'000'000LL);

  TIFF* tif = openTiffWriteUnicode(destFilePath, useBigTiff);
  if (!tif) {
    if (outError) {
      *outError = QStringLiteral("无法创建目标 TIFF 文件：%1").arg(destFilePath);
    }
    return false;
  }

  constexpr std::uint32_t kTileEdge = 512;
  TIFFSetField(tif, TIFFTAG_IMAGEWIDTH, static_cast<std::uint32_t>(w));
  TIFFSetField(tif, TIFFTAG_IMAGELENGTH, static_cast<std::uint32_t>(h));
  TIFFSetField(tif, TIFFTAG_SAMPLESPERPIXEL, static_cast<std::uint16_t>(spp));
  TIFFSetField(tif, TIFFTAG_BITSPERSAMPLE, static_cast<std::uint16_t>(8));
  TIFFSetField(tif, TIFFTAG_ORIENTATION, ORIENTATION_TOPLEFT);
  TIFFSetField(tif, TIFFTAG_PLANARCONFIG, PLANARCONFIG_CONTIG);
  TIFFSetField(tif, TIFFTAG_PHOTOMETRIC, PHOTOMETRIC_RGB);
  TIFFSetField(tif, TIFFTAG_COMPRESSION, COMPRESSION_LZW);
  TIFFSetField(tif, TIFFTAG_PREDICTOR, PREDICTOR_HORIZONTAL);
  TIFFSetField(tif, TIFFTAG_TILEWIDTH, kTileEdge);
  TIFFSetField(tif, TIFFTAG_TILELENGTH, kTileEdge);
  if (includeAlpha) {
    std::uint16_t extraSamples[1] = {EXTRASAMPLE_UNASSALPHA};
    TIFFSetField(tif, TIFFTAG_EXTRASAMPLES, 1, extraSamples);
  }

  const bool hasAdjust =
      optionalAdjustments != nullptr && optionalAdjustments->hasActiveEffect();
  const int cols = (w + static_cast<int>(kTileEdge) - 1) / static_cast<int>(kTileEdge);
  const int rows = (h + static_cast<int>(kTileEdge) - 1) / static_cast<int>(kTileEdge);
  const int totalTiles = std::max(1, cols * rows);

  std::vector<std::uint8_t> tileBuf(
      static_cast<std::size_t>(kTileEdge) * kTileEdge * static_cast<std::size_t>(spp), 0);

  int doneTiles = 0;
  for (int ty = 0; ty < rows; ++ty) {
    for (int tx = 0; tx < cols; ++tx) {
      const int x0 = tx * static_cast<int>(kTileEdge);
      const int y0 = ty * static_cast<int>(kTileEdge);
      const int tw = std::min<int>(static_cast<int>(kTileEdge), w - x0);
      const int th = std::min<int>(static_cast<int>(kTileEdge), h - y0);

      QImage patch = surface.readRegion(QRect(x0, y0, tw, th));
      if (patch.isNull()) {
        TIFFClose(tif);
        if (outError) {
          *outError = QStringLiteral("读取图像瓦片 (%1, %2) 失败。").arg(tx).arg(ty);
        }
        return false;
      }
      if (patch.format() != QImage::Format_ARGB32_Premultiplied) {
        patch = patch.convertToFormat(QImage::Format_ARGB32_Premultiplied);
      }
      if (hasAdjust) {
        applyColorAdjustmentStackToPremulImage(patch, *optionalAdjustments);
      }

      std::fill(tileBuf.begin(), tileBuf.end(), 0u);
      for (int row = 0; row < th; ++row) {
        const auto* srcRow = reinterpret_cast<const QRgb*>(patch.constScanLine(row));
        std::uint8_t* dstRow =
            tileBuf.data() + static_cast<std::size_t>(row) * kTileEdge * spp;
        for (int col = 0; col < tw; ++col) {
          const QRgb px = srcRow[col];
          const int a = qAlpha(px);
          std::uint8_t r = 0;
          std::uint8_t g = 0;
          std::uint8_t b = 0;
          if (a == 255) {
            r = static_cast<std::uint8_t>(qRed(px));
            g = static_cast<std::uint8_t>(qGreen(px));
            b = static_cast<std::uint8_t>(qBlue(px));
          } else if (a > 0) {
            r = static_cast<std::uint8_t>(std::min(255, (qRed(px) * 255 + a / 2) / a));
            g = static_cast<std::uint8_t>(std::min(255, (qGreen(px) * 255 + a / 2) / a));
            b = static_cast<std::uint8_t>(std::min(255, (qBlue(px) * 255 + a / 2) / a));
          }
          if (includeAlpha) {
            dstRow[col * 4 + 0] = r;
            dstRow[col * 4 + 1] = g;
            dstRow[col * 4 + 2] = b;
            dstRow[col * 4 + 3] = static_cast<std::uint8_t>(a);
          } else {
            // Flatten over white when alpha is omitted
            const int invA = 255 - a;
            dstRow[col * 3 + 0] = static_cast<std::uint8_t>(std::min(255, qRed(px) + invA));
            dstRow[col * 3 + 1] = static_cast<std::uint8_t>(std::min(255, qGreen(px) + invA));
            dstRow[col * 3 + 2] = static_cast<std::uint8_t>(std::min(255, qBlue(px) + invA));
          }
        }
      }

      if (TIFFWriteTile(
              tif,
              tileBuf.data(),
              static_cast<std::uint32_t>(x0),
              static_cast<std::uint32_t>(y0),
              0,
              0) < 0) {
        TIFFClose(tif);
        if (outError) {
          *outError = QStringLiteral("写入 TIFF 瓦片数据失败（磁盘空间不足或写入受阻）。");
        }
        return false;
      }

      ++doneTiles;
      if (doneTiles == totalTiles || (doneTiles % 4) == 0) {
        report(
            QStringLiteral("正在写入分块 TIFF（%1 / %2 瓦片）…").arg(doneTiles).arg(totalTiles),
            static_cast<double>(doneTiles) / static_cast<double>(totalTiles));
      }
    }
  }

  TIFFClose(tif);
  return true;
}

bool exportImageSurface(
    const ImageSurface& surface,
    const ColorAdjustmentStack& adjustments,
    const QString& destFilePath,
    ExportImageFormat format,
    int jpegQuality,
    const ExportProgressCallback& onProgress,
    QString* outError) {
  auto report = [&](const QString& stage, double frac) {
    if (onProgress) {
      onProgress(stage, frac);
    }
  };

  if (!surface.isValid()) {
    if (outError) {
      *outError = QStringLiteral("当前画布没有可导出的图像内容。");
    }
    return false;
  }

  if (format == ExportImageFormat::Tiff) {
    return writeImageSurfaceToTiledTiff(
        surface, destFilePath, /*includeAlpha=*/true, &adjustments, onProgress, outError);
  }

  const int w = surface.displayWidth();
  const int h = surface.displayHeight();
  const std::int64_t totalPx = static_cast<std::int64_t>(w) * h;
  if (totalPx > memoryBudget().maxInMemoryCanvasPixels) {
    if (outError) {
      *outError = QStringLiteral(
          "当前图像分辨率过大（%1 × %2），PNG/JPG 单帧内存导出受限，请选择导出为无损分块 TIFF（.tif）格式。")
                      .arg(w)
                      .arg(h);
    }
    return false;
  }

  report(QStringLiteral("正在合成导出图像…"), 0.25);
  QImage img = surface.isTiled() ? surface.readRegion(QRect(0, 0, w, h)) : surface.fullImage().copy();
  if (img.isNull()) {
    if (outError) {
      *outError = QStringLiteral("读取合成图像失败。");
    }
    return false;
  }

  if (adjustments.hasActiveEffect()) {
    report(QStringLiteral("正在应用手动校色参数…"), 0.55);
    applyColorAdjustmentStackToPremulImage(img, adjustments);
  }

  report(QStringLiteral("正在编码写入文件…"), 0.78);
  QImage outImg = (format == ExportImageFormat::Jpeg)
                      ? flattenPremulOverWhite(img)
                      : img.convertToFormat(QImage::Format_RGBA8888);

  QImageWriter writer(
      destFilePath, format == ExportImageFormat::Jpeg ? QByteArray("jpeg") : QByteArray("png"));
  if (format == ExportImageFormat::Jpeg) {
    writer.setQuality(std::clamp(jpegQuality, 10, 100));
  }
  if (!writer.write(outImg)) {
    if (outError) {
      *outError = QStringLiteral("导出图像失败：%1").arg(writer.errorString());
    }
    return false;
  }

  report(QStringLiteral("导出完成"), 1.0);
  return true;
}

}  // namespace xuandu
