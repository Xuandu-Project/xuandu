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
#include "core/imaging/ImageLoader.h"
#include "pages/painting-restoration/PaintingDocumentModel.h"
#include "pages/painting-restoration/PaintingTypes.h"

class QResizeEvent;
class QSplitter;

namespace xuandu {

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

  void createNewLayer();
  void duplicateSelection();
  void createNewGroup(bool groupSelectedLayers = false);
  void moveLayers(
      const std::vector<QString>& layerIds,
      const QString& targetGroupId,
      int targetIndex);
  void deleteLayers(const std::vector<QString>& layerIds);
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
  void emitHistoryState();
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
  QString lastCanvasLayerId_;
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
};

}  // namespace xuandu
