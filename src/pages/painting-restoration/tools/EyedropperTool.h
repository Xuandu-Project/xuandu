#pragma once

#include <QColor>
#include <QPointF>

#include <vector>

#include "pages/painting-restoration/tools/ICanvasTool.h"

namespace xuandu {

class EyedropperTool final : public ICanvasTool {
 public:
  explicit EyedropperTool(ICanvasToolHost& host);

  void setActive(bool active);
  void setPinMode(bool pinMode);
  bool isPinMode() const { return pinMode_; }
  void setSamplerPins(std::vector<CanvasOverlayState::ColorSamplerPinVisual> pins);
  void setHoverColors(bool valid, const QColor& beforeColor, const QColor& afterColor);

  bool isActive() const override { return active_; }
  bool isInteracting() const override { return dragging_ || draggingPinIndex_ > 0; }
  void cancel() override;
  void fillOverlayState(
      CanvasOverlayState& state,
      const ArtboardRect& artboard,
      const QPointF& origin) const override;
  std::optional<Qt::CursorShape> cursorShape(const ArtboardRect& artboard) const override;
  bool onMousePress(QMouseEvent* event, const ArtboardRect& artboard) override;
  bool onMouseMove(QMouseEvent* event, const ArtboardRect& artboard) override;
  bool onMouseRelease(QMouseEvent* event, const ArtboardRect& artboard) override;

 private:
  int hitTestPin(const QPointF& vpPos, const ArtboardRect& artboard) const;

  ICanvasToolHost& host_;
  bool active_ = false;
  bool pinMode_ = false;
  bool dragging_ = false;
  int draggingPinIndex_ = -1;
  bool hoverValid_ = false;
  QColor hoverBefore_;
  QColor hoverAfter_;
  std::vector<CanvasOverlayState::ColorSamplerPinVisual> pins_;
};

}  // namespace xuandu
