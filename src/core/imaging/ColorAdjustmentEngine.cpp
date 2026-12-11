#include "core/imaging/ColorAdjustmentEngine.h"

#include <QJsonArray>
#include <QUuid>

#include <algorithm>
#include <cmath>
#include <limits>

#include "core/threading/ParallelFor.h"

namespace xuandu {

namespace {

inline float clamp01(float v) noexcept {
  return std::clamp(v, 0.0f, 1.0f);
}

inline std::uint8_t floatToByte(float v) noexcept {
  return static_cast<std::uint8_t>(std::lround(clamp01(v) * 255.0f));
}

// Converts straight RGB [0,1] -> HSL (H in [0,360), S in [0,1], L in [0,1])
void rgbToHsl(float r, float g, float b, float& h, float& s, float& l) noexcept {
  const float maxC = std::max({r, g, b});
  const float minC = std::min({r, g, b});
  const float delta = maxC - minC;
  l = 0.5f * (maxC + minC);

  if (delta <= 1e-6f) {
    h = 0.0f;
    s = 0.0f;
    return;
  }

  s = (l <= 0.5f) ? (delta / std::max(maxC + minC, 1e-6f))
                  : (delta / std::max(2.0f - maxC - minC, 1e-6f));

  if (maxC == r) {
    h = 60.0f * std::fmod((g - b) / delta, 6.0f);
  } else if (maxC == g) {
    h = 60.0f * (((b - r) / delta) + 2.0f);
  } else {
    h = 60.0f * (((r - g) / delta) + 4.0f);
  }
  if (h < 0.0f) {
    h += 360.0f;
  }
}

void hslToRgb(float h, float s, float l, float& r, float& g, float& b) noexcept {
  h = std::fmod(h, 360.0f);
  if (h < 0.0f) {
    h += 360.0f;
  }
  s = clamp01(s);
  l = clamp01(l);

  const float c = (1.0f - std::abs(2.0f * l - 1.0f)) * s;
  const float x = c * (1.0f - std::abs(std::fmod(h / 60.0f, 2.0f) - 1.0f));
  const float m = l - 0.5f * c;

  float rp = 0.0f;
  float gp = 0.0f;
  float bp = 0.0f;
  if (h < 60.0f) {
    rp = c;
    gp = x;
  } else if (h < 120.0f) {
    rp = x;
    gp = c;
  } else if (h < 180.0f) {
    gp = c;
    bp = x;
  } else if (h < 240.0f) {
    gp = x;
    bp = c;
  } else if (h < 300.0f) {
    rp = x;
    bp = c;
  } else {
    rp = c;
    bp = x;
  }
  r = clamp01(rp + m);
  g = clamp01(gp + m);
  b = clamp01(bp + m);
}

// Evaluates a single channel under Photoshop Brightness/Contrast (modern non-clipping & legacy).
float evalBrightnessContrastChannel(float v, const BrightnessContrastParams& p) noexcept {
  if (p.isIdentity()) {
    return v;
  }

  if (p.useLegacy) {
    // Classic linear Photoshop Brightness/Contrast
    const float bOffset = static_cast<float>(std::clamp(p.brightness, -150, 150)) / 255.0f;
    float out = clamp01(v + bOffset);
    const float cNorm = static_cast<float>(std::clamp(p.contrast, -50, 100)) / 100.0f;
    const float slope = (cNorm >= 0.0f) ? (1.0f / std::max(0.05f, 1.0f - cNorm * 0.85f))
                                        : (1.0f + cNorm * 0.85f);
    return clamp01((out - 0.5f) * slope + 0.5f);
  }

  // Modern Photoshop-style Brightness/Contrast:
  // Brightness lifts/lowers midtones smoothly without hard-clipping highlights/shadows.
  float out = v;
  if (p.brightness != 0) {
    const float b = static_cast<float>(std::clamp(p.brightness, -150, 150)) / 150.0f;
    // Smooth midtone curve + subtle endpoint lift matching Photoshop CC Brightness slider
    const float midCurve = b * 0.32f * 4.0f * out * (1.0f - out);
    const float linearLift = b * 0.14f;
    out = clamp01(out + midCurve + linearLift * (b > 0.0f ? (1.0f - out * 0.35f) : (0.65f + out * 0.35f)));
  }

  if (p.contrast != 0) {
    const float c = static_cast<float>(std::clamp(p.contrast, -50, 100)) / 100.0f;
    if (c > 0.0f) {
      // Smooth cosine S-curve centered at 0.5 (never harshly clips black/white)
      constexpr float kPi = 3.14159265358979323846f;
      const float sCurve = 0.5f - 0.5f * std::cos(kPi * out);
      out = clamp01(out + (sCurve - out) * (c * 0.72f));
    } else {
      // Negative contrast gently pulls toward mid-gray 0.5
      out = clamp01(out + (0.5f - out) * (-c * 0.65f));
    }
  }
  return out;
}

float sampleLut256(const std::array<float, 256>& lut, float v) noexcept {
  const float scaled = clamp01(v) * 255.0f;
  const int idx0 = std::clamp(static_cast<int>(scaled), 0, 255);
  const int idx1 = std::min(idx0 + 1, 255);
  const float frac = scaled - static_cast<float>(idx0);
  return lut[static_cast<std::size_t>(idx0)] * (1.0f - frac) +
         lut[static_cast<std::size_t>(idx1)] * frac;
}

struct CompiledLayer {
  ColorAdjustmentType type = ColorAdjustmentType::BrightnessContrast;
  float opacity = 1.0f;

  // Brightness/Contrast
  BrightnessContrastParams bc;

  // Curves (256-entry precomputed LUTs)
  bool curvesRgbActive = false;
  bool curvesRedActive = false;
  bool curvesGreenActive = false;
  bool curvesBlueActive = false;
  std::array<float, 256> lutRgb{};
  std::array<float, 256> lutR{};
  std::array<float, 256> lutG{};
  std::array<float, 256> lutB{};

  // Hue/Saturation
  HueSaturationParams hs;

