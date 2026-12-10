#pragma once

#include "core/imaging/CloneStampEngine.h"
#include "pages/painting-restoration/tools/ICanvasTool.h"

namespace xuandu {

class CloneStampTool final : public ICanvasTool {
 public:
  explicit CloneStampTool(ICanvasToolHost& host);

  void setActive(bool active);
  void setOptions(const CloneStampUiOptions& options);
  const CloneStampUiOptions& options() const { return engine_.options(); }
  void clearSample();
  std::optional<QPointF> samplePoint() const { return engine_.samplePoint(); }
  bool isStrokeActive() const { return engine_.isStrokeActive(); }
  QRect strokeDirtyBounds() const { return engine_.strokeDirtyBounds(); }
  QImage extractRegion(const QRect& region) const { return engine_.extractRegion(region); }
  void finishActiveStrokeAndCommit();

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

 private:
  ICanvasToolHost& host_;
  bool active_ = false;
  CloneStampEngine engine_;
};

}  // namespace xuandu
