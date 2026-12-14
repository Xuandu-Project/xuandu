#include "pages/painting-restoration/components/PaintingGpuSurface.h"

#include <QMetaObject>
#include <QOpenGLContext>
#include <QOpenGLShaderProgram>
#include <QPointer>
#include <QSurfaceFormat>

#include <algorithm>
#include <cmath>
#include <vector>

#include "app/AppTheme.h"
#include "core/config/MemoryBudget.h"
#include "render/CanvasShaders.h"

namespace xuandu {

namespace {

constexpr int kTileApronPx = 4;

QImage ensurePremultipliedArgb32(const QImage& image) {
  if (image.isNull() || image.format() == QImage::Format_ARGB32_Premultiplied) {
    return image;
  }
  return image.convertToFormat(QImage::Format_ARGB32_Premultiplied);
}

}  // namespace

PaintingGpuSurface::PaintingGpuSurface(QWidget* parent) : QOpenGLWidget(parent) {
  QSurfaceFormat fmt;
  fmt.setRenderableType(QSurfaceFormat::OpenGL);
  fmt.setVersion(3, 3);
  fmt.setProfile(QSurfaceFormat::CoreProfile);
  fmt.setSwapBehavior(QSurfaceFormat::DoubleBuffer);
  fmt.setSamples(0);
  setFormat(fmt);

  setAttribute(Qt::WA_TransparentForMouseEvents, true);
  setFocusPolicy(Qt::NoFocus);
}

PaintingGpuSurface::~PaintingGpuSurface() {
  if (glInitialized_ && context()) {
    makeCurrent();
    cleanupGlResources();
    doneCurrent();
  }
}

void PaintingGpuSurface::setSurface(std::shared_ptr<const ImageSurface> surface) {
  pendingSurface_ = std::move(surface);
  hasContent_ = (pendingSurface_ != nullptr && pendingSurface_->isValid());
  blankCanvas_ = false;
  blankWidth_ = 0;
  blankHeight_ = 0;
  pendingPatches_.clear();
  pendingLiveStrokeRectImg_ = QRect();
  pendingLiveStrokeImage_ = {};
  liveStrokeNeedsUpload_ = true;
  activeNeedsFullUpload_ = true;
  lastStreamLevel_ = -1;
  lastStreamTileRange_ = QRect();
  update();
}

void PaintingGpuSurface::adoptCommittedSurface(std::shared_ptr<const ImageSurface> surface) {
  if (!surface || !surface->isValid()) {
    setSurface(std::move(surface));
    return;
  }
  pendingSurface_ = std::move(surface);
  hasContent_ = true;
  blankCanvas_ = false;
  blankWidth_ = 0;
  blankHeight_ = 0;

  // If the live GPU texture grid already matches the committed dimensions, skip full re-upload!
  if (glInitialized_ && !activeNeedsFullUpload_ && !activeGrid_.tiles.empty() &&
      activeGrid_.imageWidth == pendingSurface_->displayWidth() &&
      activeGrid_.imageHeight == pendingSurface_->displayHeight()) {
    uploadedSurfacePtr_ = pendingSurface_.get();
    update();
    return;
  }

  pendingPatches_.clear();
  pendingLiveStrokeRectImg_ = QRect();
  pendingLiveStrokeImage_ = {};
  liveStrokeNeedsUpload_ = true;
  activeNeedsFullUpload_ = true;
  lastStreamLevel_ = -1;
  lastStreamTileRange_ = QRect();
  update();
}

void PaintingGpuSurface::setBlankCanvas(int width, int height) {
  pendingSurface_.reset();
  uploadedSurfacePtr_ = nullptr;
  blankWidth_ = std::max(0, width);
  blankHeight_ = std::max(0, height);
  hasContent_ = (blankWidth_ > 0 && blankHeight_ > 0);
  blankCanvas_ = hasContent_;
  pendingPatches_.clear();
  pendingLiveStrokeRectImg_ = QRect();
  pendingLiveStrokeImage_ = {};
  liveStrokeNeedsUpload_ = true;
  activeNeedsFullUpload_ = true;
  lastStreamLevel_ = -1;
  lastStreamTileRange_ = QRect();
  update();
}

void PaintingGpuSurface::clearCanvas() {
  pendingSurface_.reset();
  uploadedSurfacePtr_ = nullptr;
  pendingUnderlay_ = {};
  pendingSelectionMask_.reset();
  uploadedSelectionPtr_ = nullptr;
  selectionNeedsUpload_ = true;
  hasContent_ = false;
  blankCanvas_ = false;
  blankWidth_ = 0;
  blankHeight_ = 0;
  pendingPatches_.clear();
  pendingLiveStrokeRectImg_ = QRect();
  pendingLiveStrokeImage_ = {};
  liveStrokeNeedsUpload_ = true;
  activeNeedsFullUpload_ = true;
  underlayNeedsUpload_ = true;
  update();
}

void PaintingGpuSurface::setUnderlayImage(QImage underlayImage) {
  pendingUnderlay_ = std::move(underlayImage);
  underlayNeedsUpload_ = true;
  update();
}

void PaintingGpuSurface::setSelectionMask(std::shared_ptr<const SelectionMask> selectionMask) {
  if (pendingSelectionMask_ == selectionMask) {
    return;
  }
  const bool samePixels =
      pendingSelectionMask_ && selectionMask &&
      pendingSelectionMask_->alphaImage().cacheKey() == selectionMask->alphaImage().cacheKey();
  pendingSelectionMask_ = std::move(selectionMask);
  if (!samePixels) {
    selectionNeedsUpload_ = true;
  }
  update();
}

void PaintingGpuSurface::setMarchingAntsState(
    const QPointF& dragOffsetImg,
    double phase,
    bool hiddenByPreview) {
  const bool changed =
      selDragOffsetImg_ != dragOffsetImg || antsPhase_ != phase ||
      antsHiddenByPreview_ != hiddenByPreview;
  selDragOffsetImg_ = dragOffsetImg;
  antsPhase_ = phase;
  antsHiddenByPreview_ = hiddenByPreview;
  if (changed && pendingSelectionMask_ && !pendingSelectionMask_->isEmpty() &&
      pendingSelectionMask_->hasVisibleContour()) {
    update();
  }
}

void PaintingGpuSurface::setSelectionTransformInverse(
    bool active,
    const QTransform& invHomography,
    double wSign) {
  selTransformActive_ = active;
  if (active) {
    selTransformInvMat_(0, 0) = static_cast<float>(invHomography.m11());
    selTransformInvMat_(0, 1) = static_cast<float>(invHomography.m21());
    selTransformInvMat_(0, 2) = static_cast<float>(invHomography.m31());
    selTransformInvMat_(1, 0) = static_cast<float>(invHomography.m12());
    selTransformInvMat_(1, 1) = static_cast<float>(invHomography.m22());
    selTransformInvMat_(1, 2) = static_cast<float>(invHomography.m32());
    selTransformInvMat_(2, 0) = static_cast<float>(invHomography.m13());
    selTransformInvMat_(2, 1) = static_cast<float>(invHomography.m23());
    selTransformInvMat_(2, 2) = static_cast<float>(invHomography.m33());
    selTransformWSign_ = (wSign >= 0.0) ? 1.0f : -1.0f;
  } else {
    selTransformInvMat_.setToIdentity();
    selTransformWSign_ = 1.0f;
  }
  if (pendingSelectionMask_ && !pendingSelectionMask_->isEmpty() &&
      pendingSelectionMask_->hasVisibleContour()) {
    update();
  }
}

void PaintingGpuSurface::setActiveLayerOffset(const QPointF& offsetImg) {
  if (activeLayerOffsetImg_ == offsetImg) {
    return;
  }
  activeLayerOffsetImg_ = offsetImg;
  update();
}

void PaintingGpuSurface::setAdjustmentLut(const DisplayColorLut& lut) {
  pendingAdjustmentLut_ = lut;
  adjustmentLutNeedsUpload_ = true;
  update();
}

void PaintingGpuSurface::uploadDirtyRect(const QRect& dirtyRect, const QImage& regionPixels) {
  if (dirtyRect.isEmpty() || regionPixels.isNull()) {
    return;
  }
  pendingPatches_.push_back({dirtyRect, ensurePremultipliedArgb32(regionPixels)});
  update();
}

void PaintingGpuSurface::setLiveStrokeOverlay(const QRect& rectImg, const QImage& pixels) {
  if (rectImg.isEmpty() || pixels.isNull()) {
    clearLiveStrokeOverlay();
    return;
  }
  pendingLiveStrokeRectImg_ = rectImg;
  pendingLiveStrokeImage_ = ensurePremultipliedArgb32(pixels);
  liveStrokeNeedsUpload_ = true;
  update();
}

void PaintingGpuSurface::clearLiveStrokeOverlay() {
  const bool hadAny =
      !liveStrokeRectImg_.isEmpty() || !pendingLiveStrokeRectImg_.isEmpty() || liveStrokeTex_ != 0;
  pendingLiveStrokeRectImg_ = QRect();
  pendingLiveStrokeImage_ = {};
  liveStrokeNeedsUpload_ = true;
  if (hadAny) {
    update();
  }
}

void PaintingGpuSurface::setViewState(
    const ArtboardRect& artboardLocal,
    double zoomScale,
    int imageWidth,
    int imageHeight,
    bool showUnderlay,
    bool strokeActive) {
  const bool changed =
      artboardLocal_.x != artboardLocal.x || artboardLocal_.y != artboardLocal.y ||
      artboardLocal_.width != artboardLocal.width ||
      artboardLocal_.height != artboardLocal.height || zoomScale_ != zoomScale ||
      imageWidth_ != imageWidth || imageHeight_ != imageHeight || showUnderlay_ != showUnderlay ||
      strokeActive_ != strokeActive;
  artboardLocal_ = artboardLocal;
  zoomScale_ = zoomScale;
  imageWidth_ = imageWidth;
  imageHeight_ = imageHeight;
  showUnderlay_ = showUnderlay;
  strokeActive_ = strokeActive;
  if (changed) {
    update();
  }
}

void PaintingGpuSurface::initializeGL() {
  if (!initializeOpenGLFunctions()) {
    glFailed_ = true;
    emit gpuInitFailed();
    return;
  }

  connect(context(), &QOpenGLContext::aboutToBeDestroyed, this, [this]() {
    if (glInitialized_) {
      makeCurrent();
      cleanupGlResources();
      doneCurrent();
    }
  });

  GLint maxTex = 4096;
  glGetIntegerv(GL_MAX_TEXTURE_SIZE, &maxTex);
  maxTextureSize_ = std::max(2048, static_cast<int>(maxTex));

  shader_ = std::make_unique<QOpenGLShaderProgram>();
  if (!shader_->addShaderFromSourceCode(QOpenGLShader::Vertex, shaders::kVertexShaderSrc) ||
      !shader_->addShaderFromSourceCode(QOpenGLShader::Fragment, shaders::kFragmentShaderSrc) ||
      !shader_->link()) {
    shader_.reset();
    glFailed_ = true;
    emit gpuInitFailed();
    return;
  }

  locViewportSize_ = shader_->uniformLocation("uViewportSize");
  locQuadRect_ = shader_->uniformLocation("uQuadRect");
  locTexCoordRect_ = shader_->uniformLocation("uTexCoordRect");
  locTileOrigin_ = shader_->uniformLocation("uTileOrigin");
  locTileSize_ = shader_->uniformLocation("uTileSize");
  locImageSize_ = shader_->uniformLocation("uImageSize");
  locTexSize_ = shader_->uniformLocation("uTexSize");
  locColor_ = shader_->uniformLocation("uColor");
  locScale_ = shader_->uniformLocation("uScale");
  locDpr_ = shader_->uniformLocation("uDpr");
  locMode_ = shader_->uniformLocation("uMode");
  locUsePixelated_ = shader_->uniformLocation("uUsePixelated");
  locShowPixelGrid_ = shader_->uniformLocation("uShowPixelGrid");
  locMaxLod_ = shader_->uniformLocation("uMaxLod");
  locSelOffsetUv_ = shader_->uniformLocation("uSelOffsetUv");
  locSelStepUv_ = shader_->uniformLocation("uSelStepUv");
  locAntsPhase_ = shader_->uniformLocation("uAntsPhase");
  locSelUseMatrix_ = shader_->uniformLocation("uSelUseMatrix");
  locSelInvMatrix_ = shader_->uniformLocation("uSelInvMatrix");
  locSelMaskOrigin_ = shader_->uniformLocation("uSelMaskOrigin");
  locSelMaskSize_ = shader_->uniformLocation("uSelMaskSize");
  locSelStepImg_ = shader_->uniformLocation("uSelStepImg");
  locSelWSign_ = shader_->uniformLocation("uSelWSign");
  locSelSrcBounds_ = shader_->uniformLocation("uSelSrcBounds");
  locAdjustmentLut_ = shader_->uniformLocation("uAdjustmentLut");
  locUseAdjustmentLut_ = shader_->uniformLocation("uUseAdjustmentLut");
  locDisplayLut_ = shader_->uniformLocation("uDisplayLut");
  locUseDisplayLut_ = shader_->uniformLocation("uUseDisplayLut");
  locTex_ = shader_->uniformLocation("uTex");

  static constexpr float kUnitQuad[12] = {
      0.0f, 0.0f, 1.0f, 0.0f, 0.0f, 1.0f, 1.0f, 0.0f, 1.0f, 1.0f, 0.0f, 1.0f,
  };

  glGenVertexArrays(1, &vao_);
  glGenBuffers(1, &vbo_);
  glBindVertexArray(vao_);
  glBindBuffer(GL_ARRAY_BUFFER, vbo_);
  glBufferData(GL_ARRAY_BUFFER, sizeof(kUnitQuad), kUnitQuad, GL_STATIC_DRAW);
  glEnableVertexAttribArray(0);
  glVertexAttribPointer(0, 2, GL_FLOAT, GL_FALSE, 2 * sizeof(float), nullptr);
  glBindBuffer(GL_ARRAY_BUFFER, 0);
  glBindVertexArray(0);

  uploadDisplayLutTexture();

  glInitialized_ = true;
  glFailed_ = false;
}

void PaintingGpuSurface::resizeGL(int /*w*/, int /*h*/) {}

void PaintingGpuSurface::cleanupGlResources() {
  destroyGrid(activeGrid_);
  destroyGrid(underlayGrid_);
  destroyStreamedTileCache();
  destroyLiveStrokeTexture();
  destroyAdjustmentLutTexture();
  destroyDisplayLutTexture();
  destroySelectionTexture();
  if (vbo_ != 0) {
    glDeleteBuffers(1, &vbo_);
    vbo_ = 0;
  }
  if (vao_ != 0) {
    glDeleteVertexArrays(1, &vao_);
    vao_ = 0;
  }
  shader_.reset();
  glInitialized_ = false;
}

void PaintingGpuSurface::destroyStreamedTileCache() {
  for (const auto& entry : streamedTileLru_) {
    if (entry.second.textureId != 0) {
      glDeleteTextures(1, &entry.second.textureId);
    }
  }
  streamedTileLru_.clear();
  streamedTileMap_.clear();
  lastStreamLevel_ = -1;
  lastStreamTileRange_ = QRect();
}

void PaintingGpuSurface::destroyLiveStrokeTexture() {
  if (liveStrokeTex_ != 0) {
    glDeleteTextures(1, &liveStrokeTex_);
    liveStrokeTex_ = 0;
  }
  liveStrokeRectImg_ = QRect();
}

void PaintingGpuSurface::destroyDisplayLutTexture() {
  if (displayLutTex_ != 0) {
    glDeleteTextures(1, &displayLutTex_);
    displayLutTex_ = 0;
  }
  displayLutActive_ = false;
}

void PaintingGpuSurface::uploadDisplayLutTexture() {
  destroyDisplayLutTexture();
  const DisplayColorLut& lut = systemDisplayColorLut();
  if (!lut.isValid()) {
    return;
  }
  constexpr int N = DisplayColorLut::kGridSize;
  glGenTextures(1, &displayLutTex_);
  glBindTexture(GL_TEXTURE_3D, displayLutTex_);
  glTexParameteri(GL_TEXTURE_3D, GL_TEXTURE_WRAP_S, GL_CLAMP_TO_EDGE);
  glTexParameteri(GL_TEXTURE_3D, GL_TEXTURE_WRAP_T, GL_CLAMP_TO_EDGE);
  glTexParameteri(GL_TEXTURE_3D, GL_TEXTURE_WRAP_R, GL_CLAMP_TO_EDGE);
  glTexParameteri(GL_TEXTURE_3D, GL_TEXTURE_MIN_FILTER, GL_LINEAR);
  glTexParameteri(GL_TEXTURE_3D, GL_TEXTURE_MAG_FILTER, GL_LINEAR);
  glPixelStorei(GL_UNPACK_ALIGNMENT, 1);
  glTexImage3D(
      GL_TEXTURE_3D,
      0,
      GL_RGB8,
      N,
      N,
      N,
      0,
      GL_RGB,
      GL_UNSIGNED_BYTE,
      lut.rgbData.data());
  glPixelStorei(GL_UNPACK_ALIGNMENT, 4);
  glBindTexture(GL_TEXTURE_3D, 0);
  displayLutActive_ = true;
}

void PaintingGpuSurface::destroyAdjustmentLutTexture() {
  if (adjustmentLutTex_ != 0) {
    glDeleteTextures(1, &adjustmentLutTex_);
    adjustmentLutTex_ = 0;
  }
  adjustmentLutActive_ = false;
}

void PaintingGpuSurface::flushAdjustmentLutUpload() {
  if (!adjustmentLutNeedsUpload_) {
    return;
  }
  adjustmentLutNeedsUpload_ = false;
  if (!pendingAdjustmentLut_.isValid()) {
    adjustmentLutActive_ = false;
    return;
  }
  constexpr int N = DisplayColorLut::kGridSize;
  const bool needAlloc = (adjustmentLutTex_ == 0);
  if (needAlloc) {
    glGenTextures(1, &adjustmentLutTex_);
  }
  glBindTexture(GL_TEXTURE_3D, adjustmentLutTex_);
  glPixelStorei(GL_UNPACK_ALIGNMENT, 1);
  if (needAlloc) {
    glTexParameteri(GL_TEXTURE_3D, GL_TEXTURE_WRAP_S, GL_CLAMP_TO_EDGE);
    glTexParameteri(GL_TEXTURE_3D, GL_TEXTURE_WRAP_T, GL_CLAMP_TO_EDGE);
    glTexParameteri(GL_TEXTURE_3D, GL_TEXTURE_WRAP_R, GL_CLAMP_TO_EDGE);
    glTexParameteri(GL_TEXTURE_3D, GL_TEXTURE_MIN_FILTER, GL_LINEAR);
    glTexParameteri(GL_TEXTURE_3D, GL_TEXTURE_MAG_FILTER, GL_LINEAR);
    glTexImage3D(
        GL_TEXTURE_3D,
        0,
        GL_RGB8,
        N,
        N,
        N,
        0,
        GL_RGB,
        GL_UNSIGNED_BYTE,
        pendingAdjustmentLut_.rgbData.data());
  } else {
    glTexSubImage3D(
        GL_TEXTURE_3D,
        0,
        0,
        0,
        0,
        N,
        N,
        N,
        GL_RGB,
        GL_UNSIGNED_BYTE,
        pendingAdjustmentLut_.rgbData.data());
  }
  glPixelStorei(GL_UNPACK_ALIGNMENT, 4);
  glBindTexture(GL_TEXTURE_3D, 0);
  adjustmentLutActive_ = true;
}

void PaintingGpuSurface::bindColorLuts() {
  const bool useAdj = adjustmentLutActive_ && adjustmentLutTex_ != 0;
  shader_->setUniformValue(locUseAdjustmentLut_, useAdj ? 1 : 0);
  if (useAdj) {
    glActiveTexture(GL_TEXTURE2);
    glBindTexture(GL_TEXTURE_3D, adjustmentLutTex_);
    shader_->setUniformValue(locAdjustmentLut_, 2);
  }
  const bool useDisp = displayLutActive_ && displayLutTex_ != 0;
  shader_->setUniformValue(locUseDisplayLut_, useDisp ? 1 : 0);
  if (useDisp) {
    glActiveTexture(GL_TEXTURE1);
    glBindTexture(GL_TEXTURE_3D, displayLutTex_);
    shader_->setUniformValue(locDisplayLut_, 1);
  }
}

void PaintingGpuSurface::destroyGrid(TextureGrid& grid) {
  for (const GpuTile& tile : grid.tiles) {
    if (tile.textureId != 0) {
      glDeleteTextures(1, &tile.textureId);
    }
  }
  grid.tiles.clear();
  grid.imageWidth = 0;
  grid.imageHeight = 0;
}

void PaintingGpuSurface::destroySelectionTexture() {
  if (selectionTex_ != 0) {
    glDeleteTextures(1, &selectionTex_);
    selectionTex_ = 0;
  }
  uploadedSelectionPtr_ = nullptr;
}

void PaintingGpuSurface::uploadSelectionMaskTexture(const SelectionMask& mask) {
  destroySelectionTexture();
  if (mask.isEmpty() || !mask.hasVisibleContour()) {
    return;
  }

  QImage img = mask.alphaImage();
  if (img.format() != QImage::Format_Grayscale8) {
    img = img.convertToFormat(QImage::Format_Grayscale8);
  }
  if (img.width() > maxTextureSize_ || img.height() > maxTextureSize_) {
    img = img.scaled(maxTextureSize_, maxTextureSize_, Qt::KeepAspectRatio, Qt::FastTransformation);
  }

  glGenTextures(1, &selectionTex_);
  glBindTexture(GL_TEXTURE_2D, selectionTex_);
  glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_S, GL_CLAMP_TO_EDGE);
  glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_T, GL_CLAMP_TO_EDGE);
  glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_NEAREST);
  glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_NEAREST);

  glPixelStorei(GL_UNPACK_ALIGNMENT, 1);
  glPixelStorei(GL_UNPACK_ROW_LENGTH, img.bytesPerLine());
  glTexImage2D(
      GL_TEXTURE_2D,
      0,
      GL_R8,
      img.width(),
      img.height(),
      0,
      GL_RED,
      GL_UNSIGNED_BYTE,
      img.constBits());
  glPixelStorei(GL_UNPACK_ROW_LENGTH, 0);
  glPixelStorei(GL_UNPACK_ALIGNMENT, 4);
  glBindTexture(GL_TEXTURE_2D, 0);
  uploadedSelectionPtr_ = &mask;
}

