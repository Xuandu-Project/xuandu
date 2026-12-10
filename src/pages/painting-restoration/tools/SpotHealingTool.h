#pragma once

#include "core/imaging/SpotHealingEngine.h"
#include "pages/painting-restoration/tools/ICanvasTool.h"

namespace xuandu {

class SpotHealingTool final : public ICanvasTool {
 public:
  explicit SpotHealingTool(ICanvasToolHost& host);

  void setActive(bool active);
  void setOptions(const SpotHealingUiOptions& options);
  const SpotHealingUiOptions& options() const { return engine_.options(); }

  bool isActive() const override { return active_; }
  bool isInteracting() const override { return engine_.isStrokeActive(); }
  void cancel() override;
  void fillOverlayState(
      CanvasOverlayState& state,
      const ArtboardRect& artboard,
      const QPointF& origin) const override;
  std::optional<Qt::CursorShape> cursorShape(const ArtboardRect& artboard) const override;
  bool onMousePress(QMouseEvent* event, const ArtboardRect& artboard) override;
  bool onMouseMove(QMouseEvent* event, const ArtboardRect& artboard) override;
  bool onMouseRelease(QMouseEvent* event, const ArtboardRect& artboard) override;
  bool onKeyPress(QKeyEvent* event) override;

 private:
  ICanvasToolHost& host_;
  bool active_ = false;
  SpotHealingEngine engine_;
};

}  // namespace xuandu
