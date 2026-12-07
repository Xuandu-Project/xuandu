#pragma once

namespace xuandu {

struct HomeLayoutMetrics {
  int edgePadding = 27;
  int wordmarkPixelSize = 60;
  double wordmarkLetterSpacingPx = 9.6;
  int wordmarkOpticalLeftPadding = 10;
  int actionGroupWidth = 160;
  int actionsRowHeight = 110;
};

inline constexpr int kHomeDefaultWidth = 900;
inline constexpr int kHomeDefaultHeight = 670;
inline constexpr int kHomeMinimumWidth = 480;
inline constexpr int kHomeMinimumHeight = 360;

inline constexpr int kHomeActionGroupGap = 12;
inline constexpr int kHomeActionButtonGap = 10;
inline constexpr int kHomeActionButtonHeight = 42;
inline constexpr int kHomeActionsTopPadding = 16;

// Computes responsive metrics matching the original Electron home.css rules:
// - --edge: clamp(16px, 4vmin, 56px)
// - .wordmark font-size: clamp(56px, 9vmin, 108px), letter-spacing: 0.16em
// - .action-group width: min(160px, 45%)
HomeLayoutMetrics computeHomeLayoutMetrics(int viewportWidth, int viewportHeight);

}  // namespace xuandu
