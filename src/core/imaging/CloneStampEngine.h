#pragma once

#include <QImage>
#include <QPointF>
#include <QRect>

#include <cstdint>
#include <optional>
#include <unordered_map>
#include <vector>

#include "pages/painting-restoration/PaintingTypes.h"

namespace xuandu {

inline constexpr int kMinCloneBrushSizePx = 1;
inline constexpr int kMaxCloneBrushSizePx = 300;
inline constexpr int kCloneTileSize = 256;

int clampCloneBrushSize(int sizePx);
int stepCloneBrushSize(int currentSizePx, bool increase);
int stepCloneBrushHardness(int currentHardness, bool increase);

// Compact patch emitted on mouse release containing ONLY the modified bounding box.
struct CloneStrokePatch {
  QRect dirtyRect;
  QImage patchedRegion;  // Format_ARGB32_Premultiplied, size == dirtyRect.size()

  bool isEmpty() const { return dirtyRect.isEmpty() || patchedRegion.isNull(); }
  bool isValid() const { return !isEmpty(); }
};

// Pure C++ Photoshop-grade Clone Stamp engine (zero Qt Widgets dependency).
// Uses lazy 256x256 tile buffers during strokes so mouse-down is O(1) (<0.05ms) even on 64 MP scans:
// - Anti-aliased soft/hard circular brush kernel (0..100% hardness)
// - Continuous spacing-based stroke interpolation
// - True Photoshop Flow (per-dab build-up) vs Opacity (per-stroke ceiling)
// - Aligned (locked offset across strokes) vs Unaligned (reset to sample point per stroke)
// - Fast dirty-rect pixel extraction for GPU glTexSubImage2D / CPU viewport cache
class CloneStampEngine {
 public:
  CloneStampEngine() = default;

  void setOptions(const CloneStampUiOptions& options);
  const CloneStampUiOptions& options() const { return options_; }

  void setSamplePoint(const QPointF& imagePoint);
  void clearSample();
  bool hasSamplePoint() const { return samplePoint_.has_value(); }
  std::optional<QPointF> samplePoint() const { return samplePoint_; }
  std::optional<QPointF> lockedOffset() const { return lockedOffset_; }

  std::optional<QPointF> previewSourcePoint(const QPointF& destPoint) const;

  // Starts an interactive stroke with O(1) setup (no full-image copy!).
  // Returns the initial dirty rect in Level-0 image coordinates.
  QRect beginStroke(
      const QImage& targetBase,
      const QImage& sourceImage,
      const QPointF& startDestPoint,
      const QImage& selectionMask = {});

  // Continues the active stroke, returning the newly dirtied rect.
  QRect continueStroke(const QPointF& nextDestPoint);

  // Extracts the current live pixels inside `region` (compositing touched tiles over baseImage_).
  // Used for ultra-fast dirty-rect uploads (glTexSubImage2D or partial CPU cache updates).
  QImage extractRegion(const QRect& region) const;

  // Finishes the active stroke and returns a compact patch of ONLY modified pixels.
  CloneStrokePatch endStrokePatch();

  // Convenience helper returning a full updated QImage (mostly for unit tests / simple callers).
  QImage endStroke();

  bool isStrokeActive() const { return strokeActive_; }
  QPointF activeStrokeOffset() const { return strokeOffset_; }
  QRect strokeDirtyBounds() const { return strokeDirtyBounds_; }
  std::size_t allocatedTileCount() const { return tiles_.size(); }

  // Reads a single live pixel during an active stroke (used by tests/diagnostics).
  QColor sampleWorkingPixel(int x, int y) const;

 private:
  struct StrokeTile {
    int originX = 0;
    int originY = 0;
    int width = 0;
    int height = 0;
    std::vector<std::uint32_t> pixels;    // Premultiplied ARGB32
    std::vector<std::uint8_t> coverage;   // Accumulated flow coverage [0..255]
  };

  static std::uint64_t makeTileKey(int tx, int ty) {
    return (static_cast<std::uint64_t>(static_cast<std::uint32_t>(ty)) << 32) |
           static_cast<std::uint32_t>(tx);
  }

  void ensureDabKernel();
  StrokeTile& getOrCreateTile(int tx, int ty);
  QRect stampDab(const QPointF& destCenter);

  CloneStampUiOptions options_;
  std::optional<QPointF> samplePoint_;
  std::optional<QPointF> lockedOffset_;

  // Cached dab alpha kernel
  int cachedKernelSize_ = -1;
  int cachedKernelHardness_ = -1;
  int kernelDim_ = 0;
  std::vector<float> kernelAlpha_;

  // Active stroke state (lazy tiles only — zero full-image working buffer!)
  bool strokeActive_ = false;
  QImage baseImage_;
  QImage sourceImage_;
  QImage selectionMask_;
  std::unordered_map<std::uint64_t, StrokeTile> tiles_;
  QRect strokeDirtyBounds_;
  QPointF strokeOffset_;
  QPointF lastDabPos_;
  double spacingCarry_ = 0.0;
};

}  // namespace xuandu
