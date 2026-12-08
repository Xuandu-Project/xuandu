#include "pages/painting-restoration/components/PaintingGpuSurface.h"

#include <QFontMetrics>
#include <QMetaObject>
#include <QOpenGLContext>
#include <QOpenGLShaderProgram>
#include <QPainter>
#include <QPainterPath>
#include <QPen>
#include <QPointer>
#include <QSurfaceFormat>

#include <algorithm>
#include <array>
#include <cmath>
#include <vector>

#include "app/AppTheme.h"

namespace xuandu {

namespace {

constexpr int kTileApronPx = 4;

const char* kVertexShaderSrc = R"GLSL(
#version 330 core
layout(location = 0) in vec2 aPos;

uniform vec2 uViewportSize;
uniform vec4 uQuadRect;
uniform vec4 uTexCoordRect;
uniform vec2 uTileOrigin;
uniform vec2 uTileSize;

out vec2 vUv;
out vec2 vImgPos;

void main() {
  vec2 pos = uQuadRect.xy + aPos * uQuadRect.zw;
  vec2 ndc;
  ndc.x = (pos.x / max(uViewportSize.x, 1.0)) * 2.0 - 1.0;
  ndc.y = 1.0 - (pos.y / max(uViewportSize.y, 1.0)) * 2.0;
  gl_Position = vec4(ndc, 0.0, 1.0);
  vUv = mix(uTexCoordRect.xy, uTexCoordRect.zw, aPos);
  vImgPos = uTileOrigin + aPos * uTileSize;
}
)GLSL";

const char* kFragmentShaderSrc = R"GLSL(
#version 330 core
in vec2 vUv;
in vec2 vImgPos;

uniform sampler2D uTex;
uniform sampler3D uDisplayLut;
uniform int uUseDisplayLut;
uniform vec2 uTexSize;
uniform vec2 uImageSize;
uniform vec4 uColor;
uniform float uScale;
uniform float uDpr;
uniform int uMode;
uniform int uUsePixelated;
uniform int uShowPixelGrid;
uniform float uMaxLod;
uniform vec2 uSelOffsetUv;
uniform vec2 uSelStepUv;
uniform float uAntsPhase;
uniform int uSelUseMatrix;
uniform mat3 uSelInvMatrix;
uniform vec2 uSelMaskOrigin;
uniform vec2 uSelMaskSize;
uniform vec2 uSelStepImg;
uniform float uSelWSign;
uniform vec4 uSelSrcBounds;

out vec4 fragColor;

bool sampleSelectionHomography(vec2 imgPos) {
  vec3 h = uSelInvMatrix * vec3(imgPos, 1.0);
  if (h.z * uSelWSign <= 1e-5) {
    return false;
  }
  vec2 srcImg = h.xy / h.z;
  if (srcImg.x < uSelSrcBounds.x || srcImg.y < uSelSrcBounds.y ||
      srcImg.x > uSelSrcBounds.z || srcImg.y > uSelSrcBounds.w) {
    return false;
  }
  vec2 uv = (srcImg - uSelMaskOrigin) / uSelMaskSize;
  return (uv.x >= 0.0 && uv.y >= 0.0 && uv.x < 1.0 && uv.y < 1.0) &&
         (texture(uTex, uv).r >= 0.498);
}

vec4 sampleCatmullRom9Tap(sampler2D tex, vec2 uv, float lod) {
  vec2 levelSize = max(vec2(1.0), uTexSize / exp2(lod));
  vec2 invLevelSize = 1.0 / levelSize;

  vec2 samplePos = uv * levelSize;
  vec2 texPos1 = floor(samplePos - 0.5) + 0.5;
  vec2 f = samplePos - texPos1;

  vec2 w0 = f * (-0.5 + f * (1.0 - 0.5 * f));
  vec2 w1 = 1.0 + f * f * (-2.5 + 1.5 * f);
  vec2 w2 = f * (0.5 + f * (2.0 - 1.5 * f));
  vec2 w3 = f * f * (-0.5 + 0.5 * f);

  vec2 w12 = w1 + w2;
  vec2 offset12 = w2 / max(w12, vec2(1e-5));

  vec2 tc0 = (texPos1 - 1.0) * invLevelSize;
  vec2 tc12 = (texPos1 + offset12) * invLevelSize;
  vec2 tc3 = (texPos1 + 2.0) * invLevelSize;

  vec4 result = vec4(0.0);
  result += textureLod(tex, vec2(tc0.x,  tc0.y),  lod) * (w0.x  * w0.y);
  result += textureLod(tex, vec2(tc12.x, tc0.y),  lod) * (w12.x * w0.y);
  result += textureLod(tex, vec2(tc3.x,  tc0.y),  lod) * (w3.x  * w0.y);

  result += textureLod(tex, vec2(tc0.x,  tc12.y), lod) * (w0.x  * w12.y);
  result += textureLod(tex, vec2(tc12.x, tc12.y), lod) * (w12.x * w12.y);
  result += textureLod(tex, vec2(tc3.x,  tc12.y), lod) * (w3.x  * w12.y);

  result += textureLod(tex, vec2(tc0.x,  tc3.y),  lod) * (w0.x  * w3.y);
  result += textureLod(tex, vec2(tc12.x, tc3.y),  lod) * (w12.x * w3.y);
  result += textureLod(tex, vec2(tc3.x,  tc3.y),  lod) * (w3.x  * w3.y);

  float a = clamp(result.a, 0.0, 1.0);
  vec3 rgb = clamp(result.rgb, vec3(0.0), vec3(a));
  return vec4(rgb, a);
}

void main() {
  if (uMode == 0) {
    fragColor = uColor;
    return;
  }

  if (uMode == 1) {
    float cellPx = max(1.0, 8.0 * uDpr);
    ivec2 cell = ivec2(floor(gl_FragCoord.xy / cellPx));
    bool light = ((cell.x + cell.y) & 1) == 0;
    float v = light ? (53.0 / 255.0) : (37.0 / 255.0);
    fragColor = vec4(v, v, v, 1.0);
    return;
  }

  if (uMode == 3) {
    float physStep = uScale * uDpr;
    vec2 fracImg = fract(vImgPos);
    bool onGridX = (vImgPos.x > 0.5 && vImgPos.x < uImageSize.x - 0.5) && (fracImg.x * physStep < 1.0);
    bool onGridY = (vImgPos.y > 0.5 && vImgPos.y < uImageSize.y - 0.5) && (fracImg.y * physStep < 1.0);
    if (onGridX || onGridY) {
      const float ga = 36.0 / 255.0;
      fragColor = vec4(ga, ga, ga, ga);
    } else {
      fragColor = vec4(0.0);
    }
    return;
  }

  if (uMode == 4) {
    if (uSelUseMatrix != 0) {
      bool c = sampleSelectionHomography(vImgPos);
      if (!c) {
        discard;
      }
      bool l = sampleSelectionHomography(vImgPos - vec2(uSelStepImg.x, 0.0));
      bool r = sampleSelectionHomography(vImgPos + vec2(uSelStepImg.x, 0.0));
      bool u = sampleSelectionHomography(vImgPos - vec2(0.0, uSelStepImg.y));
      bool d = sampleSelectionHomography(vImgPos + vec2(0.0, uSelStepImg.y));
      if (l && r && u && d) {
        discard;
      }
    } else {
      vec2 uv = vUv + uSelOffsetUv;
      bool c = (uv.x >= 0.0 && uv.y >= 0.0 && uv.x < 1.0 && uv.y < 1.0) &&
               (texture(uTex, uv).r >= 0.498);
      if (!c) {
        discard;
      }
      vec2 uvL = vec2(uv.x - uSelStepUv.x, uv.y);
      vec2 uvR = vec2(uv.x + uSelStepUv.x, uv.y);
      vec2 uvU = vec2(uv.x, uv.y - uSelStepUv.y);
      vec2 uvD = vec2(uv.x, uv.y + uSelStepUv.y);
      bool l = (uvL.x >= 0.0 && uvL.y >= 0.0 && uvL.x < 1.0 && uvL.y < 1.0) &&
               (texture(uTex, uvL).r >= 0.498);
      bool r = (uvR.x >= 0.0 && uvR.y >= 0.0 && uvR.x < 1.0 && uvR.y < 1.0) &&
               (texture(uTex, uvR).r >= 0.498);
      bool u = (uvU.x >= 0.0 && uvU.y >= 0.0 && uvU.x < 1.0 && uvU.y < 1.0) &&
               (texture(uTex, uvU).r >= 0.498);
      bool d = (uvD.x >= 0.0 && uvD.y >= 0.0 && uvD.x < 1.0 && uvD.y < 1.0) &&
               (texture(uTex, uvD).r >= 0.498);
      if (l && r && u && d) {
        discard;
      }
    }
    int stripe = int(floor((gl_FragCoord.x + gl_FragCoord.y) / max(1.0, uDpr) + uAntsPhase)) & 7;
    float v = (stripe < 4) ? 1.0 : 0.0;
    fragColor = vec4(v, v, v, 1.0);
    return;
  }

  vec4 color;
  if (uUsePixelated != 0) {
    ivec2 tc = clamp(ivec2(floor(vUv * uTexSize)), ivec2(0), ivec2(uTexSize) - ivec2(1));
    color = texelFetch(uTex, tc, 0);
  } else {
    float texelsPerPhysPx = 1.0 / max(uScale * uDpr, 1e-4);
    float lod = clamp(log2(max(texelsPerPhysPx, 1.0)) - 0.5, 0.0, uMaxLod);
    color = sampleCatmullRom9Tap(uTex, vUv, lod);
  }

  if (uShowPixelGrid != 0) {
    float physStep = uScale * uDpr;
    vec2 fracImg = fract(vImgPos);
    bool onGridX = (vImgPos.x > 0.5 && vImgPos.x < uImageSize.x - 0.5) && (fracImg.x * physStep < 1.0);
    bool onGridY = (vImgPos.y > 0.5 && vImgPos.y < uImageSize.y - 0.5) && (fracImg.y * physStep < 1.0);
    if (onGridX || onGridY) {
      const float ga = 36.0 / 255.0;
      color = vec4(vec3(ga) + color.rgb * (1.0 - ga), ga + color.a * (1.0 - ga));
    }
  }

  // Optional Working sRGB -> System Monitor ICC 3D LUT (matches Photoshop Display Color Management)
  if (uUseDisplayLut != 0 && color.a > 1e-4) {
    vec3 straight = clamp(color.rgb / color.a, 0.0, 1.0);
    vec3 lutCoord = straight * (32.0 / 33.0) + (0.5 / 33.0);
    vec3 mapped = texture(uDisplayLut, lutCoord).rgb;
    color.rgb = mapped * color.a;
  }

  fragColor = color;
}
)GLSL";

