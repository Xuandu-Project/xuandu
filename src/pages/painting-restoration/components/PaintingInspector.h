#pragma once

#include <QFrame>
#include <QPoint>
#include <QRect>

#include <optional>

#include "core/imaging/AiRestorationEngine.h"
#include "pages/painting-restoration/PaintingTypes.h"

namespace xuandu {

class AiRestorationInspectorCard;
class CloneStampInspectorCard;
class LassoInspectorCard;
class MoveInspectorCard;
class SelectionTransformInspectorCard;
class SpotHealingInspectorCard;

class PaintingInspector : public QFrame {
  Q_OBJECT

 public:
  explicit PaintingInspector(QWidget* parent = nullptr);

  void setActiveTool(PaintingActiveTool tool);
  void setMoveToolOptions(const MoveToolUiOptions& options);
  void setMoveTargetState(bool hasMovableContent, bool hasSelection, const QRect& bounds);
  void setLassoOptions(const LassoUiOptions& options);
  void setLassoSelectionState(
      bool hasCanvas,
      bool hasSelection,
      const QRect& bounds,
      bool hasVisibleContour,
      bool canExtractPixels);
  void setCloneStampOptions(const CloneStampUiOptions& options);
  void setCloneSamplePoint(std::optional<QPoint> samplePoint);
  void setCloneNotice(const QString& notice);
  void setSpotHealingOptions(const SpotHealingUiOptions& options);
  void setSelectionTransformState(bool active, SelectionTransformMode mode);
  void setAiRestorationOptions(const AiRestorationOptions& options);
  void setAiSelectionEvaluation(const AiSelectionEvaluation& eval);
  void setAiApiKeyConfigured(bool configured);
  void setAiRunning(bool running);
  void setAiFeedbackMessage(const QString& message, bool isError);
  void applyResponsiveMetrics(int panelWidth);

 signals:
  void moveShowTransformChanged(bool show);
  void moveAlignRequested(xuandu::MoveAlignMode mode);
  void lassoModeChanged(xuandu::LassoSelectionMode mode);
  void lassoFeatherChanged(int featherPx);
  void lassoAntiAliasChanged(bool antiAlias);
  void lassoSelectAllRequested();
  void lassoInvertRequested();
  void lassoDeselectRequested();
  void lassoClearContentRequested();
  void lassoLayerViaCopyRequested();
  void lassoLayerViaCutRequested();
  void colorRangeRequested();
  void transformSelectionRequested(xuandu::SelectionTransformMode mode);
  void selectionTransformModeChanged(xuandu::SelectionTransformMode mode);
  void selectionTransformFlipHRequested();
  void selectionTransformFlipVRequested();
  void selectionTransformRotate90Requested(bool clockwise);
  void selectionTransformResetRequested();
  void selectionTransformCommitRequested();
  void selectionTransformCancelRequested();
  void cloneSizeChanged(int sizePx);
  void cloneHardnessChanged(int hardness);
  void cloneOpacityChanged(int opacity);
  void cloneFlowChanged(int flow);
  void cloneAlignedChanged(bool aligned);
  void cloneSampleModeChanged(xuandu::CloneSampleMode mode);
  void spotHealingSizeChanged(int sizePx);
  void spotHealingHardnessChanged(int hardness);
  void spotHealingTypeChanged(xuandu::SpotHealingType type);
  void spotHealingSampleAllChanged(bool sampleAll);
  void aiOptionsChanged(const xuandu::AiRestorationOptions& options);
  void aiStartRestorationRequested();
  void aiOpenSettingsRequested();
  void aiSelectLassoRequested();

 private:
  void buildUi();
  void updateVisibleCards();

  PaintingActiveTool activeTool_ = PaintingActiveTool::None;
  bool selTransformActive_ = false;

  SelectionTransformInspectorCard* selectionTransformCard_ = nullptr;
  MoveInspectorCard* moveCard_ = nullptr;
  CloneStampInspectorCard* cloneCard_ = nullptr;
  LassoInspectorCard* lassoCard_ = nullptr;
  SpotHealingInspectorCard* spotHealingCard_ = nullptr;
  AiRestorationInspectorCard* aiRestorationCard_ = nullptr;
};

}  // namespace xuandu
