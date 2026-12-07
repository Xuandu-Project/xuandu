#include "core/imaging/ViewportResampler.h"

#include <QRgb>

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <numbers>
#include <thread>
#include <vector>

namespace xuandu {

namespace {

constexpr double kLanczosA = 2.0;

inline double sinc(double x) {
  const double ax = std::abs(x);
  if (ax < 1e-8) {
    return 1.0;
  }
  const double pix = std::numbers::pi * ax;
  return std::sin(pix) / pix;
}

inline double lanczos2Weight(double x) {
  const double ax = std::abs(x);
  if (ax >= kLanczosA) {
    return 0.0;
  }
  return sinc(ax) * sinc(ax / kLanczosA);
}

inline int clampInt(int v, int lo, int hi) {
  return std::max(lo, std::min(hi, v));
}

inline int clampByteFromFloat(float v) {
  return clampInt(static_cast<int>(std::lround(v)), 0, 255);
}

struct AxisTaps {
  int start = 0;
  int count = 0;
  int weightOffset = 0;
};

struct AxisKernelTable {
  std::vector<AxisTaps> taps;
  std::vector<float> weights;
  int minSrcIndex = 0;
  int maxSrcIndex = 0;
};

// Precomputes normalized separable Lanczos-2 taps for output indices [clipStart .. clipEnd).
AxisKernelTable buildAxisKernelTable(
    int srcSize,
    double srcOrigin,
    double srcSpan,
    int dstTotalSize,
    int clipStart,
    int clipEnd) {
  AxisKernelTable table;
  const int clipLen = std::max(0, clipEnd - clipStart);
  if (clipLen <= 0 || srcSize <= 0 || dstTotalSize <= 0 || srcSpan <= 0.0) {
    return table;
  }

  const double scale = dstTotalSize / srcSpan;
  const double filterScale = (scale < 1.0) ? scale : 1.0;
  const double support = kLanczosA / filterScale;
  const int approxTapsPerOut = static_cast<int>(std::ceil(support * 2.0)) + 2;

  table.taps.resize(static_cast<std::size_t>(clipLen));
  table.weights.reserve(static_cast<std::size_t>(clipLen) * approxTapsPerOut);
  table.minSrcIndex = srcSize - 1;
  table.maxSrcIndex = 0;

  for (int i = 0; i < clipLen; ++i) {
    const int dstIdx = clipStart + i;
    const double srcCenter = srcOrigin + (static_cast<double>(dstIdx) + 0.5) / scale - 0.5;

    const int left = clampInt(static_cast<int>(std::floor(srcCenter - support)), 0, srcSize - 1);
    const int right = clampInt(static_cast<int>(std::ceil(srcCenter + support)), 0, srcSize - 1);
    const int count = right - left + 1;

    table.minSrcIndex = std::min(table.minSrcIndex, left);
    table.maxSrcIndex = std::max(table.maxSrcIndex, right);

    const int offset = static_cast<int>(table.weights.size());
    double weightSum = 0.0;
    for (int s = left; s <= right; ++s) {
      const double w = lanczos2Weight((static_cast<double>(s) - srcCenter) * filterScale);
      table.weights.push_back(static_cast<float>(w));
      weightSum += w;
    }

    if (std::abs(weightSum) > 1e-8) {
      const float invSum = static_cast<float>(1.0 / weightSum);
      for (int k = 0; k < count; ++k) {
        table.weights[static_cast<std::size_t>(offset + k)] *= invSum;
      }
    } else if (count > 0) {
      table.weights[static_cast<std::size_t>(offset)] = 1.0f;
    }

    table.taps[static_cast<std::size_t>(i)] = {left, count, offset};
  }

  return table;
}

}  // namespace

QImage halveImageBox2x2(const QImage& source) {
  if (source.isNull() || source.width() <= 0 || source.height() <= 0) {
    return {};
  }

  const QImage src = (source.format() == QImage::Format_ARGB32_Premultiplied)
                         ? source
                         : source.convertToFormat(QImage::Format_ARGB32_Premultiplied);

  const int srcW = src.width();
  const int srcH = src.height();
  const int dstW = std::max(1, srcW / 2);
  const int dstH = std::max(1, srcH / 2);

  QImage dst(dstW, dstH, QImage::Format_ARGB32_Premultiplied);

  for (int y = 0; y < dstH; ++y) {
    const int sy0 = y * 2;
    const int sy1 = std::min(sy0 + 1, srcH - 1);
    const auto* row0 = reinterpret_cast<const QRgb*>(src.constScanLine(sy0));
    const auto* row1 = reinterpret_cast<const QRgb*>(src.constScanLine(sy1));
    auto* outRow = reinterpret_cast<QRgb*>(dst.scanLine(y));

    for (int x = 0; x < dstW; ++x) {
      const int sx0 = x * 2;
      const int sx1 = std::min(sx0 + 1, srcW - 1);

      const QRgb p00 = row0[sx0];
      const QRgb p10 = row0[sx1];
      const QRgb p01 = row1[sx0];
      const QRgb p11 = row1[sx1];

      const int a = (qAlpha(p00) + qAlpha(p10) + qAlpha(p01) + qAlpha(p11) + 2) >> 2;
      const int r = (qRed(p00) + qRed(p10) + qRed(p01) + qRed(p11) + 2) >> 2;
      const int g = (qGreen(p00) + qGreen(p10) + qGreen(p01) + qGreen(p11) + 2) >> 2;
      const int b = (qBlue(p00) + qBlue(p10) + qBlue(p01) + qBlue(p11) + 2) >> 2;
      outRow[x] = qRgba(std::min(r, a), std::min(g, a), std::min(b, a), a);
    }
  }

  return dst;
}

QRect halveImageBox2x2DirtyRegion(
    const QImage& source,
    const QRect& sourceDirtyRect,
    QImage& dest) {
  if (source.isNull() || dest.isNull() || sourceDirtyRect.isEmpty()) {
    return {};
  }

  const int srcW = source.width();
  const int srcH = source.height();
  const int dstW = dest.width();
  const int dstH = dest.height();

  const int dx0 = clampInt(sourceDirtyRect.left() / 2, 0, dstW - 1);
  const int dy0 = clampInt(sourceDirtyRect.top() / 2, 0, dstH - 1);
  const int dx1 = clampInt(sourceDirtyRect.right() / 2, 0, dstW - 1);
  const int dy1 = clampInt(sourceDirtyRect.bottom() / 2, 0, dstH - 1);
  if (dx0 > dx1 || dy0 > dy1) {
    return {};
  }

  for (int y = dy0; y <= dy1; ++y) {
    const int sy0 = y * 2;
    const int sy1 = std::min(sy0 + 1, srcH - 1);
    const auto* row0 = reinterpret_cast<const QRgb*>(source.constScanLine(sy0));
    const auto* row1 = reinterpret_cast<const QRgb*>(source.constScanLine(sy1));
    auto* outRow = reinterpret_cast<QRgb*>(dest.scanLine(y));

    for (int x = dx0; x <= dx1; ++x) {
      const int sx0 = x * 2;
      const int sx1 = std::min(sx0 + 1, srcW - 1);

      const QRgb p00 = row0[sx0];
      const QRgb p10 = row0[sx1];
      const QRgb p01 = row1[sx0];
      const QRgb p11 = row1[sx1];

      const int a = (qAlpha(p00) + qAlpha(p10) + qAlpha(p01) + qAlpha(p11) + 2) >> 2;
      const int r = (qRed(p00) + qRed(p10) + qRed(p01) + qRed(p11) + 2) >> 2;
      const int g = (qGreen(p00) + qGreen(p10) + qGreen(p01) + qGreen(p11) + 2) >> 2;
      const int b = (qBlue(p00) + qBlue(p10) + qBlue(p01) + qBlue(p11) + 2) >> 2;
      outRow[x] = qRgba(std::min(r, a), std::min(g, a), std::min(b, a), a);
    }
  }

  return QRect(dx0, dy0, dx1 - dx0 + 1, dy1 - dy0 + 1);
}

void resampleLanczos2Region(
    const QImage& source,
    const QRectF& sourceRect,
    QImage& destImage,
    const QRect& destClipRect) {
  if (source.isNull() || destImage.isNull() || sourceRect.width() <= 0.0 ||
      sourceRect.height() <= 0.0) {
    return;
  }

  const QImage src = (source.format() == QImage::Format_ARGB32_Premultiplied)
                         ? source
                         : source.convertToFormat(QImage::Format_ARGB32_Premultiplied);

  const QRect fullDest(0, 0, destImage.width(), destImage.height());
  const QRect clip = destClipRect.isEmpty() ? fullDest : fullDest.intersected(destClipRect);
  if (clip.isEmpty()) {
    return;
  }

  const int clipW = clip.width();
  const int clipH = clip.height();

  const AxisKernelTable xTable = buildAxisKernelTable(
      src.width(), sourceRect.left(), sourceRect.width(), destImage.width(), clip.left(), clip.right() + 1);
  const AxisKernelTable yTable = buildAxisKernelTable(
      src.height(), sourceRect.top(), sourceRect.height(), destImage.height(), clip.top(), clip.bottom() + 1);

  if (xTable.taps.empty() || yTable.taps.empty()) {
    return;
  }

  // Pass 1: Horizontal Lanczos-2 into compact float intermediate buffer [tempRows x clipW]
  const int yStart = yTable.minSrcIndex;
  const int yEnd = yTable.maxSrcIndex;
  const int tempRows = yEnd - yStart + 1;
  std::vector<float> temp(static_cast<std::size_t>(tempRows) * clipW * 4);

  auto runHorizontalRows = [&](int rowBegin, int rowEnd) {
    for (int sy = rowBegin; sy < rowEnd; ++sy) {
      const auto* srcRow = reinterpret_cast<const QRgb*>(src.constScanLine(sy));
      float* tempRow = &temp[static_cast<std::size_t>(sy - yStart) * clipW * 4];

      for (int ix = 0; ix < clipW; ++ix) {
        const AxisTaps& t = xTable.taps[static_cast<std::size_t>(ix)];
        const float* wPtr = &xTable.weights[static_cast<std::size_t>(t.weightOffset)];

        float sumR = 0.0f;
        float sumG = 0.0f;
        float sumB = 0.0f;
        float sumA = 0.0f;
        for (int k = 0; k < t.count; ++k) {
          const float w = wPtr[k];
          const QRgb px = srcRow[t.start + k];
          sumR += qRed(px) * w;
          sumG += qGreen(px) * w;
          sumB += qBlue(px) * w;
          sumA += qAlpha(px) * w;
        }

        float* dst4 = &tempRow[static_cast<std::size_t>(ix) * 4];
        dst4[0] = sumR;
        dst4[1] = sumG;
        dst4[2] = sumB;
        dst4[3] = sumA;
      }
    }
  };

  // Ensure destImage is detached BEFORE parallel workers write distinct scanlines
  destImage.detach();
  auto runVerticalRows = [&](int iyBegin, int iyEnd) {
    for (int iy = iyBegin; iy < iyEnd; ++iy) {
      const int dy = clip.top() + iy;
      const AxisTaps& t = yTable.taps[static_cast<std::size_t>(iy)];
      const float* wPtr = &yTable.weights[static_cast<std::size_t>(t.weightOffset)];
      auto* outRow = reinterpret_cast<QRgb*>(destImage.scanLine(dy));

      for (int ix = 0; ix < clipW; ++ix) {
        float sumR = 0.0f;
        float sumG = 0.0f;
        float sumB = 0.0f;
        float sumA = 0.0f;

        for (int k = 0; k < t.count; ++k) {
          const float w = wPtr[k];
          const int rowIdx = (t.start + k) - yStart;
          const float* p4 = &temp[(static_cast<std::size_t>(rowIdx) * clipW + ix) * 4];
          sumR += p4[0] * w;
          sumG += p4[1] * w;
          sumB += p4[2] * w;
          sumA += p4[3] * w;
        }

        const int outA = clampByteFromFloat(sumA);
        const int outR = clampInt(clampByteFromFloat(sumR), 0, outA);
        const int outG = clampInt(clampByteFromFloat(sumG), 0, outA);
        const int outB = clampInt(clampByteFromFloat(sumB), 0, outA);
        outRow[clip.left() + ix] = qRgba(outR, outG, outB, outA);
      }
    }
  };

  const unsigned int hwThreads = std::max(1u, std::min(8u, std::thread::hardware_concurrency()));
  const bool useParallel = hwThreads > 1 && static_cast<std::int64_t>(clipW) * clipH >= 65536;

  if (!useParallel) {
    runHorizontalRows(yStart, yEnd + 1);
    runVerticalRows(0, clipH);
    return;
  }

  auto dispatchStripes = [&](int totalCount, auto&& fn) {
    const int numWorkers = std::min<int>(static_cast<int>(hwThreads), totalCount);
    std::vector<std::thread> workers;
    workers.reserve(static_cast<std::size_t>(numWorkers - 1));
    const int chunk = (totalCount + numWorkers - 1) / numWorkers;
    for (int t = 1; t < numWorkers; ++t) {
      const int begin = t * chunk;
      const int end = std::min(totalCount, begin + chunk);
      if (begin < end) {
        workers.emplace_back([&, begin, end]() { fn(begin, end); });
      }
    }
    fn(0, std::min(totalCount, chunk));
    for (auto& w : workers) {
      w.join();
    }
  };

  dispatchStripes(tempRows, [&](int b, int e) { runHorizontalRows(yStart + b, yStart + e); });
  dispatchStripes(clipH, runVerticalRows);
}

QImage resampleLanczos2(
    const QImage& source,
    const QRectF& sourceRect,
    int destWidth,
    int destHeight) {
  if (source.isNull() || destWidth <= 0 || destHeight <= 0) {
    return {};
  }
  QImage dest(destWidth, destHeight, QImage::Format_ARGB32_Premultiplied);
  resampleLanczos2Region(source, sourceRect, dest);
  return dest;
}

}  // namespace xuandu
