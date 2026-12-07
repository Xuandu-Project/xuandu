#pragma once

#include <QString>
#include <QStringList>

#include <functional>
#include <memory>

#include "core/imaging/ImageSurface.h"

namespace xuandu {

struct ImageLoadProgress {
  QString stage;
  double fraction = 0.0;
};

using ImageLoadProgressCallback = std::function<void(const ImageLoadProgress&)>;

struct ImageLoadResult {
  std::shared_ptr<const ImageSurface> surface;
  QString displayName;
  QString sourcePath;
  QString errorMessage;

  bool ok() const { return surface != nullptr && surface->isValid() && errorMessage.isEmpty(); }
};

QString supportedImageFileDialogFilter();
bool isSupportedImagePath(const QString& filePath);
QStringList filterSupportedImagePaths(const QStringList& filePaths);

// Synchronous image decode + mipmap pyramid builder (intended to run on a worker thread).
ImageLoadResult loadImageFromFile(
    const QString& filePath,
    const ImageLoadProgressCallback& onProgress = {});

}  // namespace xuandu
