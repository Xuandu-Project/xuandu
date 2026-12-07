#pragma once

#include <QColor>
#include <QImage>
#include <QPointF>

#include <cstdint>
#include <vector>

#include "pages/painting-restoration/PaintingTypes.h"

namespace xuandu {

struct LabColor {
  float l = 0.0f;  // [0..100]
  float a = 0.0f;  // ~[-128..127]
  float b = 0.0f;  // ~[-128..127]
};

struct ColorRangeSample {
  QColor color;
  LabColor lab;
  QPointF normalizedPos;  // [0..1] x [0..1] for resolution-independent localized clusters
};

struct ColorRangeParams {
  ColorRangeMode mode = ColorRangeMode::SampledColors;
  int fuzziness = 40;              // SampledColors: [0..200]; Tonal: [0..100]
  bool localizedClusters = false;  // SampledColors spatial clustering
  int clusterRangePct = 100;       // Localized Color Clusters Range: [0..100]%
  int highlightRangeMin = 190;     // Highlights lower luminance bound [0..255]
  int shadowRangeMax = 65;         // Shadows upper luminance bound [0..255]
  int midtoneRangeMin = 85;        // Midtones lower luminance bound [0..255]
  int midtoneRangeMax = 170;       // Midtones upper luminance bound [0..255]
  bool invert = false;

  std::vector<ColorRangeSample> samples;
  std::vector<ColorRangeSample> excludedSamples;
};

// Converts sRGB (0..255) to perceptual CIE L*a*b* (D65).
LabColor srgbToLab(int r, int g, int b);

// Precomputed Lab / RGB cache for 60 FPS interactive slider & eyedropper updates in the dialog.
class ColorRangePreparedImage {
 public:
  ColorRangePreparedImage() = default;

  static ColorRangePreparedImage build(const QImage& source, int maxEdgePx = 640);

  bool isValid() const { return width_ > 0 && height_ > 0; }
  int width() const { return width_; }
  int height() const { return height_; }
  const QImage& previewRgbImage() const { return rgbImage_; }

  // Computes an 8-bit grayscale selection mask matching this prepared image's dimensions (< 2 ms).
  QImage computeMask(const ColorRangeParams& params) const;

  // Renders the dialog thumbnail or main-canvas live preview overlay (Grayscale/Matte/QuickMask).
  QImage renderPreview(const QImage& mask, ColorRangePreviewMode previewMode) const;

 private:
  int width_ = 0;
  int height_ = 0;
  QImage rgbImage_;  // Format_ARGB32_Premultiplied
  std::vector<float> labL_;
  std::vector<float> labA_;
  std::vector<float> labB_;
  std::vector<std::uint8_t> alpha_;
};

// Computes a full-resolution 8-bit grayscale selection mask (multi-threaded) on `sourceImage`.
QImage computeColorRangeMaskFullRes(const QImage& sourceImage, const ColorRangeParams& params);

// Helper creating a ColorRangeSample from an image coordinate (clamped to image bounds).
ColorRangeSample makeColorRangeSample(const QImage& sourceImage, const QPointF& imagePoint);

}  // namespace xuandu