void PaintingGpuSurface::uploadFullImageToGrid(const QImage& rawImage, TextureGrid& grid) {
  destroyGrid(grid);
  if (rawImage.isNull()) {
    return;
  }

  const QImage img = ensurePremultipliedArgb32(rawImage);
  const int imgW = img.width();
  const int imgH = img.height();
  grid.imageWidth = imgW;
  grid.imageHeight = imgH;

  const bool singleTile = (imgW <= maxTextureSize_ && imgH <= maxTextureSize_);
  const int tileCore = singleTile ? std::max(imgW, imgH) : std::max(512, maxTextureSize_ - 2 * kTileApronPx);
  const int apron = singleTile ? 0 : kTileApronPx;

  glPixelStorei(GL_UNPACK_ALIGNMENT, 4);
  glPixelStorei(GL_UNPACK_ROW_LENGTH, img.bytesPerLine() / 4);

  for (int y = 0; y < imgH; y += tileCore) {
    const int contentH = std::min(tileCore, imgH - y);
    for (int x = 0; x < imgW; x += tileCore) {
      const int contentW = std::min(tileCore, imgW - x);

      const QRect contentRect(x, y, contentW, contentH);
      const QRect texRect =
          contentRect.adjusted(-apron, -apron, apron, apron).intersected(QRect(0, 0, imgW, imgH));

      GpuTile tile;
      tile.contentRect = contentRect;
      tile.texRect = texRect;
      tile.mipmapsDirty = false;

      glGenTextures(1, &tile.textureId);
      glBindTexture(GL_TEXTURE_2D, tile.textureId);
      glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_S, GL_CLAMP_TO_EDGE);
      glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_T, GL_CLAMP_TO_EDGE);
      glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_LINEAR_MIPMAP_LINEAR);
      glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_LINEAR);

      const uchar* startPtr = img.constScanLine(texRect.y()) + texRect.x() * 4;
      glTexImage2D(
          GL_TEXTURE_2D,
          0,
          GL_RGBA8,
          texRect.width(),
          texRect.height(),
          0,
          GL_BGRA,
          GL_UNSIGNED_BYTE,
          startPtr);
      glGenerateMipmap(GL_TEXTURE_2D);

      grid.tiles.push_back(tile);
    }
  }

  glPixelStorei(GL_UNPACK_ROW_LENGTH, 0);
  glBindTexture(GL_TEXTURE_2D, 0);
}

