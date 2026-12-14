#pragma once

#include <QCursor>
#include <QImage>
#include <QPoint>
#include <QPointF>
#include <QRect>
#include <QTransform>

#include <array>
#include <cmath>
#include <memory>
#include <optional>
#include <vector>

#include "core/imaging/CloneStampEngine.h"
#include "core/imaging/ImageSurface.h"
#include "core/imaging/ImagingTypes.h"
#include "core/imaging/SelectionMask.h"
#include "pages/painting-restoration/PaintingDocumentModel.h"
#include "pages/painting-restoration/ViewportCamera.h"
#include "render/CanvasOverlayRenderer.h"

class QContextMenuEvent;
class QKeyEvent;
class QMouseEvent;
class QWidget;

namespace xuandu {

class PaintingGpuSurface;

inline QPointF snapDelta45(const QPointF& delta) {
  const double ax = std::abs(delta.x());
  const double ay = std::abs(delta.y());
  constexpr double kTan675 = 2.41421356237;
  if (ax >= kTan675 * ay) {
    return {delta.x(), 0.0};
  }
  if (ay >= kTan675 * ax) {
    return {0.0, delta.y()};
  }
  const double diag = 0.5 * (ax + ay);
  return {std::copysign(diag, delta.x()), std::copysign(diag, delta.y())};
}

// Narrow host interface exposed by PaintingCanvas to decoupled ICanvasTool controllers.
class ICanvasToolHost {
 public:
  virtual ~ICanvasToolHost() = default;

  virtual QWidget* canvasWidget() = 0;
  virtual PaintingGpuSurface* gpuSurface() const = 0;
  virtual bool hasContent() const = 0;
  virtual int displayWidth() const = 0;
  virtual int displayHeight() const = 0;
  virtual double zoomScale() const = 0;
  virtual QPointF viewportToImage(const QPointF& vpPos, const ArtboardRect& artboard) const = 0;

  virtual std::shared_ptr<const ImageSurface> surface() const = 0;
  virtual std::shared_ptr<const SelectionMask> selectionMask() const = 0;
  virtual QPoint layerOffset() const = 0;
  virtual QPoint activeRenderLayerOffset() const = 0;
  virtual const QImage& committedFloatingImage() const = 0;
  virtual const QRect& committedFloatingRectImg() const = 0;
  virtual const QImage& cloneSourceImage() const = 0;
  virtual const QImage& underlayImage() const = 0;
  virtual MoveDragVisualLayers prepareMoveDragLayers() const = 0;
  virtual void setMovePreviewBaseSurface(
      std::shared_ptr<const ImageSurface> baseSurface,
      const QPoint& baseOffset) = 0;
  virtual void clearMovePreviewBaseSurface(bool restoreNow) = 0;
  virtual bool hasMovePreviewBaseSurface() const = 0;
  virtual QImage applyDisplayColorLuts(const QImage& image) const = 0;

  virtual bool altHeld() const = 0;
  virtual bool shiftHeld() const = 0;
  virtual bool ctrlHeld() const = 0;
  virtual bool spaceOrPanning() const = 0;
  virtual bool cursorInside() const = 0;
  virtual QPointF cursorPos() const = 0;

  virtual QPointF selectionDragOffsetImg() const = 0;
  virtual void setSelectionDragOffsetImg(const QPointF& offset) = 0;

  virtual QImage buildCurrentTargetBaseImage() const = 0;
  virtual PixelRegionReader makeTargetRegionReader() const = 0;
  virtual PixelRegionReader makeEffectiveSourceRegionReader() const = 0;

  virtual void setCommittingStrokePatch(bool committing) = 0;
  virtual void setCpuPendingCommitOverlay(const QRect& rect, const QImage& image) = 0;
  virtual void updateViewportCacheForDirtyImageRect(const QRect& dirtyImgRect) = 0;
  virtual void invalidateCpuAntsCache() = 0;
  virtual void syncRenderView(bool interactiveMotion = false) = 0;
  virtual void syncCursorOverlayOnly() = 0;
  virtual void updateCursorShape() = 0;
  virtual void requestCanvasRepaint() = 0;

  // Signal forwarders
  virtual void emitCloneSamplePointChanged(std::optional<QPoint> samplePoint) = 0;
  virtual void emitCloneNoticeChanged(const QString& notice) = 0;
  virtual void emitCloneStrokePatchCommitted(const CloneStrokePatch& patch) = 0;
  virtual void emitLassoPolygonCompleted(
      const std::vector<QPointF>& imagePoints,
      LassoSelectionMode effectiveMode) = 0;
  virtual void emitSelectionTranslateRequested(int dx, int dy) = 0;
  virtual void emitSelectionDeselectRequested() = 0;
  virtual void emitSelectionTransformCommitted(const std::array<QPointF, 4>& destQuad) = 0;
  virtual void emitSelectionTransformCancelled() = 0;
  virtual void emitSelectionTransformModeChanged(SelectionTransformMode mode) = 0;
  virtual void emitColorRangeSampled(
      const QPointF& imagePoint,
      ColorRangeEyedropperMode effectiveMode) = 0;
  virtual void emitMoveContentCommitted(int dx, int dy, bool duplicate) = 0;
  virtual void emitEyedropperHovered(const QPointF& imagePoint) = 0;
  virtual void emitEyedropperClicked(const QPointF& imagePoint, bool dropPin) = 0;
  virtual void emitColorSamplerPinMoved(int pinIndex, const QPointF& imagePoint) = 0;
  virtual void emitColorSamplerPinRemoved(int pinIndex) = 0;
};

// Strategy interface for interactive PaintingCanvas tools.
class ICanvasTool {
 public:
  virtual ~ICanvasTool() = default;

  virtual bool isActive() const = 0;
  virtual bool isInteracting() const { return false; }
  virtual void cancel() {}

  virtual void fillOverlayState(
      CanvasOverlayState& state,
      const ArtboardRect& artboard,
      const QPointF& origin) const = 0;

  virtual std::optional<Qt::CursorShape> cursorShape(const ArtboardRect& /*artboard*/) const {
    return std::nullopt;
  }

  virtual bool onMousePress(QMouseEvent* /*event*/, const ArtboardRect& /*artboard*/) {
    return false;
  }
  virtual bool onMouseMove(QMouseEvent* /*event*/, const ArtboardRect& /*artboard*/) {
    return false;
  }
  virtual bool onMouseRelease(QMouseEvent* /*event*/, const ArtboardRect& /*artboard*/) {
    return false;
  }
  virtual bool onMouseDoubleClick(QMouseEvent* /*event*/, const ArtboardRect& /*artboard*/) {
    return false;
  }
  virtual bool onContextMenu(QContextMenuEvent* /*event*/) { return false; }
  virtual bool onKeyPress(QKeyEvent* /*event*/) { return false; }
};

}  // namespace xuandu
