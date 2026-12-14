#pragma once

#include <QString>
#include <QStringList>

#include <array>
#include <functional>
#include <memory>
#include <unordered_set>
#include <vector>

#include "core/imaging/AiRestorationEngine.h"
#include "core/imaging/CloneStampEngine.h"
#include "core/imaging/ColorAdjustmentEngine.h"
#include "core/imaging/ColorRangeEngine.h"
#include "core/imaging/ImageLoader.h"
#include "core/imaging/ImageSurface.h"
#include "core/imaging/SelectionMask.h"
#include "pages/painting-restoration/PaintingTypes.h"

namespace xuandu {

inline constexpr int kDefaultBlankCanvasWidth = 1600;
inline constexpr int kDefaultBlankCanvasHeight = 1200;

struct PaintingLayerRecord {
  QString id;
  QString groupId;
  PaintingLayerKind kind = PaintingLayerKind::Image;
  QString name;
  QString sourcePath;
  int width = kDefaultBlankCanvasWidth;
  int height = kDefaultBlankCanvasHeight;
  int canvasDisplayWidth = 0;   // Working display-pixel canvas width (equals proxy width when isProxy)
  int canvasDisplayHeight = 0;  // Working display-pixel canvas height (equals proxy height when isProxy)
  int offsetX = 0;              // Non-destructive top-left X of `surface` in display-canvas coordinates
  int offsetY = 0;              // Non-destructive top-left Y of `surface` in display-canvas coordinates
  bool visible = true;          // Photoshop layer visibility eye toggle
  bool locked = false;          // Photoshop layer lock toggle (blocks destructive pixel edits & deletion)
  int opacity = 100;            // 0..100%
  LayerBlendMode blendMode = LayerBlendMode::Normal;
  std::shared_ptr<const ImageSurface> surface;
};

struct FloatingSelectionState {
  QString layerId;
  QRect baseRect;   // Canvas-space rect where floating pixels were lifted
  int offsetX = 0;  // Cumulative translation since lifted
  int offsetY = 0;
  QImage pixels;    // Uncropped premultiplied ARGB32 (size == baseRect.size())

  bool isActive() const { return !layerId.isEmpty() && !pixels.isNull() && !baseRect.isEmpty(); }
  QRect currentRect() const { return baseRect.translated(offsetX, offsetY); }
};

struct PaintingGroupRecord {
  QString id;
  QString label;
  std::vector<PaintingLayerRecord> layers;
  bool visible = true;
  bool locked = false;
  int opacity = 100;
  LayerBlendMode blendMode = LayerBlendMode::PassThrough;
};

struct LayerSelectionModifiers {
  bool additive = false;  // Ctrl+Click
  bool range = false;     // Shift+Click
};

struct PaintingSelectionState {
  std::vector<QString> selectedLayerIds;
  QString selectedGroupId;
  QString anchorLayerId;
};

struct PaintingDocumentSnapshot {
  std::vector<PaintingGroupRecord> groups;
  PaintingSelectionState selection;
  std::shared_ptr<const SelectionMask> selectionMask;
  FloatingSelectionState floatingSelection;
  ColorAdjustmentStack colorAdjustments;
};

struct HistoryEntry {
  QString label;
  PaintingDocumentSnapshot snapshot;
};

// Pure Photoshop-style naming helpers
QString makeSequentialName(const QString& prefix, const std::unordered_set<QString>& existingNames);
QString makeDuplicateName(const QString& originalName, const std::unordered_set<QString>& existingNames);

struct MoveDragVisualLayers {
  bool activeLayerLocked = false;
  bool activeLayerVisible = true;
  bool hasOtherVisibleLayers = false;
  double activeLayerOpacity = 1.0;

  // Stationary composite of all visible layers strictly below the active layer (null if none below)
  std::shared_ptr<const ImageSurface> belowSurface;
  QPoint belowOffset;

  // Optional stationary composite of visible layers strictly above the active layer
  QImage aboveImage;
  QRect aboveRectImg;

  // True active layer pixels & canvas offset (distinct from flattened multi-layer composite)
  std::shared_ptr<const ImageSurface> activeSurface;
  QPoint activeOffset;

  // Active layer's already-lifted floating selection pixels (if any)
  QImage committedFloatingImage;
  QRect committedFloatingRectImg;

  // Lazy builder for stationary composite of layers below + active layer (with optional cut patch)
  std::function<std::shared_ptr<const ImageSurface>(
      const QRect& cutRectLocal,
      const QImage& cutPatch,
      bool includeCommittedFloating,
      QPoint& outOffset)>
      buildStationaryBaseWithActive;
};

using MoveDragLayersProvider = std::function<MoveDragVisualLayers()>;

// Pure Photoshop-style document model managing groups, layers, multi-selection, and Undo/Redo.
// Zero Qt Widgets dependency.
class PaintingDocumentModel {
 public:
  PaintingDocumentModel();