void PaintingGpuSurface::allocateTransparentGrid(int imgW, int imgH, TextureGrid& grid) {
  destroyGrid(grid);
  if (imgW <= 0 || imgH <= 0) {
    return;
  }

  grid.imageWidth = imgW;
  grid.imageHeight = imgH;

  const bool singleTile = (imgW <= maxTextureSize_ && imgH <= maxTextureSize_);
  const int tileCore = singleTile ? std::max(imgW, imgH) : std::max(512, maxTextureSize_ - 2 * kTileApronPx);
  const int apron = singleTile ? 0 : kTileApronPx;

  glPixelStorei(GL_UNPACK_ALIGNMENT, 4);
  glPixelStorei(GL_UNPACK_ROW_LENGTH, 0);

  std::vector<uchar> zeros;
  for (int y = 0; y < imgH; y += tileCore) {
    const int contentH = std::min(tileCore, imgH - y);
    for (int x = 0; x < imgW; x += tileCore) {
      const int contentW = std::min(tileCore, imgW - x);

      const QRect contentRect(x, y, contentW, contentH);
      const QRect texRect =
          contentRect.adjusted(-apron, -apron, apron, apron).intersected(QRect(0, 0, imgW, imgH));

      const std::size_t byteCount =
          static_cast<std::size_t>(texRect.width()) * static_cast<std::size_t>(texRect.height()) * 4;
      if (zeros.size() < byteCount) {
        zeros.assign(byteCount, 0);
      }

      GpuTile tile;
      tile.contentRect = contentRect;
      tile.texRect = texRect;
      tile.mipmapsDirty = false;

      glGenTextures(1, &tile.textureId);
      glBindTexture(GL_TEXTURE_2D, tile.textureId);
      glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_S, GL_CLAMP_TO_EDGE);
      glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_T, GL_CLAMP_TO_EDGE);
      glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_LINEAR_MIPMAP_LINEAR);
      glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_LINEAR);

      glTexImage2D(
          GL_TEXTURE_2D,
          0,
          GL_RGBA8,
          texRect.width(),
          texRect.height(),
          0,
          GL_BGRA,
          GL_UNSIGNED_BYTE,
          zeros.data());
      glGenerateMipmap(GL_TEXTURE_2D);

      grid.tiles.push_back(tile);
    }
  }

  glBindTexture(GL_TEXTURE_2D, 0);
}

