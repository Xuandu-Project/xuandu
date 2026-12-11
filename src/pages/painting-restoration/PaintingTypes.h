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

struct TrackLayerUiItem {
  QString id;
  QString name;
  PaintingLayerKind kind = PaintingLayerKind::Image;
  QImage thumbnail;
  int width = 0;
  int height = 0;
  std::int64_t fileSizeBytes = 0;
  bool isProxy = false;
};

struct TrackGroupUiItem {
  QString id;
  QString label;
  std::vector<TrackLayerUiItem> layers;
};

}  // namespace xuandu