  const std::vector<PaintingGroupRecord>& groups() const { return present_.groups; }
  const PaintingSelectionState& selection() const { return present_.selection; }
  std::shared_ptr<const SelectionMask> selectionMask() const { return present_.selectionMask; }
  bool hasPixelSelection() const {
    return present_.selectionMask != nullptr && !present_.selectionMask->isEmpty();
  }
  const FloatingSelectionState& floatingSelection() const { return present_.floatingSelection; }
  bool hasFloatingSelection() const { return present_.floatingSelection.isActive(); }

  int layerCount() const;
  int groupCount() const { return static_cast<int>(present_.groups.size()); }
  bool canDuplicateSelection() const;
  bool canUndo() const { return !undoStack_.empty(); }
  bool canRedo() const { return !redoStack_.empty(); }
  QString undoLabel() const { return undoStack_.empty() ? QString{} : undoStack_.back().label; }
  QString redoLabel() const { return redoStack_.empty() ? QString{} : redoStack_.back().label; }

  const PaintingLayerRecord* activeLayer() const;
  const PaintingLayerRecord* findLayerById(const QString& layerId) const;
  const PaintingGroupRecord* findGroupById(const QString& groupId) const;
  QSize layerCanvasDisplaySize(const QString& layerId) const;
  QSize documentCanvasDisplaySize() const;
  bool isLayerEffectivelyVisible(const QString& layerId) const;
  bool isLayerEffectivelyLocked(const QString& layerId) const;
  bool isActiveLayerEditable(QString* outReason = nullptr) const;
  std::shared_ptr<const ImageSurface> buildCompositeDisplaySurface(QPoint& outSurfaceOffset) const;
  std::shared_ptr<const ImageSurface> buildExportCompositeSurface() const;

  using ProgressCallback = std::function<void(const QString& stage, double fraction)>;

  // Photoshop core operations (each pushes an undoable snapshot)
  const PaintingLayerRecord* createNewLayer();
  bool duplicateSelection();
  const PaintingGroupRecord* createNewGroup(bool groupSelectedLayers = false);
  bool moveLayers(
      const std::vector<QString>& layerIds,
      const QString& targetGroupId,
      int targetIndex);
  bool deleteLayers(const std::vector<QString>& layerIds);
  bool setLayerVisible(const QString& layerId, bool visible);
  bool soloLayerVisibility(const QString& layerId);
  bool setLayerLocked(const QString& layerId, bool locked);
  bool setLayerOpacity(const QString& layerId, int opacity);
  bool setLayerBlendMode(const QString& layerId, LayerBlendMode mode);
  bool renameLayer(const QString& layerId, const QString& newName);
  bool arrangeSelectedLayers(LayerArrangeAction action);

  // Photoshop group operations (each pushes an undoable snapshot)
  bool setGroupVisible(const QString& groupId, bool visible);
  bool setGroupLocked(const QString& groupId, bool locked);
  bool setGroupOpacity(const QString& groupId, int opacity);
  bool setGroupBlendMode(const QString& groupId, LayerBlendMode mode);
  bool renameGroup(const QString& groupId, const QString& newLabel);
  bool moveGroup(const QString& groupId, int targetIndex);
  bool ungroupLayers(const QString& groupId);
  bool mergeGroup(const QString& groupId);
  bool deleteGroup(const QString& groupId, bool deleteContents);

  // Photoshop merge & flatten operations (all undoable)
  bool mergeDownOrSelected();
  bool mergeVisibleLayers();
  bool stampVisibleLayers();
  bool flattenImage();
  bool canMergeDownOrSelected() const;
  bool canMergeVisible() const;
  bool canUngroupActive() const;
  int appendImageLayers(const std::vector<ImageLoadResult>& loadedResults);
  bool commitLayerImage(const QString& layerId, QImage updatedImage);
  bool commitLayerPatch(
      const QString& layerId,
      const CloneStrokePatch& patch,
      const ProgressCallback& onProgress = {});

  // Photoshop Lasso / pixel selection operations (each pushes an undoable snapshot)
  bool applyLassoPolygon(
      const std::vector<QPointF>& points,
      LassoSelectionMode mode,
      bool antiAlias,
      int featherPx,
      const ProgressCallback& onProgress = {});
  bool applyColorRangeSelection(
      const ColorRangeParams& params,
      const ProgressCallback& onProgress = {});
  bool selectAllSelection();
  bool clearPixelSelection();
  bool invertPixelSelection();
  bool translatePixelSelection(int dx, int dy);
  bool transformPixelSelection(const std::array<QPointF, 4>& destQuad);
  bool clearSelectedPixels();
  const PaintingLayerRecord* layerViaSelection(bool cutFromSource);

  // AI local-ROI automatic restoration (in-place COW patch on active layer, undoable)
  AiSelectionEvaluation evaluateAiSelection(
      int contextPaddingPct = 40,
      const QString& modelId = {}) const;
  PreparedAiRestorationJob prepareAiRestorationJob(
      const AiRestorationOptions& options,
      QString* outError = nullptr) const;
  bool commitAiRestoredPatch(
      const QString& targetLayerId,
      const ComposedAiRestorationPatch& patch,
      const QString& historyLabel = QStringLiteral("AI 自动修复"));