QPointF mapImgToLocal(
    const QPointF& imgPos,
    const ArtboardRect& artboard,
    int imageWidth,
    int imageHeight) {
  if (imageWidth <= 0 || imageHeight <= 0) {
    return {};
  }
  return {
      artboard.x + (imgPos.x() / imageWidth) * artboard.width,
      artboard.y + (imgPos.y() / imageHeight) * artboard.height,
  };
}

void drawSourceCrosshair(QPainter& painter, const QPointF& center) {
  constexpr qreal kArm = 6.5;
  QPen casingPen(QColor(0, 0, 0, 195), 2.6, Qt::SolidLine, Qt::RoundCap);
  QPen innerPen(QColor(255, 255, 255, 240), 1.2, Qt::SolidLine, Qt::RoundCap);

  painter.setBrush(Qt::NoBrush);
  painter.setPen(casingPen);
  painter.drawLine(QPointF(center.x() - kArm, center.y()), QPointF(center.x() + kArm, center.y()));
  painter.drawLine(QPointF(center.x(), center.y() - kArm), QPointF(center.x(), center.y() + kArm));

  painter.setPen(innerPen);
  painter.drawLine(QPointF(center.x() - kArm, center.y()), QPointF(center.x() + kArm, center.y()));
  painter.drawLine(QPointF(center.x(), center.y() - kArm), QPointF(center.x(), center.y() + kArm));
}

