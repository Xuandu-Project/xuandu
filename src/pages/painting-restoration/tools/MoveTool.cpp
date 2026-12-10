#include "pages/painting-restoration/tools/MoveTool.h"

#include <QKeyEvent>
#include <QMouseEvent>
#include <QWidget>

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
  return dragging_ && !duplicateDrag_ && floatingImage_.isNull() &&
         host_.committedFloatingImage().isNull();
}

void MoveTool::cancel() {
  const bool hadActivity = dragging_ || !floatingImage_.isNull() || usedGpuCutPatch_;
  const bool needRestoreGpu = usedGpuCutPatch_;
  dragging_ = false;
  duplicateDrag_ = false;
  usedGpuCutPatch_ = false;
  dragOffsetImg_ = {};
  host_.setSelectionDragOffsetImg({});
  floatingRectImg_ = QRect();
  floatingImage_ = {};
  cutBaseRectImg_ = QRect();
  cutBasePatch_ = {};
  if (host_.gpuSurface()) {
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
  if (!floatingImage_.isNull() && !floatingRectImg_.isEmpty()) {
    state.moveFloatingRectImg = floatingRectImg_;
    state.moveFloatingImage = floatingImage_;
  } else if (!host_.committedFloatingImage().isNull() && !host_.committedFloatingRectImg().isEmpty()) {
    state.moveFloatingRectImg = host_.committedFloatingRectImg();
    state.moveFloatingImage = host_.committedFloatingImage();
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
  pressImg_ = host_.viewportToImage(event->position(), artboard);
  dragOffsetImg_ = {};
  duplicateDrag_ = host_.altHeld();
  usedGpuCutPatch_ = false;
  floatingRectImg_ = QRect();
  floatingImage_ = {};
  cutBaseRectImg_ = QRect();
  cutBasePatch_ = {};
  dragging_ = true;

  const auto surf = host_.surface();
  const auto sel = host_.selectionMask();
  const bool hasImg = (surf != nullptr && surf->isValid());
  const bool hasSel = (sel != nullptr && !sel->isEmpty());
  const QPoint layerOff = host_.layerOffset();

  if (hasSel && !host_.committedFloatingImage().isNull() &&
      !host_.committedFloatingRectImg().isEmpty()) {
    floatingRectImg_ = host_.committedFloatingRectImg();
    floatingImage_ = host_.committedFloatingImage();
  } else if (hasSel && hasImg) {
    const QRect layerRect(layerOff.x(), layerOff.y(), surf->displayWidth(), surf->displayHeight());
    const QRect selRect = sel->bounds().intersected(layerRect);
    if (!selRect.isEmpty() && static_cast<std::int64_t>(selRect.width()) * selRect.height() <=
                                  memoryBudget().maxInMemoryCanvasPixels) {
      const auto liftPixels = [&](const TaskProgressCallback& report,
                                  QImage& outFloating,
                                  QImage& outCutPatch) {
        if (report) {
          report(QStringLiteral("正在读取选区图像区域..."), 0.25);
        }
        const QImage srcRegion = surf->readRegion(selRect.translated(-layerOff));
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
      if (surf->isTiled() ||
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

      floatingRectImg_ = selRect;
      floatingImage_ = std::move(floating);
      if (!duplicateDrag_) {
        if (host_.gpuSurface() && !surf->isTiled()) {
          host_.gpuSurface()->uploadDirtyRect(selRect.translated(-layerOff), cutPatch);
          usedGpuCutPatch_ = true;
        } else {
          cutBaseRectImg_ = selRect;
          cutBasePatch_ = std::move(cutPatch);
        }
      }
    }
  } else if (!hasSel && hasImg && duplicateDrag_) {
    floatingRectImg_ = QRect(layerOff.x(), layerOff.y(), surf->displayWidth(), surf->displayHeight());
    floatingImage_ = surf->isTiled() ? surf->overviewImage() : surf->fullImage();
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
    } else if (!duplicateDrag_ && host_.gpuSurface()) {
      host_.gpuSurface()->setActiveLayerOffset(QPointF(host_.layerOffset()) + dragOffsetImg_);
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

  dragging_ = false;
  duplicateDrag_ = false;
  usedGpuCutPatch_ = false;
  dragOffsetImg_ = {};
  host_.setSelectionDragOffsetImg({});
  floatingRectImg_ = QRect();
  floatingImage_ = {};
  cutBaseRectImg_ = QRect();
  cutBasePatch_ = {};

  if (host_.gpuSurface()) {
    host_.gpuSurface()->setActiveLayerOffset(QPointF(host_.layerOffset()));
  }
  host_.updateCursorShape();

  if (dx != 0 || dy != 0) {
    host_.emitMoveContentCommitted(dx, dy, duplicate);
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
