#pragma once

namespace xuandu {

inline constexpr double kMinViewportZoom = 0.05;
inline constexpr double kMaxViewportZoom = 32.0;
inline constexpr int kViewportFitPaddingPx = 24;
inline constexpr double kPixelatedZoomThreshold = 2.0;
inline constexpr double kPixelGridZoomThreshold = 6.0;

struct ViewportCamera {
  double scale = 1.0;
  double panX = 0.0;
  double panY = 0.0;
  bool isFitted = true;
};

struct ArtboardRect {
  double x = 0.0;
  double y = 0.0;
  double width = 0.0;
  double height = 0.0;
};

double clampViewportZoom(double scale);

ViewportCamera computeFitCamera(
    double viewportWidth,
    double viewportHeight,
    double imageWidth,
    double imageHeight,
    double padding = kViewportFitPaddingPx);

ArtboardRect computeArtboardRect(
    const ViewportCamera& camera,
    double viewportWidth,
    double viewportHeight,
    double imageWidth,
    double imageHeight,
    double dpr = 1.0);

ViewportCamera zoomCameraAtPoint(
    const ViewportCamera& camera,
    double requestedScale,
    double anchorX,
    double anchorY,
    double viewportWidth,
    double viewportHeight);

}  // namespace xuandu
