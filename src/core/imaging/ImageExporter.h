#pragma once

#include <QString>

#include <functional>
#include <memory>

#include "core/imaging/ColorAdjustmentEngine.h"
#include "core/imaging/ImageSurface.h"

namespace xuandu {

enum class ExportImageFormat {
  Png,
  Jpeg,
  Tiff,
};

using ExportProgressCallback = std::function<void(const QString& stage, double fraction)>;

// Writes any ImageSurface (including giant out-of-core tiled BigTIFFs) to a lossless 512x512 tiled
// TIFF/BigTIFF file (optionally baking a ColorAdjustmentStack per tile on the fly).
bool writeImageSurfaceToTiledTiff(
    const ImageSurface& surface,
    const QString& destFilePath,
    bool includeAlpha,
    const ColorAdjustmentStack* optionalAdjustments = nullptr,
    const ExportProgressCallback& onProgress = {},
    QString* outError = nullptr);

// Exports a final composited ImageSurface (with optional non-destructive ColorAdjustmentStack baked)
// into PNG, JPG, or TIFF/BigTIFF.
bool exportImageSurface(
    const ImageSurface& surface,
    const ColorAdjustmentStack& adjustments,
    const QString& destFilePath,
    ExportImageFormat format,
    int jpegQuality = 95,
    const ExportProgressCallback& onProgress = {},
    QString* outError = nullptr);

}  // namespace xuandu
