#pragma once

#include "pages/painting-restoration/tools/ICanvasTool.h"

namespace xuandu {

class ColorRangeTool final : public ICanvasTool {
 public:
  explicit ColorRangeTool(ICanvasToolHost& host);

  void setSampling(bool active, ColorRangeEyedropperMode mode);
  void setPreviewImage(QImage previewImage);
  bool hasPreviewImage() const { return !previewImage_.isNull(); }
  ColorRangeEyedropperMode effectiveMode() const;

  bool isActive() const override { return samplingActive_; }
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

 private:
  ICanvasToolHost& host_;
  bool samplingActive_ = false;
  bool dragging_ = false;
  ColorRangeEyedropperMode mode_ = ColorRangeEyedropperMode::Sample;
  QImage previewImage_;
};

}  // namespace xuandu
