#pragma once

#include <QImage>
#include <QPoint>
#include <QPointF>
#include <QRect>
#include <QString>

#include <array>
#include <memory>
#include <optional>
#include <vector>

#include "core/imaging/ImagingTypes.h"
#include "core/imaging/SelectionMask.h"
#include "pages/painting-restoration/ViewportCamera.h"

class QPainter;

namespace xuandu {

struct CanvasOverlayState {
  bool cloneStampActive = false;
  bool showUnderlay = false;
  bool altHeld = false;
  bool cursorInside = false;
  bool spaceOrPanning = false;
  bool strokeActive = false;
  double brushSizePx = 40.0;
  QPointF cursorPos;  // Local to the drawing surface
  std::optional<QPointF> samplePointImg;
  std::optional<QPointF> previewSourceImg;
  QImage cloneSourceImage;
  QPoint cloneSourceOriginImg;

  // Photoshop Lasso & Marching Ants overlay state
  std::shared_ptr<const SelectionMask> selectionMask;
  QPointF selectionDragOffsetImg;
  double marchingAntsPhase = 0.0;
  bool lassoActive = false;
  bool lassoDrawing = false;
  bool lassoMoving = false;
  bool lassoHoverInsideSelection = false;
  LassoSelectionMode effectiveLassoMode = LassoSelectionMode::Replace;
  std::vector<QPointF> lassoLivePoints;

  // Photoshop Spot Healing Brush overlay state
  bool spotHealingActive = false;
  bool spotHealingDrawing = false;
  double spotBrushSizePx = 40.0;
  std::vector<QPointF> spotStrokePoints;

  // Photoshop Color Range live preview & main-canvas eyedropper overlay
  bool colorRangeSamplingActive = false;
  ColorRangeEyedropperMode effectiveEyedropperMode = ColorRangeEyedropperMode::Sample;
  QImage colorRangePreviewImage;

  // Photoshop Move Tool overlay state (floating selection/copy, transform box, delta HUD)
  bool moveActive = false;
  bool moveDragging = false;
  bool moveDuplicateDrag = false;
  bool showTransformControls = true;
  QRect moveContentBoundsImg;
  QPointF moveDragOffsetImg;
  QRect moveFloatingRectImg;
  QImage moveFloatingImage;
  double moveFloatingOpacity = 1.0;
  QRect moveAboveRectImg;
  QImage moveAboveImage;

  // Photoshop Transform Selection (Free Transform / Distort) overlay state
  bool selTransformActive = false;
  SelectionTransformMode selTransformMode = SelectionTransformMode::Distort;
  std::array<QPointF, 4> selTransformQuadImg = {};
  QPointF selTransformPivotImg;
  int selTransformHoverHandle = -1;
  int selTransformActiveHandle = -1;
  bool selTransformDragging = false;
  QString selTransformHudText;

  // Manual Color Calibration Eyedropper & Color Sampler pin overlay state
  struct ColorSamplerPinVisual {
    int index = 1;
    QPointF imagePos;
    bool selected = false;
    bool withinTolerance = false;
    bool hasTarget = false;
  };
  bool eyedropperActive = false;
  bool eyedropperPinMode = false;
  bool eyedropperHoverValid = false;
  QColor eyedropperBeforeColor;
  QColor eyedropperAfterColor;
  std::vector<ColorSamplerPinVisual> colorSamplerPins;
};

// Pure 2D QPainter overlay renderer shared by BOTH the OpenGL cursor overlay and CPU fallback.
// Zero OpenGL dependency.
class CanvasOverlayRenderer {
 public:
  static void drawCloneShowOverlay(
      QPainter& painter,
      const ArtboardRect& artboard,
      double zoomScale,
      int imageWidth,
      int imageHeight,
      const CanvasOverlayState& overlay);
  static void drawCloneCursorAndCrosshair(
      QPainter& painter,
      const ArtboardRect& artboard,
      double zoomScale,
      int imageWidth,
      int imageHeight,
      const CanvasOverlayState& overlay);
  static void drawSelectionAndLassoOverlay(
      QPainter& painter,
      const ArtboardRect& artboard,
      int imageWidth,
      int imageHeight,
      const CanvasOverlayState& overlay);
  static void drawSpotHealingOverlay(
      QPainter& painter,
      const ArtboardRect& artboard,
      double zoomScale,
      int imageWidth,
      int imageHeight,
      const CanvasOverlayState& overlay);
  static void drawColorRangeOverlay(
      QPainter& painter,
      const ArtboardRect& artboard,
      const CanvasOverlayState& overlay);
  static void drawMoveOverlay(
      QPainter& painter,
      const ArtboardRect& artboard,
      double zoomScale,
      int imageWidth,
      int imageHeight,
      const CanvasOverlayState& overlay);
  static void drawSelectionTransformOverlay(
      QPainter& painter,
      const ArtboardRect& artboard,
      int imageWidth,
      int imageHeight,
      const CanvasOverlayState& overlay);
  static void drawColorCalibrationOverlay(
      QPainter& painter,
      const ArtboardRect& artboard,
      int imageWidth,
      int imageHeight,
      const CanvasOverlayState& overlay);
};

}  // namespace xuandu
