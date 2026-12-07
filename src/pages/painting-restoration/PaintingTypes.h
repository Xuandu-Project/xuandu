#pragma once

#include <QImage>
#include <QString>

#include <cstdint>
#include <vector>

namespace xuandu {

enum class PaintingActiveTool {
  None,
  Move,
  Lasso,
  CloneStamp,
  SpotHealing,
};

enum class MoveAlignMode {
  Left,
  HorizontalCenter,
  Right,
  Top,
  VerticalCenter,
  Bottom,
};

struct MoveToolUiOptions {
  bool showTransformControls = true;
};

enum class SpotHealingType {
  ContentAware,
  ProximityMatch,
  CreateTexture,
};

enum class LassoSelectionMode {
  Replace,
  Add,
  Subtract,
  Intersect,
};

enum class SelectionTransformMode {
  FreeTransform,
  Distort,
};

enum class CloneSampleMode {
  CurrentLayer,
  AllLayers,
};

enum class PaintingLayerKind {
  Image,
  Blank,
};

struct LassoUiOptions {
  LassoSelectionMode mode = LassoSelectionMode::Replace;
  int featherPx = 0;
  bool antiAlias = true;
};

struct CloneStampUiOptions {
  int sizePx = 48;
  int hardness = 70;
  int opacity = 100;
  int flow = 100;
  bool aligned = true;
  CloneSampleMode sampleMode = CloneSampleMode::CurrentLayer;
};

struct SpotHealingUiOptions {
  int sizePx = 40;
  int hardness = 75;
  SpotHealingType type = SpotHealingType::ContentAware;
  bool sampleAllLayers = false;
};

enum class ColorRangeMode {
  SampledColors,
  Reds,
  Yellows,
  Greens,
  Cyans,
  Blues,
  Magentas,
  Highlights,
  Midtones,
  Shadows,
};

enum class ColorRangeEyedropperMode {
  Sample,
  Add,
  Subtract,
};

enum class ColorRangePreviewMode {
  None,
  Grayscale,
  BlackMatte,
  WhiteMatte,
  QuickMask,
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
