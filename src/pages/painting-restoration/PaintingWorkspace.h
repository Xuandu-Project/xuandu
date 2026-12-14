#pragma once

#include <QImage>
#include <QString>
#include <QStringList>
#include <QWidget>

#include <optional>
#include <vector>

#include "core/imaging/AiRestorationEngine.h"
#include "core/imaging/CloneStampEngine.h"
#include "core/imaging/ColorRangeEngine.h"
#include "core/imaging/ImageExporter.h"
#include "core/imaging/ImageLoader.h"
#include "pages/painting-restoration/PaintingDocumentModel.h"
#include "pages/painting-restoration/PaintingTypes.h"

class QResizeEvent;
class QSplitter;

namespace xuandu {

class BackgroundSaveManager;
class ColorCalibrationInfoDialog;
class ColorRangeDialog;
class ImageProgressDialog;
class LayerTrackPanel;
class PaintingCanvas;
class PaintingInspector;
class PaintingTools;
class QwenImageEditClient;

class PaintingWorkspace : public QWidget {
  Q_OBJECT

 public:
  explicit PaintingWorkspace(QWidget* parent = nullptr);
  ~PaintingWorkspace() override;

  PaintingActiveTool activeTool() const { return activeTool_; }
  void setActiveTool(PaintingActiveTool tool);

  const PaintingDocumentModel& document() const { return document_; }
  const MoveToolUiOptions& moveToolOptions() const { return moveOptions_; }
  const LassoUiOptions& lassoOptions() const { return lassoOptions_; }
  const CloneStampUiOptions& cloneStampOptions() const { return cloneOptions_; }
  const SpotHealingUiOptions& spotHealingOptions() const { return spotOptions_; }
  const AiRestorationOptions& aiRestorationOptions() const { return aiOptions_; }
  bool isImporting() const { return importing_; }
  bool isAiRunning() const { return aiRunning_; }
  int layerCount() const { return document_.layerCount(); }
  int groupCount() const { return document_.groupCount(); }
  bool canUndo() const { return !importing_ && !aiRunning_ && document_.canUndo(); }
  bool canRedo() const { return !importing_ && !aiRunning_ && document_.canRedo(); }

  void openFilesDialog();
  void importFiles(const QStringList& filePaths);

  // .yunhua project persistence & flattened image export (PNG / JPG / TIF)
  const QString& currentProjectPath() const { return currentProjectPath_; }
  bool isProjectDirty() const { return projectDirty_; }
  bool isSavingInBackground() const { return savingInBackground_; }
  double backgroundSaveProgress() const { return backgroundSaveProgress_; }
  const QString& backgroundSaveStage() const { return backgroundSaveStage_; }
  bool waitForBackgroundSave();
  void openProjectDialog();
  bool openProjectFile(const QString& filePath, bool promptIfDirty = true);
  bool saveProject();
  bool saveProjectAs();
  bool saveProjectToFile(const QString& filePath, bool waitForCompletion = false);
  void exportImageDialog();
  bool exportImageToFile(
      const QString& filePath,
      ExportImageFormat format,
      int jpegQuality = 95);
  bool maybeSaveUnsavedChanges();

  void createNewLayer();
  void duplicateSelection();
  void createNewGroup(bool groupSelectedLayers = false);
  void moveLayers(
      const std::vector<QString>& layerIds,
      const QString& targetGroupId,
      int targetIndex);
  void deleteLayers(const std::vector<QString>& layerIds);
  void setLayerVisible(const QString& layerId, bool visible);
  void soloLayerVisibility(const QString& layerId);
  void setLayerLocked(const QString& layerId, bool locked);
  void setLayerOpacity(const QString& layerId, int opacity);
  void setLayerBlendMode(const QString& layerId, LayerBlendMode mode);
  void promptRenameLayer(const QString& layerId);
  void arrangeSelectedLayers(LayerArrangeAction action);
  void setGroupVisible(const QString& groupId, bool visible);
  void setGroupLocked(const QString& groupId, bool locked);
  void setGroupOpacity(const QString& groupId, int opacity);
  void setGroupBlendMode(const QString& groupId, LayerBlendMode mode);
  void promptRenameGroup(const QString& groupId);
  void moveGroup(const QString& groupId, int targetIndex);
  void ungroupLayers(const QString& groupId);
  void ungroupActive();
  void mergeGroup(const QString& groupId);
  void deleteGroup(const QString& groupId, bool deleteContents);
  void mergeDownOrSelected();
  void mergeVisibleLayers();
  void stampVisibleLayers();
  void flattenImage();
  void toggleActiveVisibility();
  void toggleActiveLock();
  void renameActiveLayerOrGroup();
  void deleteActiveSelection();
  void selectAllSelection();
  void deselectSelection();
  void invertSelection();
  void clearSelectedPixels();
  void layerViaCopy();
  void layerViaCut();
  void beginSelectionTransform(SelectionTransformMode mode = SelectionTransformMode::Distort);
  void setSelectionTransformMode(SelectionTransformMode mode);
  void commitSelectionTransform();
  void cancelSelectionTransform();
  bool isSelectionTransformActive() const;
  void openColorRangeDialog();
  bool applyColorRangeSelection(const ColorRangeParams& params);
  bool canOpenColorRange() const;
  void startAiRestoration();
  void cancelAiRestoration();
  void refreshAiSettingsState();
  void openColorCalibrationInfoPanel();
  void bakeColorAdjustments();
  void saveColorCalibrationPreset();
  void loadColorCalibrationPreset();
  void moveActiveContent(int dx, int dy, bool duplicate = false);
  void alignActiveContent(MoveAlignMode mode);
  void stepCloneBrushSize(bool increase);
  void stepCloneBrushHardness(bool increase);
  void stepSpotBrushSize(bool increase);
  void stepSpotBrushHardness(bool increase);
  void undo();
  void redo();

