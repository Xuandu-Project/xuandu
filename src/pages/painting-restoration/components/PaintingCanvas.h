#pragma once

#include <QBrush>
#include <QFrame>
#include <QImage>
#include <QPoint>
#include <QPointF>
#include <QStringList>
#include <QTransform>

#include <array>
#include <memory>
#include <optional>
#include <vector>

#include "core/imaging/CloneStampEngine.h"
#include "core/imaging/ImageSurface.h"
#include "core/imaging/SelectionMask.h"
#include "core/imaging/SpotHealingEngine.h"
#include "pages/painting-restoration/PaintingTypes.h"
#include "pages/painting-restoration/ViewportCamera.h"

class QContextMenuEvent;
class QDragEnterEvent;
class QDropEvent;
class QEnterEvent;
class QEvent;
class QFocusEvent;
class QKeyEvent;
class QLabel;
class QMouseEvent;
class QPaintEvent;
class QResizeEvent;
class QScrollBar;
class QTimer;
class QWheelEvent;
class QWidget;

namespace xuandu {

class PaintingGpuSurface;
struct CanvasOverlayState;

class PaintingCanvas : public QFrame {
  Q_OBJECT

 public:
  explicit PaintingCanvas(QWidget* parent = nullptr);

  void setSurface(std::shared_ptr<const ImageSurface> surface, bool preserveCamera = false);
  void setLayerGeometry(int canvasWidth, int canvasHeight, const QPoint& layerOffset);
  void setCommittedFloatingSelection(QImage floatingPixels, const QRect& floatingRectImg);
  void setBlankCanvas(int width, int height, bool preserveCamera = false);
  void clearCanvas();
  std::shared_ptr<const ImageSurface> surface() const { return surface_; }
  int canvasWidth() const;
  int canvasHeight() const;
  const ViewportCamera& camera() const { return camera_; }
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
  std::optional<QPointF> cloneSamplePoint() const { return cloneEngine_.samplePoint(); }

  // Lasso & pixel selection controls
  void setLassoActive(bool active);
  void setLassoOptions(const LassoUiOptions& options);
  void setSelectionMask(std::shared_ptr<const SelectionMask> selectionMask);
  std::shared_ptr<const SelectionMask> selectionMask() const { return selectionMask_; }

  // Photoshop Transform Selection (Free Transform / Distort) controls
  void beginSelectionTransform(SelectionTransformMode mode);
  void setSelectionTransformMode(SelectionTransformMode mode);
  bool isSelectionTransformActive() const { return selTransformActive_; }
  SelectionTransformMode selectionTransformMode() const { return selTransformMode_; }
  std::array<QPointF, 4> selectionTransformQuad() const { return selTransformQuadImg_; }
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

  // Color Range live eyedropper & preview overlay controls
  void setColorRangeSampling(bool active, ColorRangeEyedropperMode mode = ColorRangeEyedropperMode::Sample);
  void setColorRangePreviewImage(QImage previewImage);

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

 private:
  class CursorOverlayWidget;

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
  void updateCursorShape();
  void syncRenderView(bool interactiveMotion = false);
  void syncCursorOverlayOnly();
  void finishActiveStrokeAndCommit();
  void cancelActiveLassoInteraction();
  void cancelActiveMoveInteraction();
  void recomputeSelectionTransformHomography();
  int hitTestSelectionTransform(const QPointF& vpPos, const ArtboardRect& artboard) const;
  void applySelectionTransformDrag(const QPointF& curImg);
  void updateMarchingAntsTimer();
  LassoSelectionMode effectiveLassoMode() const;
  ColorRangeEyedropperMode effectiveEyedropperMode() const;

  bool hasContent() const;
  int displayWidth() const;
  int displayHeight() const;
  int viewportWidth() const;
  int viewportHeight() const;
  ArtboardRect currentArtboardRect() const;
  QPointF viewportToImage(const QPointF& vpPos, const ArtboardRect& artboard) const;
  CanvasOverlayState buildOverlayState(const ArtboardRect& artboard, const QPointF& origin) const;
  QImage buildCurrentTargetBaseImage() const;
  PixelRegionReader makeTargetRegionReader() const;
  PixelRegionReader makeEffectiveSourceRegionReader() const;

  void invalidateViewportCache();
  void invalidateCpuAntsCache();
  void ensureViewportCache(const ArtboardRect& artboard, const QRectF& visibleArt, double dpr);
  void ensureCpuAntsOverlay(const ArtboardRect& artboard, const QRectF& visibleArt);
  void updateViewportCacheForDirtyImageRect(const QRect& dirtyImgRect);

