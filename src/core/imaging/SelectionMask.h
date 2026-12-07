#pragma once

#include <QImage>
#include <QPoint>
#include <QPointF>
#include <QRect>

#include <array>
#include <cstdint>
#include <memory>
#include <vector>

#include "pages/painting-restoration/PaintingTypes.h"

namespace xuandu {

inline constexpr int kMinLassoFeatherPx = 0;
inline constexpr int kMaxLassoFeatherPx = 100;

int clampLassoFeatherPx(int featherPx);

// Immutable 8-bit Photoshop-grade selection alpha mask (0..255 per pixel).
// Carries an independent canvas-space origin `(originX, originY)` so moving a selection
// past the canvas edges NEVER crops or destroys its off-canvas shape!
class SelectionMask {
 public:
  SelectionMask() = default;

  static std::shared_ptr<const SelectionMask> createEmpty(int width, int height);
  static std::shared_ptr<const SelectionMask> createAll(int width, int height);
  static std::shared_ptr<const SelectionMask> fromGrayscaleMask(
      QImage grayscale,
      const QPoint& origin = QPoint(0, 0),
      int canvasWidth = 0,
      int canvasHeight = 0);
  static std::shared_ptr<const SelectionMask> fromPolygon(
      int width,
      int height,
      const std::vector<QPointF>& points,
      bool antiAlias,
      int featherPx);

  // Combines a newly drawn polygon with an existing selection (may be null) using Photoshop modes.
  static std::shared_ptr<const SelectionMask> combineWithPolygon(
      const std::shared_ptr<const SelectionMask>& existing,
      int width,
      int height,
      const std::vector<QPointF>& points,
      LassoSelectionMode mode,
      bool antiAlias,
      int featherPx);

  // Returns an inverted copy of this selection mask (255 - alpha) over the canvas.
  std::shared_ptr<const SelectionMask> inverted() const;

  // Non-destructive O(1) translation: shifts origin & bounds without cropping off-canvas pixels!
  std::shared_ptr<const SelectionMask> translated(int dx, int dy) const;

  // Non-destructive Photoshop "Transform Selection -> Distort / Free Transform" projective warp.
  // Maps the 4 corners of `bounds()` (TL, TR, BR, BL) to `destQuad` in canvas coordinates via an
  // exact 2D projective homography with smooth anti-aliased bilinear resampling (never crops off-canvas).
  std::shared_ptr<const SelectionMask> transformedByQuad(
      const std::array<QPointF, 4>& destQuad) const;

  // Returns a canvas-aligned (canvasWidth x canvasHeight) Format_Grayscale8 mask for pixel tools.
  // O(1) zero-copy when origin == (0, 0) and mask dimensions match the canvas.
  QImage toCanvasAlignedImage(int targetWidth = 0, int targetHeight = 0) const;

  bool isEmpty() const { return bounds_.isEmpty() || mask_.isNull(); }
  int width() const { return canvasWidth_ > 0 ? canvasWidth_ : mask_.width(); }
  int height() const { return canvasHeight_ > 0 ? canvasHeight_ : mask_.height(); }
  QPoint origin() const { return origin_; }
  const QImage& alphaImage() const { return mask_; }  // Stored raw Format_Grayscale8 at origin_
  QRect bounds() const { return bounds_; }            // Canvas-space tight non-zero bounds (may be off-canvas)
  bool hasVisibleContour() const { return hasVisibleContour_; }

  // Returns selection coverage [0..255] at canvas coordinate (x, y).
  std::uint8_t alphaAt(int x, int y) const;

  // Hit-test for Photoshop "drag inside selection to move marquee" (>= 128 or > 0 if soft-only).
  bool containsPoint(const QPointF& imagePoint) const;

 private:
  static std::shared_ptr<const SelectionMask> finalizeFromGrayscale(
      QImage grayscale,
      const QPoint& origin,
      int canvasWidth,
      int canvasHeight);

  QImage mask_;  // QImage::Format_Grayscale8 anchored at origin_
  QPoint origin_;
  int canvasWidth_ = 0;
  int canvasHeight_ = 0;
  QRect bounds_;  // Canvas coordinates
  bool hasVisibleContour_ = false;
};

}  // namespace xuandu