void drawAltTargetCursor(QPainter& painter, const QPointF& center, qreal brushRadiusScreen) {
  const qreal r = std::clamp<qreal>(brushRadiusScreen, 8.0, 13.0);
  const qreal tickOut = r + 4.5;
  const qreal tickIn = r * 0.45;

  QPen casingPen(QColor(0, 0, 0, 200), 2.8, Qt::SolidLine, Qt::RoundCap);
  QPen ringPen(QColor(0x7b, 0xc2, 0xff), 1.4, Qt::SolidLine, Qt::RoundCap);

  auto strokeTarget = [&](const QPen& pen) {
    painter.setPen(pen);
    painter.setBrush(Qt::NoBrush);
    painter.drawEllipse(center, r, r);
    painter.drawLine(
        QPointF(center.x() - tickOut, center.y()), QPointF(center.x() - tickIn, center.y()));
    painter.drawLine(
        QPointF(center.x() + tickIn, center.y()), QPointF(center.x() + tickOut, center.y()));
    painter.drawLine(
        QPointF(center.x(), center.y() - tickOut), QPointF(center.x(), center.y() - tickIn));
    painter.drawLine(
        QPointF(center.x(), center.y() + tickIn), QPointF(center.x(), center.y() + tickOut));
  };

  strokeTarget(casingPen);
  strokeTarget(ringPen);

  painter.setPen(QPen(Qt::black, 0.8));
  painter.setBrush(Qt::white);
  painter.drawEllipse(center, 1.4, 1.4);
}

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

void PaintingGpuSurface::drawCloneShowOverlay(
    QPainter& painter,
    const ArtboardRect& artboard,
    double zoomScale,
    int /*imageWidth*/,
    int /*imageHeight*/,
    const CanvasOverlayState& overlay) {
  if (!overlay.cloneStampActive || !overlay.cursorInside || overlay.spaceOrPanning ||
      overlay.altHeld || overlay.strokeActive || !overlay.previewSourceImg.has_value() ||
      overlay.cloneSourceImage.isNull()) {
    return;
  }

  const double brushRadiusImg = overlay.brushSizePx * 0.5;
  const double brushRadiusScreen = brushRadiusImg * zoomScale;
  if (brushRadiusScreen < 3.0) {
    return;
  }

  painter.save();
  const QRectF artRect(artboard.x, artboard.y, artboard.width, artboard.height);
  painter.setClipRect(artRect);

  QPainterPath clipCircle;
  clipCircle.addEllipse(overlay.cursorPos, brushRadiusScreen, brushRadiusScreen);
  painter.setClipPath(clipCircle, Qt::IntersectClip);
  painter.setOpacity(0.62);
  painter.setRenderHint(QPainter::SmoothPixmapTransform, zoomScale < kPixelatedZoomThreshold);

  const QRectF destCircleRect(
      overlay.cursorPos.x() - brushRadiusScreen,
      overlay.cursorPos.y() - brushRadiusScreen,
      brushRadiusScreen * 2.0,
      brushRadiusScreen * 2.0);
  const QRectF srcCircleRect(
      overlay.previewSourceImg->x() - overlay.cloneSourceOriginImg.x() - brushRadiusImg,
      overlay.previewSourceImg->y() - overlay.cloneSourceOriginImg.y() - brushRadiusImg,
      brushRadiusImg * 2.0,
      brushRadiusImg * 2.0);
  painter.drawImage(destCircleRect, overlay.cloneSourceImage, srcCircleRect);
  painter.restore();
}

