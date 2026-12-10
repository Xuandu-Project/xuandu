#pragma once

#include <QTransform>

#include "pages/painting-restoration/tools/ICanvasTool.h"

namespace xuandu {

class SelectionTransformTool final : public ICanvasTool {
 public:
  explicit SelectionTransformTool(ICanvasToolHost& host);

  void begin(SelectionTransformMode mode);
  void setMode(SelectionTransformMode mode);
  SelectionTransformMode mode() const { return mode_; }
  std::array<QPointF, 4> quadImg() const { return quadImg_; }
  const QTransform& inverseHomography() const { return invH_; }
  double wSign() const { return wSign_; }
  std::uint64_t revision() const { return revision_; }

  void flipHorizontal();
  void flipVertical();
  void rotate90(bool clockwise);
  void reset();
  void commit();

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
  bool onMouseDoubleClick(QMouseEvent* event, const ArtboardRect& artboard) override;
  bool onContextMenu(QContextMenuEvent* event) override;
  bool onKeyPress(QKeyEvent* event) override;

 private:
  void recomputeHomography();
  int hitTest(const QPointF& vpPos, const ArtboardRect& artboard) const;
  void applyDrag(const QPointF& curImg);

  ICanvasToolHost& host_;
  bool active_ = false;
  SelectionTransformMode mode_ = SelectionTransformMode::Distort;
  std::array<QPointF, 4> srcQuadImg_ = {};
  std::array<QPointF, 4> quadImg_ = {};
  QPointF pivotImg_;
  QTransform invH_;
  double wSign_ = 1.0;
  std::uint64_t revision_ = 0;
  int hoverHandle_ = -1;
  int activeHandle_ = -1;
  bool dragging_ = false;
  QPointF pressImg_;
  std::array<QPointF, 4> dragStartQuad_ = {};
  QPointF dragStartPivot_;
  QString hudText_;
};

}  // namespace xuandu
