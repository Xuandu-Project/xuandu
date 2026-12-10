#include "pages/painting-restoration/tools/LassoTool.h"

#include <QKeyEvent>
#include <QMouseEvent>
#include <QWidget>

#include <algorithm>
#include <cmath>

namespace xuandu {

namespace {
constexpr double kLassoDragThresholdPx = 3.0;
}

LassoTool::LassoTool(ICanvasToolHost& host) : host_(host) {}

void LassoTool::setActive(bool active) {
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

void LassoTool::setOptions(const LassoUiOptions& options) {
  options_ = options;
  options_.featherPx = clampLassoFeatherPx(options_.featherPx);
  host_.syncCursorOverlayOnly();
}

LassoSelectionMode LassoTool::effectiveMode() const {
  if (host_.shiftHeld() && host_.altHeld()) {
    return LassoSelectionMode::Intersect;
  }
  if (host_.shiftHeld()) {
    return LassoSelectionMode::Add;
  }
  if (host_.altHeld()) {
    return LassoSelectionMode::Subtract;
  }
  return options_.mode;
}

void LassoTool::cancel() {
  const bool hadActivity = drawing_ || moving_ || pendingMove_;
  drawing_ = false;
  dragMoved_ = false;
  pendingMove_ = false;
  moving_ = false;
  host_.setSelectionDragOffsetImg({});
  livePoints_.clear();
  if (hadActivity) {
    host_.syncCursorOverlayOnly();
  }
}

void LassoTool::fillOverlayState(
    CanvasOverlayState& state,
    const ArtboardRect& artboard,
    const QPointF& /*origin*/) const {
  state.lassoActive = active_;
  state.lassoDrawing = drawing_;
  state.lassoMoving = moving_;
  state.effectiveLassoMode = drawing_ ? pressMode_ : effectiveMode();
  const auto sel = host_.selectionMask();
  if (active_ && host_.cursorInside() && sel && !sel->isEmpty()) {
    state.lassoHoverInsideSelection =
        sel->containsPoint(host_.viewportToImage(host_.cursorPos(), artboard));
  }
  state.lassoLivePoints = livePoints_;
}

std::optional<Qt::CursorShape> LassoTool::cursorShape(const ArtboardRect& /*artboard*/) const {
  if (active_) {
    return Qt::BlankCursor;
  }
  return std::nullopt;
}

bool LassoTool::onMousePress(QMouseEvent* event, const ArtboardRect& artboard) {
  if (!active_ || event->button() != Qt::LeftButton) {
    return false;
  }
  host_.canvasWidget()->setFocus(Qt::MouseFocusReason);
  const QPointF imgPt = host_.viewportToImage(event->position(), artboard);
  pressVp_ = event->position();
  pressImg_ = imgPt;
  pressMode_ = effectiveMode();
  host_.setSelectionDragOffsetImg({});

  const auto sel = host_.selectionMask();
  if (pressMode_ == LassoSelectionMode::Replace && sel && !sel->isEmpty() &&
      sel->containsPoint(imgPt)) {
    pendingMove_ = true;
    moving_ = false;
    drawing_ = false;
  } else {
    pendingMove_ = false;
    moving_ = false;
    drawing_ = true;
    dragMoved_ = false;
    livePoints_.clear();
    livePoints_.push_back(imgPt);
  }
  host_.syncCursorOverlayOnly();
  event->accept();
  return true;
}

bool LassoTool::onMouseMove(QMouseEvent* event, const ArtboardRect& artboard) {
  if (!active_) {
    return false;
  }
  const QPointF imgPt = host_.viewportToImage(event->position(), artboard);

  if (pendingMove_ || moving_) {
    if (!moving_ && std::hypot(
                        event->position().x() - pressVp_.x(),
                        event->position().y() - pressVp_.y()) >= kLassoDragThresholdPx) {
      moving_ = true;
    }
    if (moving_) {
      host_.setSelectionDragOffsetImg(imgPt - pressImg_);
    }
    host_.syncCursorOverlayOnly();
    event->accept();
    return true;
  }

  if (drawing_) {
    if (!dragMoved_ && std::hypot(
                           event->position().x() - pressVp_.x(),
                           event->position().y() - pressVp_.y()) >= kLassoDragThresholdPx) {
      dragMoved_ = true;
    }
    const double minImgDist = 0.5 / std::max(0.25, host_.zoomScale());
    if (livePoints_.empty() ||
        std::hypot(imgPt.x() - livePoints_.back().x(), imgPt.y() - livePoints_.back().y()) >=
            minImgDist) {
      livePoints_.push_back(imgPt);
    }
    host_.syncCursorOverlayOnly();
    event->accept();
    return true;
  }

  host_.syncCursorOverlayOnly();
  event->accept();
  return true;
}

bool LassoTool::onMouseRelease(QMouseEvent* event, const ArtboardRect& /*artboard*/) {
  if (!active_ || event->button() != Qt::LeftButton) {
    return false;
  }
  if (moving_) {
    const QPointF dragOff = host_.selectionDragOffsetImg();
    const int dx = static_cast<int>(std::lround(dragOff.x()));
    const int dy = static_cast<int>(std::lround(dragOff.y()));
    moving_ = false;
    pendingMove_ = false;
    host_.setSelectionDragOffsetImg({});
    if (dx != 0 || dy != 0) {
      host_.emitSelectionTranslateRequested(dx, dy);
    }
    host_.syncCursorOverlayOnly();
    event->accept();
    return true;
  }
  if (pendingMove_) {
    pendingMove_ = false;
    host_.emitSelectionDeselectRequested();
    host_.syncCursorOverlayOnly();
    event->accept();
    return true;
  }
  if (drawing_) {
    std::vector<QPointF> finishedPoints = std::move(livePoints_);
    const bool moved = dragMoved_;
    const LassoSelectionMode mode = pressMode_;
    drawing_ = false;
    dragMoved_ = false;
    livePoints_.clear();

    const auto sel = host_.selectionMask();
    if (!moved || finishedPoints.size() < 3) {
      if (mode == LassoSelectionMode::Replace && sel && !sel->isEmpty()) {
        host_.emitSelectionDeselectRequested();
      }
    } else {
      host_.emitLassoPolygonCompleted(finishedPoints, mode);
    }
    host_.syncCursorOverlayOnly();
    event->accept();
    return true;
  }
  return false;
}

bool LassoTool::onKeyPress(QKeyEvent* event) {
  if (event->key() == Qt::Key_Escape && isInteracting()) {
    cancel();
    event->accept();
    return true;
  }
  return false;
}

}  // namespace xuandu