void PaintingGpuSurface::drawCloneCursorAndCrosshair(
    QPainter& painter,
    const ArtboardRect& artboard,
    double zoomScale,
    int imageWidth,
    int imageHeight,
    const CanvasOverlayState& overlay) {
  if (!overlay.cloneStampActive || overlay.spaceOrPanning) {
    return;
  }

  painter.save();
  painter.setRenderHint(QPainter::Antialiasing, true);
  const qreal brushRadiusScreen = overlay.brushSizePx * 0.5 * zoomScale;

  if (overlay.cursorInside) {
    if (overlay.altHeld) {
      drawAltTargetCursor(painter, overlay.cursorPos, brushRadiusScreen);
    } else {
      if (overlay.previewSourceImg.has_value()) {
        drawSourceCrosshair(
            painter, mapImgToLocal(*overlay.previewSourceImg, artboard, imageWidth, imageHeight));
      }

      const qreal ringR = std::max<qreal>(3.0, brushRadiusScreen);
      painter.setBrush(Qt::NoBrush);
      painter.setPen(QPen(QColor(0, 0, 0, 195), 2.2));
      painter.drawEllipse(overlay.cursorPos, ringR, ringR);
      painter.setPen(QPen(QColor(255, 255, 255, 235), 1.1));
      painter.drawEllipse(overlay.cursorPos, ringR, ringR);

      if (ringR >= 10.0) {
        painter.setPen(QPen(Qt::black, 0.7));
        painter.setBrush(Qt::white);
        painter.drawEllipse(overlay.cursorPos, 1.2, 1.2);
      }
    }
  } else if (overlay.samplePointImg.has_value()) {
    drawSourceCrosshair(
        painter, mapImgToLocal(*overlay.samplePointImg, artboard, imageWidth, imageHeight));
  }

  painter.restore();
}

void PaintingGpuSurface::drawSelectionAndLassoOverlay(
    QPainter& painter,
    const ArtboardRect& artboard,
    int imageWidth,
    int imageHeight,
    const CanvasOverlayState& overlay) {
  if (imageWidth <= 0 || imageHeight <= 0 || artboard.width <= 0.0 || artboard.height <= 0.0) {
    return;
  }

  const double scaleX = artboard.width / imageWidth;
  const double scaleY = artboard.height / imageHeight;

  // 1. Live freehand Lasso polyline + subtle closing preview line while dragging
  if (overlay.lassoDrawing && overlay.lassoLivePoints.size() >= 2) {
    painter.save();
    painter.setRenderHint(QPainter::Antialiasing, true);

    QPolygonF liveVp;
    liveVp.reserve(static_cast<int>(overlay.lassoLivePoints.size()));
    for (const QPointF& pt : overlay.lassoLivePoints) {
      liveVp.append(QPointF(artboard.x + pt.x() * scaleX, artboard.y + pt.y() * scaleY));
    }

    // Subtle preview line closing back to the starting point
    if (liveVp.size() >= 3) {
      QPen closeDark(QColor(0, 0, 0, 120), 1.6, Qt::DotLine);
      closeDark.setCosmetic(true);
      QPen closeLight(QColor(255, 255, 255, 165), 1.0, Qt::DotLine);
      closeLight.setCosmetic(true);
      painter.setPen(closeDark);
      painter.drawLine(liveVp.last(), liveVp.first());
      painter.setPen(closeLight);
      painter.drawLine(liveVp.last(), liveVp.first());
    }

    QPen trailCasing(QColor(0, 0, 0, 215), 2.2, Qt::SolidLine, Qt::RoundCap, Qt::RoundJoin);
    trailCasing.setCosmetic(true);
    QPen trailInner(QColor(255, 255, 255, 245), 1.1, Qt::SolidLine, Qt::RoundCap, Qt::RoundJoin);
    trailInner.setCosmetic(true);
    painter.setBrush(Qt::NoBrush);
    painter.setPen(trailCasing);
    painter.drawPolyline(liveVp);
    painter.setPen(trailInner);
    painter.drawPolyline(liveVp);
    painter.restore();
  }

  // 3. Photoshop-style Lasso crosshair & mode badge (+, -, x, or move-selection icon)
  if (overlay.lassoActive && overlay.cursorInside && !overlay.spaceOrPanning) {
    painter.save();
    painter.setRenderHint(QPainter::Antialiasing, true);
    const QPointF c = overlay.cursorPos;

    // Crisp precision crosshair
    constexpr qreal kGap = 2.5;
    constexpr qreal kArm = 8.0;
    auto drawCross = [&](const QPen& pen) {
      painter.setPen(pen);
      painter.drawLine(QPointF(c.x() - kArm, c.y()), QPointF(c.x() - kGap, c.y()));
      painter.drawLine(QPointF(c.x() + kGap, c.y()), QPointF(c.x() + kArm, c.y()));
      painter.drawLine(QPointF(c.x(), c.y() - kArm), QPointF(c.x(), c.y() - kGap));
      painter.drawLine(QPointF(c.x(), c.y() + kGap), QPointF(c.x(), c.y() + kArm));
    };
    drawCross(QPen(QColor(0, 0, 0, 200), 2.6, Qt::SolidLine, Qt::RoundCap));
    drawCross(QPen(QColor(255, 255, 255, 240), 1.2, Qt::SolidLine, Qt::RoundCap));

    // Mode badge at bottom-right of cursor
    const QPointF b(c.x() + 9.0, c.y() + 9.0);
    const bool showMoveBadge =
        overlay.lassoMoving ||
        (overlay.effectiveLassoMode == LassoSelectionMode::Replace &&
         overlay.lassoHoverInsideSelection && !overlay.lassoDrawing);

    auto strokeBadge = [&](auto drawFn) {
      painter.setPen(QPen(QColor(0, 0, 0, 210), 2.4, Qt::SolidLine, Qt::RoundCap));
      drawFn();
      painter.setPen(QPen(QColor(255, 255, 255, 245), 1.2, Qt::SolidLine, Qt::RoundCap));
      drawFn();
    };

    if (showMoveBadge) {
      // Tiny dashed selection rectangle badge indicating "Move Selection Marquee"
      painter.setBrush(Qt::NoBrush);
      painter.setPen(QPen(QColor(0, 0, 0, 210), 2.2));
      painter.drawRect(QRectF(b.x() - 3.5, b.y() - 3.5, 7.0, 7.0));
      QPen dashBadge(QColor(255, 255, 255, 245), 1.0, Qt::DotLine);
      painter.setPen(dashBadge);
      painter.drawRect(QRectF(b.x() - 3.5, b.y() - 3.5, 7.0, 7.0));
    } else if (overlay.effectiveLassoMode == LassoSelectionMode::Add) {
      strokeBadge([&]() {
        painter.drawLine(QPointF(b.x() - 3.5, b.y()), QPointF(b.x() + 3.5, b.y()));
        painter.drawLine(QPointF(b.x(), b.y() - 3.5), QPointF(b.x(), b.y() + 3.5));
      });
    } else if (overlay.effectiveLassoMode == LassoSelectionMode::Subtract) {
      strokeBadge([&]() {
        painter.drawLine(QPointF(b.x() - 3.5, b.y()), QPointF(b.x() + 3.5, b.y()));
      });
    } else if (overlay.effectiveLassoMode == LassoSelectionMode::Intersect) {
      strokeBadge([&]() {
        painter.drawLine(QPointF(b.x() - 3.0, b.y() - 3.0), QPointF(b.x() + 3.0, b.y() + 3.0));
        painter.drawLine(QPointF(b.x() + 3.0, b.y() - 3.0), QPointF(b.x() - 3.0, b.y() + 3.0));
      });
    }

    painter.restore();
  }
}

