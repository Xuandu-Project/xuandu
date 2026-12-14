#pragma once

#include <QBrush>
#include <QFrame>
#include <QImage>
#include <QPoint>
#include <QPointF>
#include <QRect>
#include <QRectF>
#include <QStringList>

#include <array>
#include <cstdint>
#include <memory>
#include <optional>
#include <vector>

#include "core/imaging/CloneStampEngine.h"
#include "core/imaging/ImageSurface.h"
#include "core/imaging/SelectionMask.h"
#include "pages/painting-restoration/PaintingTypes.h"
#include "pages/painting-restoration/ViewportCamera.h"
#include "pages/painting-restoration/tools/ICanvasTool.h"
#include "render/CanvasOverlayRenderer.h"

class QContextMenuEvent;
class QDragEnterEvent;
class QDropEvent;
class QEnterEvent;
class QFocusEvent;
class QKeyEvent;
class QLabel;
class QMouseEvent;
class QPaintEvent;
class QResizeEvent;
class QScrollBar;
class QTimer;
class QWheelEvent;

namespace xuandu {

class CloneStampTool;
class ColorRangeTool;
class EyedropperTool;
class LassoTool;
class MoveTool;
class PaintingGpuSurface;
class SelectionTransformTool;
class SpotHealingTool;

class PaintingCanvas : public QFrame, private ICanvasToolHost {
  Q_OBJECT

 public:
  explicit PaintingCanvas(QWidget* parent = nullptr);
  ~PaintingCanvas() override;

  void setSurface(std::shared_ptr<const ImageSurface> surface, bool preserveCamera = false);
  void setTargetLayerSurface(
      std::shared_ptr<const ImageSurface> targetSurface,
      const QPoint& targetOffset = {});
  void setLayerGeometry(int canvasW, int canvasH, const QPoint& layerOffset);
  void setCommittedFloatingSelection(QImage floatingPixels, const QRect& floatingRectImg);
  void setBlankCanvas(int blankWidth, int blankHeight, bool preserveCamera = false);
  void clearCanvas();
  std::shared_ptr<const ImageSurface> surface() const override { return surface_; }

  const ViewportCamera& camera() const { return camera_; }
  int canvasWidth() const;
  int canvasHeight() const;
  bool isUsingGpuBackend() const { return gpuSurface_ != nullptr; }
  bool isHorizontalScrollBarVisible() const { return hScrollBarVisible_; }
  bool isVerticalScrollBarVisible() const { return vScrollBarVisible_; }
  QScrollBar* horizontalScrollBar() const { return hScrollBar_; }
  QScrollBar* verticalScrollBar() const { return vScrollBar_; }

  // Clone Stamp controls
  void setCloneStampActive(bool active);
  void setCloneStampOptions(const CloneStampUiOptions& options);
  void setCloneSources(QImage sampleSource, QImage underlayImage);
  void setCloneSourceReader(PixelRegionReader reader);
  void clearCloneSample();
  std::optional<QPointF> cloneSamplePoint() const;

  // Lasso & pixel selection controls
  void setLassoActive(bool active);
  void setLassoOptions(const LassoUiOptions& options);
  void setSelectionMask(std::shared_ptr<const SelectionMask> selectionMask);
  std::shared_ptr<const SelectionMask> selectionMask() const override { return selectionMask_; }

  // Photoshop Transform Selection (Free Transform / Distort) controls
  void beginSelectionTransform(SelectionTransformMode mode);
  void setSelectionTransformMode(SelectionTransformMode mode);
  bool isSelectionTransformActive() const;
  SelectionTransformMode selectionTransformMode() const;
  std::array<QPointF, 4> selectionTransformQuad() const;
  void flipSelectionTransformHorizontal();
  void flipSelectionTransformVertical();
  void rotateSelectionTransform90(bool clockwise);
  void resetSelectionTransform();
  void commitSelectionTransform();
  void cancelSelectionTransform();

  // Spot Healing Brush controls
  void setSpotHealingActive(bool active);
  void setSpotHealingOptions(const SpotHealingUiOptions& options);

  // Move Tool controls
  void setMoveActive(bool active);
  void setMoveOptions(const MoveToolUiOptions& options);
  void setMoveContentBounds(const QRect& bounds);
  void setMoveDragLayersProvider(MoveDragLayersProvider provider);

