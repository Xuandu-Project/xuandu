#include "pages/painting-restoration/tools/SpotHealingTool.h"

#include <QKeyEvent>
#include <QMouseEvent>
#include <QWidget>

#include "components/TaskProgressRunner.h"
#include "core/config/MemoryBudget.h"
#include "pages/painting-restoration/components/PaintingGpuSurface.h"

namespace xuandu {

SpotHealingTool::SpotHealingTool(ICanvasToolHost& host) : host_(host) {}

void SpotHealingTool::setActive(bool active) {
  if (active_ == active) {
    return;
  }
  if (!active && engine_.isStrokeActive()) {
    engine_.cancelStroke();
  }
  active_ = active;
  host_.updateCursorShape();
  host_.syncRenderView(false);
}

void SpotHealingTool::setOptions(const SpotHealingUiOptions& options) {
  engine_.setOptions(options);
  host_.syncRenderView(false);
}

void SpotHealingTool::cancel() {
  if (engine_.isStrokeActive()) {
    engine_.cancelStroke();
    host_.syncCursorOverlayOnly();
  }
}

void SpotHealingTool::fillOverlayState(
    CanvasOverlayState& state,
    const ArtboardRect& /*artboard*/,
    const QPointF& /*origin*/) const {
  state.spotHealingActive = active_;
  state.spotHealingDrawing = engine_.isStrokeActive();
  state.spotBrushSizePx = engine_.options().sizePx;
  state.spotStrokePoints = engine_.strokePoints();
}

std::optional<Qt::CursorShape> SpotHealingTool::cursorShape(const ArtboardRect& /*artboard*/) const {
  if (active_) {
    return Qt::BlankCursor;
  }
  return std::nullopt;
}

bool SpotHealingTool::onMousePress(QMouseEvent* event, const ArtboardRect& artboard) {
  if (!active_ || event->button() != Qt::LeftButton) {
    return false;
  }
  host_.canvasWidget()->setFocus(Qt::MouseFocusReason);
  const QPointF imgPt = host_.viewportToImage(event->position(), artboard);
  const auto surf = host_.surface();
  const bool useTiledStroke =
      (surf && surf->isTiled()) ||
      (static_cast<std::int64_t>(host_.displayWidth()) * host_.displayHeight() >
       memoryBudget().maxInMemoryCanvasPixels);
  if (useTiledStroke) {
    engine_.beginStrokeTiled(
        host_.displayWidth(),
        host_.displayHeight(),
        host_.makeTargetRegionReader(),
        host_.makeEffectiveSourceRegionReader(),
        imgPt,
        host_.selectionMask());
    host_.syncCursorOverlayOnly();
  } else {
    const QImage targetBase = host_.buildCurrentTargetBaseImage();
    const QImage& sourceImg =
        !host_.cloneSourceImage().isNull() ? host_.cloneSourceImage() : targetBase;
    if (!targetBase.isNull() && !sourceImg.isNull()) {
      const auto sel = host_.selectionMask();
      const QImage selMaskImg =
          (sel && !sel->isEmpty())
              ? sel->toCanvasAlignedImage(host_.displayWidth(), host_.displayHeight())
              : QImage{};
      engine_.beginStroke(targetBase, sourceImg, imgPt, selMaskImg);
      host_.syncCursorOverlayOnly();
    }
  }
  event->accept();
  return true;
}

bool SpotHealingTool::onMouseMove(QMouseEvent* event, const ArtboardRect& artboard) {
  if (!active_) {
    return false;
  }
  if (engine_.isStrokeActive()) {
    engine_.continueStroke(host_.viewportToImage(event->position(), artboard));
  }
  host_.syncCursorOverlayOnly();
  event->accept();
  return true;
}

bool SpotHealingTool::onMouseRelease(QMouseEvent* event, const ArtboardRect& /*artboard*/) {
  if (!active_ || !engine_.isStrokeActive() || event->button() != Qt::LeftButton) {
    return false;
  }
  const auto surf = host_.surface();
  const bool isTiled = (surf && surf->isTiled());
  CloneStrokePatch patch;
  TaskProgressConfig cfg;
  cfg.title = QStringLiteral("污点修复画笔");
  cfg.item = QStringLiteral("正在修复所涂抹的污点区域");
  cfg.initialStage = QStringLiteral("正在准备修复区域...");
  cfg.initialFraction = 0.05;
  cfg.showDelayMs = memoryBudget().progressDialogDelayMs;
  runTaskWithProgress(host_.canvasWidget(), cfg, [&](const TaskProgressCallback& report) {
    patch = engine_.endStrokeAndHeal(report);
  });

  if (patch.isValid()) {
    if (host_.gpuSurface() && !isTiled) {
      host_.gpuSurface()->uploadDirtyRect(patch.dirtyRect, patch.patchedRegion);
      host_.setCommittingStrokePatch(true);
      host_.emitCloneStrokePatchCommitted(patch);
      host_.setCommittingStrokePatch(false);
    } else {
      if (isTiled) {
        if (host_.gpuSurface()) {
          host_.gpuSurface()->setLiveStrokeOverlay(patch.dirtyRect, patch.patchedRegion);
        } else {
          host_.setCpuPendingCommitOverlay(patch.dirtyRect, patch.patchedRegion);
        }
      }
      host_.emitCloneStrokePatchCommitted(patch);
      host_.setCpuPendingCommitOverlay({}, {});
      if (host_.gpuSurface()) {
        host_.gpuSurface()->clearLiveStrokeOverlay();
      }
    }
  }
  host_.syncRenderView(false);
  event->accept();
  return true;
}

bool SpotHealingTool::onKeyPress(QKeyEvent* event) {
  if (event->key() == Qt::Key_Escape && engine_.isStrokeActive()) {
    cancel();
    event->accept();
    return true;
  }
  return false;
}

}  // namespace xuandu