void PaintingGpuSurface::applyPatchToGrid(const PendingPatch& patch, TextureGrid& grid) {
  if (patch.dirtyRect.isEmpty() || patch.pixels.isNull() || grid.tiles.empty()) {
    return;
  }

  glPixelStorei(GL_UNPACK_ALIGNMENT, 4);
  glPixelStorei(GL_UNPACK_ROW_LENGTH, patch.pixels.bytesPerLine() / 4);

  for (GpuTile& tile : grid.tiles) {
    const QRect hit = patch.dirtyRect.intersected(tile.texRect);
    if (hit.isEmpty()) {
      continue;
    }

    const int srcOffX = hit.x() - patch.dirtyRect.x();
    const int srcOffY = hit.y() - patch.dirtyRect.y();
    const int dstOffX = hit.x() - tile.texRect.x();
    const int dstOffY = hit.y() - tile.texRect.y();

    const uchar* ptr = patch.pixels.constScanLine(srcOffY) + srcOffX * 4;
    glBindTexture(GL_TEXTURE_2D, tile.textureId);
    glTexSubImage2D(
        GL_TEXTURE_2D,
        0,
        dstOffX,
        dstOffY,
        hit.width(),
        hit.height(),
        GL_BGRA,
        GL_UNSIGNED_BYTE,
        ptr);
    tile.mipmapsDirty = true;
  }

  glPixelStorei(GL_UNPACK_ROW_LENGTH, 0);
  glBindTexture(GL_TEXTURE_2D, 0);
}

void PaintingGpuSurface::ensureGridMipmaps(TextureGrid& grid) {
  for (GpuTile& tile : grid.tiles) {
    if (tile.mipmapsDirty && tile.textureId != 0) {
      glBindTexture(GL_TEXTURE_2D, tile.textureId);
      glGenerateMipmap(GL_TEXTURE_2D);
      tile.mipmapsDirty = false;
    }
  }
  glBindTexture(GL_TEXTURE_2D, 0);
}

void PaintingGpuSurface::drawSolidQuad(const QRectF& rectLocal, float r, float g, float b, float a) {
  shader_->setUniformValue(locMode_, 0);
  shader_->setUniformValue(
      locQuadRect_,
      static_cast<float>(rectLocal.x()),
      static_cast<float>(rectLocal.y()),
      static_cast<float>(rectLocal.width()),
      static_cast<float>(rectLocal.height()));
  shader_->setUniformValue(locColor_, r * a, g * a, b * a, a);
  glDrawArrays(GL_TRIANGLES, 0, 6);
}

void PaintingGpuSurface::drawCheckerQuad(const QRectF& rectLocal, double dpr) {
  shader_->setUniformValue(locMode_, 1);
  shader_->setUniformValue(
      locQuadRect_,
      static_cast<float>(rectLocal.x()),
      static_cast<float>(rectLocal.y()),
      static_cast<float>(rectLocal.width()),
      static_cast<float>(rectLocal.height()));
  shader_->setUniformValue(locDpr_, static_cast<float>(dpr));
  glDrawArrays(GL_TRIANGLES, 0, 6);
}

void PaintingGpuSurface::drawBlankPixelGridQuad(const QRectF& rectLocal, double dpr) {
  shader_->setUniformValue(locMode_, 3);
  shader_->setUniformValue(
      locQuadRect_,
      static_cast<float>(rectLocal.x()),
      static_cast<float>(rectLocal.y()),
      static_cast<float>(rectLocal.width()),
      static_cast<float>(rectLocal.height()));
  shader_->setUniformValue(locTileOrigin_, 0.0f, 0.0f);
  shader_->setUniformValue(
      locTileSize_, static_cast<float>(imageWidth_), static_cast<float>(imageHeight_));
  shader_->setUniformValue(
      locImageSize_, static_cast<float>(imageWidth_), static_cast<float>(imageHeight_));
  shader_->setUniformValue(locScale_, static_cast<float>(zoomScale_));
  shader_->setUniformValue(locDpr_, static_cast<float>(dpr));
  glDrawArrays(GL_TRIANGLES, 0, 6);
}

