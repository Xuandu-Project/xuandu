#include "pages/painting-restoration/components/PaintingInspector.h"

#include <QFont>
#include <QLabel>
#include <QScrollArea>
#include <QVBoxLayout>

#include "app/AppStyleSheets.h"
#include "app/AppTheme.h"
#include "pages/painting-restoration/components/inspector/AiRestorationInspectorCard.h"
#include "pages/painting-restoration/components/inspector/CloneStampInspectorCard.h"
#include "pages/painting-restoration/components/inspector/ColorCalibrationInspectorCard.h"
#include "pages/painting-restoration/components/inspector/EyedropperInspectorCard.h"
#include "pages/painting-restoration/components/inspector/LassoInspectorCard.h"
#include "pages/painting-restoration/components/inspector/MoveInspectorCard.h"
#include "pages/painting-restoration/components/inspector/SelectionTransformInspectorCard.h"
#include "pages/painting-restoration/components/inspector/SpotHealingInspectorCard.h"

namespace xuandu {

PaintingInspector::PaintingInspector(QWidget* parent) : QFrame(parent) {
  setObjectName(QStringLiteral("paintingInspector"));
  setAccessibleName(QStringLiteral("属性"));
  setAttribute(Qt::WA_StyledBackground, true);

  buildUi();
  setStyleSheet(styles::paintingInspectorStyleSheet());
  updateVisibleCards();
}

void PaintingInspector::buildUi() {
  auto* rootLayout = new QVBoxLayout(this);
  rootLayout->setContentsMargins(0, 0, 0, 0);
  rootLayout->setSpacing(0);

  auto* header = new QLabel(QStringLiteral("属性"), this);
  header->setObjectName(QStringLiteral("inspectorHeader"));
  QFont headerFont(QString::fromLatin1(theme::kFontUi));
  headerFont.setPixelSize(13);
  headerFont.setWeight(QFont::DemiBold);
  header->setFont(headerFont);
  rootLayout->addWidget(header);

  auto* scrollArea = new QScrollArea(this);
  scrollArea->setObjectName(QStringLiteral("inspectorScroll"));
  scrollArea->setFrameShape(QFrame::NoFrame);
  scrollArea->setWidgetResizable(true);
  scrollArea->setHorizontalScrollBarPolicy(Qt::ScrollBarAlwaysOff);

  auto* body = new QWidget(scrollArea);
  body->setObjectName(QStringLiteral("inspectorBody"));
  body->setMinimumWidth(0);
  auto* bodyLayout = new QVBoxLayout(body);
  bodyLayout->setContentsMargins(8, 8, 8, 8);
  bodyLayout->setSpacing(8);

  selectionTransformCard_ = new SelectionTransformInspectorCard(body);
  moveCard_ = new MoveInspectorCard(body);
  cloneCard_ = new CloneStampInspectorCard(body);
  lassoCard_ = new LassoInspectorCard(body);
  spotHealingCard_ = new SpotHealingInspectorCard(body);
  aiRestorationCard_ = new AiRestorationInspectorCard(body);
  colorCalibrationCard_ = new ColorCalibrationInspectorCard(body);
  eyedropperCard_ = new EyedropperInspectorCard(body);

  connect(
      selectionTransformCard_,
      &SelectionTransformInspectorCard::modeChanged,
      this,
      &PaintingInspector::selectionTransformModeChanged);
  connect(
      selectionTransformCard_,
      &SelectionTransformInspectorCard::flipHRequested,
      this,
      &PaintingInspector::selectionTransformFlipHRequested);
  connect(
      selectionTransformCard_,
      &SelectionTransformInspectorCard::flipVRequested,
      this,
      &PaintingInspector::selectionTransformFlipVRequested);
  connect(
      selectionTransformCard_,
      &SelectionTransformInspectorCard::rotate90Requested,
      this,
      &PaintingInspector::selectionTransformRotate90Requested);
  connect(
      selectionTransformCard_,
      &SelectionTransformInspectorCard::resetRequested,
      this,
      &PaintingInspector::selectionTransformResetRequested);
  connect(
      selectionTransformCard_,
      &SelectionTransformInspectorCard::commitRequested,
      this,
      &PaintingInspector::selectionTransformCommitRequested);
  connect(
      selectionTransformCard_,
      &SelectionTransformInspectorCard::cancelRequested,
      this,
      &PaintingInspector::selectionTransformCancelRequested);

  connect(
      moveCard_,
      &MoveInspectorCard::showTransformChanged,
      this,
      &PaintingInspector::moveShowTransformChanged);
  connect(
      moveCard_,
      &MoveInspectorCard::alignRequested,
      this,
      &PaintingInspector::moveAlignRequested);

  connect(
      cloneCard_,
      &CloneStampInspectorCard::sizeChanged,
      this,
      &PaintingInspector::cloneSizeChanged);
  connect(
      cloneCard_,
      &CloneStampInspectorCard::hardnessChanged,
      this,
      &PaintingInspector::cloneHardnessChanged);
  connect(
      cloneCard_,
      &CloneStampInspectorCard::opacityChanged,
      this,
      &PaintingInspector::cloneOpacityChanged);
  connect(
      cloneCard_,
      &CloneStampInspectorCard::flowChanged,
      this,
      &PaintingInspector::cloneFlowChanged);
  connect(
      cloneCard_,
      &CloneStampInspectorCard::alignedChanged,
      this,
      &PaintingInspector::cloneAlignedChanged);
  connect(
      cloneCard_,
      &CloneStampInspectorCard::sampleModeChanged,
      this,
      &PaintingInspector::cloneSampleModeChanged);

  connect(
      lassoCard_,
      &LassoInspectorCard::modeChanged,
      this,
      &PaintingInspector::lassoModeChanged);
  connect(
      lassoCard_,
      &LassoInspectorCard::featherChanged,
      this,
      &PaintingInspector::lassoFeatherChanged);
  connect(
      lassoCard_,
      &LassoInspectorCard::antiAliasChanged,
      this,
      &PaintingInspector::lassoAntiAliasChanged);
  connect(
      lassoCard_,
      &LassoInspectorCard::selectAllRequested,
      this,
      &PaintingInspector::lassoSelectAllRequested);
  connect(
      lassoCard_,
      &LassoInspectorCard::invertRequested,
      this,
      &PaintingInspector::lassoInvertRequested);
  connect(
      lassoCard_,
      &LassoInspectorCard::deselectRequested,
      this,
      &PaintingInspector::lassoDeselectRequested);
  connect(
      lassoCard_,
      &LassoInspectorCard::clearContentRequested,
      this,
      &PaintingInspector::lassoClearContentRequested);
  connect(
      lassoCard_,
      &LassoInspectorCard::layerViaCopyRequested,
      this,
      &PaintingInspector::lassoLayerViaCopyRequested);
  connect(
      lassoCard_,
      &LassoInspectorCard::layerViaCutRequested,
      this,
      &PaintingInspector::lassoLayerViaCutRequested);
  connect(
      lassoCard_,
      &LassoInspectorCard::colorRangeRequested,
      this,
      &PaintingInspector::colorRangeRequested);
  connect(
      lassoCard_,
      &LassoInspectorCard::transformSelectionRequested,
      this,
      &PaintingInspector::transformSelectionRequested);

  connect(
      spotHealingCard_,
      &SpotHealingInspectorCard::sizeChanged,
      this,
      &PaintingInspector::spotHealingSizeChanged);
  connect(
      spotHealingCard_,
      &SpotHealingInspectorCard::hardnessChanged,
      this,
      &PaintingInspector::spotHealingHardnessChanged);
  connect(
      spotHealingCard_,
      &SpotHealingInspectorCard::typeChanged,
      this,
      &PaintingInspector::spotHealingTypeChanged);
  connect(
      spotHealingCard_,
      &SpotHealingInspectorCard::sampleAllChanged,
      this,
      &PaintingInspector::spotHealingSampleAllChanged);

  connect(
      aiRestorationCard_,
      &AiRestorationInspectorCard::optionsChanged,
      this,
      &PaintingInspector::aiOptionsChanged);
  connect(
      aiRestorationCard_,
      &AiRestorationInspectorCard::startRestorationRequested,
      this,
      &PaintingInspector::aiStartRestorationRequested);
  connect(
      aiRestorationCard_,
      &AiRestorationInspectorCard::openSettingsRequested,
      this,
      &PaintingInspector::aiOpenSettingsRequested);
  connect(
      aiRestorationCard_,
      &AiRestorationInspectorCard::selectLassoRequested,
      this,
      &PaintingInspector::aiSelectLassoRequested);

  connect(
      colorCalibrationCard_,
      &ColorCalibrationInspectorCard::previewEnabledChanged,
      this,
      &PaintingInspector::calibPreviewEnabledChanged);
  connect(
      colorCalibrationCard_,
      &ColorCalibrationInspectorCard::addAdjustmentLayerRequested,
      this,
      &PaintingInspector::calibAddLayerRequested);
  connect(
      colorCalibrationCard_,
      &ColorCalibrationInspectorCard::createStandardStackRequested,
      this,
      &PaintingInspector::calibCreateStandardStackRequested);
  connect(
      colorCalibrationCard_,
      &ColorCalibrationInspectorCard::adjustmentLayerPreviewed,
      this,
      &PaintingInspector::calibLayerPreviewed);
  connect(
      colorCalibrationCard_,
      &ColorCalibrationInspectorCard::adjustmentLayerCommitted,
      this,
      &PaintingInspector::calibLayerCommitted);
  connect(
      colorCalibrationCard_,
      &ColorCalibrationInspectorCard::adjustmentLayerEnabledChanged,
      this,
      &PaintingInspector::calibLayerEnabledChanged);
  connect(
      colorCalibrationCard_,
      &ColorCalibrationInspectorCard::adjustmentLayerMoveRequested,
      this,
      &PaintingInspector::calibLayerMoveRequested);
  connect(
      colorCalibrationCard_,
      &ColorCalibrationInspectorCard::adjustmentLayerDeleteRequested,
      this,
      &PaintingInspector::calibLayerDeleteRequested);
  connect(
      colorCalibrationCard_,
      &ColorCalibrationInspectorCard::clearAllAdjustmentsRequested,
      this,
      &PaintingInspector::calibClearAllRequested);
  connect(
      colorCalibrationCard_,
      &ColorCalibrationInspectorCard::bakeAdjustmentsRequested,
      this,
      &PaintingInspector::calibBakeRequested);
  connect(
      colorCalibrationCard_,
      &ColorCalibrationInspectorCard::savePresetRequested,
      this,
      &PaintingInspector::calibSavePresetRequested);
  connect(
      colorCalibrationCard_,
      &ColorCalibrationInspectorCard::loadPresetRequested,
      this,
      &PaintingInspector::calibLoadPresetRequested);
  connect(
      colorCalibrationCard_,
      &ColorCalibrationInspectorCard::openInfoPanelRequested,
      this,
      &PaintingInspector::calibOpenInfoPanelRequested);
  connect(
      colorCalibrationCard_,
      &ColorCalibrationInspectorCard::togglePinModeRequested,
      this,
      &PaintingInspector::eyedropperPinModeChanged);

  connect(
      eyedropperCard_,
      &EyedropperInspectorCard::pinModeChanged,
      this,
      &PaintingInspector::eyedropperPinModeChanged);
  connect(
      eyedropperCard_,
      &EyedropperInspectorCard::sampleSizeChanged,
      this,
      &PaintingInspector::eyedropperSampleSizeChanged);
  connect(
      eyedropperCard_,
      &EyedropperInspectorCard::openInfoPanelRequested,
      this,
      &PaintingInspector::calibOpenInfoPanelRequested);
  connect(
      eyedropperCard_,
      &EyedropperInspectorCard::clearPinsRequested,
      this,
      &PaintingInspector::eyedropperClearPinsRequested);

  bodyLayout->addWidget(selectionTransformCard_);
  bodyLayout->addWidget(moveCard_);
  bodyLayout->addWidget(cloneCard_);
  bodyLayout->addWidget(lassoCard_);
  bodyLayout->addWidget(spotHealingCard_);
  bodyLayout->addWidget(aiRestorationCard_);
  bodyLayout->addWidget(colorCalibrationCard_);
  bodyLayout->addWidget(eyedropperCard_);
  bodyLayout->addStretch(1);

  scrollArea->setWidget(body);
  rootLayout->addWidget(scrollArea, 1);
}

void PaintingInspector::setActiveTool(PaintingActiveTool tool) {
  if (activeTool_ == tool) {
    return;
  }
  activeTool_ = tool;
  updateVisibleCards();
}

void PaintingInspector::setMoveToolOptions(const MoveToolUiOptions& options) {
  if (moveCard_) {
    moveCard_->setOptions(options);
  }
}

void PaintingInspector::setMoveTargetState(
    bool hasMovableContent,
    bool hasSelection,
    const QRect& bounds) {
  if (moveCard_) {
    moveCard_->setTargetState(hasMovableContent, hasSelection, bounds);
  }
}

void PaintingInspector::setLassoOptions(const LassoUiOptions& options) {
  if (lassoCard_) {
    lassoCard_->setOptions(options);
  }
}

void PaintingInspector::setLassoSelectionState(
    bool hasCanvas,
    bool hasSelection,
    const QRect& bounds,
    bool hasVisibleContour,
    bool canExtractPixels) {
  if (lassoCard_) {
    lassoCard_->setSelectionState(
        hasCanvas, hasSelection, bounds, hasVisibleContour, canExtractPixels);
  }
}

void PaintingInspector::setCloneStampOptions(const CloneStampUiOptions& options) {
  if (cloneCard_) {
    cloneCard_->setOptions(options);
  }
}

void PaintingInspector::setCloneSamplePoint(std::optional<QPoint> samplePoint) {
  if (cloneCard_) {
    cloneCard_->setSamplePoint(samplePoint);
  }
}

void PaintingInspector::setCloneNotice(const QString& notice) {
  if (cloneCard_) {
    cloneCard_->setNotice(notice);
  }
}

void PaintingInspector::setSpotHealingOptions(const SpotHealingUiOptions& options) {
  if (spotHealingCard_) {
    spotHealingCard_->setOptions(options);
  }
}

void PaintingInspector::setSelectionTransformState(bool active, SelectionTransformMode mode) {
  selTransformActive_ = active;
  if (selectionTransformCard_) {
    selectionTransformCard_->setMode(mode);
  }
  updateVisibleCards();
}

void PaintingInspector::setAiRestorationOptions(const AiRestorationOptions& options) {
  if (aiRestorationCard_) {
    aiRestorationCard_->setOptions(options);
  }
}

void PaintingInspector::setAiSelectionEvaluation(const AiSelectionEvaluation& eval) {
  if (aiRestorationCard_) {
    aiRestorationCard_->setSelectionEvaluation(eval);
  }
}

void PaintingInspector::setAiApiKeyConfigured(bool configured) {
  if (aiRestorationCard_) {
    aiRestorationCard_->setApiKeyConfigured(configured);
  }
}

void PaintingInspector::setAiRunning(bool running) {
  if (aiRestorationCard_) {
    aiRestorationCard_->setRunning(running);
  }
}

void PaintingInspector::setAiFeedbackMessage(const QString& message, bool isError) {
  if (aiRestorationCard_) {
    aiRestorationCard_->setFeedbackMessage(message, isError);
  }
}

void PaintingInspector::setColorAdjustmentStack(
    const ColorAdjustmentStack& stack,
    const QString& preferSelectLayerId) {
  if (colorCalibrationCard_) {
    colorCalibrationCard_->setAdjustmentStack(stack, preferSelectLayerId);
  }
}

void PaintingInspector::setColorCalibrationHistogram(const std::array<int, 256>& histogram) {
  if (colorCalibrationCard_) {
    colorCalibrationCard_->setHistogram(histogram);
  }
}

void PaintingInspector::setColorCalibrationHasImage(bool hasImage) {
  if (colorCalibrationCard_) {
    colorCalibrationCard_->setHasCanvasImage(hasImage);
  }
}

void PaintingInspector::setEyedropperPinMode(bool pinMode) {
  if (colorCalibrationCard_) {
    colorCalibrationCard_->setPinModeActive(pinMode);
  }
  if (eyedropperCard_) {
    eyedropperCard_->setPinMode(pinMode);
  }
}

void PaintingInspector::setEyedropperSampleSize(EyedropperSampleSize size) {
  if (eyedropperCard_) {
    eyedropperCard_->setSampleSize(size);
  }
}

void PaintingInspector::setEyedropperLiveReading(const SampledColorReading& reading) {
  if (eyedropperCard_) {
    eyedropperCard_->setLiveReading(reading);
  }
}

void PaintingInspector::setEyedropperPinCount(int count) {
  if (eyedropperCard_) {
    eyedropperCard_->setPinCount(count);
  }
}

void PaintingInspector::applyResponsiveMetrics(int panelWidth) {
  setFixedWidth(panelWidth);
}

void PaintingInspector::updateVisibleCards() {
  if (selectionTransformCard_) {
    selectionTransformCard_->setVisible(selTransformActive_);
  }
  if (moveCard_) {
    moveCard_->setVisible(!selTransformActive_ && activeTool_ == PaintingActiveTool::Move);
  }
  if (cloneCard_) {
    cloneCard_->setVisible(!selTransformActive_ && activeTool_ == PaintingActiveTool::CloneStamp);
  }
  if (lassoCard_) {
    lassoCard_->setVisible(!selTransformActive_ && activeTool_ == PaintingActiveTool::Lasso);
  }
  if (spotHealingCard_) {
    spotHealingCard_->setVisible(
        !selTransformActive_ && activeTool_ == PaintingActiveTool::SpotHealing);
  }
  if (aiRestorationCard_) {
    aiRestorationCard_->setVisible(
        !selTransformActive_ && activeTool_ == PaintingActiveTool::AiRestoration);
  }
  if (colorCalibrationCard_) {
    colorCalibrationCard_->setVisible(
        !selTransformActive_ && activeTool_ == PaintingActiveTool::ColorCalibration);
  }
  if (eyedropperCard_) {
    eyedropperCard_->setVisible(
        !selTransformActive_ && activeTool_ == PaintingActiveTool::Eyedropper);
  }
}

}  // namespace xuandu
