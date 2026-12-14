#pragma once

#include "pages/painting-restoration/tools/ICanvasTool.h"

namespace xuandu {

class MoveTool final : public ICanvasTool {
 public:
  explicit MoveTool(ICanvasToolHost& host);

  void setActive(bool active);
  void setOptions(const MoveToolUiOptions& options);
  void setContentBounds(const QRect& bounds);

  bool isLiveWholeLayerDrag() const;
  QPointF dragOffsetImg() const { return dragOffsetImg_; }
  const QRect& cutBaseRectImg() const { return cutBaseRectImg_; }
  const QImage& cutBasePatch() const { return cutBasePatch_; }

  bool isActive() const override { return active_; }
  bool isInteracting() const override { return dragging_; }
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
  MoveToolUiOptions options_;
  QRect contentBoundsImg_;
  bool dragging_ = false;
  bool duplicateDrag_ = false;
  bool liveShiftBase_ = false;
  bool usedGpuCutPatch_ = false;
  QPointF pressImg_;
  QPointF dragOffsetImg_;
  QRect floatingRectImg_;
  QImage floatingImage_;
  double floatingOpacity_ = 1.0;
  QRect aboveRectImg_;
  QImage aboveImage_;
  QRect cutBaseRectImg_;
  QImage cutBasePatch_;
};

}  // namespace xuandu