void PaintingGpuSurface::drawMarchingAntsQuad(const QRectF& rectLocal, double dpr) {
  if (selectionTex_ == 0 || antsHiddenByPreview_ || !pendingSelectionMask_ ||
      imageWidth_ <= 0 || imageHeight_ <= 0 || rectLocal.width() <= 0.0 ||
      rectLocal.height() <= 0.0) {
    return;
  }

  const int maskW = std::max(1, pendingSelectionMask_->alphaImage().width());
  const int maskH = std::max(1, pendingSelectionMask_->alphaImage().height());
  const double totalOffX = pendingSelectionMask_->origin().x() + selDragOffsetImg_.x();
  const double totalOffY = pendingSelectionMask_->origin().y() + selDragOffsetImg_.y();

  const float uvScaleX = static_cast<float>(imageWidth_) / static_cast<float>(maskW);
  const float uvScaleY = static_cast<float>(imageHeight_) / static_cast<float>(maskH);
  const float offU = static_cast<float>(-totalOffX / maskW);
  const float offV = static_cast<float>(-totalOffY / maskH);
  const float stepU = static_cast<float>(uvScaleX / std::max(1.0, rectLocal.width() * dpr));
  const float stepV = static_cast<float>(uvScaleY / std::max(1.0, rectLocal.height() * dpr));

  shader_->setUniformValue(locMode_, 4);
  shader_->setUniformValue(
      locQuadRect_,
      static_cast<float>(rectLocal.x()),
      static_cast<float>(rectLocal.y()),
      static_cast<float>(rectLocal.width()),
      static_cast<float>(rectLocal.height()));
  shader_->setUniformValue(locTexCoordRect_, 0.0f, 0.0f, uvScaleX, uvScaleY);
  shader_->setUniformValue(locTileOrigin_, 0.0f, 0.0f);
  shader_->setUniformValue(
      locTileSize_, static_cast<float>(imageWidth_), static_cast<float>(imageHeight_));
  shader_->setUniformValue(locDpr_, static_cast<float>(dpr));
  shader_->setUniformValue(locSelOffsetUv_, offU, offV);
  shader_->setUniformValue(locSelStepUv_, stepU, stepV);
  shader_->setUniformValue(locAntsPhase_, static_cast<float>(antsPhase_));
  shader_->setUniformValue(locSelUseMatrix_, selTransformActive_ ? 1 : 0);
  if (selTransformActive_) {
    const QRect b = pendingSelectionMask_->bounds();
    const float stepImgX = static_cast<float>(imageWidth_ / std::max(1.0, rectLocal.width() * dpr));
    const float stepImgY = static_cast<float>(imageHeight_ / std::max(1.0, rectLocal.height() * dpr));
    shader_->setUniformValue(locSelInvMatrix_, selTransformInvMat_);
    shader_->setUniformValue(
        locSelMaskOrigin_,
        static_cast<float>(pendingSelectionMask_->origin().x()),
        static_cast<float>(pendingSelectionMask_->origin().y()));
    shader_->setUniformValue(
        locSelMaskSize_, static_cast<float>(maskW), static_cast<float>(maskH));
    shader_->setUniformValue(locSelStepImg_, stepImgX, stepImgY);
    shader_->setUniformValue(locSelWSign_, selTransformWSign_);
    shader_->setUniformValue(
        locSelSrcBounds_,
        static_cast<float>(b.left()),
        static_cast<float>(b.top()),
        static_cast<float>(b.left() + b.width()),
        static_cast<float>(b.top() + b.height()));
  }

  glActiveTexture(GL_TEXTURE0);
  shader_->setUniformValue(locTex_, 0);
  glBindTexture(GL_TEXTURE_2D, selectionTex_);
  glDrawArrays(GL_TRIANGLES, 0, 6);
  glBindTexture(GL_TEXTURE_2D, 0);
}

void PaintingGpuSurface::drawTextureGrid(
    const TextureGrid& grid,
    bool allowPixelGrid,
    double dpr,
    const QPointF& offsetImg,
    bool stretchToCanvas) {
  if (grid.tiles.empty() || grid.imageWidth <= 0 || grid.imageHeight <= 0 ||
      artboardLocal_.width <= 0.0 || artboardLocal_.height <= 0.0) {
    return;
  }

  const double canvasW = (imageWidth_ > 0) ? imageWidth_ : grid.imageWidth;
  const double canvasH = (imageHeight_ > 0) ? imageHeight_ : grid.imageHeight;
  const double tileSpaceW = stretchToCanvas ? static_cast<double>(grid.imageWidth) : canvasW;
  const double tileSpaceH = stretchToCanvas ? static_cast<double>(grid.imageHeight) : canvasH;
  const double shiftVpX = (offsetImg.x() / canvasW) * artboardLocal_.width;
  const double shiftVpY = (offsetImg.y() / canvasH) * artboardLocal_.height;

  const bool usePixelated = !stretchToCanvas && (zoomScale_ >= kPixelatedZoomThreshold);
  const bool showGrid =
      !stretchToCanvas && allowPixelGrid && (zoomScale_ >= kPixelGridZoomThreshold);
  const double effScale = stretchToCanvas
                              ? (artboardLocal_.width / std::max(1.0, tileSpaceW))
                              : zoomScale_;

  shader_->setUniformValue(locMode_, 2);
  shader_->setUniformValue(
      locImageSize_, static_cast<float>(grid.imageWidth), static_cast<float>(grid.imageHeight));
  shader_->setUniformValue(locScale_, static_cast<float>(effScale));
  shader_->setUniformValue(locDpr_, static_cast<float>(dpr));
  shader_->setUniformValue(locUsePixelated_, usePixelated ? 1 : 0);
  shader_->setUniformValue(locShowPixelGrid_, showGrid ? 1 : 0);
  bindColorLuts();

  glActiveTexture(GL_TEXTURE0);
  shader_->setUniformValue(locTex_, 0);

  for (const GpuTile& tile : grid.tiles) {
    if (tile.textureId == 0) {
      continue;
    }

    const double qx =
        artboardLocal_.x + shiftVpX +
        (static_cast<double>(tile.contentRect.x()) / tileSpaceW) * artboardLocal_.width;
    const double qy =
        artboardLocal_.y + shiftVpY +
        (static_cast<double>(tile.contentRect.y()) / tileSpaceH) * artboardLocal_.height;
    const double qw = (static_cast<double>(tile.contentRect.width()) / tileSpaceW) * artboardLocal_.width;
    const double qh = (static_cast<double>(tile.contentRect.height()) / tileSpaceH) * artboardLocal_.height;

    const float u0 =
        static_cast<float>(tile.contentRect.x() - tile.texRect.x()) / tile.texRect.width();
    const float v0 =
        static_cast<float>(tile.contentRect.y() - tile.texRect.y()) / tile.texRect.height();
    const float u1 =
        static_cast<float>(tile.contentRect.x() + tile.contentRect.width() - tile.texRect.x()) /
        tile.texRect.width();
    const float v1 =
        static_cast<float>(tile.contentRect.y() + tile.contentRect.height() - tile.texRect.y()) /
        tile.texRect.height();

    const int maxDim = std::max(tile.texRect.width(), tile.texRect.height());
    const float maxLod =
        tile.mipmapsDirty ? 0.0f : std::floor(std::log2(static_cast<float>(std::max(1, maxDim))));

    shader_->setUniformValue(
        locQuadRect_,
        static_cast<float>(qx),
        static_cast<float>(qy),
        static_cast<float>(qw),
        static_cast<float>(qh));
    shader_->setUniformValue(locTexCoordRect_, u0, v0, u1, v1);
    shader_->setUniformValue(
        locTileOrigin_,
        static_cast<float>(tile.contentRect.x()),
        static_cast<float>(tile.contentRect.y()));
    shader_->setUniformValue(
        locTileSize_,
        static_cast<float>(tile.contentRect.width()),
        static_cast<float>(tile.contentRect.height()));
    shader_->setUniformValue(
        locTexSize_,
        static_cast<float>(tile.texRect.width()),
        static_cast<float>(tile.texRect.height()));
    shader_->setUniformValue(locMaxLod_, maxLod);

    glBindTexture(GL_TEXTURE_2D, tile.textureId);
    glDrawArrays(GL_TRIANGLES, 0, 6);
  }

  glBindTexture(GL_TEXTURE_2D, 0);
}