  // Color Range live eyedropper & preview overlay controls
  void setColorRangeSampling(
      bool active,
      ColorRangeEyedropperMode mode = ColorRangeEyedropperMode::Sample);
  void setColorRangePreviewImage(QImage previewImage);

  // Manual Color Calibration 3D LUT live preview & Eyedropper / Color Sampler pins
  void setColorAdjustmentLut(const DisplayColorLut& lut);
  void setEyedropperActive(bool active);
  void setEyedropperPinMode(bool pinMode);
  void setColorSamplerPins(std::vector<CanvasOverlayState::ColorSamplerPinVisual> pins);
  void setEyedropperHoverColors(bool valid, const QColor& beforeColor, const QColor& afterColor);

  void fitToScreen();
  void zoomToActualPixels();
  void zoomByFactor(double factor);

 signals:
  void filesDropped(const QStringList& filePaths);
  void cloneSamplePointChanged(std::optional<QPoint> samplePoint);
  void cloneNoticeChanged(const QString& notice);
  void cloneStrokePatchCommitted(const xuandu::CloneStrokePatch& patch);
  void lassoPolygonCompleted(
      const std::vector<QPointF>& imagePoints,
      xuandu::LassoSelectionMode effectiveMode);
  void selectionTranslateRequested(int dx, int dy);
  void selectionDeselectRequested();
  void selectionTransformCommitted(const std::array<QPointF, 4>& destQuad);
  void selectionTransformCancelled();
  void selectionTransformModeChanged(xuandu::SelectionTransformMode mode);
  void colorRangeSampled(
      const QPointF& imagePoint,
      xuandu::ColorRangeEyedropperMode effectiveMode);
  void moveContentCommitted(int dx, int dy, bool duplicate);
  void eyedropperHovered(const QPointF& imagePoint);
  void eyedropperClicked(const QPointF& imagePoint, bool dropPin);
  void colorSamplerPinMoved(int pinIndex, const QPointF& imagePoint);
  void colorSamplerPinRemoved(int pinIndex);

 protected:
  void paintEvent(QPaintEvent* event) override;
  void resizeEvent(QResizeEvent* event) override;
  void wheelEvent(QWheelEvent* event) override;
  void mousePressEvent(QMouseEvent* event) override;
  void mouseMoveEvent(QMouseEvent* event) override;
  void mouseReleaseEvent(QMouseEvent* event) override;
  void mouseDoubleClickEvent(QMouseEvent* event) override;
  void contextMenuEvent(QContextMenuEvent* event) override;
  void enterEvent(QEnterEvent* event) override;
  void leaveEvent(QEvent* event) override;
  void keyPressEvent(QKeyEvent* event) override;
  void keyReleaseEvent(QKeyEvent* event) override;
  void focusOutEvent(QFocusEvent* event) override;
  void dragEnterEvent(QDragEnterEvent* event) override;
  void dropEvent(QDropEvent* event) override;
  bool eventFilter(QObject* watched, QEvent* event) override;

 private:
  class CursorOverlayWidget;

  // ICanvasToolHost implementation
  QWidget* canvasWidget() override { return this; }
  PaintingGpuSurface* gpuSurface() const override { return gpuSurface_; }
  bool hasContent() const override;
  int displayWidth() const override;
  int displayHeight() const override;
  double zoomScale() const override { return camera_.scale; }
  QPointF viewportToImage(const QPointF& vpPos, const ArtboardRect& artboard) const override;
  QPoint layerOffset() const override { return layerOffset_; }
  QPoint activeRenderLayerOffset() const override {
    return movePreviewBaseActive_ ? movePreviewBaseOffset_ : layerOffset_;
  }
  const QImage& committedFloatingImage() const override { return committedFloatingImage_; }
  const QRect& committedFloatingRectImg() const override { return committedFloatingRectImg_; }
  const QImage& cloneSourceImage() const override { return cloneSourceImage_; }
  const QImage& underlayImage() const override { return underlayImage_; }
  MoveDragVisualLayers prepareMoveDragLayers() const override;
  void setMovePreviewBaseSurface(
      std::shared_ptr<const ImageSurface> baseSurface,
      const QPoint& baseOffset) override;
  void clearMovePreviewBaseSurface(bool restoreNow) override;
  bool hasMovePreviewBaseSurface() const override { return movePreviewBaseActive_; }
  QImage applyDisplayColorLuts(const QImage& image) const override;
  bool altHeld() const override { return altHeld_; }
  bool shiftHeld() const override { return shiftHeld_; }
  bool ctrlHeld() const override { return ctrlHeld_; }
  bool spaceOrPanning() const override { return spaceHeld_ || panning_; }
  bool cursorInside() const override { return cursorInside_; }
  QPointF cursorPos() const override { return cursorPos_; }
  QPointF selectionDragOffsetImg() const override { return selectionDragOffsetImg_; }
  void setSelectionDragOffsetImg(const QPointF& offset) override { selectionDragOffsetImg_ = offset; }
  QImage buildCurrentTargetBaseImage() const override;
  PixelRegionReader makeTargetRegionReader() const override;
  PixelRegionReader makeEffectiveSourceRegionReader() const override;
  void setCommittingStrokePatch(bool committing) override { committingStrokePatch_ = committing; }
  void setCpuPendingCommitOverlay(const QRect& rect, const QImage& image) override;
  void updateViewportCacheForDirtyImageRect(const QRect& dirtyImgRect) override;
  void invalidateCpuAntsCache() override;
  void syncRenderView(bool interactiveMotion = false) override;
  void syncCursorOverlayOnly() override;
  void updateCursorShape() override;
  void requestCanvasRepaint() override { update(); }

