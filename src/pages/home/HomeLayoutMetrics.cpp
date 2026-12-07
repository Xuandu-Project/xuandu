#include "pages/home/HomeLayoutMetrics.h"

#include <algorithm>
#include <cmath>

namespace xuandu {

namespace {

constexpr int kEdgeMinPx = 16;
constexpr int kEdgeMaxPx = 56;
constexpr double kEdgeVminRatio = 0.04;

constexpr int kWordmarkMinPx = 56;
constexpr int kWordmarkMaxPx = 108;
constexpr double kWordmarkVminRatio = 0.09;
constexpr double kWordmarkLetterSpacingEm = 0.16;

constexpr int kActionGroupMaxWidthPx = 160;
constexpr double kActionGroupWidthRatio = 0.45;
constexpr int kButtonsPerActionGroup = 2;

int roundToInt(double value) {
  return static_cast<int>(std::lround(value));
}

}  // namespace

HomeLayoutMetrics computeHomeLayoutMetrics(int viewportWidth, int viewportHeight) {
  const int safeWidth = std::max(0, viewportWidth);
  const int safeHeight = std::max(0, viewportHeight);
  const int vmin = std::min(safeWidth, safeHeight);

  HomeLayoutMetrics metrics;
  metrics.edgePadding = std::clamp(roundToInt(vmin * kEdgeVminRatio), kEdgeMinPx, kEdgeMaxPx);
  metrics.wordmarkPixelSize =
      std::clamp(roundToInt(vmin * kWordmarkVminRatio), kWordmarkMinPx, kWordmarkMaxPx);
  metrics.wordmarkLetterSpacingPx = metrics.wordmarkPixelSize * kWordmarkLetterSpacingEm;
  metrics.wordmarkOpticalLeftPadding = roundToInt(metrics.wordmarkLetterSpacingPx);

  const int contentWidth = std::max(0, safeWidth - 2 * metrics.edgePadding);
  metrics.actionGroupWidth =
      std::min(kActionGroupMaxWidthPx, roundToInt(contentWidth * kActionGroupWidthRatio));

  metrics.actionsRowHeight = kHomeActionsTopPadding +
                             kButtonsPerActionGroup * kHomeActionButtonHeight +
                             (kButtonsPerActionGroup - 1) * kHomeActionButtonGap;
  return metrics;
}

}  // namespace xuandu
