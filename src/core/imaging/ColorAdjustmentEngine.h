#pragma once

#include <QColor>
#include <QImage>
#include <QJsonObject>
#include <QPointF>
#include <QString>

#include <array>
#include <cstdint>
#include <vector>

#include "core/imaging/ColorManagement.h"

namespace xuandu {

struct CmykColor {
  double c = 0.0;  // 0.0 .. 100.0 (%)
  double m = 0.0;  // 0.0 .. 100.0 (%)
  double y = 0.0;  // 0.0 .. 100.0 (%)
  double k = 0.0;  // 0.0 .. 100.0 (%)
};

struct HsbColor {
  double h = 0.0;  // 0.0 .. 360.0 (degrees)
  double s = 0.0;  // 0.0 .. 100.0 (%)
  double b = 0.0;  // 0.0 .. 100.0 (%)
};

enum class EyedropperSampleSize {
  Point1x1 = 1,
  Average3x3 = 3,
  Average5x5 = 5,
  Average11x11 = 11,
};

enum class ColorAdjustmentType {
  BrightnessContrast,
  Curves,
  HueSaturation,
  SelectiveColor,
};

// 1. Photoshop-style Brightness / Contrast parameters
struct BrightnessContrastParams {
  int brightness = 0;   // -150 .. +150
  int contrast = 0;     // -50 .. +100
  bool useLegacy = false;

  bool isIdentity() const noexcept { return brightness == 0 && contrast == 0; }
  bool operator==(const BrightnessContrastParams& o) const noexcept {
    return brightness == o.brightness && contrast == o.contrast && useLegacy == o.useLegacy;
  }
  bool operator!=(const BrightnessContrastParams& o) const noexcept { return !(*this == o); }
};

// 2. Photoshop-style Curves parameters (RGB composite + R, G, B individual channels)
enum class CurveChannel {
  Rgb = 0,
  Red = 1,
  Green = 2,
  Blue = 3,
};

struct CurvePoint {
  int x = 0;  // Input  0..255
  int y = 0;  // Output 0..255

  bool operator==(const CurvePoint& o) const noexcept { return x == o.x && y == o.y; }
  bool operator!=(const CurvePoint& o) const noexcept { return !(*this == o); }
};

struct CurvesParams {
  std::array<std::vector<CurvePoint>, 4> channels = {{
      {{0, 0}, {255, 255}},
      {{0, 0}, {255, 255}},
      {{0, 0}, {255, 255}},
      {{0, 0}, {255, 255}},
  }};

  const std::vector<CurvePoint>& points(CurveChannel ch) const noexcept {
    return channels[static_cast<std::size_t>(ch)];
  }
  std::vector<CurvePoint>& points(CurveChannel ch) noexcept {
    return channels[static_cast<std::size_t>(ch)];
  }
  bool isChannelIdentity(CurveChannel ch) const noexcept;
  bool isIdentity() const noexcept;
  bool operator==(const CurvesParams& o) const noexcept { return channels == o.channels; }
  bool operator!=(const CurvesParams& o) const noexcept { return !(*this == o); }
};

// 3. Photoshop-style Hue / Saturation parameters (Master + 6 chromatic ranges)
enum class HueSatChannel {
  Master = 0,
  Reds = 1,
  Yellows = 2,
  Greens = 3,
  Cyans = 4,
  Blues = 5,
  Magentas = 6,
};

struct HueSatChannelValues {
  int hue = 0;         // -180 .. +180
  int saturation = 0;  // -100 .. +100
  int lightness = 0;   // -100 .. +100

  bool isIdentity() const noexcept { return hue == 0 && saturation == 0 && lightness == 0; }
  bool operator==(const HueSatChannelValues& o) const noexcept {
    return hue == o.hue && saturation == o.saturation && lightness == o.lightness;
  }
  bool operator!=(const HueSatChannelValues& o) const noexcept { return !(*this == o); }
};

struct HueSaturationParams {
  std::array<HueSatChannelValues, 7> channels = {};

  const HueSatChannelValues& channel(HueSatChannel ch) const noexcept {
    return channels[static_cast<std::size_t>(ch)];
  }
  HueSatChannelValues& channel(HueSatChannel ch) noexcept {
    return channels[static_cast<std::size_t>(ch)];
  }
  bool isIdentity() const noexcept;
  bool operator==(const HueSaturationParams& o) const noexcept { return channels == o.channels; }
  bool operator!=(const HueSaturationParams& o) const noexcept { return !(*this == o); }
};

// 4. Photoshop-style Selective Color parameters (9 color channels, Relative / Absolute)
enum class SelectiveColorChannel {
  Reds = 0,
  Yellows = 1,
  Greens = 2,
  Cyans = 3,
  Blues = 4,
  Magentas = 5,
  Whites = 6,
  Neutrals = 7,
  Blacks = 8,
};

struct SelectiveColorChannelValues {
  int cyan = 0;     // -100 .. +100 (%)
  int magenta = 0;  // -100 .. +100 (%)
  int yellow = 0;   // -100 .. +100 (%)
  int black = 0;    // -100 .. +100 (%)

  bool isIdentity() const noexcept {
    return cyan == 0 && magenta == 0 && yellow == 0 && black == 0;
  }
  bool operator==(const SelectiveColorChannelValues& o) const noexcept {
    return cyan == o.cyan && magenta == o.magenta && yellow == o.yellow && black == o.black;
  }
  bool operator!=(const SelectiveColorChannelValues& o) const noexcept { return !(*this == o); }
};

struct SelectiveColorParams {
  std::array<SelectiveColorChannelValues, 9> channels = {};
  bool absolute = false;  // false = Relative (PS default), true = Absolute

