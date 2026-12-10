#include "pages/painting-restoration/tools/ColorRangeTool.h"

#include <QMouseEvent>

namespace xuandu {

ColorRangeTool::ColorRangeTool(ICanvasToolHost& host) : host_(host) {}

void ColorRangeTool::setSampling(bool active, ColorRangeEyedropperMode mode) {
  samplingActive_ = active;
  mode_ = mode;
  if (!active) {
    dragging_ = false;
    previewImage_ = {};
  }
  host_.updateCursorShape();
  host_.syncCursorOverlayOnly();
}

void ColorRangeTool::setPreviewImage(QImage previewImage) {
  previewImage_ = std::move(previewImage);
  host_.syncCursorOverlayOnly();
}

ColorRangeEyedropperMode ColorRangeTool::effectiveMode() const {
  if (host_.shiftHeld()) {
    return ColorRangeEyedropperMode::Add;
  }
  if (host_.altHeld()) {
    return ColorRangeEyedropperMode::Subtract;
  }
  return mode_;
}

void ColorRangeTool::cancel() {
  dragging_ = false;
}

void ColorRangeTool::fillOverlayState(
    CanvasOverlayState& state,
    const ArtboardRect& /*artboard*/,
    const QPointF& /*origin*/) const {
  state.colorRangeSamplingActive = samplingActive_;
  state.effectiveEyedropperMode = effectiveMode();
  state.colorRangePreviewImage = previewImage_;
}

std::optional<Qt::CursorShape> ColorRangeTool::cursorShape(const ArtboardRect& /*artboard*/) const {
  if (samplingActive_) {
    return Qt::CrossCursor;
  }
  return std::nullopt;
}

bool ColorRangeTool::onMousePress(QMouseEvent* event, const ArtboardRect& artboard) {
  if (!samplingActive_ || event->button() != Qt::LeftButton) {
    return false;
  }
  const QPointF imgPt = host_.viewportToImage(event->position(), artboard);
  if (imgPt.x() >= 0.0 && imgPt.x() < host_.displayWidth() && imgPt.y() >= 0.0 &&
      imgPt.y() < host_.displayHeight()) {
    dragging_ = true;
    host_.emitColorRangeSampled(imgPt, effectiveMode());
  }
  host_.syncCursorOverlayOnly();
  event->accept();
  return true;
}

bool ColorRangeTool::onMouseMove(QMouseEvent* event, const ArtboardRect& artboard) {
  if (!samplingActive_) {
    return false;
  }
  if (dragging_ && (event->buttons() & Qt::LeftButton)) {
    const QPointF imgPt = host_.viewportToImage(event->position(), artboard);
    if (imgPt.x() >= 0.0 && imgPt.x() < host_.displayWidth() && imgPt.y() >= 0.0 &&
        imgPt.y() < host_.displayHeight()) {
      host_.emitColorRangeSampled(imgPt, effectiveMode());
    }
  }
  host_.syncCursorOverlayOnly();
  event->accept();
  return true;
}

bool ColorRangeTool::onMouseRelease(QMouseEvent* event, const ArtboardRect& /*artboard*/) {
  if (!dragging_ || event->button() != Qt::LeftButton) {
    return false;
  }
  dragging_ = false;
  event->accept();
  return true;
}

}  // namespace xuandu