bool PaintingGpuSurface::drawTiledSurfaceStreamed(double dpr, const QPointF& offsetImg) {
  if (!pendingSurface_ || !pendingSurface_->isTiled() || imageWidth_ <= 0 || imageHeight_ <= 0 ||
      artboardLocal_.width <= 0.0 || artboardLocal_.height <= 0.0) {
    return false;
  }

  auto pyramid = pendingSurface_->tiledPyramid();
  if (!pyramid) {
    return false;
  }

  const int ovLevel = pyramid->overviewLevel();
  const double effZoomPhys = std::max(1e-4, zoomScale_ * dpr);
  const int desiredLevel =
      std::clamp(static_cast<int>(std::floor(-std::log2(effZoomPhys))), 0, ovLevel);

  // Zoomed out far enough that resident overview already meets screen resolution -> zero streaming!
  if (desiredLevel >= ovLevel) {
    if (lastStreamLevel_ != desiredLevel) {
      lastStreamLevel_ = desiredLevel;
      lastStreamTileRange_ = QRect();
      ++tileRequestGeneration_;
      pyramid->setActiveRequestGeneration(tileRequestGeneration_);
    }
    drawTextureGrid(activeGrid_, false, dpr, offsetImg, true);
    return true;
  }

  const double canvasW = static_cast<double>(imageWidth_);
  const double canvasH = static_cast<double>(imageHeight_);
  const double shiftVpX = (offsetImg.x() / canvasW) * artboardLocal_.width;
  const double shiftVpY = (offsetImg.y() / canvasH) * artboardLocal_.height;

  const double visX0 = std::clamp(
      (0.0 - (artboardLocal_.x + shiftVpX)) / artboardLocal_.width * canvasW, 0.0, canvasW);
  const double visX1 = std::clamp(
      (static_cast<double>(width()) - (artboardLocal_.x + shiftVpX)) / artboardLocal_.width *
          canvasW,
      0.0,
      canvasW);
  const double visY0 = std::clamp(
      (0.0 - (artboardLocal_.y + shiftVpY)) / artboardLocal_.height * canvasH, 0.0, canvasH);
  const double visY1 = std::clamp(
      (static_cast<double>(height()) - (artboardLocal_.y + shiftVpY)) / artboardLocal_.height *
          canvasH,
      0.0,
      canvasH);

  if (visX1 <= visX0 || visY1 <= visY0) {
    return true;
  }

  const int scaleFactor = 1 << desiredLevel;
  const int maxCols = pyramid->tileCols(desiredLevel);
  const int maxRows = pyramid->tileRows(desiredLevel);
  const int tx0 = std::clamp(
      static_cast<int>(std::floor(visX0 / (scaleFactor * kPyramidTileSize))), 0, maxCols - 1);
  const int tx1 = std::clamp(
      static_cast<int>(std::floor((visX1 - 0.001) / (scaleFactor * kPyramidTileSize))),
      0,
      maxCols - 1);
  const int ty0 = std::clamp(
      static_cast<int>(std::floor(visY0 / (scaleFactor * kPyramidTileSize))), 0, maxRows - 1);
  const int ty1 = std::clamp(
      static_cast<int>(std::floor((visY1 - 0.001) / (scaleFactor * kPyramidTileSize))),
      0,
      maxRows - 1);

  const QRect tileRange(tx0, ty0, tx1 - tx0 + 1, ty1 - ty0 + 1);
  if (desiredLevel != lastStreamLevel_ || tileRange != lastStreamTileRange_ ||
      pyramid->activeRequestGeneration() != tileRequestGeneration_) {
    lastStreamLevel_ = desiredLevel;
    lastStreamTileRange_ = tileRange;
    ++tileRequestGeneration_;
    pyramid->setActiveRequestGeneration(tileRequestGeneration_);
  }

  const double centerTx = (tx0 + tx1) * 0.5;
  const double centerTy = (ty0 + ty1) * 0.5;
  struct VisibleTileReq {
    int tx = 0;
    int ty = 0;
    double distSq = 0.0;
  };
  std::vector<VisibleTileReq> visibleTiles;
  visibleTiles.reserve(static_cast<std::size_t>(tileRange.width() * tileRange.height()));
  for (int ty = ty0; ty <= ty1; ++ty) {
    for (int tx = tx0; tx <= tx1; ++tx) {
      const double dx = tx - centerTx;
      const double dy = ty - centerTy;
      visibleTiles.push_back({tx, ty, dx * dx + dy * dy});
    }
  }
  std::sort(visibleTiles.begin(), visibleTiles.end(), [](const auto& a, const auto& b) {
    return a.distSq < b.distSq;
  });

  const std::uint64_t dirtyRev = pendingSurface_->dirtyTileRevision();
  const DirtyTileMap* dirtyMap = pendingSurface_->dirtyTiles();
  int uploadsThisFrame = 0;
  const int kMaxUploadsPerFrame = memoryBudget().maxGpuTileUploadsPerFrame;
  bool anyMissingTile = false;

  std::vector<std::pair<QRect, StreamedGpuTileEntry>> readyToDraw;
  readyToDraw.reserve(visibleTiles.size());

  QPointer<PaintingGpuSurface> safeThis(this);
  for (const auto& req : visibleTiles) {
    const TileKey tKey{desiredLevel, req.tx, req.ty};
    const bool tileIsDirty = (dirtyMap != nullptr && dirtyMap->contains(tKey));
    const std::uint64_t tileDirtyRev = tileIsDirty ? dirtyRev : 0ULL;
    const StreamedGpuTileKey gpuKey{
        pyramid->pyramidId(), tileDirtyRev, desiredLevel, req.tx, req.ty};
    auto it = streamedTileMap_.find(gpuKey);
    if (it != streamedTileMap_.end()) {
      streamedTileLru_.splice(streamedTileLru_.begin(), streamedTileLru_, it->second);
      readyToDraw.emplace_back(
          pyramid->tileRectInLevel0(desiredLevel, req.tx, req.ty), it->second->second);
      continue;
    }

    const QImage ramTile = pendingSurface_->getTileCached(tKey);
    if (!ramTile.isNull()) {
      if (uploadsThisFrame < kMaxUploadsPerFrame) {
        const QImage uploadImg = ensurePremultipliedArgb32(ramTile);
        GLuint texId = 0;
        glGenTextures(1, &texId);
        glBindTexture(GL_TEXTURE_2D, texId);
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_S, GL_CLAMP_TO_EDGE);
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_T, GL_CLAMP_TO_EDGE);
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_LINEAR_MIPMAP_LINEAR);
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_LINEAR);
        glPixelStorei(GL_UNPACK_ALIGNMENT, 4);
        glPixelStorei(GL_UNPACK_ROW_LENGTH, uploadImg.bytesPerLine() / 4);
        glTexImage2D(
            GL_TEXTURE_2D,
            0,
            GL_RGBA8,
            uploadImg.width(),
            uploadImg.height(),
            0,
            GL_BGRA,
            GL_UNSIGNED_BYTE,
            uploadImg.constBits());
        glPixelStorei(GL_UNPACK_ROW_LENGTH, 0);
        glGenerateMipmap(GL_TEXTURE_2D);
        glBindTexture(GL_TEXTURE_2D, 0);

        StreamedGpuTileEntry entry{texId, uploadImg.width(), uploadImg.height()};
        streamedTileLru_.emplace_front(gpuKey, entry);
        streamedTileMap_[gpuKey] = streamedTileLru_.begin();
        while (streamedTileLru_.size() > memoryBudget().maxGpuStreamedTiles) {
          const auto& victim = streamedTileLru_.back();
          if (victim.second.textureId != 0) {
            glDeleteTextures(1, &victim.second.textureId);
          }
          streamedTileMap_.erase(victim.first);
          streamedTileLru_.pop_back();
        }
        ++uploadsThisFrame;
        readyToDraw.emplace_back(pyramid->tileRectInLevel0(desiredLevel, req.tx, req.ty), entry);
      } else {
        anyMissingTile = true;
      }
    } else {
      anyMissingTile = true;
      pyramid->requestTileAsync(tKey, tileRequestGeneration_, [safeThis](const TileKey&) {
        if (safeThis) {
          QMetaObject::invokeMethod(safeThis.data(), "update", Qt::QueuedConnection);
        }
      });
    }
  }

  if (uploadsThisFrame >= kMaxUploadsPerFrame && anyMissingTile) {
    QMetaObject::invokeMethod(this, "update", Qt::QueuedConnection);
  }

  if (anyMissingTile && !activeGrid_.tiles.empty()) {
    drawTextureGrid(activeGrid_, false, dpr, offsetImg, true);
  }

  if (readyToDraw.empty()) {
    return true;
  }

  const bool usePixelated = (desiredLevel == 0) && (zoomScale_ >= kPixelatedZoomThreshold);
  const bool showGrid = (desiredLevel == 0) && (zoomScale_ >= kPixelGridZoomThreshold);
  const double tileTexelScale = zoomScale_ * static_cast<double>(scaleFactor);

  shader_->setUniformValue(locMode_, 2);
  shader_->setUniformValue(
      locImageSize_, static_cast<float>(imageWidth_), static_cast<float>(imageHeight_));
  shader_->setUniformValue(locScale_, static_cast<float>(tileTexelScale));
  shader_->setUniformValue(locDpr_, static_cast<float>(dpr));
  shader_->setUniformValue(locUsePixelated_, usePixelated ? 1 : 0);
  shader_->setUniformValue(locShowPixelGrid_, showGrid ? 1 : 0);
  bindColorLuts();

  glActiveTexture(GL_TEXTURE0);
  shader_->setUniformValue(locTex_, 0);

  for (const auto& [rectL0, entry] : readyToDraw) {
    const double qx =
        artboardLocal_.x + shiftVpX + (static_cast<double>(rectL0.x()) / canvasW) * artboardLocal_.width;
    const double qy =
        artboardLocal_.y + shiftVpY + (static_cast<double>(rectL0.y()) / canvasH) * artboardLocal_.height;
    const double qw = (static_cast<double>(rectL0.width()) / canvasW) * artboardLocal_.width;
    const double qh = (static_cast<double>(rectL0.height()) / canvasH) * artboardLocal_.height;

    const int maxDim = std::max(entry.width, entry.height);
    const float maxLod = std::floor(std::log2(static_cast<float>(std::max(1, maxDim))));

    shader_->setUniformValue(
        locQuadRect_,
        static_cast<float>(qx),
        static_cast<float>(qy),
        static_cast<float>(qw),
        static_cast<float>(qh));
    shader_->setUniformValue(locTexCoordRect_, 0.0f, 0.0f, 1.0f, 1.0f);
    shader_->setUniformValue(
        locTileOrigin_, static_cast<float>(rectL0.x()), static_cast<float>(rectL0.y()));
    shader_->setUniformValue(
        locTileSize_, static_cast<float>(rectL0.width()), static_cast<float>(rectL0.height()));
    shader_->setUniformValue(
        locTexSize_, static_cast<float>(entry.width), static_cast<float>(entry.height));
    shader_->setUniformValue(locMaxLod_, maxLod);

    glBindTexture(GL_TEXTURE_2D, entry.textureId);
    glDrawArrays(GL_TRIANGLES, 0, 6);
  }
  glBindTexture(GL_TEXTURE_2D, 0);
  return true;
}

