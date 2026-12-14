#include "pages/painting-restoration/tools/MoveTool.h"

#include <QKeyEvent>
#include <QMouseEvent>
#include <QWidget>

#include <algorithm>
#include <cmath>

#include "components/TaskProgressRunner.h"
#include "core/config/MemoryBudget.h"
#include "pages/painting-restoration/components/PaintingGpuSurface.h"

namespace xuandu {

MoveTool::MoveTool(ICanvasToolHost& host) : host_(host) {}

void MoveTool::setActive(bool active) {
  if (active_ == active) {
    return;
  }
  if (!active) {
    cancel();
  }
  active_ = active;
  host_.updateCursorShape();
  host_.syncCursorOverlayOnly();
}

void MoveTool::setOptions(const MoveToolUiOptions& options) {
  options_ = options;
  host_.syncCursorOverlayOnly();
}

void MoveTool::setContentBounds(const QRect& bounds) {
  if (contentBoundsImg_ == bounds) {
    return;
  }
  contentBoundsImg_ = bounds;
  host_.syncCursorOverlayOnly();
}

bool MoveTool::isLiveWholeLayerDrag() const {
  return dragging_ && liveShiftBase_;
}

void MoveTool::cancel() {
  const bool hadActivity = dragging_ || !floatingImage_.isNull() || !aboveImage_.isNull() ||
                           usedGpuCutPatch_ || host_.hasMovePreviewBaseSurface();
  const bool needRestoreGpu = usedGpuCutPatch_;
  dragging_ = false;
  duplicateDrag_ = false;
  liveShiftBase_ = false;
  usedGpuCutPatch_ = false;
  dragOffsetImg_ = {};
  host_.setSelectionDragOffsetImg({});
  floatingRectImg_ = QRect();
  floatingImage_ = {};
  floatingOpacity_ = 1.0;
  aboveRectImg_ = QRect();
  aboveImage_ = {};
  cutBaseRectImg_ = QRect();
  cutBasePatch_ = {};
  if (host_.hasMovePreviewBaseSurface()) {
    host_.clearMovePreviewBaseSurface(true);
  } else if (host_.gpuSurface()) {
    host_.gpuSurface()->setActiveLayerOffset(QPointF(host_.layerOffset()));
    const auto surf = host_.surface();
    if (needRestoreGpu && surf && surf->isValid()) {
      host_.gpuSurface()->setSurface(surf);
    }
  }
  if (hadActivity) {
    host_.invalidateCpuAntsCache();
    host_.syncRenderView(false);
  }
}

void MoveTool::fillOverlayState(
    CanvasOverlayState& state,
    const ArtboardRect& /*artboard*/,
    const QPointF& /*origin*/) const {
  state.moveActive = active_;
  state.moveDragging = dragging_;
  state.moveDuplicateDrag = duplicateDrag_;
  state.showTransformControls = options_.showTransformControls;
  state.moveContentBoundsImg = contentBoundsImg_;
  state.moveDragOffsetImg = dragOffsetImg_;
  state.moveFloatingOpacity = floatingOpacity_;
  state.moveAboveRectImg = aboveRectImg_;
  state.moveAboveImage = aboveImage_;
  if (!floatingImage_.isNull() && !floatingRectImg_.isEmpty()) {
    state.moveFloatingRectImg = floatingRectImg_;
    state.moveFloatingImage = floatingImage_;
  } else if (!host_.committedFloatingImage().isNull() && !host_.committedFloatingRectImg().isEmpty()) {
    state.moveFloatingRectImg = host_.committedFloatingRectImg();
    state.moveFloatingImage = host_.committedFloatingImage();
    state.moveFloatingOpacity = 1.0;
    state.moveDragOffsetImg = dragging_ ? dragOffsetImg_ : QPointF{};
  }
}

std::optional<Qt::CursorShape> MoveTool::cursorShape(const ArtboardRect& /*artboard*/) const {
  if (!active_) {
    return std::nullopt;
  }
  return dragging_ ? Qt::ClosedHandCursor : Qt::SizeAllCursor;
}

bool MoveTool::onMousePress(QMouseEvent* event, const ArtboardRect& artboard) {
  if (!active_ || event->button() != Qt::LeftButton) {
    return false;
  }
  host_.canvasWidget()->setFocus(Qt::MouseFocusReason);

  const MoveDragVisualLayers layers = host_.prepareMoveDragLayers();
  if (layers.activeLayerLocked) {
    event->accept();
    return true;
  }

  pressImg_ = host_.viewportToImage(event->position(), artboard);
  dragOffsetImg_ = {};
  duplicateDrag_ = host_.altHeld();
  liveShiftBase_ = false;
  usedGpuCutPatch_ = false;
  floatingRectImg_ = QRect();
  floatingImage_ = {};
  floatingOpacity_ = std::clamp(layers.activeLayerOpacity, 0.0, 1.0);
  aboveRectImg_ = QRect();
  aboveImage_ = {};
  cutBaseRectImg_ = QRect();
  cutBasePatch_ = {};
  dragging_ = true;

  const auto activeSurf = layers.activeSurface;
  const QPoint activeOff = layers.activeOffset;
  const auto sel = host_.selectionMask();
  const bool hasTargetImg = (activeSurf != nullptr && activeSurf->isValid());
  const bool hasSel = (sel != nullptr && !sel->isEmpty());
  const bool multiLayer = layers.hasOtherVisibleLayers;

  const bool hasCommittedFloat =
      !layers.committedFloatingImage.isNull() && !layers.committedFloatingRectImg.isEmpty();
  const bool hasHostCommittedFloat =
      !host_.committedFloatingImage().isNull() && !host_.committedFloatingRectImg().isEmpty();

  auto mountAboveOverlay = [&]() {
    if (!layers.aboveImage.isNull() && !layers.aboveRectImg.isEmpty()) {
      aboveRectImg_ = layers.aboveRectImg;
      aboveImage_ = host_.applyDisplayColorLuts(layers.aboveImage);
    }
  };

  if (hasSel && (hasCommittedFloat || hasHostCommittedFloat)) {
    const QImage& flImg =
        hasCommittedFloat ? layers.committedFloatingImage : host_.committedFloatingImage();
    const QRect& flRect =
        hasCommittedFloat ? layers.committedFloatingRectImg : host_.committedFloatingRectImg();
    if (layers.activeLayerVisible) {
      floatingRectImg_ = flRect;
      floatingImage_ = host_.applyDisplayColorLuts(flImg);
    }
    if (multiLayer && layers.buildStationaryBaseWithActive) {
      const bool needBaseSwap = !duplicateDrag_ || !layers.aboveImage.isNull();
      if (needBaseSwap) {
        QPoint baseOff;
        auto baseSurf = layers.buildStationaryBaseWithActive({}, {}, duplicateDrag_, baseOff);
        host_.setMovePreviewBaseSurface(std::move(baseSurf), baseOff);
      }
      mountAboveOverlay();
    }
  } else if (hasSel && hasTargetImg) {
    const QRect layerRect(
        activeOff.x(), activeOff.y(), activeSurf->displayWidth(), activeSurf->displayHeight());
    const QRect selRect = sel->bounds().intersected(layerRect);
    if (!selRect.isEmpty() && static_cast<std::int64_t>(selRect.width()) * selRect.height() <=
                                  memoryBudget().maxInMemoryCanvasPixels) {
      const auto liftPixels = [&](const TaskProgressCallback& report,
                                  QImage& outFloating,
                                  QImage& outCutPatch) {
        if (report) {
          report(QStringLiteral("正在读取选区图像区域..."), 0.25);
        }
        const QImage srcRegion = activeSurf->readRegion(selRect.translated(-activeOff));
        if (report) {
          report(QStringLiteral("正在提取选区像素..."), 0.60);
        }
        outFloating = QImage(selRect.size(), QImage::Format_ARGB32_Premultiplied);
        if (!duplicateDrag_) {
          outCutPatch = QImage(selRect.size(), QImage::Format_ARGB32_Premultiplied);
        }
        for (int row = 0; row < selRect.height(); ++row) {
          const int cy = selRect.top() + row;
          const auto* sRow = reinterpret_cast<const QRgb*>(srcRegion.constScanLine(row));
          auto* fRow = reinterpret_cast<QRgb*>(outFloating.scanLine(row));
          QRgb* cRow =
              !duplicateDrag_ ? reinterpret_cast<QRgb*>(outCutPatch.scanLine(row)) : nullptr;
          for (int col = 0; col < selRect.width(); ++col) {
            const std::uint8_t m = sel->alphaAt(selRect.left() + col, cy);
            const QRgb px = sRow[col];
            if (m == 0) {
              fRow[col] = 0;
              if (cRow) cRow[col] = px;
            } else if (m == 255) {
              fRow[col] = px;
              if (cRow) cRow[col] = 0;
            } else {
              fRow[col] = qRgba(
                  (qRed(px) * m + 127) / 255,
                  (qGreen(px) * m + 127) / 255,
                  (qBlue(px) * m + 127) / 255,
                  (qAlpha(px) * m + 127) / 255);
              if (cRow) {
                const int keep = 255 - m;
                cRow[col] = qRgba(
                    (qRed(px) * keep + 127) / 255,
                    (qGreen(px) * keep + 127) / 255,
                    (qBlue(px) * keep + 127) / 255,
                    (qAlpha(px) * keep + 127) / 255);
              }
            }
          }
        }
      };

      QImage floating;
      QImage cutPatch;
      if (activeSurf->isTiled() ||
          static_cast<std::int64_t>(selRect.width()) * selRect.height() > 512LL * 512) {
        TaskProgressConfig cfg;
        cfg.title = QStringLiteral("移动工具");
        cfg.item = QStringLiteral("正在准备选区像素");
        cfg.initialStage = QStringLiteral("正在读取选区图像区域...");
        cfg.initialFraction = 0.20;
        cfg.showDelayMs = memoryBudget().progressDialogDelayMs;
        runTaskWithProgress(host_.canvasWidget(), cfg, [&](const TaskProgressCallback& report) {
          liftPixels(report, floating, cutPatch);
        });
      } else {
        liftPixels({}, floating, cutPatch);
      }

      if (layers.activeLayerVisible) {
        floatingRectImg_ = selRect;
        floatingImage_ = host_.applyDisplayColorLuts(floating);
      }

      if (multiLayer && layers.buildStationaryBaseWithActive) {
        if (!duplicateDrag_) {
          QPoint baseOff;
          auto baseSurf = layers.buildStationaryBaseWithActive(
              selRect.translated(-activeOff), cutPatch, false, baseOff);
          host_.setMovePreviewBaseSurface(std::move(baseSurf), baseOff);
        } else if (!layers.aboveImage.isNull()) {
          QPoint baseOff;
          auto baseSurf = layers.buildStationaryBaseWithActive({}, {}, true, baseOff);
          host_.setMovePreviewBaseSurface(std::move(baseSurf), baseOff);
        }
        mountAboveOverlay();
      } else if (!duplicateDrag_ && layers.activeLayerVisible) {
        if (host_.gpuSurface() && !activeSurf->isTiled()) {
          host_.gpuSurface()->uploadDirtyRect(selRect.translated(-activeOff), cutPatch);
          usedGpuCutPatch_ = true;
        } else {
          cutBaseRectImg_ = selRect;
          cutBasePatch_ = host_.applyDisplayColorLuts(cutPatch);
        }
      }
    }
  } else if (!hasSel && hasTargetImg && layers.activeLayerVisible) {
    if (duplicateDrag_) {
      floatingRectImg_ = QRect(
          activeOff.x(), activeOff.y(), activeSurf->displayWidth(), activeSurf->displayHeight());
      const QImage rawLayer =
          activeSurf->isTiled() ? activeSurf->overviewImage() : activeSurf->fullImage();
      floatingImage_ = host_.applyDisplayColorLuts(rawLayer);
      if (multiLayer && !layers.aboveImage.isNull() && layers.buildStationaryBaseWithActive) {
        QPoint baseOff;
        auto baseSurf = layers.buildStationaryBaseWithActive({}, {}, true, baseOff);
        host_.setMovePreviewBaseSurface(std::move(baseSurf), baseOff);
        mountAboveOverlay();
      }
    } else if (!multiLayer) {
      // Single visible layer fast path: zero-copy GPU/CPU base offset shift
      liveShiftBase_ = true;
    } else if (!layers.belowSurface) {
      // Multi-layer document where active layer is the bottommost visible layer:
      // mount ONLY the active layer on the shifting base (supports giant tiled BigTIFFs!),
      // and keep all upper layers stationary in the above overlay.
      host_.setMovePreviewBaseSurface(activeSurf, activeOff);
      mountAboveOverlay();
      liveShiftBase_ = true;
    } else {
      // Multi-layer document with stationary layers below the active layer:
      // keep layers below stationary on the base surface, float ONLY the active layer smoothly,
      // and keep any layers above stationary on top.
      host_.setMovePreviewBaseSurface(layers.belowSurface, layers.belowOffset);
      floatingRectImg_ = QRect(
          activeOff.x(), activeOff.y(), activeSurf->displayWidth(), activeSurf->displayHeight());
      const QImage rawLayer =
          activeSurf->isTiled() ? activeSurf->overviewImage() : activeSurf->fullImage();
      floatingImage_ = host_.applyDisplayColorLuts(rawLayer);
      mountAboveOverlay();
      liveShiftBase_ = false;
    }
  }

  host_.updateCursorShape();
  host_.syncCursorOverlayOnly();
  event->accept();
  return true;
}

bool MoveTool::onMouseMove(QMouseEvent* event, const ArtboardRect& artboard) {
  if (!active_) {
    return false;
  }
  if (dragging_) {
    QPointF delta = host_.viewportToImage(event->position(), artboard) - pressImg_;
    if (host_.shiftHeld()) {
      delta = snapDelta45(delta);
    }
    dragOffsetImg_ = QPointF(std::round(delta.x()), std::round(delta.y()));
    const auto sel = host_.selectionMask();
    if (sel && !sel->isEmpty()) {
      host_.setSelectionDragOffsetImg(dragOffsetImg_);
    } else if (liveShiftBase_ && host_.gpuSurface()) {
      host_.gpuSurface()->setActiveLayerOffset(
          QPointF(host_.activeRenderLayerOffset()) + dragOffsetImg_);
    }
    host_.syncCursorOverlayOnly();
  }
  event->accept();
  return true;
}

bool MoveTool::onMouseRelease(QMouseEvent* event, const ArtboardRect& /*artboard*/) {
  if (!dragging_ || event->button() != Qt::LeftButton) {
    return false;
  }
  const int dx = static_cast<int>(std::lround(dragOffsetImg_.x()));
  const int dy = static_cast<int>(std::lround(dragOffsetImg_.y()));
  const bool duplicate = duplicateDrag_;
  const bool usedGpuCut = usedGpuCutPatch_;
  const bool hadPreviewBase = host_.hasMovePreviewBaseSurface();

  dragging_ = false;
  duplicateDrag_ = false;
  liveShiftBase_ = false;
  usedGpuCutPatch_ = false;
  dragOffsetImg_ = {};
  host_.setSelectionDragOffsetImg({});
  floatingRectImg_ = QRect();
  floatingImage_ = {};
  floatingOpacity_ = 1.0;
  aboveRectImg_ = QRect();
  aboveImage_ = {};
  cutBaseRectImg_ = QRect();
  cutBasePatch_ = {};

  if (!hadPreviewBase && host_.gpuSurface()) {
    host_.gpuSurface()->setActiveLayerOffset(QPointF(host_.layerOffset()));
  }
  host_.updateCursorShape();

  if (dx != 0 || dy != 0) {
    host_.emitMoveContentCommitted(dx, dy, duplicate);
    // If the document updated the canvas surface, PaintingCanvas::setSurface already cleared
    // the temporary preview base; otherwise restore the original surface cleanly.
    if (host_.hasMovePreviewBaseSurface()) {
      host_.clearMovePreviewBaseSurface(true);
    }
  } else if (hadPreviewBase) {
    host_.clearMovePreviewBaseSurface(true);
  } else if (usedGpuCut && host_.gpuSurface()) {
    const auto surf = host_.surface();
    if (surf && surf->isValid()) {
      host_.gpuSurface()->setSurface(surf);
    }
  }
  host_.syncRenderView(false);
  event->accept();
  return true;
}

bool MoveTool::onKeyPress(QKeyEvent* event) {
  if (event->key() == Qt::Key_Escape && dragging_) {
    cancel();
    event->accept();
    return true;
  }
  if (active_ && !dragging_) {
    const int step = event->modifiers().testFlag(Qt::ShiftModifier) ? 10 : 1;
    const bool dup = event->modifiers().testFlag(Qt::AltModifier);
    int dx = 0;
    int dy = 0;
    switch (event->key()) {
      case Qt::Key_Left:
        dx = -step;
        break;
      case Qt::Key_Right:
        dx = step;
        break;
      case Qt::Key_Up:
        dy = -step;
        break;
      case Qt::Key_Down:
        dy = step;
        break;
      default:
        break;
    }
    if (dx != 0 || dy != 0) {
      host_.emitMoveContentCommitted(dx, dy, dup);
      event->accept();
      return true;
    }
  }
  return false;
}

}  // namespace xuandu