void PaintingGpuSurface::drawSpotHealingOverlay(
    QPainter& painter,
    const ArtboardRect& artboard,
    double zoomScale,
    int imageWidth,
    int imageHeight,
    const CanvasOverlayState& overlay) {
  if (!overlay.spotHealingActive || overlay.spaceOrPanning || imageWidth <= 0 || imageHeight <= 0 ||
      artboard.width <= 0.0 || artboard.height <= 0.0) {
    return;
  }

  const double scaleX = artboard.width / imageWidth;
  const double scaleY = artboard.height / imageHeight;
  const qreal brushDiameterScreen = std::max<qreal>(2.0, overlay.spotBrushSizePx * zoomScale);

  // 1. Live Photoshop dark translucent stroke mask while dragging
  if (overlay.spotHealingDrawing && !overlay.spotStrokePoints.empty()) {
    painter.save();
    painter.setRenderHint(QPainter::Antialiasing, true);
    painter.setClipRect(QRectF(artboard.x, artboard.y, artboard.width, artboard.height));

    const QColor maskColor(24, 24, 24, 165);
    if (overlay.spotStrokePoints.size() == 1) {
      const QPointF p(
          artboard.x + overlay.spotStrokePoints[0].x() * scaleX,
          artboard.y + overlay.spotStrokePoints[0].y() * scaleY);
      painter.setPen(Qt::NoPen);
      painter.setBrush(maskColor);
      painter.drawEllipse(p, brushDiameterScreen * 0.5, brushDiameterScreen * 0.5);
    } else {
      QPainterPath strokePath;
      strokePath.moveTo(
          artboard.x + overlay.spotStrokePoints[0].x() * scaleX,
          artboard.y + overlay.spotStrokePoints[0].y() * scaleY);
      for (std::size_t i = 1; i < overlay.spotStrokePoints.size(); ++i) {
        strokePath.lineTo(
            artboard.x + overlay.spotStrokePoints[i].x() * scaleX,
            artboard.y + overlay.spotStrokePoints[i].y() * scaleY);
      }
      QPen maskPen(maskColor, brushDiameterScreen, Qt::SolidLine, Qt::RoundCap, Qt::RoundJoin);
      painter.setPen(maskPen);
      painter.setBrush(Qt::NoBrush);
      painter.drawPath(strokePath);
    }
    painter.restore();
  }

  // 2. Dual-contrast Photoshop brush outline ring at cursor
  if (overlay.cursorInside) {
    painter.save();
    painter.setRenderHint(QPainter::Antialiasing, true);
    const qreal ringR = std::max<qreal>(3.0, brushDiameterScreen * 0.5);
    painter.setBrush(Qt::NoBrush);
    painter.setPen(QPen(QColor(0, 0, 0, 195), 2.2));
    painter.drawEllipse(overlay.cursorPos, ringR, ringR);
    painter.setPen(QPen(QColor(255, 255, 255, 235), 1.1));
    painter.drawEllipse(overlay.cursorPos, ringR, ringR);

    if (ringR >= 10.0) {
      painter.setPen(QPen(Qt::black, 0.7));
      painter.setBrush(Qt::white);
      painter.drawEllipse(overlay.cursorPos, 1.2, 1.2);
    }
    painter.restore();
  }
}

