#include "core/imaging/ImageLoader.h"

#include <QFileInfo>
#include <QImageIOHandler>
#include <QImageReader>
#include <QSize>

#include <array>

namespace xuandu {

namespace {

constexpr std::array<const char*, 12> kSupportedExtensions = {
    "tif",
    "tiff",
    "png",
    "jpg",
    "jpeg",
    "webp",
    "bmp",
    "gif",
    "tga",
    "svg",
    "pbm",
    "ppm",
};

void emitProgress(
    const ImageLoadProgressCallback& callback,
    const QString& stage,
    double fraction) {
  if (callback) {
    callback({stage, fraction});
  }
}

QSize orientedHeaderSize(const QImageReader& reader) {
  QSize size = reader.size();
  if (!size.isValid()) {
    return size;
  }
  if (reader.transformation().testFlag(QImageIOHandler::TransformationRotate90)) {
    size.transpose();
  }
  return size;
}

}  // namespace

QString supportedImageFileDialogFilter() {
  return QStringLiteral(
      "书画图像文件 (*.tif *.tiff *.png *.jpg *.jpeg *.webp *.bmp *.gif *.tga *.svg);;"
      "TIFF 图像 (*.tif *.tiff);;"
      "PNG 图像 (*.png);;"
      "JPEG 图像 (*.jpg *.jpeg);;"
      "WebP 图像 (*.webp);;"
      "BMP 图像 (*.bmp);;"
      "所有文件 (*.*)");
}

bool isSupportedImagePath(const QString& filePath) {
  const QString ext = QFileInfo(filePath).suffix().toLower();
  if (ext.isEmpty()) {
    return false;
  }
  for (const char* supported : kSupportedExtensions) {
    if (ext == QLatin1StringView(supported)) {
      return true;
    }
  }
  return false;
}

QStringList filterSupportedImagePaths(const QStringList& filePaths) {
  QStringList matched;
  matched.reserve(filePaths.size());
  for (const QString& path : filePaths) {
    if (isSupportedImagePath(path)) {
      matched.push_back(path);
    }
  }
  return matched;
}

ImageLoadResult loadImageFromFile(
    const QString& filePath,
    const ImageLoadProgressCallback& onProgress) {
  ImageLoadResult result;
  result.sourcePath = filePath;

  const QFileInfo fileInfo(filePath);
  result.displayName =
      fileInfo.fileName().isEmpty() ? QStringLiteral("未命名图像") : fileInfo.fileName();

  if (!fileInfo.exists() || !fileInfo.isFile()) {
    result.errorMessage = QStringLiteral("文件不存在或无法读取。");
    return result;
  }

  emitProgress(onProgress, QStringLiteral("正在读取图像头信息"), 0.08);

  // Disable Qt 6's default 128 MB decode cap so large high-resolution painting scans open cleanly.
  QImageReader::setAllocationLimit(0);

  QImageReader reader(filePath);
  reader.setAutoTransform(true);

  const QString format = QString::fromLatin1(reader.format()).toLower();
  const QSize headerSize = orientedHeaderSize(reader);

  int originalWidth = headerSize.isValid() ? headerSize.width() : 0;
  int originalHeight = headerSize.isValid() ? headerSize.height() : 0;
  bool isProxy = false;

  if (originalWidth > 0 && originalHeight > 0) {
    const DisplayDimensions display = computeDisplayDimensions(originalWidth, originalHeight);
    isProxy = display.isProxy;
    if (isProxy) {
      emitProgress(
          onProgress,
          QStringLiteral("检测到超大图（%1 × %2），正在生成高清显示表面")
              .arg(originalWidth)
              .arg(originalHeight),
          0.25);
      // Note: QImageReader::setScaledSize operates in pre-transform coordinates when autoTransform
      // is enabled on some codecs, so map back to raw orientation if transposed.
      QSize scaledTarget(display.width, display.height);
      if (reader.size().isValid() && reader.size() != headerSize) {
        scaledTarget.transpose();
      }
      reader.setScaledSize(scaledTarget);
    } else {
      emitProgress(onProgress, QStringLiteral("正在解码原图"), 0.25);
    }
  } else {
    emitProgress(onProgress, QStringLiteral("正在解码图像"), 0.25);
  }

  QImage decoded = reader.read();
  if (decoded.isNull()) {
    result.errorMessage = reader.errorString().isEmpty()
                              ? QStringLiteral("无法解析图像，文件可能已损坏或格式不受支持。")
                              : reader.errorString();
    return result;
  }

  if (originalWidth <= 0 || originalHeight <= 0) {
    originalWidth = decoded.width();
    originalHeight = decoded.height();
  }

  // Fallback scale if a decoder ignored setScaledSize on an extreme-resolution file
  const DisplayDimensions postCheck = computeDisplayDimensions(decoded.width(), decoded.height());
  if (postCheck.isProxy) {
    isProxy = true;
    emitProgress(onProgress, QStringLiteral("正在优化超大图显示表面"), 0.60);
    decoded = decoded.scaled(
        postCheck.width, postCheck.height, Qt::IgnoreAspectRatio, Qt::SmoothTransformation);
  }

  emitProgress(onProgress, QStringLiteral("正在构建多级缩放金字塔与缩略图"), 0.72);
  result.surface = ImageSurface::fromDecodedImage(
      std::move(decoded),
      originalWidth,
      originalHeight,
      isProxy,
      format.isEmpty() ? fileInfo.suffix().toLower() : format,
      fileInfo.size());

  if (!result.surface || !result.surface->isValid()) {
    result.errorMessage = QStringLiteral("无法构建图像显示表面。");
    return result;
  }

  emitProgress(onProgress, QStringLiteral("即将完成"), 0.96);
  return result;
}

}  // namespace xuandu
