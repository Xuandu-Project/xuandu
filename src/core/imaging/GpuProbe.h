#pragma once

#include <QString>

namespace xuandu {

struct GpuCapabilities {
  bool hardwareAccelerated = false;
  bool forcedCpuFallback = false;
  int maxTextureSize = 0;
  int majorVersion = 0;
  int minorVersion = 0;
  QString renderer;
  QString vendor;
};

// Returns true when XUANDU_FORCE_CPU_CANVAS is set to a truthy value ("1", "true", "yes").
bool isForceCpuCanvasEnabled();

// Probes whether a hardware-accelerated OpenGL 3.3 Core GPU is available.
// The raw hardware probe is cached once per process; XUANDU_FORCE_CPU_CANVAS is checked dynamically.
GpuCapabilities probeHardwareGpu(bool ignoreEnvOverride = false);

// Helper exposed for unit testing renderer blacklist matching.
bool isSoftwareOpenGlRenderer(const QString& renderer, const QString& vendor);

}  // namespace xuandu
