#include "pages/painting-restoration/tools/EyedropperTool.h"

#include <QMouseEvent>

#include <algorithm>
#include <cmath>

namespace xuandu {

EyedropperTool::EyedropperTool(ICanvasToolHost& host) : host_(host) {}

void EyedropperTool::setActive(bool active) {
  if (active_ == active) {
    return;
  }
  active_ = active;
  dragging_ = false;
  draggingPinIndex_ = -1;
  if (!active_) {
    hoverValid_ = false;
  }
  host_.updateCursorShape();
  host_.syncCursorOverlayOnly();
}

void EyedropperTool::setPinMode(bool pinMode) {
  if (pinMode_ == pinMode) {
    return;
  }
  pinMode_ = pinMode;
  host_.updateCursorShape();
  host_.syncCursorOverlayOnly();
}

void EyedropperTool::setSamplerPins(std::vector<CanvasOverlayState::ColorSamplerPinVisual> pins) {
  pins_ = std::move(pins);
  host_.syncCursorOverlayOnly();
}

void EyedropperTool::setHoverColors(
    bool valid,
    const QColor& beforeColor,
    const QColor& afterColor) {
  hoverValid_ = valid;
  hoverBefore_ = beforeColor;
  hoverAfter_ = afterColor;
  host_.syncCursorOverlayOnly();
}

void EyedropperTool::cancel() {
  dragging_ = false;
  draggingPinIndex_ = -1;
  host_.syncCursorOverlayOnly();
}

void EyedropperTool::fillOverlayState(
    CanvasOverlayState& state,
    const ArtboardRect& /*artboard*/,
    const QPointF& /*origin*/) const {
  state.eyedropperActive = active_;
  state.eyedropperPinMode = pinMode_;
  state.eyedropperHoverValid = hoverValid_;
  state.eyedropperBeforeColor = hoverBefore_;
  state.eyedropperAfterColor = hoverAfter_;
  state.colorSamplerPins = pins_;
}

std::optional<Qt::CursorShape> EyedropperTool::cursorShape(const ArtboardRect& /*artboard*/) const {
  if (!active_) {
    return std::nullopt;
  }
  return Qt::CrossCursor;
}

int EyedropperTool::hitTestPin(const QPointF& vpPos, const ArtboardRect& artboard) const {
  const int imgW = host_.displayWidth();
  const int imgH = host_.displayHeight();
  if (imgW <= 0 || imgH <= 0 || artboard.width <= 0.0 || artboard.height <= 0.0) {
    return -1;
  }
  constexpr double kHitRadiusPx = 12.0;
  int bestIdx = -1;
  double bestDist = kHitRadiusPx;
  for (const auto& pin : pins_) {
    const double px = artboard.x + (pin.imagePos.x() / static_cast<double>(imgW)) * artboard.width;
    const double py = artboard.y + (pin.imagePos.y() / static_cast<double>(imgH)) * artboard.height;
    const double d = std::hypot(vpPos.x() - px, vpPos.y() - py);
    if (d <= bestDist) {
      bestDist = d;
      bestIdx = pin.index;
    }
  }
  return bestIdx;
}

bool EyedropperTool::onMousePress(QMouseEvent* event, const ArtboardRect& artboard) {
  if (!active_ || !host_.hasContent() || event->button() != Qt::LeftButton ||
      host_.spaceOrPanning()) {
    return false;
  }

  const QPointF vpPos = event->position();
  const int hitPin = hitTestPin(vpPos, artboard);
  if (hitPin > 0) {
    if (event->modifiers().testFlag(Qt::AltModifier)) {
      host_.emitColorSamplerPinRemoved(hitPin);
      return true;
    }
    draggingPinIndex_ = hitPin;
    const QPointF imgPt = host_.viewportToImage(vpPos, artboard);
    host_.emitColorSamplerPinMoved(draggingPinIndex_, imgPt);
    return true;
  }

  const QPointF imgPt = host_.viewportToImage(vpPos, artboard);
  const bool dropPin = pinMode_ || event->modifiers().testFlag(Qt::ShiftModifier);
  dragging_ = !dropPin;
  host_.emitEyedropperClicked(imgPt, dropPin);
  return true;
}

bool EyedropperTool::onMouseMove(QMouseEvent* event, const ArtboardRect& artboard) {
  if (!active_ || !host_.hasContent() || host_.spaceOrPanning()) {
    return false;
  }

  const QPointF imgPt = host_.viewportToImage(event->position(), artboard);
  if (draggingPinIndex_ > 0) {
    host_.emitColorSamplerPinMoved(draggingPinIndex_, imgPt);
    return true;
  }

  host_.emitEyedropperHovered(imgPt);
  if (dragging_) {
    host_.emitEyedropperClicked(imgPt, false);
    return true;
  }
  return false;
}

bool EyedropperTool::onMouseRelease(QMouseEvent* event, const ArtboardRect& /*artboard*/) {
  if (!active_ || event->button() != Qt::LeftButton) {
    return false;
  }
  if (draggingPinIndex_ > 0 || dragging_) {
    draggingPinIndex_ = -1;
    dragging_ = false;
    host_.syncCursorOverlayOnly();
    return true;
  }
  return false;
}

}  // namespace xuandu
