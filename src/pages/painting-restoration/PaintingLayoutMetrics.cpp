#include "pages/painting-restoration/PaintingLayoutMetrics.h"

#include <algorithm>
#include <cmath>

namespace xuandu {

namespace {

int roundToInt(double value) {
  return static_cast<int>(std::lround(value));
}

int clampResponsive(int dimension, double ratio, int minPx, int maxPx) {
  return std::clamp(roundToInt(dimension * ratio), minPx, maxPx);
}

}  // namespace

TrackPanelBounds computeTrackPanelBounds(int viewportHeight) {
  const int safeViewport = std::max(0, viewportHeight);
  const int maxByTop = safeViewport - kMinWorkspaceTopHeight;
  const int maxByRatio = static_cast<int>(std::floor(safeViewport * kMaxTrackPanelRatio));
  const int maxHeight = std::max(kMinTrackPanelHeight, std::min(maxByTop, maxByRatio));
  return {kMinTrackPanelHeight, maxHeight};
}

int clampTrackPanelHeight(int requestedHeight, int viewportHeight) {
  const auto bounds = computeTrackPanelBounds(viewportHeight);
  return std::clamp(requestedHeight, bounds.minHeight, bounds.maxHeight);
}

PaintingLayoutMetrics computePaintingLayoutMetrics(int viewportWidth, int viewportHeight) {
  const int safeW = std::max(0, viewportWidth);
  const int safeH = std::max(0, viewportHeight);

  PaintingLayoutMetrics metrics;
  metrics.inspectorWidth = clampResponsive(safeW, 0.15, 192, 236);
  metrics.toolsWidth = clampResponsive(safeW, 0.12, 152, 192);
  metrics.defaultTrackPanelHeight = clampResponsive(safeH, 0.17, 118, 176);
  metrics.backButtonMinHeight = clampResponsive(safeH, 0.055, 38, 52);
  metrics.trackRowHeight = clampResponsive(safeH, 0.105, 74, 96);
  metrics.trackHeaderWidth = clampResponsive(safeW, 0.07, 76, 108);
  return metrics;
}

}  // namespace xuandu
