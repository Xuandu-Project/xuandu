#pragma once

namespace xuandu {

struct TrackPanelBounds {
  int minHeight = 84;
  int maxHeight = 84;
};

struct PaintingLayoutMetrics {
  int inspectorWidth = 210;
  int toolsWidth = 172;
  int defaultTrackPanelHeight = 148;
  int backButtonMinHeight = 44;
  int trackRowHeight = 84;
  int trackHeaderWidth = 92;
};

inline constexpr int kWorkspacePadding = 4;
inline constexpr int kWorkspaceGap = 2;
inline constexpr int kMinTrackPanelHeight = 84;
inline constexpr int kMinWorkspaceTopHeight = 220;
inline constexpr double kMaxTrackPanelRatio = 0.65;
inline constexpr int kTrackPreviewControlsWidth = 34;

TrackPanelBounds computeTrackPanelBounds(int viewportHeight);
int clampTrackPanelHeight(int requestedHeight, int viewportHeight);

// Computes responsive metrics matching original painting-restoration/styles/workspace.css:
// - inspector width: clamp(192px, 15vw, 236px)
// - tools width: clamp(152px, 12vw, 192px)
// - default track panel height: clamp(118px, 17vh, 176px)
// - back button min-height: clamp(38px, 5.5vh, 52px)
// - track row height: clamp(74px, 10.5vh, 96px)
// - track header width: clamp(76px, 7vw, 108px)
PaintingLayoutMetrics computePaintingLayoutMetrics(int viewportWidth, int viewportHeight);

}  // namespace xuandu
