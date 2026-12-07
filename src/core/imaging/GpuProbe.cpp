#include "core/imaging/GpuProbe.h"

#include <QGuiApplication>
#include <QOffscreenSurface>
#include <QOpenGLContext>
#include <QOpenGLFunctions>
#include <QSurfaceFormat>
#include <QtGlobal>

#include <mutex>

namespace xuandu {

namespace {

constexpr int kMinHardwareTextureSize = 2048;

GpuCapabilities runHardwareOpenGlProbe() {
  GpuCapabilities caps;
  if (!QGuiApplication::instance()) {
    return caps;
  }

  const QString platform = QGuiApplication::platformName().toLower();
  if (platform == QStringLiteral("offscreen") || platform == QStringLiteral("minimal")) {
    return caps;
  }

  QSurfaceFormat fmt;
  fmt.setRenderableType(QSurfaceFormat::OpenGL);
  fmt.setVersion(3, 3);
  fmt.setProfile(QSurfaceFormat::CoreProfile);

  QOffscreenSurface surface;
  surface.setFormat(fmt);
  surface.create();
  if (!surface.isValid()) {
    return caps;
  }

  QOpenGLContext context;
  context.setFormat(fmt);
  if (!context.create()) {
    return caps;
  }

  if (!context.makeCurrent(&surface)) {
    return caps;
  }

  const QSurfaceFormat actual = context.format();
  caps.majorVersion = actual.majorVersion();
  caps.minorVersion = actual.minorVersion();

  const bool meetsVersion =
      !context.isOpenGLES() &&
      (actual.majorVersion() > 3 || (actual.majorVersion() == 3 && actual.minorVersion() >= 3));

  QOpenGLFunctions* fn = context.functions();
  if (fn && meetsVersion) {
    const auto* rendererStr = reinterpret_cast<const char*>(fn->glGetString(GL_RENDERER));
    const auto* vendorStr = reinterpret_cast<const char*>(fn->glGetString(GL_VENDOR));
    if (rendererStr) {
      caps.renderer = QString::fromUtf8(rendererStr).trimmed();
    }
    if (vendorStr) {
      caps.vendor = QString::fromUtf8(vendorStr).trimmed();
    }

    GLint maxTex = 0;
    fn->glGetIntegerv(GL_MAX_TEXTURE_SIZE, &maxTex);
    caps.maxTextureSize = static_cast<int>(maxTex);

    if (caps.maxTextureSize >= kMinHardwareTextureSize &&
        !isSoftwareOpenGlRenderer(caps.renderer, caps.vendor)) {
      caps.hardwareAccelerated = true;
    }
  }

  context.doneCurrent();
  surface.destroy();
  return caps;
}

}  // namespace

bool isForceCpuCanvasEnabled() {
  const QString raw = qEnvironmentVariable("XUANDU_FORCE_CPU_CANVAS").trimmed().toLower();
  return raw == QStringLiteral("1") || raw == QStringLiteral("true") ||
         raw == QStringLiteral("yes") || raw == QStringLiteral("on");
}

bool isSoftwareOpenGlRenderer(const QString& renderer, const QString& vendor) {
  const QString combined = (renderer + QLatin1Char(' ') + vendor).toLower();
  if (combined.trimmed().isEmpty()) {
    return true;
  }
  static const QStringList kSoftwareTokens = {
      QStringLiteral("gdi generic"),
      QStringLiteral("microsoft basic render"),
      QStringLiteral("llvmpipe"),
      QStringLiteral("softpipe"),
      QStringLiteral("swiftshader"),
      QStringLiteral("mesa offscreen"),
      QStringLiteral("swrast"),
      QStringLiteral("direct3d12 (microsoft basic"),
  };
  for (const QString& token : kSoftwareTokens) {
    if (combined.contains(token)) {
      return true;
    }
  }
  return false;
}

GpuCapabilities probeHardwareGpu(bool ignoreEnvOverride) {
  if (!ignoreEnvOverride && isForceCpuCanvasEnabled()) {
    GpuCapabilities forced;
    forced.hardwareAccelerated = false;
    forced.forcedCpuFallback = true;
    return forced;
  }

  static std::once_flag probeOnce;
  static GpuCapabilities cachedCaps;
  std::call_once(probeOnce, []() { cachedCaps = runHardwareOpenGlProbe(); });
  return cachedCaps;
}

}  // namespace xuandu
