#include "core/imaging/ColorManagement.h"

#include <QColorSpace>
#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QMutex>
#include <QMutexLocker>

#include <lcms2.h>

#include <algorithm>
#include <array>
#include <cmath>
#include <cstring>

#ifdef Q_OS_WIN
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#endif

namespace xuandu {

namespace {

cmsUInt32Number toLcmsFormat(ColorPixelLayout layout) {
  switch (layout) {
    case ColorPixelLayout::Rgb8:
      return TYPE_RGB_8;
    case ColorPixelLayout::Rgba8:
      return TYPE_RGBA_8;
    case ColorPixelLayout::Bgra8:
      return TYPE_BGRA_8;
    case ColorPixelLayout::Rgb16:
      return TYPE_RGB_16;
    case ColorPixelLayout::Rgba16:
      return TYPE_RGBA_16;
    case ColorPixelLayout::Gray8:
      return TYPE_GRAY_8;
    case ColorPixelLayout::Gray16:
      return TYPE_GRAY_16;
    case ColorPixelLayout::Cmyk8:
      return TYPE_CMYK_8;
    case ColorPixelLayout::Cmyk16:
      return TYPE_CMYK_16;
    case ColorPixelLayout::Lab8:
      return TYPE_Lab_8;
    case ColorPixelLayout::Lab16:
      return TYPE_Lab_16;
  }
  return TYPE_RGB_8;
}

bool layoutHasAlpha(ColorPixelLayout layout) {
  return layout == ColorPixelLayout::Rgba8 || layout == ColorPixelLayout::Bgra8 ||
         layout == ColorPixelLayout::Rgba16;
}

bool layoutIsGray(ColorPixelLayout layout) {
  return layout == ColorPixelLayout::Gray8 || layout == ColorPixelLayout::Gray16;
}

bool layoutIsCmyk(ColorPixelLayout layout) {
  return layout == ColorPixelLayout::Cmyk8 || layout == ColorPixelLayout::Cmyk16;
}

bool layoutIsLab(ColorPixelLayout layout) {
  return layout == ColorPixelLayout::Lab8 || layout == ColorPixelLayout::Lab16;
}

QString readProfileDescription(cmsHPROFILE profile) {
  if (!profile) {
    return {};
  }
  const cmsUInt32Number len = cmsGetProfileInfoASCII(
      profile, cmsInfoDescription, "en", "US", nullptr, 0);
  if (len == 0 || len > 512) {
    return {};
  }
  std::vector<char> buf(len, '\0');
  cmsGetProfileInfoASCII(profile, cmsInfoDescription, "en", "US", buf.data(), len);
  return QString::fromUtf8(buf.data()).trimmed();
}

cmsHPROFILE openDefaultProfileForLayout(ColorPixelLayout layout) {
  if (layoutIsGray(layout)) {
    cmsToneCurve* srgbGamma = cmsBuildParametricToneCurve(
        nullptr, 4, std::array<cmsFloat64Number, 5>{2.4, 1.0 / 1.055, 0.055 / 1.055, 1.0 / 12.92, 0.04045}.data());
    cmsHPROFILE gray = cmsCreateGrayProfile(cmsD50_xyY(), srgbGamma);
    cmsFreeToneCurve(srgbGamma);
    return gray;
  }
  if (layoutIsLab(layout)) {
    return cmsCreateLab4Profile(nullptr);
  }
  return cmsCreate_sRGBProfile();
}

bool isProfileEffectivelySrgb(cmsHPROFILE profile) {
  if (!profile) {
    return true;
  }
  if (cmsGetColorSpace(profile) != cmsSigRgbData) {
    return false;
  }
  cmsHPROFILE srgb = cmsCreate_sRGBProfile();
  if (!srgb) {
    return false;
  }
  cmsHTRANSFORM xf = cmsCreateTransform(
      profile,
      TYPE_RGB_8,
      srgb,
      TYPE_RGB_8,
      INTENT_RELATIVE_COLORIMETRIC,
      cmsFLAGS_BLACKPOINTCOMPENSATION);
  cmsCloseProfile(srgb);
  if (!xf) {
    return false;
  }

  static constexpr std::array<std::uint8_t, 24> kProbes = {
      255, 0,   0,
      0,   255, 0,
      0,   0,   255,
      184, 42,  32,   // cinnabar red
      223, 211, 186,  // Xuan paper cream
      128, 128, 128,
      255, 255, 0,
      0,   255, 255,
  };
  std::array<std::uint8_t, 24> out{};
  cmsDoTransform(xf, kProbes.data(), out.data(), 8);
  cmsDeleteTransform(xf);

  int maxDiff = 0;
  for (std::size_t i = 0; i < kProbes.size(); ++i) {
    maxDiff = std::max(maxDiff, std::abs(static_cast<int>(kProbes[i]) - static_cast<int>(out[i])));
  }
  return maxDiff <= 1;
}

QByteArray readWindowsSystemMonitorIcc() {
#ifdef Q_OS_WIN
  HDC hdc = GetDC(nullptr);
  if (!hdc) {
    return {};
  }
  DWORD pathLen = 0;
  GetICMProfileW(hdc, &pathLen, nullptr);
  if (pathLen <= 1 || pathLen > 4096) {
    ReleaseDC(nullptr, hdc);
    return {};
  }
  std::vector<wchar_t> pathBuf(pathLen, L'\0');
  const BOOL ok = GetICMProfileW(hdc, &pathLen, pathBuf.data());
  ReleaseDC(nullptr, hdc);
  if (!ok) {
    return {};
  }
  const QString path = QString::fromWCharArray(pathBuf.data());
  QFile file(path);
  if (!file.open(QIODevice::ReadOnly)) {
    return {};
  }
  return file.readAll();
#else
  return {};
#endif
}

inline void premultiplyBgraRow(std::uint32_t* row, int count) {
  for (int x = 0; x < count; ++x) {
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

}  // namespace

ColorTransform::~ColorTransform() {
  if (handle_) {
    cmsDeleteTransform(static_cast<cmsHTRANSFORM>(handle_));
    handle_ = nullptr;
  }
}

std::shared_ptr<const ColorTransform> ColorTransform::createToWorkingSrgb(
    const QByteArray& sourceIccProfile,
    ColorPixelLayout srcLayout) {
  cmsHPROFILE srcProfile = nullptr;
  if (!sourceIccProfile.isEmpty()) {
    srcProfile = cmsOpenProfileFromMem(
        sourceIccProfile.constData(), static_cast<cmsUInt32Number>(sourceIccProfile.size()));
  }

  // Validate profile color space matches pixel layout; fall back safely if mismatched
  if (srcProfile) {
    const cmsColorSpaceSignature sig = cmsGetColorSpace(srcProfile);
    const bool okMatch =
        (layoutIsGray(srcLayout) && sig == cmsSigGrayData) ||
        (layoutIsCmyk(srcLayout) && sig == cmsSigCmykData) ||
        (layoutIsLab(srcLayout) && sig == cmsSigLabData) ||
        (!layoutIsGray(srcLayout) && !layoutIsCmyk(srcLayout) && !layoutIsLab(srcLayout) &&
         sig == cmsSigRgbData);
    if (!okMatch) {
      cmsCloseProfile(srcProfile);
      srcProfile = nullptr;
    }
  }

  if (!srcProfile) {
    if (layoutIsCmyk(srcLayout)) {
      // Untagged CMYK cannot use sRGB profile in lcms2; caller handles clean fallback
      return nullptr;
    }
    srcProfile = openDefaultProfileForLayout(srcLayout);
    if (!srcProfile) {
      return nullptr;
    }
  }

  // Fast-path: 8-bit RGB/RGBA/BGRA whose source profile is already sRGB -> no transform needed
  if (!layoutIsGray(srcLayout) && !layoutIsCmyk(srcLayout) && !layoutIsLab(srcLayout) &&
      srcLayout != ColorPixelLayout::Rgb16 && srcLayout != ColorPixelLayout::Rgba16 &&
      isProfileEffectivelySrgb(srcProfile)) {
    cmsCloseProfile(srcProfile);
    return nullptr;
  }

  cmsHPROFILE dstProfile = cmsCreate_sRGBProfile();
  if (!dstProfile) {
    cmsCloseProfile(srcProfile);
    return nullptr;
  }

  cmsUInt32Number flags = cmsFLAGS_BLACKPOINTCOMPENSATION;
  if (layoutHasAlpha(srcLayout)) {
    flags |= cmsFLAGS_COPY_ALPHA;
  }

  cmsHTRANSFORM xf = cmsCreateTransform(
      srcProfile,
      toLcmsFormat(srcLayout),
      dstProfile,
      TYPE_BGRA_8,
      INTENT_RELATIVE_COLORIMETRIC,
      flags);

  const QString desc = readProfileDescription(srcProfile);
  cmsCloseProfile(srcProfile);
  cmsCloseProfile(dstProfile);

  if (!xf) {
    return nullptr;
  }

  auto result = std::shared_ptr<ColorTransform>(new ColorTransform());
  result->handle_ = xf;
  result->srcLayout_ = srcLayout;
  result->sourceDescription_ = desc;
  return result;
}

void ColorTransform::transformScanline(
    const void* srcRow,
    std::uint32_t* dstBgra,
    int pixelCount) const {
  if (!handle_ || !srcRow || !dstBgra || pixelCount <= 0) {
    return;
  }
  cmsDoTransform(
      static_cast<cmsHTRANSFORM>(handle_),
      srcRow,
      dstBgra,
      static_cast<cmsUInt32Number>(pixelCount));

  if (!layoutHasAlpha(srcLayout_)) {
    for (int i = 0; i < pixelCount; ++i) {
      dstBgra[i] |= 0xff000000u;
    }
  }
}

DisplayColorLut buildDisplayColorLutFromIcc(const QByteArray& monitorIccProfile) {
  DisplayColorLut lut;
  if (monitorIccProfile.isEmpty()) {
    return lut;
  }

  cmsHPROFILE monProfile = cmsOpenProfileFromMem(
      monitorIccProfile.constData(), static_cast<cmsUInt32Number>(monitorIccProfile.size()));
  if (!monProfile) {
    return lut;
  }
  if (cmsGetColorSpace(monProfile) != cmsSigRgbData || isProfileEffectivelySrgb(monProfile)) {
    cmsCloseProfile(monProfile);
    return lut;
  }

  cmsHPROFILE srgbProfile = cmsCreate_sRGBProfile();
  if (!srgbProfile) {
    cmsCloseProfile(monProfile);
    return lut;
  }

  cmsHTRANSFORM xf = cmsCreateTransform(
      srgbProfile,
      TYPE_RGB_8,
      monProfile,
      TYPE_RGB_8,
      INTENT_RELATIVE_COLORIMETRIC,
      cmsFLAGS_BLACKPOINTCOMPENSATION);
  lut.monitorProfileName = readProfileDescription(monProfile);
  cmsCloseProfile(srgbProfile);
  cmsCloseProfile(monProfile);
  if (!xf) {
    return lut;
  }

  constexpr int N = DisplayColorLut::kGridSize;
  constexpr std::size_t kTotalEntries = static_cast<std::size_t>(N) * N * N;
  std::vector<std::uint8_t> srcGrid(kTotalEntries * 3);
  lut.rgbData.resize(kTotalEntries * 3);

  std::size_t idx = 0;
  for (int b = 0; b < N; ++b) {
    const std::uint8_t bv = static_cast<std::uint8_t>(std::lround(b * 255.0 / (N - 1)));
    for (int g = 0; g < N; ++g) {
      const std::uint8_t gv = static_cast<std::uint8_t>(std::lround(g * 255.0 / (N - 1)));
      for (int r = 0; r < N; ++r) {
        const std::uint8_t rv = static_cast<std::uint8_t>(std::lround(r * 255.0 / (N - 1)));
        srcGrid[idx++] = rv;
        srcGrid[idx++] = gv;
        srcGrid[idx++] = bv;
      }
    }
  }

  cmsDoTransform(xf, srcGrid.data(), lut.rgbData.data(), static_cast<cmsUInt32Number>(kTotalEntries));
  cmsDeleteTransform(xf);
  lut.active = true;
  return lut;
}

const DisplayColorLut& systemDisplayColorLut() {
  static DisplayColorLut sLut;
  static bool sInitialized = false;
  static QMutex sMutex;
  QMutexLocker lock(&sMutex);
  if (!sInitialized) {
    sLut = buildDisplayColorLutFromIcc(readWindowsSystemMonitorIcc());
    sInitialized = true;
  }
  return sLut;
}

void DisplayColorLut::applyToPremulImage(QImage& image) const {
  if (!isValid() || image.isNull()) {
    return;
  }
  if (image.format() != QImage::Format_ARGB32_Premultiplied) {
    image = image.convertToFormat(QImage::Format_ARGB32_Premultiplied);
  }

  constexpr int N = kGridSize;
  constexpr double kScale = static_cast<double>(N - 1) / 255.0;
  const std::uint8_t* lut = rgbData.data();

  auto fetch = [&](int r, int g, int b, int c) -> double {
    const std::size_t off = (static_cast<std::size_t>(b * N + g) * N + r) * 3 + c;
    return static_cast<double>(lut[off]);
  };

  const int w = image.width();
  const int h = image.height();
  for (int y = 0; y < h; ++y) {
    auto* row = reinterpret_cast<std::uint32_t*>(image.scanLine(y));
    for (int x = 0; x < w; ++x) {
      const std::uint32_t px = row[x];
      const int a = static_cast<int>(px >> 24);
      if (a == 0) {
        continue;
      }
      double sr = static_cast<double>((px >> 16) & 0xffu);
      double sg = static_cast<double>((px >> 8) & 0xffu);
      double sb = static_cast<double>(px & 0xffu);
      if (a < 255) {
        const double invA = 255.0 / static_cast<double>(a);
        sr = std::min(255.0, sr * invA);
        sg = std::min(255.0, sg * invA);
        sb = std::min(255.0, sb * invA);
      }

      const double fr = sr * kScale;
      const double fg = sg * kScale;
      const double fb = sb * kScale;
      const int r0 = std::min(N - 2, static_cast<int>(fr));
      const int g0 = std::min(N - 2, static_cast<int>(fg));
      const int b0 = std::min(N - 2, static_cast<int>(fb));
      const double dr = fr - r0;
      const double dg = fg - g0;
      const double db = fb - b0;

      auto sampleCh = [&](int c) -> int {
        const double c000 = fetch(r0, g0, b0, c);
        const double c100 = fetch(r0 + 1, g0, b0, c);
        const double c010 = fetch(r0, g0 + 1, b0, c);
        const double c110 = fetch(r0 + 1, g0 + 1, b0, c);
        const double c001 = fetch(r0, g0, b0 + 1, c);
        const double c101 = fetch(r0 + 1, g0, b0 + 1, c);
        const double c011 = fetch(r0, g0 + 1, b0 + 1, c);
        const double c111 = fetch(r0 + 1, g0 + 1, b0 + 1, c);

        const double c00 = c000 + (c100 - c000) * dr;
        const double c10 = c010 + (c110 - c010) * dr;
        const double c01 = c001 + (c101 - c001) * dr;
        const double c11 = c011 + (c111 - c011) * dr;
        const double c0 = c00 + (c10 - c00) * dg;
        const double c1 = c01 + (c11 - c01) * dg;
        const double val = c0 + (c1 - c0) * db;
        return std::clamp(static_cast<int>(std::lround(val)), 0, 255);
      };

      int outR = sampleCh(0);
      int outG = sampleCh(1);
      int outB = sampleCh(2);
      if (a < 255) {
        outR = (outR * a + 127) / 255;
        outG = (outG * a + 127) / 255;
        outB = (outB * a + 127) / 255;
      }
      row[x] = (static_cast<std::uint32_t>(a) << 24) |
               (static_cast<std::uint32_t>(outR) << 16) |
               (static_cast<std::uint32_t>(outG) << 8) |
               static_cast<std::uint32_t>(outB);
    }
  }
}

QImage convertImageToWorkingSrgb(QImage image, const QByteArray& overrideIccProfile) {
  if (image.isNull()) {
    return {};
  }

  QByteArray icc = overrideIccProfile;
  if (icc.isEmpty() && image.colorSpace().isValid()) {
    icc = image.colorSpace().iccProfile();
  }

  // Handle 16-bit per channel formats cleanly via LittleCMS 2 (zero 8-bit pre-quantization!)
  const QImage::Format fmt = image.format();
  if (fmt == QImage::Format_RGBA64 || fmt == QImage::Format_RGBX64 ||
      fmt == QImage::Format_RGBA64_Premultiplied) {
    QImage src16 = (fmt == QImage::Format_RGBA64) ? image : image.convertToFormat(QImage::Format_RGBA64);
    auto xf = ColorTransform::createToWorkingSrgb(icc, ColorPixelLayout::Rgba16);
    if (xf && xf->isValid()) {
      QImage out(src16.width(), src16.height(), QImage::Format_ARGB32_Premultiplied);
      for (int y = 0; y < src16.height(); ++y) {
        auto* dstRow = reinterpret_cast<std::uint32_t*>(out.scanLine(y));
        xf->transformScanline(src16.constScanLine(y), dstRow, src16.width());
        premultiplyBgraRow(dstRow, src16.width());
      }
      out.setColorSpace(QColorSpace::SRgb);
      return out;
    }
  } else if (fmt == QImage::Format_Grayscale16) {
    auto xf = ColorTransform::createToWorkingSrgb(icc, ColorPixelLayout::Gray16);
    if (xf && xf->isValid()) {
      QImage out(image.width(), image.height(), QImage::Format_ARGB32_Premultiplied);
      for (int y = 0; y < image.height(); ++y) {
        auto* dstRow = reinterpret_cast<std::uint32_t*>(out.scanLine(y));
        xf->transformScanline(image.constScanLine(y), dstRow, image.width());
      }
      out.setColorSpace(QColorSpace::SRgb);
      return out;
    }
  }

  // 8-bit path: transform straight ARGB32 (BGRA8 in memory) via LittleCMS 2 when ICC differs from sRGB
  if (!icc.isEmpty()) {
    auto xf = ColorTransform::createToWorkingSrgb(icc, ColorPixelLayout::Bgra8);
    if (xf && xf->isValid()) {
      QImage straight = (fmt == QImage::Format_ARGB32)
                            ? image
                            : image.convertToFormat(QImage::Format_ARGB32);
      QImage out(straight.width(), straight.height(), QImage::Format_ARGB32_Premultiplied);
      for (int y = 0; y < straight.height(); ++y) {
        auto* dstRow = reinterpret_cast<std::uint32_t*>(out.scanLine(y));
        xf->transformScanline(straight.constScanLine(y), dstRow, straight.width());
        premultiplyBgraRow(dstRow, straight.width());
      }
      out.setColorSpace(QColorSpace::SRgb);
      return out;
    }
  }

  // Fallback: Qt built-in QColorSpace conversion if non-sRGB color space lacked raw ICC bytes
  if (image.colorSpace().isValid() && image.colorSpace() != QColorSpace::SRgb) {
    image.convertToColorSpace(QColorSpace::SRgb);
  }
  if (image.format() != QImage::Format_ARGB32_Premultiplied) {
    image = image.convertToFormat(QImage::Format_ARGB32_Premultiplied);
  }
  image.setColorSpace(QColorSpace::SRgb);
  return image;
}

QByteArray makeAdobeRgb1998IccProfile() {
  const cmsCIExyY d65 = {0.3127, 0.3290, 1.0};
  const cmsCIExyYTRIPLE adobePrimaries = {
      {0.6400, 0.3300, 1.0},  // Red
      {0.2100, 0.7100, 1.0},  // Green
      {0.1500, 0.0600, 1.0},  // Blue
  };
  cmsToneCurve* gamma22 = cmsBuildGamma(nullptr, 2.19921875);
  cmsToneCurve* curves[3] = {gamma22, gamma22, gamma22};
  cmsHPROFILE profile = cmsCreateRGBProfile(&d65, &adobePrimaries, curves);
  cmsFreeToneCurve(gamma22);
  if (!profile) {
    return {};
  }

  cmsUInt32Number bytesNeeded = 0;
  cmsSaveProfileToMem(profile, nullptr, &bytesNeeded);
  QByteArray payload;
  if (bytesNeeded > 0) {
    payload.resize(static_cast<qsizetype>(bytesNeeded));
    if (!cmsSaveProfileToMem(profile, payload.data(), &bytesNeeded)) {
      payload.clear();
    }
  }
  cmsCloseProfile(profile);
  return payload;
}

QString describeIccProfile(const QByteArray& iccProfile) {
  if (iccProfile.isEmpty()) {
    return {};
  }
  cmsHPROFILE profile = cmsOpenProfileFromMem(
      iccProfile.constData(), static_cast<cmsUInt32Number>(iccProfile.size()));
  if (!profile) {
    return {};
  }
  const QString desc = readProfileDescription(profile);
  cmsCloseProfile(profile);
  return desc;
}

namespace {

struct CmykConverterState {
  cmsHTRANSFORM transform = nullptr;
  QString profileName;

  CmykConverterState() {
    const QStringList searchDirs = {
        QStringLiteral("C:/Program Files/Common Files/Adobe/Color/Profiles/Recommended"),
        QStringLiteral("C:/Program Files (x86)/Common Files/Adobe/Color/Profiles/Recommended"),
        QStringLiteral("C:/Windows/System32/spool/drivers/color"),
    };
    const QStringList preferredNames = {
        QStringLiteral("USWebCoatedSWOP.icc"),
        QStringLiteral("WebCoatedSWOP2006Grade5.icc"),
        QStringLiteral("JapanColor2001Coated.icc"),
        QStringLiteral("CoatedFOGRA39.icc"),
        QStringLiteral("RSWOP.icm"),
    };

    cmsHPROFILE cmykProfile = nullptr;
    for (const QString& dirPath : searchDirs) {
      QDir dir(dirPath);
      if (!dir.exists()) {
        continue;
      }
      for (const QString& fileName : preferredNames) {
        const QString fullPath = dir.filePath(fileName);
        if (!QFileInfo::exists(fullPath)) {
          continue;
        }
        QFile file(fullPath);
        if (!file.open(QIODevice::ReadOnly)) {
          continue;
        }
        const QByteArray raw = file.readAll();
        if (raw.isEmpty()) {
          continue;
        }
        cmsHPROFILE candidate =
            cmsOpenProfileFromMem(raw.constData(), static_cast<cmsUInt32Number>(raw.size()));
        if (candidate && cmsGetColorSpace(candidate) == cmsSigCmykData) {
          cmykProfile = candidate;
          profileName = readProfileDescription(candidate);
          if (profileName.isEmpty()) {
            profileName = fileName;
          }
          break;
        }
        if (candidate) {
          cmsCloseProfile(candidate);
        }
      }
      if (cmykProfile) {
        break;
      }
    }

    if (cmykProfile) {
      cmsHPROFILE srgb = cmsCreate_sRGBProfile();
      if (srgb) {
        transform = cmsCreateTransform(
            srgb,
            TYPE_RGB_8,
            cmykProfile,
            TYPE_CMYK_16,
            INTENT_RELATIVE_COLORIMETRIC,
            cmsFLAGS_BLACKPOINTCOMPENSATION);
        cmsCloseProfile(srgb);
      }
      cmsCloseProfile(cmykProfile);
    }

    if (!transform) {
      profileName = QStringLiteral("内置标准 CMYK (无外部 ICC)");
    }
  }

  ~CmykConverterState() {
    if (transform) {
      cmsDeleteTransform(transform);
      transform = nullptr;
    }
  }
};

const CmykConverterState& sharedCmykConverter() {
  static const CmykConverterState instance;
  return instance;
}

}  // namespace

void convertSrgbToCmyk(
    std::uint8_t r,
    std::uint8_t g,
    std::uint8_t b,
    double& outC,
    double& outM,
    double& outY,
    double& outK) {
  const CmykConverterState& conv = sharedCmykConverter();
  if (conv.transform) {
    const std::uint8_t rgb[3] = {r, g, b};
    std::uint16_t cmyk16[4] = {0, 0, 0, 0};
    cmsDoTransform(conv.transform, rgb, cmyk16, 1);
    outC = std::clamp(static_cast<double>(cmyk16[0]) * 100.0 / 65535.0, 0.0, 100.0);
    outM = std::clamp(static_cast<double>(cmyk16[1]) * 100.0 / 65535.0, 0.0, 100.0);
    outY = std::clamp(static_cast<double>(cmyk16[2]) * 100.0 / 65535.0, 0.0, 100.0);
    outK = std::clamp(static_cast<double>(cmyk16[3]) * 100.0 / 65535.0, 0.0, 100.0);
    return;
  }

  // Fallback smooth GCR CMYK conversion when no system CMYK ICC profile is present
  const double rf = r / 255.0;
  const double gf = g / 255.0;
  const double bf = b / 255.0;
  const double k = 1.0 - std::max({rf, gf, bf});
  if (k >= 1.0 - 1e-6) {
    outC = 0.0;
    outM = 0.0;
    outY = 0.0;
    outK = 100.0;
    return;
  }
  const double inv = 1.0 / (1.0 - k);
  outC = std::clamp((1.0 - rf - k) * inv * 100.0, 0.0, 100.0);
  outM = std::clamp((1.0 - gf - k) * inv * 100.0, 0.0, 100.0);
  outY = std::clamp((1.0 - bf - k) * inv * 100.0, 0.0, 100.0);
  outK = std::clamp(k * 100.0, 0.0, 100.0);
}

QString activeCmykProfileDescription() {
  return sharedCmykConverter().profileName;
}

}  // namespace xuandu