  std::shared_ptr<const ImageSurface> surface_;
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

  // Progressive CPU fallback state (fast mipmap during motion + multi-threaded Lanczos-2 refine)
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

  // CPU fallback out-of-core BigTIFF tile streaming state
  std::uint64_t cpuStreamGen_ = 1;
  int cpuLastStreamLevel_ = -1;
  QRect cpuLastStreamTileRange_;
  QRect cpuPendingCommitRect_;
  QImage cpuPendingCommitImage_;

  // CPU fallback O(viewport) screen-space marching ants edge cache
  const SelectionMask* cpuAntsMaskPtr_ = nullptr;
  QRectF cpuAntsArtboardRect_;
  QRectF cpuAntsVisibleArt_;
  QPointF cpuAntsDragOffset_;
  std::vector<std::uint32_t> cpuAntsEdgeCoords_;
  QImage cpuAntsOverlay_;
  int cpuAntsRenderedPhase_ = -1;
  bool cpuAntsCacheValid_ = false;

  // Viewport pan state
  bool spaceHeld_ = false;
  bool panning_ = false;
  QPointF panStartPos_;
  double panStartX_ = 0.0;
  double panStartY_ = 0.0;

  // Clone Stamp state
  bool cloneStampActive_ = false;
  bool altHeld_ = false;
  bool shiftHeld_ = false;
  bool ctrlHeld_ = false;
  bool cursorInside_ = false;
  QPointF cursorPos_;
  CloneStampEngine cloneEngine_;
  QImage cloneSourceImage_;
  PixelRegionReader cloneSourceReader_;
  QImage underlayImage_;

  // Lasso & pixel selection state
  bool lassoActive_ = false;
  LassoUiOptions lassoOptions_;
  std::shared_ptr<const SelectionMask> selectionMask_;
  QTimer* marchingAntsTimer_ = nullptr;
  double marchingAntsPhase_ = 0.0;
  bool lassoDrawing_ = false;
  bool lassoDragMoved_ = false;
  bool lassoPendingMove_ = false;
  bool lassoMoving_ = false;
  LassoSelectionMode lassoPressMode_ = LassoSelectionMode::Replace;
  QPointF lassoPressVp_;
  QPointF lassoPressImg_;
  QPointF selectionDragOffsetImg_;
  std::vector<QPointF> lassoLivePoints_;

  // Spot Healing Brush state
  bool spotHealingActive_ = false;
  SpotHealingEngine spotEngine_;

  // Color Range live sampling & preview overlay state
  bool colorRangeSamplingActive_ = false;
  bool colorRangeDragging_ = false;
  ColorRangeEyedropperMode colorRangeEyedropperMode_ = ColorRangeEyedropperMode::Sample;
  QImage colorRangePreviewImage_;

  // Move Tool interactive drag state
  bool moveActive_ = false;
  MoveToolUiOptions moveOptions_;
  QRect moveContentBoundsImg_;
  bool moveDragging_ = false;
  bool moveDuplicateDrag_ = false;
  bool moveUsedGpuCutPatch_ = false;
  QPointF movePressImg_;
  QPointF moveDragOffsetImg_;
  QRect moveFloatingRectImg_;
  QImage moveFloatingImage_;
  QRect moveCutBaseRectImg_;
  QImage moveCutBasePatch_;

  // Photoshop Transform Selection (Free Transform / Distort) state
  bool selTransformActive_ = false;
  SelectionTransformMode selTransformMode_ = SelectionTransformMode::Distort;
  std::array<QPointF, 4> selTransformSrcQuadImg_ = {};
  std::array<QPointF, 4> selTransformQuadImg_ = {};
  std::array<QPointF, 4> selTransformDragStartQuad_ = {};
  QPointF selTransformPivotImg_;
  QPointF selTransformDragStartPivot_;
  QPointF selTransformPressImg_;
  QTransform selTransformInvH_;
  double selTransformWSign_ = 1.0;
  int selTransformHoverHandle_ = -1;
  int selTransformActiveHandle_ = -1;
  bool selTransformDragging_ = false;
  QString selTransformHudText_;
  std::uint64_t selTransformRevision_ = 0;
  std::uint64_t cpuAntsTransformRev_ = 0;

  QWidget* statusOverlay_ = nullptr;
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
