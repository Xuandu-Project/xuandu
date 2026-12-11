#pragma once

#include <QByteArray>
#include <QImage>
#include <QString>

#include <cstdint>
#include <memory>
#include <vector>

namespace xuandu {

enum class ColorPixelLayout {
  Rgb8,
  Rgba8,
  Bgra8,
  Rgb16,
  Rgba16,
  Gray8,
  Gray16,
  Cmyk8,
  Cmyk16,
  Lab8,
  Lab16,
};

// Thread-safe immutable LittleCMS 2 color transform (Source ICC -> Working sRGB BGRA8).
// Once constructed, `transformScanline` is safe to invoke concurrently from worker threads.
class ColorTransform {
 public:
  ~ColorTransform();

  ColorTransform(const ColorTransform&) = delete;
  ColorTransform& operator=(const ColorTransform&) = delete;

  static std::shared_ptr<const ColorTransform> createToWorkingSrgb(
      const QByteArray& sourceIccProfile,
      ColorPixelLayout srcLayout);

  bool isValid() const { return handle_ != nullptr; }
  ColorPixelLayout sourceLayout() const { return srcLayout_; }
  const QString& sourceProfileDescription() const { return sourceDescription_; }

  // Transforms `pixelCount` pixels from `srcRow` (matching `sourceLayout()`) into `dstBgra`
  // (little-endian BGRA8 = QImage::Format_ARGB32, non-premultiplied).
  void transformScanline(const void* srcRow, std::uint32_t* dstBgra, int pixelCount) const;

 private:
  ColorTransform() = default;

  void* handle_ = nullptr;  // cmsHTRANSFORM (opaque to keep lcms2.h out of public headers)
  ColorPixelLayout srcLayout_ = ColorPixelLayout::Rgb8;
  QString sourceDescription_;
};

// 33x33x33 sRGB -> Monitor ICC 3D LUT matching Photoshop's Working Space -> Display Profile output.
// Identity (no-op) when the monitor runs standard sRGB or has no custom ICC profile.
struct DisplayColorLut {
  static constexpr int kGridSize = 33;

  bool active = false;
  QString monitorProfileName;
  // Packed R-fastest, G-middle, B-slowest: index = ((b * kGridSize + g) * kGridSize + r) * 3
  std::vector<std::uint8_t> rgbData;

  bool isValid() const {
    return active && rgbData.size() == static_cast<std::size_t>(kGridSize) * kGridSize * kGridSize * 3;
  }

  // Applies the 3D LUT in-place to a premultiplied ARGB32 viewport image (CPU fallback path).
  void applyToPremulImage(QImage& image) const;
};

// Queries the active OS monitor ICC profile (Windows ICM) and builds a DisplayColorLut (cached).
const DisplayColorLut& systemDisplayColorLut();

// Builds a DisplayColorLut from an explicit ICC profile payload (used by unit tests & diagnostics).
DisplayColorLut buildDisplayColorLutFromIcc(const QByteArray& monitorIccProfile);

// Converts a decoded QImage (8-bit or 16-bit, RGB/RGBA/Gray, with QImage::colorSpace() or override ICC)
// into working sRGB QImage::Format_ARGB32_Premultiplied using LittleCMS 2 (Relative Colorimetric + BPC).
QImage convertImageToWorkingSrgb(QImage image, const QByteArray& overrideIccProfile = {});

// Builds an Adobe RGB (1998) ICC profile payload via LittleCMS 2 (for testing & fallback tagging).
QByteArray makeAdobeRgb1998IccProfile();

// Extracts a human-readable description string from a raw ICC profile payload.
QString describeIccProfile(const QByteArray& iccProfile);

// Converts an 8-bit working sRGB triple (0..255) into CMYK percentages (0.0..100.0) using
// LittleCMS 2 with an installed system CMYK ICC profile (e.g. SWOP v2 / Coated) when available,
// or a Photoshop SWOP-aligned GCR fallback otherwise. Thread-safe.
void convertSrgbToCmyk(
    std::uint8_t r,
    std::uint8_t g,
    std::uint8_t b,
    double& outC,
    double& outM,
    double& outY,
    double& outK);

// Returns the human-readable name of the active CMYK conversion profile (ICC name or built-in SWOP).
QString activeCmykProfileDescription();

}  // namespace xuandu