  // Selective Color
  SelectiveColorParams sc;
};

std::vector<CompiledLayer> compileStack(const ColorAdjustmentStack& stack) {
  std::vector<CompiledLayer> compiled;
  if (!stack.previewEnabled) {
    return compiled;
  }
  compiled.reserve(stack.layers.size());
  for (const ColorAdjustmentLayer& layer : stack.layers) {
    if (!layer.enabled || layer.opacity <= 0 || layer.isIdentity()) {
      continue;
    }
    CompiledLayer cl;
    cl.type = layer.type;
    cl.opacity = std::clamp(static_cast<float>(layer.opacity) / 100.0f, 0.0f, 1.0f);
    switch (layer.type) {
      case ColorAdjustmentType::BrightnessContrast:
        cl.bc = layer.brightnessContrast;
        break;
      case ColorAdjustmentType::Curves:
        cl.curvesRgbActive = !layer.curves.isChannelIdentity(CurveChannel::Rgb);
        cl.curvesRedActive = !layer.curves.isChannelIdentity(CurveChannel::Red);
        cl.curvesGreenActive = !layer.curves.isChannelIdentity(CurveChannel::Green);
        cl.curvesBlueActive = !layer.curves.isChannelIdentity(CurveChannel::Blue);
        if (cl.curvesRgbActive) {
          cl.lutRgb = evaluateCurveLut(layer.curves.points(CurveChannel::Rgb));
        }
        if (cl.curvesRedActive) {
          cl.lutR = evaluateCurveLut(layer.curves.points(CurveChannel::Red));
        }
        if (cl.curvesGreenActive) {
          cl.lutG = evaluateCurveLut(layer.curves.points(CurveChannel::Green));
        }
        if (cl.curvesBlueActive) {
          cl.lutB = evaluateCurveLut(layer.curves.points(CurveChannel::Blue));
        }
        break;
      case ColorAdjustmentType::HueSaturation:
        cl.hs = layer.hueSaturation;
        break;
      case ColorAdjustmentType::SelectiveColor:
        cl.sc = layer.selectiveColor;
        break;
    }
    compiled.push_back(std::move(cl));
  }
  return compiled;
}

void applyHueSaturationValues(
    float& r,
    float& g,
    float& b,
    float hueDeltaDeg,
    float satDelta,
    float lightDelta) noexcept {
  if (std::abs(hueDeltaDeg) < 1e-5f && std::abs(satDelta) < 1e-5f && std::abs(lightDelta) < 1e-5f) {
    return;
  }
  float h = 0.0f;
  float s = 0.0f;
  float l = 0.0f;
  rgbToHsl(r, g, b, h, s, l);

  h = std::fmod(h + hueDeltaDeg, 360.0f);
  if (h < 0.0f) {
    h += 360.0f;
  }

  if (satDelta < 0.0f) {
    s = clamp01(s * (1.0f + satDelta));
  } else if (satDelta > 0.0f) {
    // Photoshop-style saturation boost (scales more gently near 0 and 1)
    s = clamp01(s + (1.0f - s) * satDelta * std::min(1.0f, s * 2.5f + 0.15f));
  }

  hslToRgb(h, s, l, r, g, b);

  // Photoshop applies Lightness as a blend toward white (+L) or black (-L)
  if (lightDelta > 0.0f) {
    r = clamp01(r + (1.0f - r) * lightDelta);
    g = clamp01(g + (1.0f - g) * lightDelta);
    b = clamp01(b + (1.0f - b) * lightDelta);
  } else if (lightDelta < 0.0f) {
    const float k = 1.0f + lightDelta;
    r = clamp01(r * k);
    g = clamp01(g * k);
    b = clamp01(b * k);
  }
}

void applyHueSaturationLayer(float& r, float& g, float& b, const HueSaturationParams& p) noexcept {
  // 1. Apply Master channel first
  const HueSatChannelValues& master = p.channel(HueSatChannel::Master);
  if (!master.isIdentity()) {
    applyHueSaturationValues(
        r,
        g,
        b,
        static_cast<float>(master.hue),
        static_cast<float>(master.saturation) / 100.0f,
        static_cast<float>(master.lightness) / 100.0f);
  }

  // 2. Accumulate weighted chromatic channels (Reds=0, Yellows=60, Greens=120, Cyans=180, Blues=240, Magentas=300)
  float h = 0.0f;
  float s = 0.0f;
  float l = 0.0f;
  rgbToHsl(r, g, b, h, s, l);
  if (s <= 1e-4f) {
    return;
  }
  const float satGate = std::clamp(s / 0.04f, 0.0f, 1.0f);

  static constexpr std::array<float, 6> kCenters = {0.0f, 60.0f, 120.0f, 180.0f, 240.0f, 300.0f};
  float totalHue = 0.0f;
  float totalSat = 0.0f;
  float totalLight = 0.0f;
  bool anyActive = false;

  for (int i = 0; i < 6; ++i) {
    const HueSatChannelValues& ch = p.channels[static_cast<std::size_t>(i + 1)];
    if (ch.isIdentity()) {
      continue;
    }
    float dist = std::abs(h - kCenters[static_cast<std::size_t>(i)]);
    if (dist > 180.0f) {
      dist = 360.0f - dist;
    }
    float w = 0.0f;
    if (dist <= 15.0f) {
      w = 1.0f;
    } else if (dist < 45.0f) {
      w = (45.0f - dist) / 30.0f;
    }
    w *= satGate;
    if (w > 1e-5f) {
      totalHue += static_cast<float>(ch.hue) * w;
      totalSat += (static_cast<float>(ch.saturation) / 100.0f) * w;
      totalLight += (static_cast<float>(ch.lightness) / 100.0f) * w;
      anyActive = true;
    }
  }

  if (anyActive) {
    applyHueSaturationValues(
        r,
        g,
        b,
        totalHue,
        std::clamp(totalSat, -1.0f, 1.0f),
        std::clamp(totalLight, -1.0f, 1.0f));
  }
}

void applySelectiveColorLayer(float& r, float& g, float& b, const SelectiveColorParams& p) noexcept {
  const float maxC = std::max({r, g, b});
  const float minC = std::min({r, g, b});
  const float midC = r + g + b - maxC - minC;

  // Photoshop-accurate channel membership weights in [0, 1]
  std::array<float, 9> weights{};
  weights[static_cast<std::size_t>(SelectiveColorChannel::Reds)] =
      (maxC == r) ? std::max(0.0f, maxC - midC) : 0.0f;
  weights[static_cast<std::size_t>(SelectiveColorChannel::Yellows)] =
      (minC == b) ? std::max(0.0f, midC - minC) : 0.0f;
  weights[static_cast<std::size_t>(SelectiveColorChannel::Greens)] =
      (maxC == g) ? std::max(0.0f, maxC - midC) : 0.0f;
  weights[static_cast<std::size_t>(SelectiveColorChannel::Cyans)] =
      (minC == r) ? std::max(0.0f, midC - minC) : 0.0f;
  weights[static_cast<std::size_t>(SelectiveColorChannel::Blues)] =
      (maxC == b) ? std::max(0.0f, maxC - midC) : 0.0f;
  weights[static_cast<std::size_t>(SelectiveColorChannel::Magentas)] =
      (minC == g) ? std::max(0.0f, midC - minC) : 0.0f;
  weights[static_cast<std::size_t>(SelectiveColorChannel::Whites)] =
      (minC > 0.5f) ? (minC - 0.5f) * 2.0f : 0.0f;
  weights[static_cast<std::size_t>(SelectiveColorChannel::Neutrals)] =
      std::max(0.0f, 1.0f - (std::abs(maxC - 0.5f) + std::abs(minC - 0.5f)));
  weights[static_cast<std::size_t>(SelectiveColorChannel::Blacks)] =
      (maxC < 0.5f) ? (0.5f - maxC) * 2.0f : 0.0f;

  float deltaR = 0.0f;
  float deltaG = 0.0f;
  float deltaB = 0.0f;

  auto accumulateComponent = [&](float compVal, float w, float inkSlider, float blackSlider) -> float {
    const float ink = 1.0f - compVal;
    float deltaInk = 0.0f;
    if (p.absolute) {
      deltaInk = w * (inkSlider + blackSlider);
    } else {
      // Relative: changes existing ink proportionally (ink * (1 + k) * (1 + s) - ink)
      deltaInk = w * ink * (inkSlider + blackSlider + inkSlider * blackSlider);
    }
    deltaInk = std::clamp(deltaInk, -w, w);
    return -deltaInk;
  };

  for (std::size_t i = 0; i < 9; ++i) {
    const float w = weights[i];
    if (w <= 1e-5f) {
      continue;
    }
    const SelectiveColorChannelValues& ch = p.channels[i];
    if (ch.isIdentity()) {
      continue;
    }
    const float c = static_cast<float>(std::clamp(ch.cyan, -100, 100)) / 100.0f;
    const float m = static_cast<float>(std::clamp(ch.magenta, -100, 100)) / 100.0f;
    const float y = static_cast<float>(std::clamp(ch.yellow, -100, 100)) / 100.0f;
    const float k = static_cast<float>(std::clamp(ch.black, -100, 100)) / 100.0f;

    deltaR += accumulateComponent(r, w, c, k);
    deltaG += accumulateComponent(g, w, m, k);
    deltaB += accumulateComponent(b, w, y, k);
  }

  r = clamp01(r + deltaR);
  g = clamp01(g + deltaG);
  b = clamp01(b + deltaB);
}

void evaluateCompiledStack(
    float r,
    float g,
    float b,
    const std::vector<CompiledLayer>& compiled,
    float& outR,
    float& outG,
    float& outB) noexcept {
  outR = clamp01(r);
  outG = clamp01(g);
  outB = clamp01(b);

  for (const CompiledLayer& cl : compiled) {
    float nr = outR;
    float ng = outG;
    float nb = outB;

    switch (cl.type) {
      case ColorAdjustmentType::BrightnessContrast:
        nr = evalBrightnessContrastChannel(nr, cl.bc);
        ng = evalBrightnessContrastChannel(ng, cl.bc);
        nb = evalBrightnessContrastChannel(nb, cl.bc);
        break;
      case ColorAdjustmentType::Curves:
        if (cl.curvesRgbActive) {
          nr = sampleLut256(cl.lutRgb, nr);
          ng = sampleLut256(cl.lutRgb, ng);
          nb = sampleLut256(cl.lutRgb, nb);
        }
        if (cl.curvesRedActive) {
          nr = sampleLut256(cl.lutR, nr);
        }
        if (cl.curvesGreenActive) {
          ng = sampleLut256(cl.lutG, ng);
        }
        if (cl.curvesBlueActive) {
          nb = sampleLut256(cl.lutB, nb);
        }
        break;
      case ColorAdjustmentType::HueSaturation:
        applyHueSaturationLayer(nr, ng, nb, cl.hs);
        break;
      case ColorAdjustmentType::SelectiveColor:
        applySelectiveColorLayer(nr, ng, nb, cl.sc);
        break;
    }

    if (cl.opacity < 1.0f) {
      const float op = cl.opacity;
      outR = outR * (1.0f - op) + nr * op;
      outG = outG * (1.0f - op) + ng * op;
      outB = outB * (1.0f - op) + nb * op;
    } else {
      outR = nr;
      outG = ng;
      outB = nb;
    }
  }
}

QString adjustmentTypeToKey(ColorAdjustmentType type) {
  switch (type) {
    case ColorAdjustmentType::BrightnessContrast:
      return QStringLiteral("brightness_contrast");
    case ColorAdjustmentType::Curves:
      return QStringLiteral("curves");
    case ColorAdjustmentType::HueSaturation:
      return QStringLiteral("hue_saturation");
    case ColorAdjustmentType::SelectiveColor:
      return QStringLiteral("selective_color");
  }
  return QStringLiteral("brightness_contrast");
}

bool adjustmentTypeFromKey(const QString& key, ColorAdjustmentType& outType) {
  if (key == QStringLiteral("brightness_contrast")) {
    outType = ColorAdjustmentType::BrightnessContrast;
    return true;
  }
  if (key == QStringLiteral("curves")) {
    outType = ColorAdjustmentType::Curves;
    return true;
  }
  if (key == QStringLiteral("hue_saturation")) {
    outType = ColorAdjustmentType::HueSaturation;
    return true;
  }
  if (key == QStringLiteral("selective_color")) {
    outType = ColorAdjustmentType::SelectiveColor;
    return true;
  }
  return false;
}

}  // namespace

bool CurvesParams::isChannelIdentity(CurveChannel ch) const noexcept {
  const auto& pts = points(ch);
  if (pts.size() != 2) {
    return false;
  }
  return pts[0].x == 0 && pts[0].y == 0 && pts[1].x == 255 && pts[1].y == 255;
}

bool CurvesParams::isIdentity() const noexcept {
  return isChannelIdentity(CurveChannel::Rgb) && isChannelIdentity(CurveChannel::Red) &&
         isChannelIdentity(CurveChannel::Green) && isChannelIdentity(CurveChannel::Blue);
}

bool HueSaturationParams::isIdentity() const noexcept {
  for (const auto& ch : channels) {
    if (!ch.isIdentity()) {
      return false;
    }
  }
  return true;
}

bool SelectiveColorParams::isIdentity() const noexcept {
  for (const auto& ch : channels) {
    if (!ch.isIdentity()) {
      return false;
    }
  }
  return true;
}

bool ColorAdjustmentLayer::isIdentity() const noexcept {
  switch (type) {
    case ColorAdjustmentType::BrightnessContrast:
      return brightnessContrast.isIdentity();
    case ColorAdjustmentType::Curves:
      return curves.isIdentity();
    case ColorAdjustmentType::HueSaturation:
      return hueSaturation.isIdentity();
    case ColorAdjustmentType::SelectiveColor:
      return selectiveColor.isIdentity();
  }
  return true;
}

bool ColorAdjustmentLayer::operator==(const ColorAdjustmentLayer& o) const noexcept {
  return id == o.id && name == o.name && type == o.type && enabled == o.enabled &&
         opacity == o.opacity && brightnessContrast == o.brightnessContrast &&
         curves == o.curves && hueSaturation == o.hueSaturation &&
         selectiveColor == o.selectiveColor;
}

bool ColorAdjustmentStack::hasActiveEffect() const noexcept {
  if (!previewEnabled) {
    return false;
  }
  for (const ColorAdjustmentLayer& layer : layers) {
    if (layer.enabled && layer.opacity > 0 && !layer.isIdentity()) {
      return true;
    }
  }
  return false;
}

QString colorAdjustmentTypeName(ColorAdjustmentType type) {
  switch (type) {
    case ColorAdjustmentType::BrightnessContrast:
      return QStringLiteral("亮度/对比度");
    case ColorAdjustmentType::Curves:
      return QStringLiteral("曲线");
    case ColorAdjustmentType::HueSaturation:
      return QStringLiteral("色相/饱和度");
    case ColorAdjustmentType::SelectiveColor:
      return QStringLiteral("可选颜色");
  }
  return QStringLiteral("亮度/对比度");
}

QString curveChannelName(CurveChannel ch) {
  switch (ch) {
    case CurveChannel::Rgb:
      return QStringLiteral("RGB");
    case CurveChannel::Red:
      return QStringLiteral("红");
    case CurveChannel::Green:
      return QStringLiteral("绿");
    case CurveChannel::Blue:
      return QStringLiteral("蓝");
  }
  return QStringLiteral("RGB");
}

QString hueSatChannelName(HueSatChannel ch) {
  switch (ch) {
    case HueSatChannel::Master:
      return QStringLiteral("全图");
    case HueSatChannel::Reds:
      return QStringLiteral("红色");
    case HueSatChannel::Yellows:
      return QStringLiteral("黄色");
    case HueSatChannel::Greens:
      return QStringLiteral("绿色");
    case HueSatChannel::Cyans:
      return QStringLiteral("青色");
    case HueSatChannel::Blues:
      return QStringLiteral("蓝色");
    case HueSatChannel::Magentas:
      return QStringLiteral("洋红");
  }
  return QStringLiteral("全图");
}

QString selectiveColorChannelName(SelectiveColorChannel ch) {
  switch (ch) {
    case SelectiveColorChannel::Reds:
      return QStringLiteral("红色");
    case SelectiveColorChannel::Yellows:
      return QStringLiteral("黄色");
    case SelectiveColorChannel::Greens:
      return QStringLiteral("绿色");
    case SelectiveColorChannel::Cyans:
      return QStringLiteral("青色");
    case SelectiveColorChannel::Blues:
      return QStringLiteral("蓝色");
    case SelectiveColorChannel::Magentas:
      return QStringLiteral("洋红");
    case SelectiveColorChannel::Whites:
      return QStringLiteral("白色");
    case SelectiveColorChannel::Neutrals:
      return QStringLiteral("中性色");
    case SelectiveColorChannel::Blacks:
      return QStringLiteral("黑色");
  }
  return QStringLiteral("红色");
}

HsbColor rgbToHsb(std::uint8_t r, std::uint8_t g, std::uint8_t b) {
  const double rf = r / 255.0;
  const double gf = g / 255.0;
  const double bf = b / 255.0;
  const double maxC = std::max({rf, gf, bf});
  const double minC = std::min({rf, gf, bf});
  const double delta = maxC - minC;

  HsbColor out;
  out.b = maxC * 100.0;
  out.s = (maxC > 1e-9) ? (delta / maxC) * 100.0 : 0.0;
  if (delta <= 1e-9) {
    out.h = 0.0;
  } else if (maxC == rf) {
    out.h = 60.0 * std::fmod((gf - bf) / delta, 6.0);
  } else if (maxC == gf) {
    out.h = 60.0 * (((bf - rf) / delta) + 2.0);
  } else {
    out.h = 60.0 * (((rf - gf) / delta) + 4.0);
  }
  if (out.h < 0.0) {
    out.h += 360.0;
  }
  return out;
}

QColor hsbToRgb(const HsbColor& hsb) {
  const double h = std::fmod(std::fmod(hsb.h, 360.0) + 360.0, 360.0);
  const double s = std::clamp(hsb.s, 0.0, 100.0) / 100.0;
  const double v = std::clamp(hsb.b, 0.0, 100.0) / 100.0;
  const double c = v * s;
  const double x = c * (1.0 - std::abs(std::fmod(h / 60.0, 2.0) - 1.0));
  const double m = v - c;

  double rp = 0.0;
  double gp = 0.0;
  double bp = 0.0;
  if (h < 60.0) {
    rp = c;
    gp = x;
  } else if (h < 120.0) {
    rp = x;
    gp = c;
  } else if (h < 180.0) {
    gp = c;
    bp = x;
  } else if (h < 240.0) {
    gp = x;
    bp = c;
  } else if (h < 300.0) {
    rp = x;
    bp = c;
  } else {
    rp = c;
    bp = x;
  }
  return QColor(
      static_cast<int>(std::lround(std::clamp(rp + m, 0.0, 1.0) * 255.0)),
      static_cast<int>(std::lround(std::clamp(gp + m, 0.0, 1.0) * 255.0)),
      static_cast<int>(std::lround(std::clamp(bp + m, 0.0, 1.0) * 255.0)));
}

CmykColor rgbToCmyk(std::uint8_t r, std::uint8_t g, std::uint8_t b) {
  CmykColor out;
  convertSrgbToCmyk(r, g, b, out.c, out.m, out.y, out.k);
  return out;
}

QColor cmykToPreviewRgb(const CmykColor& cmyk) {
  const double c = std::clamp(cmyk.c, 0.0, 100.0) / 100.0;
  const double m = std::clamp(cmyk.m, 0.0, 100.0) / 100.0;
  const double y = std::clamp(cmyk.y, 0.0, 100.0) / 100.0;
  const double k = std::clamp(cmyk.k, 0.0, 100.0) / 100.0;
  const int r = static_cast<int>(std::lround((1.0 - c) * (1.0 - k) * 255.0));
  const int g = static_cast<int>(std::lround((1.0 - m) * (1.0 - k) * 255.0));
  const int b = static_cast<int>(std::lround((1.0 - y) * (1.0 - k) * 255.0));
  return QColor(std::clamp(r, 0, 255), std::clamp(g, 0, 255), std::clamp(b, 0, 255));
}

std::array<float, 256> evaluateCurveLut(const std::vector<CurvePoint>& controlPoints) {
  std::array<float, 256> lut{};
  if (controlPoints.empty()) {
    for (int i = 0; i < 256; ++i) {
      lut[static_cast<std::size_t>(i)] = static_cast<float>(i) / 255.0f;
    }
    return lut;
  }

  std::vector<CurvePoint> pts;
  pts.reserve(controlPoints.size());
  for (const CurvePoint& p : controlPoints) {
    pts.push_back({std::clamp(p.x, 0, 255), std::clamp(p.y, 0, 255)});
  }
  std::sort(pts.begin(), pts.end(), [](const CurvePoint& a, const CurvePoint& b) {
    return a.x < b.x;
  });

  // Deduplicate identical x coordinates (keep last)
  std::vector<CurvePoint> uniq;
  uniq.reserve(pts.size());
  for (const CurvePoint& p : pts) {
    if (!uniq.empty() && uniq.back().x == p.x) {
      uniq.back().y = p.y;
    } else {
      uniq.push_back(p);
    }
  }

  const std::size_t n = uniq.size();
  if (n == 1) {
    const float val = static_cast<float>(uniq[0].y) / 255.0f;
    lut.fill(val);
    return lut;
  }

  // Fritsch-Carlson monotone cubic Hermite spline (matches Photoshop Curves without overshoot)
  std::vector<double> dx(n - 1);
  std::vector<double> dy(n - 1);
  std::vector<double> slope(n - 1);
  for (std::size_t i = 0; i + 1 < n; ++i) {
    dx[i] = static_cast<double>(uniq[i + 1].x - uniq[i].x);
    dy[i] = static_cast<double>(uniq[i + 1].y - uniq[i].y);
    slope[i] = dy[i] / std::max(1.0, dx[i]);
  }

  std::vector<double> tangents(n, 0.0);
  tangents[0] = slope[0];
  tangents[n - 1] = slope[n - 2];
  for (std::size_t i = 1; i + 1 < n; ++i) {
    if (slope[i - 1] * slope[i] <= 0.0) {
      tangents[i] = 0.0;
    } else {
      const double w1 = 2.0 * dx[i] + dx[i - 1];
      const double w2 = dx[i] + 2.0 * dx[i - 1];
      tangents[i] = (w1 + w2) / (w1 / slope[i - 1] + w2 / slope[i]);
    }
  }

  for (std::size_t i = 0; i + 1 < n; ++i) {
    if (std::abs(slope[i]) <= 1e-9) {
      tangents[i] = 0.0;
      tangents[i + 1] = 0.0;
    } else {
      const double alpha = tangents[i] / slope[i];
      const double beta = tangents[i + 1] / slope[i];
      const double sq = alpha * alpha + beta * beta;
      if (sq > 9.0) {
        const double tau = 3.0 / std::sqrt(sq);
        tangents[i] = tau * alpha * slope[i];
        tangents[i + 1] = tau * beta * slope[i];
      }
    }
  }

  std::size_t seg = 0;
  for (int x = 0; x < 256; ++x) {
    if (x <= uniq.front().x) {
      lut[static_cast<std::size_t>(x)] = static_cast<float>(uniq.front().y) / 255.0f;
      continue;
    }
    if (x >= uniq.back().x) {
      lut[static_cast<std::size_t>(x)] = static_cast<float>(uniq.back().y) / 255.0f;
      continue;
    }
    while (seg + 1 < n && x > uniq[seg + 1].x) {
      ++seg;
    }
    const double h = dx[seg];
    const double t = static_cast<double>(x - uniq[seg].x) / h;
    const double t2 = t * t;
    const double t3 = t2 * t;
    const double h00 = 2.0 * t3 - 3.0 * t2 + 1.0;
    const double h10 = t3 - 2.0 * t2 + t;
    const double h01 = -2.0 * t3 + 3.0 * t2;
    const double h11 = t3 - t2;
    const double y = h00 * uniq[seg].y + h10 * h * tangents[seg] + h01 * uniq[seg + 1].y +
                     h11 * h * tangents[seg + 1];
    lut[static_cast<std::size_t>(x)] = clamp01(static_cast<float>(y / 255.0));
  }

  return lut;
}

void applyColorAdjustmentStackToRgb(
    float r,
    float g,
    float b,
    const ColorAdjustmentStack& stack,
    float& outR,
    float& outG,
    float& outB) {
  const std::vector<CompiledLayer> compiled = compileStack(stack);
  evaluateCompiledStack(r, g, b, compiled, outR, outG, outB);
}

QColor applyColorAdjustmentStackToColor(const QColor& rgb, const ColorAdjustmentStack& stack) {
  if (!rgb.isValid()) {
    return rgb;
  }
  float outR = 0.0f;
  float outG = 0.0f;
  float outB = 0.0f;
  applyColorAdjustmentStackToRgb(
      static_cast<float>(rgb.red()) / 255.0f,
      static_cast<float>(rgb.green()) / 255.0f,
      static_cast<float>(rgb.blue()) / 255.0f,
      stack,
      outR,
      outG,
      outB);
  return QColor(floatToByte(outR), floatToByte(outG), floatToByte(outB), rgb.alpha());
}

DisplayColorLut buildColorAdjustmentLut(const ColorAdjustmentStack& stack) {
  DisplayColorLut lut;
  const std::vector<CompiledLayer> compiled = compileStack(stack);
  if (compiled.empty()) {
    return lut;
  }

  constexpr int N = DisplayColorLut::kGridSize;
  lut.active = true;
  lut.monitorProfileName = QStringLiteral("ColorAdjustmentStack3DLut");
  lut.rgbData.resize(static_cast<std::size_t>(N) * N * N * 3);

  constexpr float kInv = 1.0f / static_cast<float>(N - 1);
  for (int b = 0; b < N; ++b) {
    const float bf = static_cast<float>(b) * kInv;
    for (int g = 0; g < N; ++g) {
      const float gf = static_cast<float>(g) * kInv;
      const std::size_t rowOffset = (static_cast<std::size_t>(b) * N + g) * N * 3;
      for (int r = 0; r < N; ++r) {
        const float rf = static_cast<float>(r) * kInv;
        float outR = rf;
        float outG = gf;
        float outB = bf;
        evaluateCompiledStack(rf, gf, bf, compiled, outR, outG, outB);
        const std::size_t idx = rowOffset + static_cast<std::size_t>(r) * 3;
        lut.rgbData[idx + 0] = floatToByte(outR);
        lut.rgbData[idx + 1] = floatToByte(outG);
        lut.rgbData[idx + 2] = floatToByte(outB);
      }
    }
  }
  return lut;
}

void applyColorAdjustmentStackToPremulImage(QImage& image, const ColorAdjustmentStack& stack) {
  if (image.isNull()) {
    return;
  }
  const std::vector<CompiledLayer> compiled = compileStack(stack);
  if (compiled.empty()) {
    return;
  }
  if (image.format() != QImage::Format_ARGB32_Premultiplied) {
    image = image.convertToFormat(QImage::Format_ARGB32_Premultiplied);
  }
  const int w = image.width();
  const int h = image.height();

  parallelForRange(0, h, 32, [&](int y0, int y1, int /*threadId*/) {
    for (int y = y0; y < y1; ++y) {
      auto* row = reinterpret_cast<std::uint32_t*>(image.scanLine(y));
      for (int x = 0; x < w; ++x) {
        const std::uint32_t px = row[x];
        const std::uint32_t a = px >> 24;
        if (a == 0) {
          continue;
        }
        const float invA = 1.0f / static_cast<float>(a);
        const float rf = static_cast<float>((px >> 16) & 0xffu) * invA;
        const float gf = static_cast<float>((px >> 8) & 0xffu) * invA;
        const float bf = static_cast<float>(px & 0xffu) * invA;

        float outR = rf;
        float outG = gf;
        float outB = bf;
        evaluateCompiledStack(rf, gf, bf, compiled, outR, outG, outB);

        const float af = static_cast<float>(a);
        const auto nr = static_cast<std::uint32_t>(std::lround(outR * af));
        const auto ng = static_cast<std::uint32_t>(std::lround(outG * af));
        const auto nb = static_cast<std::uint32_t>(std::lround(outB * af));
        row[x] = (a << 24) | (std::min(nr, a) << 16) | (std::min(ng, a) << 8) | std::min(nb, a);
      }
    }
  });
}

std::array<int, 256> computeLuminanceHistogram(const QImage& image) {
  std::array<int, 256> hist{};
  if (image.isNull()) {
    return hist;
  }
  QImage img = (image.format() == QImage::Format_ARGB32_Premultiplied)
                   ? image
                   : image.convertToFormat(QImage::Format_ARGB32_Premultiplied);
  const int w = img.width();
  const int h = img.height();
  // Subsample smoothly if image is very large so histogram computation stays < 3 ms
  const int step = std::max(1, static_cast<int>(std::sqrt(static_cast<double>(w) * h / 262144.0)));
  for (int y = 0; y < h; y += step) {
    const auto* row = reinterpret_cast<const std::uint32_t*>(img.constScanLine(y));
    for (int x = 0; x < w; x += step) {
      const std::uint32_t px = row[x];
      const std::uint32_t a = px >> 24;
      if (a == 0) {
        continue;
      }
      const std::uint32_t r = (a == 255) ? ((px >> 16) & 0xffu)
                                         : std::min<std::uint32_t>(255u, (((px >> 16) & 0xffu) * 255u) / a);
      const std::uint32_t g = (a == 255) ? ((px >> 8) & 0xffu)
                                         : std::min<std::uint32_t>(255u, (((px >> 8) & 0xffu) * 255u) / a);
      const std::uint32_t b = (a == 255) ? (px & 0xffu)
                                         : std::min<std::uint32_t>(255u, ((px & 0xffu) * 255u) / a);
      const int lum = std::clamp(static_cast<int>(0.299 * r + 0.587 * g + 0.114 * b + 0.5), 0, 255);
      hist[static_cast<std::size_t>(lum)] += 1;
    }
  }
  return hist;
}

SampledColorReading evaluateSampledColorReading(
    const QColor& rawRgb,
    const QPointF& imagePos,
    const ColorAdjustmentStack& stack,
    const ColorSamplerPoint* targetPoint,
    double tolerancePct) {
  SampledColorReading out;
  if (!rawRgb.isValid()) {
    return out;
  }

  out.valid = true;
  out.imagePos = imagePos;
  out.beforeRgb = rawRgb;
  out.afterRgb = applyColorAdjustmentStackToColor(rawRgb, stack);
  out.beforeCmyk = rgbToCmyk(
      static_cast<std::uint8_t>(out.beforeRgb.red()),
      static_cast<std::uint8_t>(out.beforeRgb.green()),
      static_cast<std::uint8_t>(out.beforeRgb.blue()));
  out.afterCmyk = rgbToCmyk(
      static_cast<std::uint8_t>(out.afterRgb.red()),
      static_cast<std::uint8_t>(out.afterRgb.green()),
      static_cast<std::uint8_t>(out.afterRgb.blue()));
  out.beforeHsb = rgbToHsb(
      static_cast<std::uint8_t>(out.beforeRgb.red()),
      static_cast<std::uint8_t>(out.beforeRgb.green()),
      static_cast<std::uint8_t>(out.beforeRgb.blue()));
  out.afterHsb = rgbToHsb(
      static_cast<std::uint8_t>(out.afterRgb.red()),
      static_cast<std::uint8_t>(out.afterRgb.green()),
      static_cast<std::uint8_t>(out.afterRgb.blue()));

  if (targetPoint && targetPoint->hasTarget) {
    out.hasTarget = true;
    const double dc = std::abs(out.afterCmyk.c - targetPoint->targetCmyk.c);
    const double dm = std::abs(out.afterCmyk.m - targetPoint->targetCmyk.m);
    const double dy = std::abs(out.afterCmyk.y - targetPoint->targetCmyk.y);
    const double dk = std::abs(out.afterCmyk.k - targetPoint->targetCmyk.k);
    out.maxCmykDeltaPct = std::max({dc, dm, dy, dk});

    double dh = std::abs(out.afterHsb.h - targetPoint->targetHsb.h);
    if (dh > 180.0) {
      dh = 360.0 - dh;
    }
    out.hueDeltaDeg = dh;
    const double ds = std::abs(out.afterHsb.s - targetPoint->targetHsb.s);
    const double db = std::abs(out.afterHsb.b - targetPoint->targetHsb.b);
    out.maxHsbSbDeltaPct = std::max(ds, db);

    const double tol = std::max(0.0, tolerancePct);
    // Low-saturation neutrals/blacks (S < 12%) have unstable Hue angles (like Swatch d in PS workflow),
    // so check CMYK + S/B within tolerance, and check Hue (<= 2% of 360° = 7.2° or <= 3°) for chromatic swatches.
    const bool hueOk = (targetPoint->targetHsb.s < 12.0) || (out.hueDeltaDeg <= std::max(3.0, tol * 3.6));
    out.withinTolerance =
        (out.maxCmykDeltaPct <= tol) && (out.maxHsbSbDeltaPct <= tol) && hueOk;
  }

  return out;
}

ColorAdjustmentStack createStandardCalibrationStack() {
  ColorAdjustmentStack stack;
  stack.previewEnabled = true;

  auto makeLayer = [](ColorAdjustmentType type, const QString& name) {
    ColorAdjustmentLayer l;
    l.id = QUuid::createUuid().toString(QUuid::WithoutBraces);
    l.type = type;
    l.name = name;
    l.enabled = true;
    l.opacity = 100;
    return l;
  };

  stack.layers.push_back(makeLayer(ColorAdjustmentType::Curves, QStringLiteral("曲线 1")));
  stack.layers.push_back(
      makeLayer(ColorAdjustmentType::BrightnessContrast, QStringLiteral("亮度/对比度 1")));
  stack.layers.push_back(
      makeLayer(ColorAdjustmentType::HueSaturation, QStringLiteral("色相/饱和度 1")));
  stack.layers.push_back(
      makeLayer(ColorAdjustmentType::SelectiveColor, QStringLiteral("可选颜色 1")));
  return stack;
}

QJsonObject serializeColorAdjustmentStack(const ColorAdjustmentStack& stack) {
  QJsonObject root;
  root.insert(QStringLiteral("version"), 1);
  root.insert(QStringLiteral("previewEnabled"), stack.previewEnabled);

  QJsonArray layersArr;
  for (const ColorAdjustmentLayer& layer : stack.layers) {
    QJsonObject lobj;
    lobj.insert(QStringLiteral("id"), layer.id);
    lobj.insert(QStringLiteral("name"), layer.name);
    lobj.insert(QStringLiteral("type"), adjustmentTypeToKey(layer.type));
    lobj.insert(QStringLiteral("enabled"), layer.enabled);
    lobj.insert(QStringLiteral("opacity"), layer.opacity);

    switch (layer.type) {
      case ColorAdjustmentType::BrightnessContrast: {
        QJsonObject p;
        p.insert(QStringLiteral("brightness"), layer.brightnessContrast.brightness);
        p.insert(QStringLiteral("contrast"), layer.brightnessContrast.contrast);
        p.insert(QStringLiteral("useLegacy"), layer.brightnessContrast.useLegacy);
        lobj.insert(QStringLiteral("params"), p);
        break;
      }
      case ColorAdjustmentType::Curves: {
        QJsonArray chArr;
        for (const auto& pts : layer.curves.channels) {
          QJsonArray ptArr;
          for (const CurvePoint& pt : pts) {
            QJsonObject po;
            po.insert(QStringLiteral("x"), pt.x);
            po.insert(QStringLiteral("y"), pt.y);
            ptArr.append(po);
          }
          chArr.append(ptArr);
        }
        QJsonObject p;
        p.insert(QStringLiteral("channels"), chArr);
        lobj.insert(QStringLiteral("params"), p);
        break;
      }
      case ColorAdjustmentType::HueSaturation: {
        QJsonArray chArr;
        for (const auto& ch : layer.hueSaturation.channels) {
          QJsonObject co;
          co.insert(QStringLiteral("h"), ch.hue);
          co.insert(QStringLiteral("s"), ch.saturation);
          co.insert(QStringLiteral("l"), ch.lightness);
          chArr.append(co);
        }
        QJsonObject p;
        p.insert(QStringLiteral("channels"), chArr);
        lobj.insert(QStringLiteral("params"), p);
        break;
      }
      case ColorAdjustmentType::SelectiveColor: {
        QJsonArray chArr;
        for (const auto& ch : layer.selectiveColor.channels) {
          QJsonObject co;
          co.insert(QStringLiteral("c"), ch.cyan);
          co.insert(QStringLiteral("m"), ch.magenta);
          co.insert(QStringLiteral("y"), ch.yellow);
          co.insert(QStringLiteral("k"), ch.black);
          chArr.append(co);
        }
        QJsonObject p;
        p.insert(QStringLiteral("absolute"), layer.selectiveColor.absolute);
        p.insert(QStringLiteral("channels"), chArr);
        lobj.insert(QStringLiteral("params"), p);
        break;
      }
    }
    layersArr.append(lobj);
  }
  root.insert(QStringLiteral("layers"), layersArr);
  return root;
}

bool deserializeColorAdjustmentStack(
    const QJsonObject& obj,
    ColorAdjustmentStack& outStack,
    QString* outError) {
  if (!obj.contains(QStringLiteral("layers")) || !obj.value(QStringLiteral("layers")).isArray()) {
    if (outError) {
      *outError = QStringLiteral("校色预设文件缺少 layers 字段。");
    }
    return false;
  }

  ColorAdjustmentStack parsed;
  parsed.previewEnabled = obj.value(QStringLiteral("previewEnabled")).toBool(true);
  const QJsonArray arr = obj.value(QStringLiteral("layers")).toArray();
  for (const QJsonValue& val : arr) {
    if (!val.isObject()) {
      continue;
    }
    const QJsonObject lobj = val.toObject();
    ColorAdjustmentType type = ColorAdjustmentType::BrightnessContrast;
    if (!adjustmentTypeFromKey(lobj.value(QStringLiteral("type")).toString(), type)) {
      continue;
    }
    ColorAdjustmentLayer layer;
    layer.id = lobj.value(QStringLiteral("id")).toString();
    if (layer.id.isEmpty()) {
      layer.id = QUuid::createUuid().toString(QUuid::WithoutBraces);
    }
    layer.type = type;
    layer.name = lobj.value(QStringLiteral("name")).toString(colorAdjustmentTypeName(type));
    layer.enabled = lobj.value(QStringLiteral("enabled")).toBool(true);
    layer.opacity = std::clamp(lobj.value(QStringLiteral("opacity")).toInt(100), 0, 100);

    const QJsonObject p = lobj.value(QStringLiteral("params")).toObject();
    switch (type) {
      case ColorAdjustmentType::BrightnessContrast:
        layer.brightnessContrast.brightness =
            std::clamp(p.value(QStringLiteral("brightness")).toInt(0), -150, 150);
        layer.brightnessContrast.contrast =
            std::clamp(p.value(QStringLiteral("contrast")).toInt(0), -50, 100);
        layer.brightnessContrast.useLegacy = p.value(QStringLiteral("useLegacy")).toBool(false);
        break;
      case ColorAdjustmentType::Curves: {
        const QJsonArray chArr = p.value(QStringLiteral("channels")).toArray();
        for (int c = 0; c < 4 && c < chArr.size(); ++c) {
          const QJsonArray ptArr = chArr.at(c).toArray();
          std::vector<CurvePoint> pts;
          for (const QJsonValue& pv : ptArr) {
            const QJsonObject po = pv.toObject();
            pts.push_back({
                std::clamp(po.value(QStringLiteral("x")).toInt(0), 0, 255),
                std::clamp(po.value(QStringLiteral("y")).toInt(0), 0, 255),
            });
          }
          if (pts.size() >= 2) {
            layer.curves.channels[static_cast<std::size_t>(c)] = std::move(pts);
          }
        }
        break;
      }
      case ColorAdjustmentType::HueSaturation: {
        const QJsonArray chArr = p.value(QStringLiteral("channels")).toArray();
        for (int c = 0; c < 7 && c < chArr.size(); ++c) {
          const QJsonObject co = chArr.at(c).toObject();
          auto& dst = layer.hueSaturation.channels[static_cast<std::size_t>(c)];
          dst.hue = std::clamp(co.value(QStringLiteral("h")).toInt(0), -180, 180);
          dst.saturation = std::clamp(co.value(QStringLiteral("s")).toInt(0), -100, 100);
          dst.lightness = std::clamp(co.value(QStringLiteral("l")).toInt(0), -100, 100);
        }
        break;
      }
      case ColorAdjustmentType::SelectiveColor: {
        layer.selectiveColor.absolute = p.value(QStringLiteral("absolute")).toBool(false);
        const QJsonArray chArr = p.value(QStringLiteral("channels")).toArray();
        for (int c = 0; c < 9 && c < chArr.size(); ++c) {
          const QJsonObject co = chArr.at(c).toObject();
          auto& dst = layer.selectiveColor.channels[static_cast<std::size_t>(c)];
          dst.cyan = std::clamp(co.value(QStringLiteral("c")).toInt(0), -100, 100);
          dst.magenta = std::clamp(co.value(QStringLiteral("m")).toInt(0), -100, 100);
          dst.yellow = std::clamp(co.value(QStringLiteral("y")).toInt(0), -100, 100);
          dst.black = std::clamp(co.value(QStringLiteral("k")).toInt(0), -100, 100);
        }
        break;
      }
    }
    parsed.layers.push_back(std::move(layer));
  }

  outStack = std::move(parsed);
  return true;
}

}  // namespace xuandu
