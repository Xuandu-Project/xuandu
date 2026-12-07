#include "pages/painting-restoration/ViewportCamera.h"

#include <algorithm>
#include <cmath>

namespace xuandu {

double clampViewportZoom(double scale) {
  if (!std::isfinite(scale) || scale <= 0.0) {
    return 1.0;
  }
  return std::clamp(scale, kMinViewportZoom, kMaxViewportZoom);
}

ViewportCamera computeFitCamera(
    double viewportWidth,
    double viewportHeight,
    double imageWidth,
    double imageHeight,
    double padding) {
  if (viewportWidth <= 0.0 || viewportHeight <= 0.0 || imageWidth <= 0.0 || imageHeight <= 0.0) {
    return {1.0, 0.0, 0.0, true};
  }
  const double availW = std::max(1.0, viewportWidth - padding * 2.0);
  const double availH = std::max(1.0, viewportHeight - padding * 2.0);
  const double scale =
      clampViewportZoom(std::min({1.0, availW / imageWidth, availH / imageHeight}));
  return {scale, 0.0, 0.0, true};
}

ArtboardRect computeArtboardRect(
    const ViewportCamera& camera,
    double viewportWidth,
    double viewportHeight,
    double imageWidth,
    double imageHeight,
    double dpr) {
  const double safeDpr = (std::isfinite(dpr) && dpr > 0.0) ? dpr : 1.0;
  const double rawW = imageWidth * camera.scale;
  const double rawH = imageHeight * camera.scale;
  const double rawX = viewportWidth * 0.5 + camera.panX - rawW * 0.5;
  const double rawY = viewportHeight * 0.5 + camera.panY - rawH * 0.5;

  const double x = std::round(rawX * safeDpr) / safeDpr;
  const double y = std::round(rawY * safeDpr) / safeDpr;
  const double right = std::round((rawX + rawW) * safeDpr) / safeDpr;
  const double bottom = std::round((rawY + rawH) * safeDpr) / safeDpr;

  return {
      x,
      y,
      std::max(1.0 / safeDpr, right - x),
      std::max(1.0 / safeDpr, bottom - y),
  };
}

ViewportCamera zoomCameraAtPoint(
    const ViewportCamera& camera,
    double requestedScale,
    double anchorX,
    double anchorY,
    double viewportWidth,
    double viewportHeight) {
  const double nextScale = clampViewportZoom(requestedScale);
  if (std::abs(nextScale - camera.scale) < 1e-6) {
    ViewportCamera next = camera;
    next.isFitted = false;
    return next;
  }

  const double ratio = nextScale / camera.scale;
  const double relX = anchorX - viewportWidth * 0.5;
  const double relY = anchorY - viewportHeight * 0.5;

  return {
      nextScale,
      relX - (relX - camera.panX) * ratio,
      relY - (relY - camera.panY) * ratio,
      false,
  };
}

}  // namespace xuandu
