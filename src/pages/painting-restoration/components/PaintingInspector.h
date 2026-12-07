#pragma once

#include <QFrame>
#include <QPoint>
#include <QRect>

#include <array>
#include <optional>

#include "pages/painting-restoration/PaintingTypes.h"

class QCheckBox;
class QLabel;
class QPushButton;
class QSlider;
class QWidget;

namespace xuandu {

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

 private:
  void buildUi();
  QWidget* buildMoveCard(QWidget* parent);
  QWidget* buildCloneStampCard(QWidget* parent);
  QWidget* buildLassoCard(QWidget* parent);
  QWidget* buildSelectionTransformCard(QWidget* parent);
  QWidget* buildSpotHealingCard(QWidget* parent);
  void applyStyleSheet();
  void updateVisibleCards();
  void updateLassoModeButtons();
  void updateSelectionTransformModeButtons();
  void updateCloneSampleButtons();
  void updateSpotHealingTypeButtons();

  PaintingActiveTool activeTool_ = PaintingActiveTool::None;
  MoveToolUiOptions moveOptions_;
  LassoUiOptions lassoOptions_;
  CloneStampUiOptions cloneOptions_;
  SpotHealingUiOptions spotHealingOptions_;

  QWidget* moveCard_ = nullptr;
  QWidget* cloneCard_ = nullptr;
  QWidget* lassoCard_ = nullptr;
  QWidget* selectionTransformCard_ = nullptr;
  QWidget* spotHealingCard_ = nullptr;
  bool selTransformActive_ = false;
  SelectionTransformMode selTransformMode_ = SelectionTransformMode::Distort;

  QCheckBox* moveTransformCheck_ = nullptr;
  QLabel* moveStatusBox_ = nullptr;
  std::array<QPushButton*, 6> moveAlignButtons_ = {};

  QSlider* cloneSizeSlider_ = nullptr;
  QSlider* cloneHardnessSlider_ = nullptr;
  QSlider* cloneOpacitySlider_ = nullptr;
  QSlider* cloneFlowSlider_ = nullptr;
  QCheckBox* cloneAlignedCheck_ = nullptr;
  QLabel* cloneStatusBox_ = nullptr;
  QLabel* cloneNoticeLabel_ = nullptr;

  QSlider* lassoFeatherSlider_ = nullptr;
  QCheckBox* lassoAntiAliasCheck_ = nullptr;
  QLabel* lassoStatusBox_ = nullptr;
  QLabel* lassoNoticeLabel_ = nullptr;

  QSlider* spotSizeSlider_ = nullptr;
  QSlider* spotHardnessSlider_ = nullptr;
  QCheckBox* spotSampleAllCheck_ = nullptr;

  QPushButton* colorRangeQuickButton_ = nullptr;
  QPushButton* transformSelectionQuickButton_ = nullptr;
  std::array<QPushButton*, 2> selTransformModeButtons_ = {};
  std::array<QPushButton*, 4> lassoModeButtons_ = {};
  std::array<QPushButton*, 6> lassoActionButtons_ = {};
  std::array<QPushButton*, 2> cloneSampleButtons_ = {};
  std::array<QPushButton*, 3> spotTypeButtons_ = {};
};

}  // namespace xuandu