  // Non-destructive manual color calibration adjustment stack & color-card sampler API
  const ColorAdjustmentStack& colorAdjustments() const { return present_.colorAdjustments; }
  void setColorAdjustmentPreviewEnabled(bool enabled);
  QString addColorAdjustmentLayer(ColorAdjustmentType type);
  void loadStandardCalibrationStack();
  bool replaceColorAdjustmentStack(
      ColorAdjustmentStack stack,
      const QString& historyLabel = QStringLiteral("加载校色预设"));
  bool previewColorAdjustmentLayer(const ColorAdjustmentLayer& updatedLayer);
  bool commitColorAdjustmentLayer(
      const ColorAdjustmentLayer& beforeLayer,
      const ColorAdjustmentLayer& afterLayer,
      const QString& historyLabel = QStringLiteral("调整校色参数"));
  bool setColorAdjustmentLayerEnabled(const QString& layerId, bool enabled);
  bool moveColorAdjustmentLayer(const QString& layerId, int delta);
  bool removeColorAdjustmentLayer(const QString& layerId);
  bool clearColorAdjustments();
  bool bakeColorAdjustmentsToActiveLayer();

  // Exact pixel sampling & histogram for Eyedropper / Color Card verification (works on tiled BigTIFFs)
  QColor sampleRawCanvasColor(
      const QPointF& canvasPos,
      EyedropperSampleSize sampleSize = EyedropperSampleSize::Average5x5) const;
  SampledColorReading sampleCanvasReading(
      const QPointF& canvasPos,
      EyedropperSampleSize sampleSize = EyedropperSampleSize::Average5x5,
      const ColorSamplerPoint* target = nullptr,
      double tolerancePct = 2.0) const;
  std::array<int, 256> computeActiveLayerHistogram() const;

  // Fixed color-card sampler pins (#1..#8)
  const std::vector<ColorSamplerPoint>& colorSamplers() const { return colorSamplers_; }
  int addColorSampler(const QPointF& canvasPos);
  bool moveColorSampler(int index, const QPointF& canvasPos);
  bool updateColorSamplerTarget(
      int index,
      const QString& label,
      bool hasTarget,
      const CmykColor& targetCmyk,
      const HsbColor& targetHsb,
      const QColor& displayColor);
  bool removeColorSampler(int index);
  void clearColorSamplers();

  // Photoshop Move Tool operations (move layer or selected pixels, Alt-duplicate, canvas alignment)
  bool moveActiveContent(int dx, int dy, bool duplicate = false);
  bool alignActiveContent(MoveAlignMode mode);
  QRect activeContentBounds() const;
  MoveDragVisualLayers buildMoveDragVisualLayers() const;

  // Clone Stamp sampling & non-destructive underlay compositing
  QImage buildLayerTargetImage(const QString& layerId) const;
  QImage buildCloneSourceImage(CloneSampleMode sampleMode) const;
  QImage buildUnderlayImage() const;

  // On-demand region composite for Clone Stamp & Spot Healing on giant (10 GB+) tiled BigTIFFs.
  QImage readCompositeRegion(const QRect& canvasRect, CloneSampleMode sampleMode) const;

  // Photoshop selection operations (Click / Ctrl+Click / Shift+Click / Group header click)
  void selectLayer(const QString& layerId, LayerSelectionModifiers modifiers = {});
  void selectGroup(const QString& groupId);

  // History navigation
  bool undo();
  bool redo();

  // Project persistence (.yunhua) snapshot export & restore
  PaintingDocumentSnapshot exportSnapshotForSave() const;
  void loadFromProjectSnapshot(
      PaintingDocumentSnapshot snapshot,
      std::vector<ColorSamplerPoint> samplers);

  // Converts current groups into lightweight UI items for LayerTrackPanel
  std::vector<TrackGroupUiItem> toTrackGroupUiItems() const;

 private:
  void commitState(PaintingDocumentSnapshot nextState, const QString& label = {});
  std::unordered_set<QString> collectLayerNames(const PaintingDocumentSnapshot& state) const;
  std::unordered_set<QString> collectGroupNames(const PaintingDocumentSnapshot& state) const;
  std::vector<QString> orderedLayerIds(const PaintingDocumentSnapshot& state) const;
  QSize resolveNewLayerDimensions(const PaintingDocumentSnapshot& state) const;
  std::size_t findGroupIndexForLayer(
      const PaintingDocumentSnapshot& state,
      const QString& layerId) const;
  std::size_t findGroupIndex(const PaintingDocumentSnapshot& state, const QString& groupId) const;

  PaintingDocumentSnapshot present_;
  std::vector<HistoryEntry> undoStack_;
  std::vector<HistoryEntry> redoStack_;
  std::vector<ColorSamplerPoint> colorSamplers_;
};

}  // namespace xuandu