void PaintingGpuSurface::drawColorRangeOverlay(
    QPainter& painter,
    const ArtboardRect& artboard,
    const CanvasOverlayState& overlay) {
  if (!overlay.colorRangePreviewImage.isNull() && artboard.width > 0.0 && artboard.height > 0.0) {
    painter.save();
    const QRectF artRect(artboard.x, artboard.y, artboard.width, artboard.height);
    painter.setClipRect(artRect);
    painter.setRenderHint(QPainter::SmoothPixmapTransform, true);
    painter.drawImage(artRect, overlay.colorRangePreviewImage);
    painter.restore();
  }

  if (overlay.colorRangeSamplingActive && overlay.cursorInside && !overlay.spaceOrPanning) {
    painter.save();
    painter.setRenderHint(QPainter::Antialiasing, true);
    const QPointF c = overlay.cursorPos;

    // Eyedropper precision target ring + crosshair
    painter.setBrush(Qt::NoBrush);
    painter.setPen(QPen(QColor(0, 0, 0, 210), 2.4));
    painter.drawEllipse(c, 5.5, 5.5);
    painter.setPen(QPen(QColor(0x7b, 0xc2, 0xff), 1.3));
    painter.drawEllipse(c, 5.5, 5.5);
    painter.setPen(QPen(Qt::black, 0.8));
    painter.setBrush(Qt::white);
    painter.drawEllipse(c, 1.3, 1.3);

    // + / - badge when in Add or Subtract eyedropper mode
    if (overlay.effectiveEyedropperMode != ColorRangeEyedropperMode::Sample) {
      const QPointF b(c.x() + 9.5, c.y() + 9.5);
      auto strokeBadge = [&](auto drawFn) {
        painter.setPen(QPen(QColor(0, 0, 0, 210), 2.4, Qt::SolidLine, Qt::RoundCap));
        drawFn();
        painter.setPen(QPen(QColor(255, 255, 255, 245), 1.2, Qt::SolidLine, Qt::RoundCap));
        drawFn();
      };
      if (overlay.effectiveEyedropperMode == ColorRangeEyedropperMode::Add) {
        strokeBadge([&]() {
          painter.drawLine(QPointF(b.x() - 3.5, b.y()), QPointF(b.x() + 3.5, b.y()));
          painter.drawLine(QPointF(b.x(), b.y() - 3.5), QPointF(b.x(), b.y() + 3.5));
        });
      } else {
        strokeBadge([&]() {
          painter.drawLine(QPointF(b.x() - 3.5, b.y()), QPointF(b.x() + 3.5, b.y()));
        });
      }
    }
    painter.restore();
  }
}

