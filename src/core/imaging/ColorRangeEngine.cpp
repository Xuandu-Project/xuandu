#include "core/imaging/ColorRangeEngine.h"

#include <QRgb>

#include <algorithm>
#include <array>
#include <cmath>
#include <thread>

namespace xuandu {

namespace {

const std::array<float, 256>& srgbToLinearLut() {
  static const auto lut = []() {
    std::array<float, 256> t{};
    for (int i = 0; i < 256; ++i) {
      const float c = i / 255.0f;
      t[static_cast<std::size_t>(i)] =
          (c <= 0.04045f) ? (c / 12.92f) : std::pow((c + 0.055f) / 1.055f, 2.4f);
    }
    return t;
  }();
  return lut;
}

constexpr int kCbrtLutSize = 4096;

const std::array<float, kCbrtLutSize + 1>& labFTransferLut() {
  static const auto lut = []() {
    std::array<float, kCbrtLutSize + 1> t{};
    constexpr float kEpsilon = 216.0f / 24389.0f;  // 0.00885645
    constexpr float kKappa = 24389.0f / 27.0f;
    for (int i = 0; i <= kCbrtLutSize; ++i) {
      const float v = static_cast<float>(i) / static_cast<float>(kCbrtLutSize);
      t[static_cast<std::size_t>(i)] =
          (v > kEpsilon) ? std::cbrtf(v) : ((kKappa * v + 16.0f) / 116.0f);
    }
    return t;
  }();
  return lut;
}

inline float evalLabF(float v) {
  if (v <= 0.0f) {
    return 16.0f / 116.0f;
  }
  if (v >= 1.0f) {
    return std::cbrtf(v);
  }
  const float pos = v * static_cast<float>(kCbrtLutSize);
  const int idx = static_cast<int>(pos);
  const float frac = pos - static_cast<float>(idx);
  const auto& lut = labFTransferLut();
  return lut[static_cast<std::size_t>(idx)] * (1.0f - frac) +
         lut[static_cast<std::size_t>(idx + 1)] * frac;
}

inline float smoothFalloff(float value, float inner, float outer) {
  if (value <= inner) {
    return 1.0f;
  }
  if (value >= outer) {
    return 0.0f;
  }
  const float span = std::max(1e-4f, outer - inner);
  const float t = (value - inner) / span;
  // Smooth Hermite S-curve matching Photoshop's gentle selection transitions
  return 1.0f - t * t * (3.0f - 2.0f * t);
}

inline void unpremultiplyRgb(QRgb premul, int& r, int& g, int& b, int& a) {
  a = qAlpha(premul);
  if (a == 255) {
    r = qRed(premul);
    g = qGreen(premul);
    b = qBlue(premul);
  } else if (a == 0) {
    r = g = b = 0;
  } else {
    r = std::min(255, (qRed(premul) * 255 + a / 2) / a);
    g = std::min(255, (qGreen(premul) * 255 + a / 2) / a);
    b = std::min(255, (qBlue(premul) * 255 + a / 2) / a);
  }
}

// Evaluates Photoshop's 6 primary color ranges (Reds, Yellows, Greens, Cyans, Blues, Magentas).
inline float evalColorPresetAlpha(int r, int g, int b, ColorRangeMode mode) {
  const int maxC = std::max({r, g, b});
  const int minC = std::min({r, g, b});
  const int chroma = maxC - minC;
  if (chroma <= 0) {
    return 0.0f;
  }

  float hueDeg = 0.0f;
  const float fChroma = static_cast<float>(chroma);
  if (maxC == r) {
    hueDeg = 60.0f * std::fmod((static_cast<float>(g - b) / fChroma) + 6.0f, 6.0f);
  } else if (maxC == g) {
    hueDeg = 60.0f * ((static_cast<float>(b - r) / fChroma) + 2.0f);
  } else {
    hueDeg = 60.0f * ((static_cast<float>(r - g) / fChroma) + 4.0f);
  }

  float targetHue = 0.0f;
  switch (mode) {
    case ColorRangeMode::Reds:
      targetHue = 0.0f;
      break;
    case ColorRangeMode::Yellows:
      targetHue = 60.0f;
      break;
    case ColorRangeMode::Greens:
      targetHue = 120.0f;
      break;
    case ColorRangeMode::Cyans:
      targetHue = 180.0f;
      break;
    case ColorRangeMode::Blues:
      targetHue = 240.0f;
      break;
    case ColorRangeMode::Magentas:
      targetHue = 300.0f;
      break;
    default:
      return 0.0f;
  }

  float diff = std::abs(hueDeg - targetHue);
  if (diff > 180.0f) {
    diff = 360.0f - diff;
  }
  const float hueWeight = (diff <= 30.0f) ? 1.0f : std::clamp((60.0f - diff) / 30.0f, 0.0f, 1.0f);
  return hueWeight * (fChroma / 255.0f);
}

inline float evalTonalAlpha(float lum255, const ColorRangeParams& params) {
  const float fuzz = static_cast<float>(std::clamp(params.fuzziness, 0, 100));
  switch (params.mode) {
    case ColorRangeMode::Highlights: {
      const float rMin = static_cast<float>(std::clamp(params.highlightRangeMin, 0, 255));
      if (lum255 >= rMin) {
        return 1.0f;
      }
      if (fuzz <= 0.0f) {
        return 0.0f;
      }
      return smoothFalloff(rMin - lum255, 0.0f, fuzz * 1.5f);
    }
    case ColorRangeMode::Shadows: {
      const float rMax = static_cast<float>(std::clamp(params.shadowRangeMax, 0, 255));
      if (lum255 <= rMax) {
        return 1.0f;
      }
      if (fuzz <= 0.0f) {
        return 0.0f;
      }
      return smoothFalloff(lum255 - rMax, 0.0f, fuzz * 1.5f);
    }
    case ColorRangeMode::Midtones: {
      const float rMin = static_cast<float>(std::clamp(params.midtoneRangeMin, 0, 255));
      const float rMax = static_cast<float>(std::clamp(params.midtoneRangeMax, 0, 255));
      const float lo = std::min(rMin, rMax);
      const float hi = std::max(rMin, rMax);
      if (lum255 >= lo && lum255 <= hi) {
        return 1.0f;
      }
      if (fuzz <= 0.0f) {
        return 0.0f;
      }
      const float dist = (lum255 < lo) ? (lo - lum255) : (lum255 - hi);
      return smoothFalloff(dist, 0.0f, fuzz * 1.25f);
    }
    default:
      return 0.0f;
  }
}

inline float evalSampledLabAlpha(
    const LabColor& pxLab,
    float normX,
    float normY,
    const ColorRangeParams& params) {
  if (params.samples.empty()) {
    return 0.0f;
  }

  const float fuzz = static_cast<float>(std::clamp(params.fuzziness, 0, 200));
  const float innerR = fuzz * 0.22f;
  const float outerR = std::max(innerR + 1.5f, fuzz * 0.72f);

  const bool localized = params.localizedClusters;
  const float maxSpatialR =
      (static_cast<float>(std::clamp(params.clusterRangePct, 0, 100)) / 100.0f) * 0.85f + 0.02f;
  const float innerSpatialR = maxSpatialR * 0.45f;

  float best = 0.0f;
  for (const ColorRangeSample& s : params.samples) {
    const float dl = pxLab.l - s.lab.l;
    const float da = pxLab.a - s.lab.a;
    const float db = pxLab.b - s.lab.b;
    const float dist = std::sqrt(dl * dl + da * da + db * db);
    float w = smoothFalloff(dist, innerR, outerR);
    if (w <= best) {
      continue;
    }
    if (localized) {
      const float dx = normX - static_cast<float>(s.normalizedPos.x());
      const float dy = normY - static_cast<float>(s.normalizedPos.y());
      const float sDist = std::sqrt(dx * dx + dy * dy);
      w *= smoothFalloff(sDist, innerSpatialR, maxSpatialR);
    }
    if (w > best) {
      best = w;
      if (best >= 0.999f) {
        break;
      }
    }
  }

  // Apply subtracted (-) eyedropper exclusion samples
  if (best > 0.0f && !params.excludedSamples.empty()) {
    const float exInner = innerR * 0.85f;
    const float exOuter = std::max(exInner + 1.5f, outerR * 0.85f);
    for (const ColorRangeSample& ex : params.excludedSamples) {
      const float dl = pxLab.l - ex.lab.l;
      const float da = pxLab.a - ex.lab.a;
      const float db = pxLab.b - ex.lab.b;
      const float dist = std::sqrt(dl * dl + da * da + db * db);
      float exW = smoothFalloff(dist, exInner, exOuter);
      if (localized) {
        const float dx = normX - static_cast<float>(ex.normalizedPos.x());
        const float dy = normY - static_cast<float>(ex.normalizedPos.y());
        const float sDist = std::sqrt(dx * dx + dy * dy);
        exW *= smoothFalloff(sDist, innerSpatialR, maxSpatialR);
      }
      best *= (1.0f - exW);
      if (best <= 0.001f) {
        best = 0.0f;
        break;
      }
    }
  }

  return best;
}

inline std::uint8_t evaluatePixelAlphaByte(
    int r,
    int g,
    int b,
    int a,
    const LabColor& lab,
    float normX,
    float normY,
    const ColorRangeParams& params) {
  float sel = 0.0f;
  if (a > 0) {
    switch (params.mode) {
      case ColorRangeMode::SampledColors:
        sel = evalSampledLabAlpha(lab, normX, normY, params);
        break;
      case ColorRangeMode::Reds:
      case ColorRangeMode::Yellows:
      case ColorRangeMode::Greens:
      case ColorRangeMode::Cyans:
      case ColorRangeMode::Blues:
      case ColorRangeMode::Magentas:
        sel = evalColorPresetAlpha(r, g, b, params.mode);
        break;
      case ColorRangeMode::Highlights:
      case ColorRangeMode::Midtones:
      case ColorRangeMode::Shadows:
        sel = evalTonalAlpha(lab.l * 2.55f, params);
        break;
    }
    if (a < 255) {
      sel *= (a / 255.0f);
    }
  }

  if (params.invert) {
    sel = 1.0f - sel;
  }
  return static_cast<std::uint8_t>(std::clamp(static_cast<int>(std::lround(sel * 255.0f)), 0, 255));
}

}  // namespace

LabColor srgbToLab(int r, int g, int b) {
  const auto& lin = srgbToLinearLut();
  const float rl = lin[static_cast<std::size_t>(std::clamp(r, 0, 255))];
  const float gl = lin[static_cast<std::size_t>(std::clamp(g, 0, 255))];
  const float bl = lin[static_cast<std::size_t>(std::clamp(b, 0, 255))];

  // Linear sRGB -> D65 white-normalized XYZ
  const float x = 0.433953f * rl + 0.376219f * gl + 0.189828f * bl;
  const float y = 0.212673f * rl + 0.715152f * gl + 0.072175f * bl;
  const float z = 0.017758f * rl + 0.109477f * gl + 0.872765f * bl;

  const float fx = evalLabF(x);
  const float fy = evalLabF(y);
  const float fz = evalLabF(z);

  return {116.0f * fy - 16.0f, 500.0f * (fx - fy), 200.0f * (fy - fz)};
}

ColorRangePreparedImage ColorRangePreparedImage::build(const QImage& source, int maxEdgePx) {
  ColorRangePreparedImage out;
  if (source.isNull() || source.width() <= 0 || source.height() <= 0) {
    return out;
  }

  QImage working = source;
  const int maxDim = std::max(source.width(), source.height());
  if (maxEdgePx > 0 && maxDim > maxEdgePx) {
    working = source.scaled(
        maxEdgePx, maxEdgePx, Qt::KeepAspectRatio, Qt::SmoothTransformation);
  }
  if (working.format() != QImage::Format_ARGB32_Premultiplied) {
    working = working.convertToFormat(QImage::Format_ARGB32_Premultiplied);
  }

  out.width_ = working.width();
  out.height_ = working.height();
  out.rgbImage_ = std::move(working);

  const std::size_t count = static_cast<std::size_t>(out.width_) * out.height_;
  out.labL_.resize(count);
  out.labA_.resize(count);
  out.labB_.resize(count);
  out.alpha_.resize(count);

  for (int y = 0; y < out.height_; ++y) {
    const auto* row = reinterpret_cast<const QRgb*>(out.rgbImage_.constScanLine(y));
    const std::size_t rowOff = static_cast<std::size_t>(y) * out.width_;
    for (int x = 0; x < out.width_; ++x) {
      int r = 0;
      int g = 0;
      int b = 0;
      int a = 0;
      unpremultiplyRgb(row[x], r, g, b, a);
      const LabColor lab = srgbToLab(r, g, b);
      const std::size_t idx = rowOff + static_cast<std::size_t>(x);
      out.labL_[idx] = lab.l;
      out.labA_[idx] = lab.a;
      out.labB_[idx] = lab.b;
      out.alpha_[idx] = static_cast<std::uint8_t>(a);
    }
  }

  return out;
}

QImage ColorRangePreparedImage::computeMask(const ColorRangeParams& params) const {
  if (!isValid()) {
    return {};
  }

  QImage mask(width_, height_, QImage::Format_Grayscale8);
  const float invW = 1.0f / static_cast<float>(std::max(1, width_ - 1));
  const float invH = 1.0f / static_cast<float>(std::max(1, height_ - 1));

  for (int y = 0; y < height_; ++y) {
    const auto* rgbRow = reinterpret_cast<const QRgb*>(rgbImage_.constScanLine(y));
    std::uint8_t* dstRow = mask.scanLine(y);
    const std::size_t rowOff = static_cast<std::size_t>(y) * width_;
    const float normY = y * invH;

    for (int x = 0; x < width_; ++x) {
      const std::size_t idx = rowOff + static_cast<std::size_t>(x);
      int r = 0;
      int g = 0;
      int b = 0;
      int a = 0;
      unpremultiplyRgb(rgbRow[x], r, g, b, a);
      const LabColor lab{labL_[idx], labA_[idx], labB_[idx]};
      dstRow[x] = evaluatePixelAlphaByte(r, g, b, a, lab, x * invW, normY, params);
    }
  }

  return mask;
}

QImage ColorRangePreparedImage::renderPreview(
    const QImage& mask,
    ColorRangePreviewMode previewMode) const {
  if (!isValid() || mask.isNull() || mask.size() != QSize(width_, height_) ||
      previewMode == ColorRangePreviewMode::None) {
    return {};
  }

  QImage out(width_, height_, QImage::Format_ARGB32_Premultiplied);
  for (int y = 0; y < height_; ++y) {
    const auto* rgbRow = reinterpret_cast<const QRgb*>(rgbImage_.constScanLine(y));
    const std::uint8_t* mRow = mask.constScanLine(y);
    auto* dstRow = reinterpret_cast<QRgb*>(out.scanLine(y));

    switch (previewMode) {
      case ColorRangePreviewMode::Grayscale:
        for (int x = 0; x < width_; ++x) {
          const int m = mRow[x];
          dstRow[x] = qRgba(m, m, m, 255);
        }
        break;
      case ColorRangePreviewMode::BlackMatte:
        for (int x = 0; x < width_; ++x) {
          int r = 0, g = 0, b = 0, a = 0;
          unpremultiplyRgb(rgbRow[x], r, g, b, a);
          const int m = mRow[x];
          dstRow[x] = qRgba((r * m + 127) / 255, (g * m + 127) / 255, (b * m + 127) / 255, 255);
        }
        break;
      case ColorRangePreviewMode::WhiteMatte:
        for (int x = 0; x < width_; ++x) {
          int r = 0, g = 0, b = 0, a = 0;
          unpremultiplyRgb(rgbRow[x], r, g, b, a);
          const int m = mRow[x];
          const int invM = 255 - m;
          dstRow[x] = qRgba(
              (r * m + 255 * invM + 127) / 255,
              (g * m + 255 * invM + 127) / 255,
              (b * m + 255 * invM + 127) / 255,
              255);
        }
        break;
      case ColorRangePreviewMode::QuickMask:
        for (int x = 0; x < width_; ++x) {
          int r = 0, g = 0, b = 0, a = 0;
          unpremultiplyRgb(rgbRow[x], r, g, b, a);
          // Unselected pixels (255 - m) receive Photoshop's 50% translucent rubylith red overlay
          const int unSel = 255 - mRow[x];
          const int overlayA = (unSel * 128 + 127) / 255;
          const int keep = 255 - overlayA;
          dstRow[x] = qRgba(
              (r * keep + 255 * overlayA + 127) / 255,
              (g * keep + 127) / 255,
              (b * keep + 127) / 255,
              255);
        }
        break;
      case ColorRangePreviewMode::None:
        break;
    }
  }

  return out;
}

QImage computeColorRangeMaskFullRes(const QImage& sourceImage, const ColorRangeParams& params) {
  if (sourceImage.isNull() || sourceImage.width() <= 0 || sourceImage.height() <= 0) {
    return {};
  }

  const QImage src = (sourceImage.format() == QImage::Format_ARGB32_Premultiplied)
                         ? sourceImage
                         : sourceImage.convertToFormat(QImage::Format_ARGB32_Premultiplied);
  const int w = src.width();
  const int h = src.height();
  QImage mask(w, h, QImage::Format_Grayscale8);
  // Pre-detach before parallel workers write scanlines
  (void)mask.scanLine(0);

  // Warm up static LUTs on calling thread before spawning workers
  (void)srgbToLab(128, 128, 128);

  const float invW = 1.0f / static_cast<float>(std::max(1, w - 1));
  const float invH = 1.0f / static_cast<float>(std::max(1, h - 1));

  auto processRows = [&](int yStart, int yEnd) {
    for (int y = yStart; y < yEnd; ++y) {
      const auto* rgbRow = reinterpret_cast<const QRgb*>(src.constScanLine(y));
      std::uint8_t* dstRow = mask.scanLine(y);
      const float normY = y * invH;
      for (int x = 0; x < w; ++x) {
        int r = 0;
        int g = 0;
        int b = 0;
        int a = 0;
        unpremultiplyRgb(rgbRow[x], r, g, b, a);
        const LabColor lab = srgbToLab(r, g, b);
        dstRow[x] = evaluatePixelAlphaByte(r, g, b, a, lab, x * invW, normY, params);
      }
    }
  };

  const unsigned int hw = std::thread::hardware_concurrency();
  const int threads =
      (static_cast<std::int64_t>(w) * h >= 65536) ? std::clamp(static_cast<int>(hw == 0 ? 4 : hw), 1, 8) : 1;

  if (threads <= 1) {
    processRows(0, h);
  } else {
    std::vector<std::thread> workers;
    workers.reserve(static_cast<std::size_t>(threads - 1));
    for (int t = 1; t < threads; ++t) {
      const int s = (h * t) / threads;
      const int e = (h * (t + 1)) / threads;
      workers.emplace_back([&, s, e]() { processRows(s, e); });
    }
    processRows(0, h / threads);
    for (auto& th : workers) {
      th.join();
    }
  }

  return mask;
}

ColorRangeSample makeColorRangeSample(const QImage& sourceImage, const QPointF& imagePoint) {
  ColorRangeSample sample;
  if (sourceImage.isNull() || sourceImage.width() <= 0 || sourceImage.height() <= 0) {
    return sample;
  }
  const int x = std::clamp(static_cast<int>(std::floor(imagePoint.x())), 0, sourceImage.width() - 1);
  const int y = std::clamp(static_cast<int>(std::floor(imagePoint.y())), 0, sourceImage.height() - 1);
  const QColor c = sourceImage.pixelColor(x, y);
  sample.color = QColor(c.red(), c.green(), c.blue());
  sample.lab = srgbToLab(c.red(), c.green(), c.blue());
  sample.normalizedPos = QPointF(
      static_cast<double>(x) / std::max(1, sourceImage.width() - 1),
      static_cast<double>(y) / std::max(1, sourceImage.height() - 1));
  return sample;
}

}  // namespace xuandu
