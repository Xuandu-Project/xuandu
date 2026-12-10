#pragma once

#include <QImage>
#include <QPainter>
#include <QPen>
#include <QString>

#include <algorithm>
#include <cstdint>
#include <iostream>
#include <string>
#include <vector>

#include <tiffio.h>

namespace xuandu_test {

inline int gFailures = 0;

inline void check(bool condition, const char* expr, const char* file, int line) {
  if (!condition) {
    std::cerr << "[FAIL] " << file << ":" << line << ": " << expr << std::endl;
    ++gFailures;
  }
}

#define CHECK(expr) ::xuandu_test::check((expr), #expr, __FILE__, __LINE__)

inline QImage makeSyntheticScrollImage(int width, int height, bool withTransparency) {
  QImage img(width, height, QImage::Format_ARGB32_Premultiplied);
  img.fill(withTransparency ? QColor(0, 0, 0, 0) : QColor(0xd8, 0xc9, 0xa8));

  QPainter p(&img);
  p.setRenderHint(QPainter::Antialiasing, true);

  if (withTransparency) {
    p.fillRect(width / 8, height / 8, width * 3 / 4, height * 3 / 4, QColor(0xde, 0xd0, 0xb2));
  }

  p.setPen(QPen(QColor(0x28, 0x26, 0x24), std::max(2, width / 180)));
  for (int i = 0; i < 6; ++i) {
    const int x = width * (i + 2) / 9;
    p.drawLine(x, height / 5, x - width / 40, height * 4 / 5);
  }
  p.fillRect(width * 3 / 4, height * 2 / 3, width / 12, width / 12, QColor(0xb8, 0x2a, 0x20));
  return img;
}

inline bool writeTestTiffRgb8(
    const QString& path,
    int width,
    int height,
    bool tiled,
    const QByteArray& iccProfile) {
#ifdef _WIN32
  const std::wstring wpath = path.toStdWString();
  TIFF* tif = TIFFOpenW(wpath.c_str(), "w");
#else
  const QByteArray utf8 = path.toUtf8();
  TIFF* tif = TIFFOpen(utf8.constData(), "w");
#endif
  if (!tif) {
    return false;
  }

  TIFFSetField(tif, TIFFTAG_IMAGEWIDTH, static_cast<std::uint32_t>(width));
  TIFFSetField(tif, TIFFTAG_IMAGELENGTH, static_cast<std::uint32_t>(height));
  TIFFSetField(tif, TIFFTAG_SAMPLESPERPIXEL, 3);
  TIFFSetField(tif, TIFFTAG_BITSPERSAMPLE, 8);
  TIFFSetField(tif, TIFFTAG_ORIENTATION, ORIENTATION_TOPLEFT);
  TIFFSetField(tif, TIFFTAG_PLANARCONFIG, PLANARCONFIG_CONTIG);
  TIFFSetField(tif, TIFFTAG_PHOTOMETRIC, PHOTOMETRIC_RGB);
  TIFFSetField(tif, TIFFTAG_COMPRESSION, COMPRESSION_NONE);
  if (!iccProfile.isEmpty()) {
    TIFFSetField(
        tif,
        TIFFTAG_ICCPROFILE,
        static_cast<std::uint32_t>(iccProfile.size()),
        iccProfile.constData());
  }

  auto pixelAt = [](int x, int y, std::uint8_t& r, std::uint8_t& g, std::uint8_t& b) {
    if (x >= 480 && x < 560 && y >= 480 && y < 560) {
      r = 160;
      g = 200;
      b = 80;
    } else if (((x / 128) + (y / 128)) % 2 == 0) {
      r = 184;
      g = 42;
      b = 32;
    } else {
      r = 196;
      g = 158;
      b = 96;
    }
  };

  bool ok = true;
  if (tiled) {
    constexpr std::uint32_t kTw = 256;
    constexpr std::uint32_t kTh = 256;
    TIFFSetField(tif, TIFFTAG_TILEWIDTH, kTw);
    TIFFSetField(tif, TIFFTAG_TILELENGTH, kTh);
    std::vector<std::uint8_t> tileBuf(static_cast<std::size_t>(kTw) * kTh * 3, 0);
    for (int ty = 0; ty < height; ty += static_cast<int>(kTh)) {
      for (int tx = 0; tx < width; tx += static_cast<int>(kTw)) {
        std::fill(tileBuf.begin(), tileBuf.end(), 0);
        for (int row = 0; row < static_cast<int>(kTh); ++row) {
          const int y = ty + row;
          if (y >= height) {
            break;
          }
          for (int col = 0; col < static_cast<int>(kTw); ++col) {
            const int x = tx + col;
            if (x >= width) {
              break;
            }
            const std::size_t idx =
                (static_cast<std::size_t>(row) * kTw + static_cast<std::size_t>(col)) * 3;
            pixelAt(x, y, tileBuf[idx], tileBuf[idx + 1], tileBuf[idx + 2]);
          }
        }
        if (TIFFWriteTile(
                tif,
                tileBuf.data(),
                static_cast<std::uint32_t>(tx),
                static_cast<std::uint32_t>(ty),
                0,
                0) < 0) {
          ok = false;
        }
      }
    }
  } else {
    TIFFSetField(tif, TIFFTAG_ROWSPERSTRIP, 64);
    std::vector<std::uint8_t> rowBuf(static_cast<std::size_t>(width) * 3, 0);
    for (int y = 0; y < height; ++y) {
      for (int x = 0; x < width; ++x) {
        const std::size_t idx = static_cast<std::size_t>(x) * 3;
        pixelAt(x, y, rowBuf[idx], rowBuf[idx + 1], rowBuf[idx + 2]);
      }
      if (TIFFWriteScanline(tif, rowBuf.data(), static_cast<std::uint32_t>(y), 0) < 0) {
        ok = false;
      }
    }
  }

  TIFFClose(tif);
  return ok;
}

}  // namespace xuandu_test