void PaintingGpuSurface::drawMoveOverlay(
    QPainter& painter,
    const ArtboardRect& artboard,
    double zoomScale,
    int imageWidth,
    int imageHeight,
    const CanvasOverlayState& overlay) {
  if (imageWidth <= 0 || imageHeight <= 0 || artboard.width <= 0.0 || artboard.height <= 0.0) {
    return;
  }

  const double scaleX = artboard.width / imageWidth;
  const double scaleY = artboard.height / imageHeight;
  const QRectF artRect(artboard.x, artboard.y, artboard.width, artboard.height);

  // 1. Live floating pixels (selected pixels being moved or Alt+Drag layer copy)
  if (!overlay.moveFloatingImage.isNull() && !overlay.moveFloatingRectImg.isEmpty()) {
    painter.save();
    painter.setClipRect(artRect);
    painter.setRenderHint(QPainter::SmoothPixmapTransform, zoomScale < kPixelatedZoomThreshold);
    const QRectF dstRect(
        artboard.x + (overlay.moveFloatingRectImg.x() + overlay.moveDragOffsetImg.x()) * scaleX,
        artboard.y + (overlay.moveFloatingRectImg.y() + overlay.moveDragOffsetImg.y()) * scaleY,
        overlay.moveFloatingRectImg.width() * scaleX,
        overlay.moveFloatingRectImg.height() * scaleY);
    painter.drawImage(dstRect, overlay.moveFloatingImage);
    painter.restore();
  }

  if (!overlay.moveActive) {
    return;
  }

  // 2. Photoshop-style Transform Bounding Box & 8 handles
  if (overlay.showTransformControls && !overlay.moveContentBoundsImg.isEmpty()) {
    painter.save();
    painter.setRenderHint(QPainter::Antialiasing, false);
    const QRectF boxVp(
        artboard.x + (overlay.moveContentBoundsImg.x() + overlay.moveDragOffsetImg.x()) * scaleX,
        artboard.y + (overlay.moveContentBoundsImg.y() + overlay.moveDragOffsetImg.y()) * scaleY,
        overlay.moveContentBoundsImg.width() * scaleX,
        overlay.moveContentBoundsImg.height() * scaleY);

    QPen boxPen(QColor(0x4b, 0xa3, 0xff), 1.0);
    boxPen.setCosmetic(true);
    painter.setPen(boxPen);
    painter.setBrush(Qt::NoBrush);
    painter.drawRect(boxVp);

    // 8 crisp 6x6 corner & edge handles
    constexpr qreal kHalf = 3.0;
    const std::array<QPointF, 8> handles = {{
        boxVp.topLeft(),
        QPointF(boxVp.center().x(), boxVp.top()),
        boxVp.topRight(),
        QPointF(boxVp.right(), boxVp.center().y()),
        boxVp.bottomRight(),
        QPointF(boxVp.center().x(), boxVp.bottom()),
        boxVp.bottomLeft(),
        QPointF(boxVp.left(), boxVp.center().y()),
    }};
    painter.setBrush(Qt::white);
    for (const QPointF& h : handles) {
      painter.drawRect(QRectF(h.x() - kHalf, h.y() - kHalf, kHalf * 2.0, kHalf * 2.0));
    }
    painter.restore();
  }

  // 3. Smart-guide style ΔX / ΔY HUD readout near cursor during active drag
  if (overlay.moveDragging) {
    const int dx = static_cast<int>(std::lround(overlay.moveDragOffsetImg.x()));
    const int dy = static_cast<int>(std::lround(overlay.moveDragOffsetImg.y()));
    QString text = QStringLiteral("ΔX: %1%2 px  ΔY: %3%4 px")
                       .arg(dx >= 0 ? QStringLiteral("+") : QString{})
                       .arg(dx)
                       .arg(dy >= 0 ? QStringLiteral("+") : QString{})
                       .arg(dy);
    if (overlay.moveDuplicateDrag) {
      text = QStringLiteral("复制  ") + text;
    }

    painter.save();
    painter.setRenderHint(QPainter::Antialiasing, true);
    QFont font = painter.font();
    font.setPixelSize(11);
    painter.setFont(font);
    const QFontMetrics fm(font);
    const QSize textSize = fm.size(Qt::TextSingleLine, text);
    const QRectF pill(
        overlay.cursorPos.x() + 14.0,
        overlay.cursorPos.y() + 14.0,
        textSize.width() + 12.0,
        textSize.height() + 8.0);
    painter.setPen(QPen(QColor(0x5a, 0xa9, 0xff), 1.0));
    painter.setBrush(QColor(25, 29, 34, 228));
    painter.drawRoundedRect(pill, 3.0, 3.0);
    painter.setPen(QColor(238, 244, 252));
    painter.drawText(pill, Qt::AlignCenter, text);
    painter.restore();
  }
}