void PaintingGpuSurface::drawLiveStrokeOverlay(double dpr) {
  if (liveStrokeTex_ == 0 || liveStrokeRectImg_.isEmpty() || imageWidth_ <= 0 || imageHeight_ <= 0 ||
      artboardLocal_.width <= 0.0 || artboardLocal_.height <= 0.0) {
    return;
  }

  const double canvasW = static_cast<double>(imageWidth_);
  const double canvasH = static_cast<double>(imageHeight_);
  const double qx =
      artboardLocal_.x + (static_cast<double>(liveStrokeRectImg_.x()) / canvasW) * artboardLocal_.width;
  const double qy =
      artboardLocal_.y + (static_cast<double>(liveStrokeRectImg_.y()) / canvasH) * artboardLocal_.height;
  const double qw =
      (static_cast<double>(liveStrokeRectImg_.width()) / canvasW) * artboardLocal_.width;
  const double qh =
      (static_cast<double>(liveStrokeRectImg_.height()) / canvasH) * artboardLocal_.height;

  const bool usePixelated = (zoomScale_ >= kPixelatedZoomThreshold);
  const bool showGrid = (zoomScale_ >= kPixelGridZoomThreshold);

  shader_->setUniformValue(locMode_, 2);
  shader_->setUniformValue(
      locImageSize_, static_cast<float>(imageWidth_), static_cast<float>(imageHeight_));
  shader_->setUniformValue(locScale_, static_cast<float>(zoomScale_));
  shader_->setUniformValue(locDpr_, static_cast<float>(dpr));
  shader_->setUniformValue(locUsePixelated_, usePixelated ? 1 : 0);
  shader_->setUniformValue(locShowPixelGrid_, showGrid ? 1 : 0);
  bindColorLuts();

  glActiveTexture(GL_TEXTURE0);
  shader_->setUniformValue(locTex_, 0);
  shader_->setUniformValue(
      locQuadRect_,
      static_cast<float>(qx),
      static_cast<float>(qy),
      static_cast<float>(qw),
      static_cast<float>(qh));
  shader_->setUniformValue(locTexCoordRect_, 0.0f, 0.0f, 1.0f, 1.0f);
  shader_->setUniformValue(
      locTileOrigin_,
      static_cast<float>(liveStrokeRectImg_.x()),
      static_cast<float>(liveStrokeRectImg_.y()));
  shader_->setUniformValue(
      locTileSize_,
      static_cast<float>(liveStrokeRectImg_.width()),
      static_cast<float>(liveStrokeRectImg_.height()));
  shader_->setUniformValue(
      locTexSize_,
      static_cast<float>(liveStrokeRectImg_.width()),
      static_cast<float>(liveStrokeRectImg_.height()));
  const int maxDim = std::max(liveStrokeRectImg_.width(), liveStrokeRectImg_.height());
  shader_->setUniformValue(
      locMaxLod_, std::floor(std::log2(static_cast<float>(std::max(1, maxDim)))));

  glBindTexture(GL_TEXTURE_2D, liveStrokeTex_);
  glDrawArrays(GL_TRIANGLES, 0, 6);
  glBindTexture(GL_TEXTURE_2D, 0);
}