 signals:
  void backRequested();
  void aiSettingsRequested();
  void importFinished(int importedCount, int failedCount);
  void historyStateChanged(bool canUndo, bool canRedo);
  void selectionActionsStateChanged(bool hasCanvas, bool hasSelection, bool canColorRange);
  void layerActionsStateChanged();
  void projectStateChanged(const QString& projectPath, bool dirty);
  void backgroundSaveStateChanged(bool saving, double progress, const QString& stage);

 protected:
  void resizeEvent(QResizeEvent* event) override;

 private:
  void buildUi();
  void setupShortcuts();
  void applyStyleSheet();
  void toggleTool(PaintingActiveTool tool);
  void applyResponsiveLayout(int viewportWidth, int viewportHeight);
  void applyTrackHeight(int targetTrackHeight, int availableHeight);
  void handleSplitterMoved(int pos, int index);
  void resetTrackPanelHeight();

  void updateImportProgress(const QString& item, const QString& stage, double fraction);
  void finishImport(
      const std::vector<ImageLoadResult>& loadedResults,
      const QStringList& failedNames);
  void handleCloneStrokePatchCommitted(const CloneStrokePatch& patch);
  void handleLassoPolygonCompleted(
      const std::vector<QPointF>& imagePoints,
      LassoSelectionMode effectiveMode);
  void handleSelectionTranslateRequested(int dx, int dy);
  void handleSelectionTransformCommitted(const std::array<QPointF, 4>& destQuad);
  void closeColorRangeSession();
  void syncMoveOptionsToUi();
  void syncLassoOptionsToUi();
  void syncCloneOptionsToUi();
  void syncSpotHealingOptionsToUi();
  void syncAiOptionsToUi();
  void refreshColorCalibrationLutAndSamplers();
  void syncColorCalibrationUi(const QString& preferSelectLayerId = {});
  void handleEyedropperHovered(const QPointF& imagePoint);
  void handleEyedropperClicked(const QPointF& imagePoint, bool dropPin);
  void handleColorSamplerPinMoved(int pinIndex, const QPointF& imagePoint);
  void handleColorSamplerPinRemoved(int pinIndex);
  void handleAiClientFinished(const QImage& restoredImage, const QString& requestId);
  void handleAiClientFailed(const QString& errorMessage, bool cancelled);
  void finishAiProgressDialog();
  void refreshCloneSources();
  void syncUiFromDocument(bool rebuildTracks);
  void syncCanvasFromActiveLayer();
  void markDocumentModified();
  void emitHistoryState();
  void setupBackgroundSaveManager();
  bool isBusy() const { return importing_ || busy_ || aiRunning_; }
  bool runBusyTask(
      const QString& title,
      const QString& item,
      const QString& initialStage,
      double initialFraction,
      const std::function<void(const std::function<void(const QString&, double)>& report)>& work);

  PaintingActiveTool activeTool_ = PaintingActiveTool::None;
  MoveToolUiOptions moveOptions_;
  LassoUiOptions lassoOptions_;
  CloneStampUiOptions cloneOptions_;
  SpotHealingUiOptions spotOptions_;
  AiRestorationOptions aiOptions_;
  EyedropperSampleSize eyedropperSampleSize_ = EyedropperSampleSize::Average5x5;
  bool eyedropperPinMode_ = false;
  double colorTolerancePct_ = 2.0;
  std::optional<QPointF> lastEyedropperHoverImg_;
  std::optional<int> customTrackHeight_;
  bool importing_ = false;
  bool busy_ = false;
  bool aiRunning_ = false;
  QString lastOpenDirectory_;
  QString currentProjectPath_;
  bool projectDirty_ = false;
  std::uint64_t documentRevision_ = 0;
  std::uint64_t savedRevision_ = 0;
  bool savingInBackground_ = false;
  double backgroundSaveProgress_ = 0.0;
  QString backgroundSaveStage_;
  bool suppressDirtyOnNextHistoryEmit_ = false;
  QString lastCanvasLayerId_;
  QSize lastCanvasDisplaySize_;
  QString pendingAiTargetLayerId_;
  PreparedAiRestorationJob pendingAiJob_;

  PaintingDocumentModel document_;

  QSplitter* verticalSplitter_ = nullptr;
  QWidget* topSection_ = nullptr;
  PaintingInspector* inspector_ = nullptr;
  PaintingCanvas* canvas_ = nullptr;
  PaintingTools* tools_ = nullptr;
  LayerTrackPanel* trackPanel_ = nullptr;
  ImageProgressDialog* progressDialog_ = nullptr;
  ImageProgressDialog* aiProgressDialog_ = nullptr;
  ColorRangeDialog* colorRangeDialog_ = nullptr;
  ColorCalibrationInfoDialog* colorCalibrationInfoDialog_ = nullptr;
  QwenImageEditClient* aiClient_ = nullptr;
  BackgroundSaveManager* backgroundSaver_ = nullptr;
};

}  // namespace xuandu