  const SelectiveColorChannelValues& channel(SelectiveColorChannel ch) const noexcept {
    return channels[static_cast<std::size_t>(ch)];
  }
  SelectiveColorChannelValues& channel(SelectiveColorChannel ch) noexcept {
    return channels[static_cast<std::size_t>(ch)];
  }
  bool isIdentity() const noexcept;
  bool operator==(const SelectiveColorParams& o) const noexcept {
    return channels == o.channels && absolute == o.absolute;
  }
  bool operator!=(const SelectiveColorParams& o) const noexcept { return !(*this == o); }
};

// Single non-destructive adjustment layer in the calibration stack.
struct ColorAdjustmentLayer {
  QString id;
  QString name;
  ColorAdjustmentType type = ColorAdjustmentType::BrightnessContrast;
  bool enabled = true;
  int opacity = 100;  // 0 .. 100 (%)

  BrightnessContrastParams brightnessContrast;
  CurvesParams curves;
  HueSaturationParams hueSaturation;
  SelectiveColorParams selectiveColor;

  bool isIdentity() const noexcept;
  bool operator==(const ColorAdjustmentLayer& o) const noexcept;
  bool operator!=(const ColorAdjustmentLayer& o) const noexcept { return !(*this == o); }
};

// Ordered stack of non-destructive adjustment layers (evaluated index 0 -> back).
struct ColorAdjustmentStack {
  std::vector<ColorAdjustmentLayer> layers;
  bool previewEnabled = true;

  bool hasActiveEffect() const noexcept;
  bool operator==(const ColorAdjustmentStack& o) const noexcept {
    return previewEnabled == o.previewEnabled && layers == o.layers;
  }
  bool operator!=(const ColorAdjustmentStack& o) const noexcept { return !(*this == o); }
};

// Fixed canvas sampler pin used for official color-card verification (e.g. #1 色卡a .. #4 色卡d).
struct ColorSamplerPoint {
  int index = 1;
  QString label;
  QPointF imagePos;
  bool hasTarget = false;
  CmykColor targetCmyk;
  HsbColor targetHsb;
  QColor targetDisplayColor;
};

struct SampledColorReading {
  bool valid = false;
  QPointF imagePos;
  QColor beforeRgb;
  QColor afterRgb;
  CmykColor beforeCmyk;
  CmykColor afterCmyk;
  HsbColor beforeHsb;
  HsbColor afterHsb;

  // Target comparison (valid when ColorSamplerPoint::hasTarget is true)
  bool hasTarget = false;
  double maxCmykDeltaPct = 0.0;
  double maxHsbSbDeltaPct = 0.0;
  double hueDeltaDeg = 0.0;
  bool withinTolerance = false;
};

// Human-readable localized names
QString colorAdjustmentTypeName(ColorAdjustmentType type);
QString curveChannelName(CurveChannel ch);
QString hueSatChannelName(HueSatChannel ch);
QString selectiveColorChannelName(SelectiveColorChannel ch);

// Color space conversions
HsbColor rgbToHsb(std::uint8_t r, std::uint8_t g, std::uint8_t b);
QColor hsbToRgb(const HsbColor& hsb);
CmykColor rgbToCmyk(std::uint8_t r, std::uint8_t g, std::uint8_t b);
QColor cmykToPreviewRgb(const CmykColor& cmyk);

// Curve spline LUT builder (monotone Fritsch-Carlson cubic Hermite spline -> 256 values in [0, 1])
std::array<float, 256> evaluateCurveLut(const std::vector<CurvePoint>& controlPoints);

// Exact single-pixel evaluation (used for Eyedropper / Color Card verification and LUT building)
void applyColorAdjustmentStackToRgb(
    float r,
    float g,
    float b,
    const ColorAdjustmentStack& stack,
    float& outR,
    float& outG,
    float& outB);

QColor applyColorAdjustmentStackToColor(const QColor& rgb, const ColorAdjustmentStack& stack);

// Builds a 33x33x33 3D LUT for real-time 60 FPS GPU & CPU viewport preview.
// Returns inactive DisplayColorLut when stack has no active effect.
DisplayColorLut buildColorAdjustmentLut(const ColorAdjustmentStack& stack);

// Applies the adjustment stack directly in-place to a premultiplied ARGB32 QImage (multi-threaded).
void applyColorAdjustmentStackToPremulImage(QImage& image, const ColorAdjustmentStack& stack);

// Computes a 256-bin luminance histogram (0..255) from a premultiplied ARGB32 image.
std::array<int, 256> computeLuminanceHistogram(const QImage& image);

// Evaluates a SampledColorReading from an unadjusted RGB sample, active adjustment stack, and optional target.
SampledColorReading evaluateSampledColorReading(
    const QColor& rawRgb,
    const QPointF& imagePos,
    const ColorAdjustmentStack& stack,
    const ColorSamplerPoint* targetPoint = nullptr,
    double tolerancePct = 2.0);

// Creates a default Photoshop manual calibration stack (Curves + Brightness/Contrast + Hue/Sat + Selective Color).
ColorAdjustmentStack createStandardCalibrationStack();

// JSON preset serialization for saving & reusing calibration stacks across scan batches.
QJsonObject serializeColorAdjustmentStack(const ColorAdjustmentStack& stack);
bool deserializeColorAdjustmentStack(
    const QJsonObject& obj,
    ColorAdjustmentStack& outStack,
    QString* outError = nullptr);

}  // namespace xuandu