  void emitCloneSamplePointChanged(std::optional<QPoint> samplePoint) override {
    emit cloneSamplePointChanged(samplePoint);
  }
  void emitCloneNoticeChanged(const QString& notice) override { emit cloneNoticeChanged(notice); }
  void emitCloneStrokePatchCommitted(const CloneStrokePatch& patch) override {
    emit cloneStrokePatchCommitted(patch);
  }
  void emitLassoPolygonCompleted(
      const std::vector<QPointF>& imagePoints,
      LassoSelectionMode effectiveMode) override {
    emit lassoPolygonCompleted(imagePoints, effectiveMode);
  }
  void emitSelectionTranslateRequested(int dx, int dy) override {
    emit selectionTranslateRequested(dx, dy);
  }
  void emitSelectionDeselectRequested() override { emit selectionDeselectRequested(); }
  void emitSelectionTransformCommitted(const std::array<QPointF, 4>& destQuad) override {
    emit selectionTransformCommitted(destQuad);
  }
  void emitSelectionTransformCancelled() override { emit selectionTransformCancelled(); }
  void emitSelectionTransformModeChanged(SelectionTransformMode mode) override {
    emit selectionTransformModeChanged(mode);
  }
  void emitColorRangeSampled(
      const QPointF& imagePoint,
      ColorRangeEyedropperMode effectiveMode) override {
    emit colorRangeSampled(imagePoint, effectiveMode);
  }
  void emitMoveContentCommitted(int dx, int dy, bool duplicate) override {
    emit moveContentCommitted(dx, dy, duplicate);
  }
  void emitEyedropperHovered(const QPointF& imagePoint) override {
    emit eyedropperHovered(imagePoint);
  }
  void emitEyedropperClicked(const QPointF& imagePoint, bool dropPin) override {
    emit eyedropperClicked(imagePoint, dropPin);
  }
  void emitColorSamplerPinMoved(int pinIndex, const QPointF& imagePoint) override {
    emit colorSamplerPinMoved(pinIndex, imagePoint);
  }
  void emitColorSamplerPinRemoved(int pinIndex) override {
    emit colorSamplerPinRemoved(pinIndex);
  }

  void buildUi();
  void initRenderBackend();
  void fallbackToCpuBackend();
  void applyStyleSheet();
  void updateStatusOverlay();
  void repositionStatusOverlay();
  void layoutChildSurfaces();
  void syncScrollBarsFromCamera();
  void handleHorizontalScroll(int value);
  void handleVerticalScroll(int value);
  void updateMarchingAntsTimer();
  bool anyOverlayToolActive() const;
  bool isCursorOverViewport() const;
  void setSpacePanHeld(bool held, Qt::KeyboardModifiers modifiers);

  int viewportWidth() const;
  int viewportHeight() const;
  ArtboardRect currentArtboardRect() const;
  CanvasOverlayState buildOverlayState(const ArtboardRect& artboard, const QPointF& origin) const;
  void invalidateViewportCache();
  void ensureViewportCache(const ArtboardRect& artboard, const QRectF& visibleArt, double dpr);
  void ensureCpuAntsOverlay(const ArtboardRect& artboard, const QRectF& visibleArt);
  const std::shared_ptr<const ImageSurface>& activeRenderSurface() const {
    return movePreviewBaseActive_ ? movePreviewBaseSurface_ : surface_;
  }

