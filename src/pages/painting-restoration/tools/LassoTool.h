#pragma once

#include "pages/painting-restoration/tools/ICanvasTool.h"

namespace xuandu {

class LassoTool final : public ICanvasTool {
 public:
  explicit LassoTool(ICanvasToolHost& host);

  void setActive(bool active);
  void setOptions(const LassoUiOptions& options);
  LassoSelectionMode effectiveMode() const;

  bool isActive() const override { return active_; }
  bool isInteracting() const override { return drawing_ || moving_ || pendingMove_; }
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
  LassoUiOptions options_;
  bool drawing_ = false;
  bool dragMoved_ = false;
  bool pendingMove_ = false;
  bool moving_ = false;
  LassoSelectionMode pressMode_ = LassoSelectionMode::Replace;
  QPointF pressVp_;
  QPointF pressImg_;
  std::vector<QPointF> livePoints_;
};

}  // namespace xuandu
