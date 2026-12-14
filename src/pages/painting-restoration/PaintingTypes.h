#pragma once

#include <QImage>
#include <QString>

#include <cstdint>
#include <vector>

#include "core/imaging/ImagingTypes.h"

namespace xuandu {

enum class PaintingActiveTool {
  None,
  Move,
  Lasso,
  CloneStamp,
  SpotHealing,
  AiRestoration,
  ColorCalibration,
  Eyedropper,
};

enum class PaintingLayerKind {
  Image,
  Blank,
};

enum class LayerBlendMode {
  PassThrough,  // Group default: children composite directly onto layers below
  Normal,
  Multiply,
  Screen,
  Overlay,
  SoftLight,
  Darken,
  Lighten,
  Difference,
};

enum class LayerArrangeAction {
  BringToFront,
  StepForward,
  StepBackward,
  SendToBack,
};

inline QString layerBlendModeName(LayerBlendMode mode) {
  switch (mode) {
    case LayerBlendMode::PassThrough:
      return QStringLiteral("穿透");
    case LayerBlendMode::Normal:
      return QStringLiteral("正常");
    case LayerBlendMode::Multiply:
      return QStringLiteral("正片叠底");
    case LayerBlendMode::Screen:
      return QStringLiteral("滤色");
    case LayerBlendMode::Overlay:
      return QStringLiteral("叠加");
    case LayerBlendMode::SoftLight:
      return QStringLiteral("柔光");
    case LayerBlendMode::Darken:
      return QStringLiteral("变暗");
    case LayerBlendMode::Lighten:
      return QStringLiteral("变亮");
    case LayerBlendMode::Difference:
      return QStringLiteral("差值");
  }
  return QStringLiteral("正常");
}

struct TrackLayerUiItem {
  QString id;
  QString name;
  PaintingLayerKind kind = PaintingLayerKind::Image;
  QImage thumbnail;
  int width = 0;
  int height = 0;
  std::int64_t fileSizeBytes = 0;
  bool isProxy = false;
  bool visible = true;
  bool effectivelyVisible = true;
  bool locked = false;
  bool effectivelyLocked = false;
  int opacity = 100;
  LayerBlendMode blendMode = LayerBlendMode::Normal;
};

struct TrackGroupUiItem {
  QString id;
  QString label;
  bool visible = true;
  bool locked = false;
  int opacity = 100;
  LayerBlendMode blendMode = LayerBlendMode::PassThrough;
  std::vector<TrackLayerUiItem> layers;
};

}  // namespace xuandu
