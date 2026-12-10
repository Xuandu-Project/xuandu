#include "pages/painting-restoration/tools/CloneStampTool.h"

#include <QMouseEvent>
#include <QWidget>

#include <algorithm>
#include <cmath>

#include "components/TaskProgressRunner.h"
#include "core/config/MemoryBudget.h"
#include "core/imaging/ColorManagement.h"
#include "pages/painting-restoration/components/PaintingGpuSurface.h"

namespace xuandu {

CloneStampTool::CloneStampTool(ICanvasToolHost& host) : host_(host) {}

void CloneStampTool::setActive(bool active) {
  if (active_ == active) {
    return;
  }
  if (!active && engine_.isStrokeActive()) {
    finishActiveStrokeAndCommit();
  }
  active_ = active;
  host_.updateCursorShape();
  host_.syncRenderView(false);
}

void CloneStampTool::setOptions(const CloneStampUiOptions& options) {
  engine_.setOptions(options);
  host_.syncRenderView(false);
}

void CloneStampTool::clearSample() {
  engine_.clearSample();
  host_.emitCloneSamplePointChanged(std::nullopt);
  host_.syncCursorOverlayOnly();
}

void CloneStampTool::cancel() {
  if (engine_.isStrokeActive()) {
    finishActiveStrokeAndCommit();
  }
}

void CloneStampTool::finishActiveStrokeAndCommit() {
  if (!engine_.isStrokeActive()) {
    return;
  }
  const auto surf = host_.surface();
  const bool isTiled = (surf && surf->isTiled());
  const QRect bounds = engine_.strokeDirtyBounds();
  CloneStrokePatch patch;
  if (static_cast<std::int64_t>(bounds.width()) * bounds.height() > 1024LL * 1024) {
    TaskProgressConfig cfg;
    cfg.title = QStringLiteral("仿制图章");
    cfg.item = QStringLiteral("正在合成笔触修改区域");
    cfg.initialStage = QStringLiteral("正在提取修改像素...");
    cfg.initialFraction = -1.0;
    cfg.showDelayMs = memoryBudget().progressDialogDelayMs;
    runTaskWithProgress(host_.canvasWidget(), cfg, [&](const TaskProgressCallback&) {
      patch = engine_.endStrokePatch();
    });
  } else {
    patch = engine_.endStrokePatch();
  }

  // Keep live stroke overlay visible while commitLayerPatch runs on worker thread (zero flicker!)
  if (patch.isValid()) {
    if (isTiled) {
      if (host_.gpuSurface()) {
        host_.gpuSurface()->setLiveStrokeOverlay(patch.dirtyRect, patch.patchedRegion);
      } else {
        host_.setCpuPendingCommitOverlay(patch.dirtyRect, patch.patchedRegion);
      }
    }
    host_.setCommittingStrokePatch(!isTiled);
    host_.emitCloneStrokePatchCommitted(patch);
    host_.setCommittingStrokePatch(false);
  }

  host_.setCpuPendingCommitOverlay({}, {});
  if (host_.gpuSurface()) {
    host_.gpuSurface()->clearLiveStrokeOverlay();
  }
  host_.syncRenderView(false);
}

void CloneStampTool::fillOverlayState(
    CanvasOverlayState& state,
    const ArtboardRect& artboard,
    const QPointF& /*origin*/) const {
  state.cloneStampActive = active_;
  state.strokeActive = engine_.isStrokeActive();
  state.brushSizePx = engine_.options().sizePx;
  state.samplePointImg = engine_.samplePoint();
  if (active_ && host_.cursorInside() && engine_.hasSamplePoint()) {
    state.previewSourceImg =
        engine_.previewSourcePoint(host_.viewportToImage(host_.cursorPos(), artboard));
  }
  state.cloneSourceImage = host_.cloneSourceImage();
  state.cloneSourceOriginImg = QPoint(0, 0);
  if (state.cloneStampActive && state.cursorInside && !state.spaceOrPanning && !state.altHeld &&
      !state.strokeActive && state.previewSourceImg.has_value() && state.cloneSourceImage.isNull() &&
      host_.displayWidth() > 0 && host_.displayHeight() > 0) {
    const int pad = static_cast<int>(std::ceil(state.brushSizePx * 0.5)) + 2;
    const int cx = static_cast<int>(std::floor(state.previewSourceImg->x()));
    const int cy = static_cast<int>(std::floor(state.previewSourceImg->y()));
    const QRect patchRect =
        QRect(cx - pad, cy - pad, pad * 2 + 2, pad * 2 + 2)
            .intersected(QRect(0, 0, host_.displayWidth(), host_.displayHeight()));
    if (!patchRect.isEmpty()) {
      const auto srcReader = host_.makeEffectiveSourceRegionReader();
      if (srcReader) {
        QImage patch = srcReader(patchRect);
        const DisplayColorLut& lut = systemDisplayColorLut();
        if (lut.isValid() && !patch.isNull()) {
          lut.applyToPremulImage(patch);
        }
        state.cloneSourceImage = std::move(patch);
        state.cloneSourceOriginImg = patchRect.topLeft();
      }
    }
  }
}

std::optional<Qt::CursorShape> CloneStampTool::cursorShape(const ArtboardRect& /*artboard*/) const {
  if (active_) {
    return Qt::BlankCursor;
  }
  return std::nullopt;
}

bool CloneStampTool::onMousePress(QMouseEvent* event, const ArtboardRect& artboard) {
  if (!active_ || event->button() != Qt::LeftButton) {
    return false;
  }
  host_.canvasWidget()->setFocus(Qt::MouseFocusReason);
  const QPointF imgPt = host_.viewportToImage(event->position(), artboard);
  const bool insideArtboard = imgPt.x() >= 0.0 && imgPt.x() < host_.displayWidth() &&
                              imgPt.y() >= 0.0 && imgPt.y() < host_.displayHeight();

  if (host_.altHeld()) {
    if (insideArtboard) {
      const QPointF clamped(
          std::clamp(imgPt.x(), 0.0, static_cast<double>(host_.displayWidth() - 1)),
          std::clamp(imgPt.y(), 0.0, static_cast<double>(host_.displayHeight() - 1)));
      engine_.setSamplePoint(clamped);
      host_.emitCloneSamplePointChanged(QPoint(
          static_cast<int>(std::lround(clamped.x())),
          static_cast<int>(std::lround(clamped.y()))));
      host_.emitCloneNoticeChanged({});
      host_.syncCursorOverlayOnly();
    }
    event->accept();
    return true;
  }

  if (!engine_.hasSamplePoint()) {
    host_.emitCloneNoticeChanged(
        QStringLiteral("无法使用仿制图章工具，因为未定义要仿制的区域（按住 Alt 键点击画布定义源点）。"));
    event->accept();
    return true;
  }

  const auto surf = host_.surface();
  const bool useTiledStroke =
      (surf && surf->isTiled()) ||
      (static_cast<std::int64_t>(host_.displayWidth()) * host_.displayHeight() >
       memoryBudget().maxInMemoryCanvasPixels);
  if (useTiledStroke) {
    host_.emitCloneNoticeChanged({});
    const QRect dirty = engine_.beginStrokeTiled(
        host_.displayWidth(),
        host_.displayHeight(),
        host_.makeTargetRegionReader(),
        host_.makeEffectiveSourceRegionReader(),
        imgPt,
        host_.selectionMask());
    if (host_.gpuSurface()) {
      if (!dirty.isEmpty()) {
        const QRect bounds = engine_.strokeDirtyBounds();
        host_.gpuSurface()->setLiveStrokeOverlay(bounds, engine_.extractRegion(bounds));
      }
      host_.syncRenderView(false);
    } else {
      host_.requestCanvasRepaint();
    }
  } else {
    const QImage targetBase = host_.buildCurrentTargetBaseImage();
    const QImage& sourceImg =
        !host_.cloneSourceImage().isNull() ? host_.cloneSourceImage() : targetBase;
    if (!targetBase.isNull() && !sourceImg.isNull()) {
      host_.emitCloneNoticeChanged({});
      const auto sel = host_.selectionMask();
      const QImage selMaskImg =
          (sel && !sel->isEmpty())
              ? sel->toCanvasAlignedImage(host_.displayWidth(), host_.displayHeight())
              : QImage{};
      const QRect dirty = engine_.beginStroke(targetBase, sourceImg, imgPt, selMaskImg);
      const bool canLivePatchGpu =
          host_.layerOffset().isNull() && host_.committedFloatingImage().isNull() && surf &&
          !surf->isTiled() && surf->displayWidth() == host_.displayWidth() &&
          surf->displayHeight() == host_.displayHeight();
      if (host_.gpuSurface()) {
        if (!dirty.isEmpty() && canLivePatchGpu) {
          host_.gpuSurface()->uploadDirtyRect(dirty, engine_.extractRegion(dirty));
        }
        host_.syncRenderView(false);
      } else {
        host_.updateViewportCacheForDirtyImageRect(dirty);
        host_.requestCanvasRepaint();
      }
    }
  }
  event->accept();
  return true;
}

bool CloneStampTool::onMouseMove(QMouseEvent* event, const ArtboardRect& artboard) {
  if (!active_) {
    return false;
  }
  if (engine_.isStrokeActive()) {
    const QPointF imgPt = host_.viewportToImage(event->position(), artboard);
    const QRect dirty = engine_.continueStroke(imgPt);
    const auto surf = host_.surface();
    const bool isTiled = (surf && surf->isTiled());
    const bool canLivePatchGpu =
        host_.layerOffset().isNull() && host_.committedFloatingImage().isNull() && surf &&
        !isTiled && surf->displayWidth() == host_.displayWidth() &&
        surf->displayHeight() == host_.displayHeight();
    if (host_.gpuSurface()) {
      if (!dirty.isEmpty()) {
        if (isTiled) {
          const QRect bounds = engine_.strokeDirtyBounds();
          host_.gpuSurface()->setLiveStrokeOverlay(bounds, engine_.extractRegion(bounds));
        } else if (canLivePatchGpu) {
          host_.gpuSurface()->uploadDirtyRect(dirty, engine_.extractRegion(dirty));
        }
      }
      host_.syncCursorOverlayOnly();
    } else {
      if (!isTiled) {
        host_.updateViewportCacheForDirtyImageRect(dirty);
      }
      host_.requestCanvasRepaint();
    }
  } else {
    host_.syncCursorOverlayOnly();
  }
  event->accept();
  return true;
}

bool CloneStampTool::onMouseRelease(QMouseEvent* event, const ArtboardRect& /*artboard*/) {
  if (!engine_.isStrokeActive() || event->button() != Qt::LeftButton) {
    return false;
  }
  finishActiveStrokeAndCommit();
  event->accept();
  return true;
}

}  // namespace xuandu