void PaintingGpuSurface::paintGL() {
  if (!glInitialized_ || glFailed_ || !shader_) {
    return;
  }

  const double dpr = std::max(1.0, devicePixelRatioF());
  const int physW = std::max(1, static_cast<int>(std::lround(width() * dpr)));
  const int physH = std::max(1, static_cast<int>(std::lround(height() * dpr)));

  // 1. Flush queued full uploads and incremental dirty-rect patches
  flushAdjustmentLutUpload();
  if (activeNeedsFullUpload_) {
    if (pendingSurface_ && pendingSurface_->isValid()) {
      uploadFullImageToGrid(pendingSurface_->fullImage(), activeGrid_);
      uploadedSurfacePtr_ = pendingSurface_.get();
      if (!pendingSurface_->isTiled() && !streamedTileLru_.empty()) {
        destroyStreamedTileCache();
      }
    } else {
      destroyGrid(activeGrid_);
      destroyStreamedTileCache();
      uploadedSurfacePtr_ = nullptr;
    }
    activeNeedsFullUpload_ = false;
  }

  if (underlayNeedsUpload_) {
    if (!pendingUnderlay_.isNull()) {
      uploadFullImageToGrid(pendingUnderlay_, underlayGrid_);
    } else {
      destroyGrid(underlayGrid_);
    }
    underlayNeedsUpload_ = false;
  }

  if (selectionNeedsUpload_) {
    if (pendingSelectionMask_ && !pendingSelectionMask_->isEmpty() &&
        pendingSelectionMask_->hasVisibleContour()) {
      if (uploadedSelectionPtr_ != pendingSelectionMask_.get()) {
        uploadSelectionMaskTexture(*pendingSelectionMask_);
      }
    } else {
      destroySelectionTexture();
    }
    selectionNeedsUpload_ = false;
  }

  if (!pendingPatches_.empty()) {
    if (activeGrid_.tiles.empty() && imageWidth_ > 0 && imageHeight_ > 0) {
      allocateTransparentGrid(imageWidth_, imageHeight_, activeGrid_);
    }
    for (const PendingPatch& patch : pendingPatches_) {
      applyPatchToGrid(patch, activeGrid_);
    }
    pendingPatches_.clear();
  }

  if (liveStrokeNeedsUpload_) {
    if (pendingLiveStrokeImage_.isNull() || pendingLiveStrokeRectImg_.isEmpty()) {
      destroyLiveStrokeTexture();
    } else {
      if (liveStrokeTex_ == 0) {
        glGenTextures(1, &liveStrokeTex_);
      }
      glBindTexture(GL_TEXTURE_2D, liveStrokeTex_);
      glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_S, GL_CLAMP_TO_EDGE);
      glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_T, GL_CLAMP_TO_EDGE);
      glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_LINEAR_MIPMAP_LINEAR);
      glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_LINEAR);
      glPixelStorei(GL_UNPACK_ALIGNMENT, 4);
      glPixelStorei(GL_UNPACK_ROW_LENGTH, pendingLiveStrokeImage_.bytesPerLine() / 4);
      glTexImage2D(
          GL_TEXTURE_2D,
          0,
          GL_RGBA8,
          pendingLiveStrokeImage_.width(),
          pendingLiveStrokeImage_.height(),
          0,
          GL_BGRA,
          GL_UNSIGNED_BYTE,
          pendingLiveStrokeImage_.constBits());
      glPixelStorei(GL_UNPACK_ROW_LENGTH, 0);
      glGenerateMipmap(GL_TEXTURE_2D);
      glBindTexture(GL_TEXTURE_2D, 0);
      liveStrokeRectImg_ = pendingLiveStrokeRectImg_;
    }
    liveStrokeNeedsUpload_ = false;
  }

  // Regenerate mipmaps when zoomed out (lod > 0) or after stroke ends
  if (!strokeActive_ || (zoomScale_ * dpr < 0.75)) {
    ensureGridMipmaps(activeGrid_);
  }

  // 2. Render backdrop + artboard + tiles via pure OpenGL 3.3 Core
  glViewport(0, 0, physW, physH);
  glDisable(GL_DEPTH_TEST);
  glDisable(GL_CULL_FACE);
  glDisable(GL_SCISSOR_TEST);
  glEnable(GL_BLEND);
  glBlendFunc(GL_ONE, GL_ONE_MINUS_SRC_ALPHA);

  const QColor bg(theme::kColorBgCanvas);
  glClearColor(bg.redF(), bg.greenF(), bg.blueF(), 1.0f);
  glClear(GL_COLOR_BUFFER_BIT);

  if (hasContent_ && artboardLocal_.width > 0.0 && artboardLocal_.height > 0.0) {
    shader_->bind();
    glBindVertexArray(vao_);
    shader_->setUniformValue(
        locViewportSize_, static_cast<float>(width()), static_cast<float>(height()));

    const QRectF artRect(
        artboardLocal_.x, artboardLocal_.y, artboardLocal_.width, artboardLocal_.height);

    // Subtle elevation shadow behind the artboard
    for (int i = 3; i >= 1; --i) {
      const double spread = i * 2.5;
      drawSolidQuad(
          artRect.adjusted(-spread, -spread + 2.0, spread, spread + 2.0),
          0.0f,
          0.0f,
          0.0f,
          22.0f / 255.0f);
    }

    // Crisp screen-space dark transparency checkerboard
    drawCheckerQuad(artRect, dpr);

    // Optional All-Layers non-destructive underlay
    if (showUnderlay_ && !underlayGrid_.tiles.empty()) {
      drawTextureGrid(underlayGrid_, false, dpr);
    }

    // Active layer: Out-of-Core BigTIFF viewport tile streaming OR standard texture grid
    if (pendingSurface_ && pendingSurface_->isTiled()) {
      const bool needsScissor =
          std::abs(activeLayerOffsetImg_.x()) > 1e-4 ||
          std::abs(activeLayerOffsetImg_.y()) > 1e-4;
      if (needsScissor) {
        const int sx = std::max(0, static_cast<int>(std::floor(artRect.left() * dpr)));
        const int syTop = std::max(0, static_cast<int>(std::floor(artRect.top() * dpr)));
        const int sxRight = std::min(physW, static_cast<int>(std::ceil(artRect.right() * dpr)));
        const int syBot = std::min(physH, static_cast<int>(std::ceil(artRect.bottom() * dpr)));
        glEnable(GL_SCISSOR_TEST);
        glScissor(sx, std::max(0, physH - syBot), std::max(0, sxRight - sx), std::max(0, syBot - syTop));
      }
      drawTiledSurfaceStreamed(dpr, activeLayerOffsetImg_);
      if (liveStrokeTex_ != 0 && !liveStrokeRectImg_.isEmpty()) {
        drawLiveStrokeOverlay(dpr);
      }
      if (needsScissor) {
        glDisable(GL_SCISSOR_TEST);
      }
    } else if (!activeGrid_.tiles.empty()) {
      const bool needsScissor =
          std::abs(activeLayerOffsetImg_.x()) > 1e-4 ||
          std::abs(activeLayerOffsetImg_.y()) > 1e-4 ||
          (imageWidth_ > 0 && activeGrid_.imageWidth != imageWidth_) ||
          (imageHeight_ > 0 && activeGrid_.imageHeight != imageHeight_);
      if (needsScissor) {
        const int sx = std::max(0, static_cast<int>(std::floor(artRect.left() * dpr)));
        const int syTop = std::max(0, static_cast<int>(std::floor(artRect.top() * dpr)));
        const int sxRight = std::min(physW, static_cast<int>(std::ceil(artRect.right() * dpr)));
        const int syBot = std::min(physH, static_cast<int>(std::ceil(artRect.bottom() * dpr)));
        glEnable(GL_SCISSOR_TEST);
        glScissor(sx, std::max(0, physH - syBot), std::max(0, sxRight - sx), std::max(0, syBot - syTop));
      }
      drawTextureGrid(activeGrid_, true, dpr, activeLayerOffsetImg_, false);
      if (needsScissor) {
        glDisable(GL_SCISSOR_TEST);
      }
    } else if (zoomScale_ >= kPixelGridZoomThreshold && imageWidth_ > 0 && imageHeight_ > 0) {
      drawBlankPixelGridQuad(artRect, dpr);
    }

    // Crisp 1-physical-pixel artboard boundary outline (#4a4a4a)
    const double t = 1.0 / dpr;
    const float br = 0x4a / 255.0f;
    drawSolidQuad(QRectF(artRect.left(), artRect.top(), artRect.width(), t), br, br, br, 1.0f);
    drawSolidQuad(
        QRectF(artRect.left(), artRect.bottom() - t, artRect.width(), t), br, br, br, 1.0f);
    drawSolidQuad(QRectF(artRect.left(), artRect.top(), t, artRect.height()), br, br, br, 1.0f);
    drawSolidQuad(
        QRectF(artRect.right() - t, artRect.top(), t, artRect.height()), br, br, br, 1.0f);

    // Screen-space O(viewport) Photoshop Marching Ants pass (< 0.1 ms regardless of speckle count!)
    if (selectionTex_ != 0 && !antsHiddenByPreview_) {
      drawMarchingAntsQuad(artRect, dpr);
    }

    glBindVertexArray(0);
    shader_->release();
  }

  glDisable(GL_BLEND);
}

}  // namespace xuandu