void PaintingGpuSurface::drawSelectionTransformOverlay(
    QPainter& painter,
    const ArtboardRect& artboard,
    int imageWidth,
    int imageHeight,
    const CanvasOverlayState& overlay) {
  if (!overlay.selTransformActive || imageWidth <= 0 || imageHeight <= 0 ||
      artboard.width <= 0.0 || artboard.height <= 0.0) {
    return;
  }

  std::array<QPointF, 4> cornersVp;
  for (std::size_t i = 0; i < 4; ++i) {
    cornersVp[i] = mapImgToLocal(overlay.selTransformQuadImg[i], artboard, imageWidth, imageHeight);
  }
  const std::array<QPointF, 8> handlesVp = {
      cornersVp[0],
      cornersVp[1],
      cornersVp[2],
      cornersVp[3],
      (cornersVp[0] + cornersVp[1]) * 0.5,
      (cornersVp[1] + cornersVp[2]) * 0.5,
      (cornersVp[2] + cornersVp[3]) * 0.5,
      (cornersVp[3] + cornersVp[0]) * 0.5,
  };
  const QPointF pivotVp =
      mapImgToLocal(overlay.selTransformPivotImg, artboard, imageWidth, imageHeight);

  painter.save();
  painter.setRenderHint(QPainter::Antialiasing, true);

  // 1. Subtle Photoshop-style perspective diagonals in Distort mode or during drag
  if (overlay.selTransformMode == SelectionTransformMode::Distort || overlay.selTransformDragging) {
    QPen diagPen(QColor(0x5a, 0xa9, 0xff, 96), 1.0, Qt::DashLine);
    painter.setPen(diagPen);
    painter.drawLine(cornersVp[0], cornersVp[2]);
    painter.drawLine(cornersVp[1], cornersVp[3]);
  }

  // 2. Crisp dual-contrast quad border (visible on both light Xuan paper and dark ink)
  QPolygonF quadPoly;
  quadPoly.reserve(4);
  for (const QPointF& pt : cornersVp) {
    quadPoly.push_back(pt);
  }
  painter.setBrush(Qt::NoBrush);
  painter.setPen(QPen(QColor(0, 0, 0, 145), 2.4));
  painter.drawPolygon(quadPoly);
  painter.setPen(QPen(QColor(0x4a, 0xa3, 0xff), 1.25));
  painter.drawPolygon(quadPoly);

  // 3. Center reference pivot crosshair (projective center of transformed quad)
  {
    constexpr qreal kPivotR = 4.5;
    painter.setPen(QPen(QColor(0, 0, 0, 175), 2.2));
    painter.setBrush(Qt::NoBrush);
    painter.drawEllipse(pivotVp, kPivotR, kPivotR);
    painter.drawLine(QPointF(pivotVp.x() - 7.0, pivotVp.y()), QPointF(pivotVp.x() + 7.0, pivotVp.y()));
    painter.drawLine(QPointF(pivotVp.x(), pivotVp.y() - 7.0), QPointF(pivotVp.x(), pivotVp.y() + 7.0));

    painter.setPen(QPen(QColor(0x74, 0xbd, 0xff), 1.1));
    painter.drawEllipse(pivotVp, kPivotR, kPivotR);
    painter.drawLine(QPointF(pivotVp.x() - 7.0, pivotVp.y()), QPointF(pivotVp.x() + 7.0, pivotVp.y()));
    painter.drawLine(QPointF(pivotVp.x(), pivotVp.y() - 7.0), QPointF(pivotVp.x(), pivotVp.y() + 7.0));
  }

  // 4. Eight crisp square Photoshop transform handles (4 corners + 4 edge midpoints)
  for (int i = 0; i < 8; ++i) {
    const bool isActive = (overlay.selTransformActiveHandle == i);
    const bool isHover = (overlay.selTransformHoverHandle == i);
    const qreal half = (isActive || isHover) ? 4.5 : 3.5;
    const QRectF hRect(
        handlesVp[static_cast<std::size_t>(i)].x() - half,
        handlesVp[static_cast<std::size_t>(i)].y() - half,
        half * 2.0,
        half * 2.0);
    painter.setPen(QPen(isActive ? QColor(0x16, 0x5c, 0xb8) : QColor(0x28, 0x74, 0xd1), 1.3));
    painter.setBrush(isActive ? QColor(0x7b, 0xc2, 0xff)
                              : (isHover ? QColor(0xd8, 0xec, 0xff) : Qt::white));
    painter.drawRect(hRect);
  }

  // 5. Live compact Photoshop HUD pill while dragging
  if (overlay.selTransformDragging && !overlay.selTransformHudText.isEmpty() &&
      overlay.cursorInside) {
    QFont font(QString::fromLatin1(theme::kFontUi));
    font.setPixelSize(11);
    painter.setFont(font);
    const QFontMetrics fm(font);
    const QSize textSize = fm.size(Qt::TextSingleLine, overlay.selTransformHudText);
    const QRectF pill(
        overlay.cursorPos.x() + 14.0,
        overlay.cursorPos.y() + 14.0,
        textSize.width() + 12.0,
        textSize.height() + 8.0);
    painter.setPen(QPen(QColor(0x5a, 0xa9, 0xff), 1.0));
    painter.setBrush(QColor(25, 29, 34, 228));
    painter.drawRoundedRect(pill, 3.0, 3.0);
    painter.setPen(QColor(238, 244, 252));
    painter.drawText(pill, Qt::AlignCenter, overlay.selTransformHudText);
  }

  painter.restore();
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
  if (!shader_->addShaderFromSourceCode(QOpenGLShader::Vertex, kVertexShaderSrc) ||
      !shader_->addShaderFromSourceCode(QOpenGLShader::Fragment, kFragmentShaderSrc) ||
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
  shader_->setUniformValue(locUseDisplayLut_, (displayLutActive_ && displayLutTex_ != 0) ? 1 : 0);
  if (displayLutActive_ && displayLutTex_ != 0) {
    glActiveTexture(GL_TEXTURE1);
    glBindTexture(GL_TEXTURE_3D, displayLutTex_);
    shader_->setUniformValue(locDisplayLut_, 1);
  }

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
  if (desiredLevel != lastStreamLevel_ || tileRange != lastStreamTileRange_) {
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
  constexpr int kMaxUploadsPerFrame = 24;
  bool anyMissingTile = false;

  std::vector<std::pair<QRect, StreamedGpuTileEntry>> readyToDraw;
  readyToDraw.reserve(visibleTiles.size());

  QPointer<PaintingGpuSurface> safeThis(this);
  for (const auto& req : visibleTiles) {
    const TileKey tKey{desiredLevel, req.tx, req.ty};
    const bool tileIsDirty = (dirtyMap != nullptr && dirtyMap->contains(tKey));
    const std::uint64_t tileDirtyRev = tileIsDirty ? dirtyRev : 0ULL;
    const StreamedGpuTileKey gpuKey{pyramid.get(), tileDirtyRev, desiredLevel, req.tx, req.ty};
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
        while (streamedTileLru_.size() > kMaxStreamedGpuTiles) {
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
  shader_->setUniformValue(locUseDisplayLut_, (displayLutActive_ && displayLutTex_ != 0) ? 1 : 0);
  if (displayLutActive_ && displayLutTex_ != 0) {
    glActiveTexture(GL_TEXTURE1);
    glBindTexture(GL_TEXTURE_3D, displayLutTex_);
    shader_->setUniformValue(locDisplayLut_, 1);
  }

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
  shader_->setUniformValue(locUseDisplayLut_, (displayLutActive_ && displayLutTex_ != 0) ? 1 : 0);
  if (displayLutActive_ && displayLutTex_ != 0) {
    glActiveTexture(GL_TEXTURE1);
    glBindTexture(GL_TEXTURE_3D, displayLutTex_);
    shader_->setUniformValue(locDisplayLut_, 1);
  }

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
