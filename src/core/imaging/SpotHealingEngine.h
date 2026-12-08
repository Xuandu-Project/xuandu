#pragma once

#include <QImage>
#include <QPointF>
#include <QRect>

#include <vector>

#include "core/imaging/CloneStampEngine.h"
#include "pages/painting-restoration/PaintingTypes.h"

namespace xuandu {

// Pure C++20 Photoshop-grade Spot Healing Brush engine (zero Qt Widgets dependency).
// Implements all three classic Photoshop Spot Healing modes with Poisson gradient-domain blending:
// - ContentAware:   Multi-scale Gaussian Pyramid PatchMatch + weighted patch voting + Poisson blend
// - ProximityMatch: Best-matching surrounding boundary patch offset + Poisson blend
// - CreateTexture:  Harmonic base + local high-frequency grain synthesis + Poisson blend
class SpotHealingEngine {
 public:
  SpotHealingEngine() = default;

  void setOptions(const SpotHealingUiOptions& options);
  const SpotHealingUiOptions& options() const { return options_; }

  // Starts an interactive stroke (O(1), records trail points only; heavy healing runs on release).
  void beginStroke(
      const QImage& targetBase,
      const QImage& sourceImage,
      const QPointF& startPoint,
      const QImage& selectionMask = {});

  // Starts an out-of-core stroke using on-demand ROI region readers (zero full-canvas allocation!).
  void beginStrokeTiled(
      int canvasWidth,
      int canvasHeight,
      PixelRegionReader targetReader,
      PixelRegionReader sourceReader,
      const QPointF& startPoint,
      std::shared_ptr<const SelectionMask> selectionMask = {});

  // Appends stroke points while dragging (for live dark translucent stroke mask preview).
  void continueStroke(const QPointF& nextPoint);

  // Cancels an active stroke without modifying pixels.
  void cancelStroke();

  // Executes healing inside the local ROI and returns a compact CloneStrokePatch for incremental commit.
  using ProgressCallback = std::function<void(const QString& stage, double fraction)>;
  CloneStrokePatch endStrokeAndHeal(const ProgressCallback& onProgress = {});

  bool isStrokeActive() const { return strokeActive_; }
  const std::vector<QPointF>& strokePoints() const { return strokePoints_; }

 private:
  SpotHealingUiOptions options_;
  bool strokeActive_ = false;
  int canvasWidth_ = 0;
  int canvasHeight_ = 0;
  QImage targetBase_;
  QImage sourceImage_;
  QImage selectionMask_;
  PixelRegionReader targetReader_;
  PixelRegionReader sourceReader_;
  std::shared_ptr<const SelectionMask> selectionMaskObj_;
  std::vector<QPointF> strokePoints_;
};

}  // namespace xuandu