  std::shared_ptr<const ImageSurface> surface_;
  std::shared_ptr<const ImageSurface> targetSurface_;
  QPoint targetLayerOffset_;
  MoveDragLayersProvider moveDragLayersProvider_;
  bool movePreviewBaseActive_ = false;
  std::shared_ptr<const ImageSurface> movePreviewBaseSurface_;
  QPoint movePreviewBaseOffset_;
  int canvasOverrideWidth_ = 0;
  int canvasOverrideHeight_ = 0;
  QPoint layerOffset_;
  QImage committedFloatingImage_;
  QRect committedFloatingRectImg_;
  int blankWidth_ = 0;
  int blankHeight_ = 0;
  ViewportCamera camera_;
  QBrush checkerBrush_;

  // GPU-first render backend (nullptr when running in CPU fallback mode)
  PaintingGpuSurface* gpuSurface_ = nullptr;
  CursorOverlayWidget* cursorOverlay_ = nullptr;

  // Progressive CPU fallback state (fast mipmap during motion + Lanczos-2 refine + tiled stream)
  QTimer* cpuRefineTimer_ = nullptr;
  bool cpuInteractivePreview_ = false;
  QImage viewportCache_;
  const ImageSurface* cachedSurfacePtr_ = nullptr;
  QRectF cachedArtboardRect_;
  QRectF cachedVisibleArt_;
  double cachedDpr_ = 0.0;
  std::size_t cachedMipIndex_ = 0;
  bool viewportCacheValid_ = false;
  bool committingStrokePatch_ = false;

  std::uint64_t cpuStreamGen_ = 1;
  int cpuLastStreamLevel_ = -1;
  QRect cpuLastStreamTileRange_;
  QRect cpuPendingCommitRect_;
  QImage cpuPendingCommitImage_;

  // CPU fallback O(viewport) screen-space marching ants cache
  const SelectionMask* cpuAntsMaskPtr_ = nullptr;
  QRectF cpuAntsArtboardRect_;
  QRectF cpuAntsVisibleArt_;
  QPointF cpuAntsDragOffset_;
  std::uint64_t cpuAntsTransformRev_ = 0;
  std::vector<std::uint32_t> cpuAntsEdgeCoords_;
  QImage cpuAntsOverlay_;
  int cpuAntsRenderedPhase_ = -1;
  bool cpuAntsCacheValid_ = false;

  // Shared selection & source state
  DisplayColorLut colorAdjustmentLut_;
  std::shared_ptr<const SelectionMask> selectionMask_;
  QPointF selectionDragOffsetImg_;
  QTimer* marchingAntsTimer_ = nullptr;
  double marchingAntsPhase_ = 0.0;
  QImage cloneSourceImage_;
  PixelRegionReader cloneSourceReader_;
  QImage underlayImage_;

  // Viewport input & pan state
  bool spaceHeld_ = false;
  bool panning_ = false;
  bool altHeld_ = false;
  bool shiftHeld_ = false;
  bool ctrlHeld_ = false;
  bool cursorInside_ = false;
  QPointF cursorPos_;
  QPointF panStartPos_;
  double panStartX_ = 0.0;
  double panStartY_ = 0.0;

  // Decoupled interactive tool strategies (ordered by modal priority)
  std::unique_ptr<ColorRangeTool> colorRangeTool_;
  std::unique_ptr<SelectionTransformTool> selTransformTool_;
  std::unique_ptr<MoveTool> moveTool_;
  std::unique_ptr<CloneStampTool> cloneStampTool_;
  std::unique_ptr<LassoTool> lassoTool_;
  std::unique_ptr<SpotHealingTool> spotHealingTool_;
  std::unique_ptr<EyedropperTool> eyedropperTool_;
  std::array<ICanvasTool*, 7> toolDispatchOrder_ = {};

  QFrame* statusOverlay_ = nullptr;
  QLabel* zoomReadout_ = nullptr;
  QLabel* dimsReadout_ = nullptr;
  QScrollBar* hScrollBar_ = nullptr;
  QScrollBar* vScrollBar_ = nullptr;
  QWidget* scrollCorner_ = nullptr;
  bool hScrollBarVisible_ = false;
  bool vScrollBarVisible_ = false;
  bool updatingScrollBars_ = false;
};

}  // namespace xuandu
