#include "pages/painting-restoration/PaintingWorkspace.h"

#include <QDir>
#include <QFile>
#include <QFileDialog>
#include <QFileInfo>
#include <QHBoxLayout>
#include <QInputDialog>
#include <QJsonDocument>
#include <QJsonObject>
#include <QKeySequence>
#include <QMessageBox>
#include <QMetaObject>
#include <QMouseEvent>
#include <QPainter>
#include <QPointer>
#include <QResizeEvent>
#include <QShortcut>
#include <QSplitter>
#include <QSplitterHandle>
#include <QStandardPaths>
#include <QThreadPool>
#include <QVBoxLayout>

#include <algorithm>
#include <cmath>
#include <functional>

#include "app/AppTheme.h"
#include "components/AiSettingsDialog.h"
#include "components/ImageProgressDialog.h"
#include "components/TaskProgressRunner.h"
#include "core/ai/QwenImageEditClient.h"
#include "core/config/AiSettings.h"
#include "core/imaging/CloneStampEngine.h"
#include "pages/painting-restoration/BackgroundSaveManager.h"
#include "pages/painting-restoration/PaintingLayoutMetrics.h"
#include "pages/painting-restoration/YunhuaProjectSerializer.h"
#include "pages/painting-restoration/components/ColorCalibrationInfoDialog.h"
#include "pages/painting-restoration/components/ColorRangeDialog.h"
#include "pages/painting-restoration/components/LayerTrackPanel.h"
#include "pages/painting-restoration/components/PaintingCanvas.h"
#include "pages/painting-restoration/components/PaintingInspector.h"
#include "pages/painting-restoration/components/PaintingTools.h"

namespace xuandu {

namespace {

constexpr int kTrackSplitterHandleHeight = 4;

class TrackSplitterHandle : public QSplitterHandle {
 public:
  explicit TrackSplitterHandle(Qt::Orientation orientation, QSplitter* parent)
      : QSplitterHandle(orientation, parent) {
    setCursor(Qt::SizeVerCursor);
    setToolTip(QStringLiteral("拖动调整高度（双击重置）"));
    setAttribute(Qt::WA_Hover, true);
  }

  std::function<void()> onDoubleClick;

 protected:
  void enterEvent(QEnterEvent* event) override {
    hovered_ = true;
    update();
    QSplitterHandle::enterEvent(event);
  }

  void leaveEvent(QEvent* event) override {
    hovered_ = false;
    update();
    QSplitterHandle::leaveEvent(event);
  }

  void mousePressEvent(QMouseEvent* event) override {
    if (event->button() == Qt::LeftButton) {
      pressed_ = true;
      update();
    }
    QSplitterHandle::mousePressEvent(event);
  }

  void mouseReleaseEvent(QMouseEvent* event) override {
    pressed_ = false;
    update();
    QSplitterHandle::mouseReleaseEvent(event);
  }

  void mouseDoubleClickEvent(QMouseEvent* event) override {
    if (event->button() == Qt::LeftButton && onDoubleClick) {
      onDoubleClick();
      event->accept();
      return;
    }
    QSplitterHandle::mouseDoubleClickEvent(event);
  }

  void paintEvent(QPaintEvent* /*event*/) override {
    QPainter painter(this);
    painter.fillRect(rect(), QColor(theme::kColorBgWorkspace));
    if (pressed_ || hovered_) {
      const QColor lineColor = pressed_ ? QColor(0xb0, 0xb0, 0xb0) : QColor(0x7a, 0x7a, 0x7a);
      const int y = (height() - 2) / 2;
      painter.fillRect(0, y, width(), 2, lineColor);
    }
  }

 private:
  bool hovered_ = false;
  bool pressed_ = false;
};

class TrackSplitter : public QSplitter {
 public:
  explicit TrackSplitter(QWidget* parent = nullptr) : QSplitter(Qt::Vertical, parent) {
    setHandleWidth(kTrackSplitterHandleHeight);
    setChildrenCollapsible(false);
  }

  std::function<void()> onResetRequested;

 protected:
  QSplitterHandle* createHandle() override {
    auto* handle = new TrackSplitterHandle(orientation(), this);
    handle->onDoubleClick = [this]() {
      if (onResetRequested) {
        onResetRequested();
      }
    };
    return handle;
  }
};

}  // namespace

PaintingWorkspace::PaintingWorkspace(QWidget* parent) : QWidget(parent) {
  setObjectName(QStringLiteral("paintingWorkspace"));
  setAccessibleName(QStringLiteral("书画修复"));
  setAttribute(Qt::WA_StyledBackground, true);

  buildUi();
  setupBackgroundSaveManager();
  setupShortcuts();
  applyStyleSheet();
  syncMoveOptionsToUi();
  syncLassoOptionsToUi();
  syncCloneOptionsToUi();
  syncSpotHealingOptionsToUi();
  syncAiOptionsToUi();
  syncUiFromDocument(true);
  applyResponsiveLayout(1280, 800);
}

PaintingWorkspace::~PaintingWorkspace() {
  cancelAiRestoration();
  if (backgroundSaver_) {
    backgroundSaver_->waitForIdle();
  }
}

void PaintingWorkspace::setupBackgroundSaveManager() {
  backgroundSaver_ = new BackgroundSaveManager(this);

  connect(
      backgroundSaver_,
      &BackgroundSaveManager::saveStarted,
      this,
      [this](const QString& /*filePath*/, std::uint64_t /*revision*/) {
        savingInBackground_ = true;
        backgroundSaveProgress_ = 0.0;
        backgroundSaveStage_ = QStringLiteral("正在后台保存…");
        emit backgroundSaveStateChanged(true, 0.0, backgroundSaveStage_);
      });

  connect(
      backgroundSaver_,
      &BackgroundSaveManager::saveProgress,
      this,
      [this](const QString& /*filePath*/, const QString& stage, double fraction) {
        savingInBackground_ = true;
        backgroundSaveProgress_ = fraction;
        backgroundSaveStage_ = stage;
        emit backgroundSaveStateChanged(true, fraction, stage);
      });

  connect(
      backgroundSaver_,
      &BackgroundSaveManager::saveSucceeded,
      this,
      [this](
          const QString& filePath,
          std::uint64_t revision,
          bool /*incrementalAppend*/,
          std::uint64_t /*generation*/) {
        currentProjectPath_ = QFileInfo(filePath).absoluteFilePath();
        lastOpenDirectory_ = QFileInfo(currentProjectPath_).absolutePath();
        savedRevision_ = std::max(savedRevision_, revision);
        projectDirty_ = (documentRevision_ != savedRevision_);
        savingInBackground_ = backgroundSaver_->isSaving();
        if (!savingInBackground_) {
          backgroundSaveProgress_ = 1.0;
          backgroundSaveStage_.clear();
        }
        emit projectStateChanged(currentProjectPath_, projectDirty_);
        emit backgroundSaveStateChanged(
            savingInBackground_, backgroundSaveProgress_, backgroundSaveStage_);
      });

  connect(
      backgroundSaver_,
      &BackgroundSaveManager::saveFailed,
      this,
      [this](const QString& /*filePath*/, std::uint64_t /*revision*/, const QString& errorMessage) {
        savingInBackground_ = backgroundSaver_->isSaving();
        if (!savingInBackground_) {
          backgroundSaveProgress_ = 0.0;
          backgroundSaveStage_.clear();
        }
        emit backgroundSaveStateChanged(
            savingInBackground_, backgroundSaveProgress_, backgroundSaveStage_);
        if (isVisible()) {
          QMessageBox::warning(
              this,
              QStringLiteral("保存项目失败"),
              errorMessage.isEmpty() ? QStringLiteral("无法保存该项目文件。") : errorMessage);
        }
      });
}

void PaintingWorkspace::buildUi() {
  auto* rootLayout = new QVBoxLayout(this);
  rootLayout->setContentsMargins(
      kWorkspacePadding, kWorkspacePadding, kWorkspacePadding, kWorkspacePadding);
  rootLayout->setSpacing(0);

  auto* splitter = new TrackSplitter(this);
  splitter->setObjectName(QStringLiteral("paintingVerticalSplitter"));
  splitter->onResetRequested = [this]() { resetTrackPanelHeight(); };
  verticalSplitter_ = splitter;

  topSection_ = new QWidget(verticalSplitter_);
  topSection_->setObjectName(QStringLiteral("paintingTopSection"));
  topSection_->setMinimumHeight(kMinWorkspaceTopHeight);

  auto* topLayout = new QHBoxLayout(topSection_);
  topLayout->setContentsMargins(0, 0, 0, 0);
  topLayout->setSpacing(kWorkspaceGap);

  inspector_ = new PaintingInspector(topSection_);
  canvas_ = new PaintingCanvas(topSection_);
  tools_ = new PaintingTools(topSection_);

  topLayout->addWidget(inspector_);
  topLayout->addWidget(canvas_, 1);
  topLayout->addWidget(tools_);

  trackPanel_ = new LayerTrackPanel(verticalSplitter_);

  verticalSplitter_->addWidget(topSection_);
  verticalSplitter_->addWidget(trackPanel_);
  verticalSplitter_->setStretchFactor(0, 1);
  verticalSplitter_->setStretchFactor(1, 0);

  connect(verticalSplitter_, &QSplitter::splitterMoved, this, &PaintingWorkspace::handleSplitterMoved);

  // Wire navigation, file import, Photoshop layer/group operations, and tool toggling
  connect(tools_, &PaintingTools::backRequested, this, &PaintingWorkspace::backRequested);
  connect(tools_, &PaintingTools::saveProjectRequested, this, &PaintingWorkspace::saveProject);
  connect(tools_, &PaintingTools::saveProjectAsRequested, this, &PaintingWorkspace::saveProjectAs);
  connect(tools_, &PaintingTools::openFileRequested, this, &PaintingWorkspace::openFilesDialog);
  connect(tools_, &PaintingTools::createLayerRequested, this, &PaintingWorkspace::createNewLayer);
  connect(
      tools_, &PaintingTools::duplicateLayerRequested, this, &PaintingWorkspace::duplicateSelection);
  connect(tools_, &PaintingTools::createGroupRequested, this, [this]() {
    createNewGroup(false);
  });
  connect(tools_, &PaintingTools::toggleMoveRequested, this, [this]() {
    toggleTool(PaintingActiveTool::Move);
  });
  connect(tools_, &PaintingTools::toggleLassoRequested, this, [this]() {
    toggleTool(PaintingActiveTool::Lasso);
  });
  connect(tools_, &PaintingTools::toggleCloneStampRequested, this, [this]() {
    toggleTool(PaintingActiveTool::CloneStamp);
  });
  connect(tools_, &PaintingTools::toggleSpotHealingRequested, this, [this]() {
    toggleTool(PaintingActiveTool::SpotHealing);
  });
  connect(tools_, &PaintingTools::toggleAiRestorationRequested, this, [this]() {
    toggleTool(PaintingActiveTool::AiRestoration);
  });
  connect(tools_, &PaintingTools::toggleColorCalibrationRequested, this, [this]() {
    toggleTool(PaintingActiveTool::ColorCalibration);
  });
  connect(tools_, &PaintingTools::toggleEyedropperRequested, this, [this]() {
    toggleTool(PaintingActiveTool::Eyedropper);
  });

  // Wire Inspector Move Tool options & canvas alignment -> Canvas / Document
  connect(inspector_, &PaintingInspector::moveShowTransformChanged, this, [this](bool show) {
    moveOptions_.showTransformControls = show;
    canvas_->setMoveOptions(moveOptions_);
  });
  connect(
      inspector_,
      &PaintingInspector::moveAlignRequested,
      this,
      &PaintingWorkspace::alignActiveContent);

  // Wire Inspector Lasso options & actions -> Canvas / Document
  connect(inspector_, &PaintingInspector::lassoModeChanged, this, [this](LassoSelectionMode mode) {
    lassoOptions_.mode = mode;
    canvas_->setLassoOptions(lassoOptions_);
  });
  connect(inspector_, &PaintingInspector::lassoFeatherChanged, this, [this](int featherPx) {
    lassoOptions_.featherPx = clampLassoFeatherPx(featherPx);
    canvas_->setLassoOptions(lassoOptions_);
  });
  connect(inspector_, &PaintingInspector::lassoAntiAliasChanged, this, [this](bool antiAlias) {
    lassoOptions_.antiAlias = antiAlias;
    canvas_->setLassoOptions(lassoOptions_);
  });
  connect(
      inspector_,
      &PaintingInspector::lassoSelectAllRequested,
      this,
      &PaintingWorkspace::selectAllSelection);
  connect(
      inspector_,
      &PaintingInspector::lassoInvertRequested,
      this,
      &PaintingWorkspace::invertSelection);
  connect(
      inspector_,
      &PaintingInspector::lassoDeselectRequested,
      this,
      &PaintingWorkspace::deselectSelection);
  connect(
      inspector_,
      &PaintingInspector::lassoClearContentRequested,
      this,
      &PaintingWorkspace::clearSelectedPixels);
  connect(
      inspector_,
      &PaintingInspector::lassoLayerViaCopyRequested,
      this,
      &PaintingWorkspace::layerViaCopy);
  connect(
      inspector_,
      &PaintingInspector::lassoLayerViaCutRequested,
      this,
      &PaintingWorkspace::layerViaCut);
  connect(
      inspector_,
      &PaintingInspector::colorRangeRequested,
      this,
      &PaintingWorkspace::openColorRangeDialog);
  connect(
      inspector_,
      &PaintingInspector::transformSelectionRequested,
      this,
      &PaintingWorkspace::beginSelectionTransform);
  connect(
      inspector_,
      &PaintingInspector::selectionTransformModeChanged,
      this,
      &PaintingWorkspace::setSelectionTransformMode);
  connect(inspector_, &PaintingInspector::selectionTransformFlipHRequested, this, [this]() {
    if (canvas_) canvas_->flipSelectionTransformHorizontal();
  });
  connect(inspector_, &PaintingInspector::selectionTransformFlipVRequested, this, [this]() {
    if (canvas_) canvas_->flipSelectionTransformVertical();
  });
  connect(
      inspector_,
      &PaintingInspector::selectionTransformRotate90Requested,
      this,
      [this](bool clockwise) {
        if (canvas_) canvas_->rotateSelectionTransform90(clockwise);
      });
  connect(inspector_, &PaintingInspector::selectionTransformResetRequested, this, [this]() {
    if (canvas_) canvas_->resetSelectionTransform();
  });
  connect(
      inspector_,
      &PaintingInspector::selectionTransformCommitRequested,
      this,
      &PaintingWorkspace::commitSelectionTransform);
  connect(
      inspector_,
      &PaintingInspector::selectionTransformCancelRequested,
      this,
      &PaintingWorkspace::cancelSelectionTransform);

  // Wire Canvas Lasso, Selection Transform & Color Range interaction -> Document
  connect(
      canvas_,
      &PaintingCanvas::lassoPolygonCompleted,
      this,
      &PaintingWorkspace::handleLassoPolygonCompleted);
  connect(
      canvas_,
      &PaintingCanvas::selectionTranslateRequested,
      this,
      &PaintingWorkspace::handleSelectionTranslateRequested);
  connect(
      canvas_,
      &PaintingCanvas::selectionDeselectRequested,
      this,
      &PaintingWorkspace::deselectSelection);
  connect(
      canvas_,
      &PaintingCanvas::selectionTransformCommitted,
      this,
      &PaintingWorkspace::handleSelectionTransformCommitted);
  connect(canvas_, &PaintingCanvas::selectionTransformCancelled, this, [this]() {
    if (inspector_) {
      inspector_->setSelectionTransformState(false, SelectionTransformMode::Distort);
    }
  });
  connect(
      canvas_,
      &PaintingCanvas::selectionTransformModeChanged,
      this,
      [this](SelectionTransformMode mode) {
        if (inspector_) {
          inspector_->setSelectionTransformState(isSelectionTransformActive(), mode);
        }
      });
  connect(
      canvas_,
      &PaintingCanvas::moveContentCommitted,
      this,
      &PaintingWorkspace::moveActiveContent);
  canvas_->setMoveDragLayersProvider([this]() { return document_.buildMoveDragVisualLayers(); });
  connect(
      canvas_,
      &PaintingCanvas::colorRangeSampled,
      this,
      [this](const QPointF& imagePoint, ColorRangeEyedropperMode mode) {
        if (colorRangeDialog_ && colorRangeDialog_->isVisible()) {
          QPointF samplePt = imagePoint;
          if (const PaintingLayerRecord* active = document_.activeLayer();
              active && active->surface && active->surface->isTiled()) {
            const QSize disp = document_.layerCanvasDisplaySize(active->id);
            const QSize ov = active->surface->overviewImage().size();
            if (disp.width() > 0 && disp.height() > 0 && !ov.isEmpty() && disp != ov &&
                static_cast<std::int64_t>(disp.width()) * disp.height() > 64LL * 1024 * 1024) {
              samplePt.setX(imagePoint.x() * static_cast<double>(ov.width()) / disp.width());
              samplePt.setY(imagePoint.y() * static_cast<double>(ov.height()) / disp.height());
            }
          }
          colorRangeDialog_->applySampleFromImage(samplePt, mode);
        }
      });

  // Wire Inspector Spot Healing Brush options -> Canvas
  connect(inspector_, &PaintingInspector::spotHealingSizeChanged, this, [this](int sizePx) {
    spotOptions_.sizePx = clampCloneBrushSize(sizePx);
    canvas_->setSpotHealingOptions(spotOptions_);
  });
  connect(inspector_, &PaintingInspector::spotHealingHardnessChanged, this, [this](int hardness) {
    spotOptions_.hardness = std::clamp(hardness, 0, 100);
    canvas_->setSpotHealingOptions(spotOptions_);
  });
  connect(
      inspector_,
      &PaintingInspector::spotHealingTypeChanged,
      this,
      [this](SpotHealingType type) {
        spotOptions_.type = type;
        canvas_->setSpotHealingOptions(spotOptions_);
      });
  connect(
      inspector_,
      &PaintingInspector::spotHealingSampleAllChanged,
      this,
      [this](bool sampleAll) {
        spotOptions_.sampleAllLayers = sampleAll;
        canvas_->setSpotHealingOptions(spotOptions_);
        refreshCloneSources();
      });

  // Wire Inspector AI Automatic Restoration options & actions
  connect(
      inspector_,
      &PaintingInspector::aiOptionsChanged,
      this,
      [this](const AiRestorationOptions& options) {
        aiOptions_ = options;
        if (inspector_) {
          const bool hasKey = hasApiKeyForModel(aiOptions_.modelId);
          inspector_->setAiApiKeyConfigured(hasKey);
          if (hasKey) {
            inspector_->setAiFeedbackMessage({}, false);
          }
          inspector_->setAiSelectionEvaluation(
              document_.evaluateAiSelection(aiOptions_.contextPaddingPct, aiOptions_.modelId));
        }
      });
  connect(
      inspector_,
      &PaintingInspector::aiStartRestorationRequested,
      this,
      &PaintingWorkspace::startAiRestoration);
  connect(inspector_, &PaintingInspector::aiOpenSettingsRequested, this, [this]() {
    emit aiSettingsRequested();
  });
  connect(inspector_, &PaintingInspector::aiSelectLassoRequested, this, [this]() {
    setActiveTool(PaintingActiveTool::Lasso);
  });

  // Wire Manual Color Calibration & Eyedropper Inspector -> Document / Canvas / Info Panel
  connect(inspector_, &PaintingInspector::calibPreviewEnabledChanged, this, [this](bool enabled) {
    document_.setColorAdjustmentPreviewEnabled(enabled);
    refreshColorCalibrationLutAndSamplers();
  });
  connect(
      inspector_,
      &PaintingInspector::calibAddLayerRequested,
      this,
      [this](ColorAdjustmentType type) {
        const QString newId = document_.addColorAdjustmentLayer(type);
        syncColorCalibrationUi(newId);
        refreshColorCalibrationLutAndSamplers();
        emitHistoryState();
      });
  connect(inspector_, &PaintingInspector::calibCreateStandardStackRequested, this, [this]() {
    document_.loadStandardCalibrationStack();
    syncColorCalibrationUi();
    refreshColorCalibrationLutAndSamplers();
    emitHistoryState();
  });
  connect(
      inspector_,
      &PaintingInspector::calibLayerPreviewed,
      this,
      [this](const ColorAdjustmentLayer& layer) {
        if (document_.previewColorAdjustmentLayer(layer)) {
          refreshColorCalibrationLutAndSamplers();
        }
      });
  connect(
      inspector_,
      &PaintingInspector::calibLayerCommitted,
      this,
      [this](
          const ColorAdjustmentLayer& beforeLayer,
          const ColorAdjustmentLayer& afterLayer,
          const QString& historyLabel) {
        if (document_.commitColorAdjustmentLayer(beforeLayer, afterLayer, historyLabel)) {
          refreshColorCalibrationLutAndSamplers();
          emitHistoryState();
        }
      });
  connect(
      inspector_,
      &PaintingInspector::calibLayerEnabledChanged,
      this,
      [this](const QString& layerId, bool enabled) {
        if (document_.setColorAdjustmentLayerEnabled(layerId, enabled)) {
          syncColorCalibrationUi(layerId);
          refreshColorCalibrationLutAndSamplers();
          emitHistoryState();
        }
      });
  connect(
      inspector_,
      &PaintingInspector::calibLayerMoveRequested,
      this,
      [this](const QString& layerId, int delta) {
        if (document_.moveColorAdjustmentLayer(layerId, delta)) {
          syncColorCalibrationUi(layerId);
          refreshColorCalibrationLutAndSamplers();
          emitHistoryState();
        }
      });
  connect(
      inspector_,
      &PaintingInspector::calibLayerDeleteRequested,
      this,
      [this](const QString& layerId) {
        if (document_.removeColorAdjustmentLayer(layerId)) {
          syncColorCalibrationUi();
          refreshColorCalibrationLutAndSamplers();
          emitHistoryState();
        }
      });
  connect(inspector_, &PaintingInspector::calibClearAllRequested, this, [this]() {
    if (document_.clearColorAdjustments()) {
      syncColorCalibrationUi();
      refreshColorCalibrationLutAndSamplers();
      emitHistoryState();
    }
  });
  connect(
      inspector_,
      &PaintingInspector::calibBakeRequested,
      this,
      &PaintingWorkspace::bakeColorAdjustments);
  connect(
      inspector_,
      &PaintingInspector::calibSavePresetRequested,
      this,
      &PaintingWorkspace::saveColorCalibrationPreset);
  connect(
      inspector_,
      &PaintingInspector::calibLoadPresetRequested,
      this,
      &PaintingWorkspace::loadColorCalibrationPreset);
  connect(
      inspector_,
      &PaintingInspector::calibOpenInfoPanelRequested,
      this,
      &PaintingWorkspace::openColorCalibrationInfoPanel);
  connect(inspector_, &PaintingInspector::eyedropperPinModeChanged, this, [this](bool pinMode) {
    eyedropperPinMode_ = pinMode;
    if (canvas_) {
      canvas_->setEyedropperPinMode(pinMode);
    }
    if (inspector_) {
      inspector_->setEyedropperPinMode(pinMode);
    }
    if (colorCalibrationInfoDialog_) {
      colorCalibrationInfoDialog_->setPinModeActive(pinMode);
    }
  });
  connect(
      inspector_,
      &PaintingInspector::eyedropperSampleSizeChanged,
      this,
      [this](EyedropperSampleSize sz) {
        eyedropperSampleSize_ = sz;
        if (inspector_) {
          inspector_->setEyedropperSampleSize(sz);
        }
        if (colorCalibrationInfoDialog_) {
          colorCalibrationInfoDialog_->setSampleSize(sz);
        }
        refreshColorCalibrationLutAndSamplers();
      });
  connect(inspector_, &PaintingInspector::eyedropperClearPinsRequested, this, [this]() {
    if (!document_.colorSamplers().empty()) {
      document_.clearColorSamplers();
      refreshColorCalibrationLutAndSamplers();
      markDocumentModified();
    }
  });

  // Wire Canvas Eyedropper & Color Sampler pin interactions
  connect(
      canvas_,
      &PaintingCanvas::eyedropperHovered,
      this,
      &PaintingWorkspace::handleEyedropperHovered);
  connect(
      canvas_,
      &PaintingCanvas::eyedropperClicked,
      this,
      &PaintingWorkspace::handleEyedropperClicked);
  connect(
      canvas_,
      &PaintingCanvas::colorSamplerPinMoved,
      this,
      &PaintingWorkspace::handleColorSamplerPinMoved);
  connect(
      canvas_,
      &PaintingCanvas::colorSamplerPinRemoved,
      this,
      &PaintingWorkspace::handleColorSamplerPinRemoved);

  // Wire Inspector Clone Stamp options -> Canvas
  connect(inspector_, &PaintingInspector::cloneSizeChanged, this, [this](int sizePx) {
    cloneOptions_.sizePx = clampCloneBrushSize(sizePx);
    canvas_->setCloneStampOptions(cloneOptions_);
  });
  connect(inspector_, &PaintingInspector::cloneHardnessChanged, this, [this](int hardness) {
    cloneOptions_.hardness = std::clamp(hardness, 0, 100);
    canvas_->setCloneStampOptions(cloneOptions_);
  });
  connect(inspector_, &PaintingInspector::cloneOpacityChanged, this, [this](int opacity) {
    cloneOptions_.opacity = std::clamp(opacity, 1, 100);
    canvas_->setCloneStampOptions(cloneOptions_);
  });
  connect(inspector_, &PaintingInspector::cloneFlowChanged, this, [this](int flow) {
    cloneOptions_.flow = std::clamp(flow, 1, 100);
    canvas_->setCloneStampOptions(cloneOptions_);
  });
  connect(inspector_, &PaintingInspector::cloneAlignedChanged, this, [this](bool aligned) {
    cloneOptions_.aligned = aligned;
    canvas_->setCloneStampOptions(cloneOptions_);
  });
  connect(
      inspector_,
      &PaintingInspector::cloneSampleModeChanged,
      this,
      [this](CloneSampleMode mode) {
        cloneOptions_.sampleMode = mode;
        canvas_->setCloneStampOptions(cloneOptions_);
        inspector_->setCloneNotice({});
        refreshCloneSources();
      });

  // Wire Canvas Clone Stamp feedback & stroke commit
  connect(
      canvas_,
      &PaintingCanvas::cloneSamplePointChanged,
      inspector_,
      &PaintingInspector::setCloneSamplePoint);
  connect(
      canvas_,
      &PaintingCanvas::cloneNoticeChanged,
      inspector_,
      &PaintingInspector::setCloneNotice);
  connect(
      canvas_,
      &PaintingCanvas::cloneStrokePatchCommitted,
      this,
      &PaintingWorkspace::handleCloneStrokePatchCommitted);

  connect(canvas_, &PaintingCanvas::filesDropped, this, &PaintingWorkspace::importFiles);
  connect(
      trackPanel_,
      &LayerTrackPanel::layerSelected,
      this,
      [this](const QString& layerId, bool additive, bool range) {
        document_.selectLayer(layerId, {additive, range});
        syncUiFromDocument(false);
      });
  connect(trackPanel_, &LayerTrackPanel::groupSelected, this, [this](const QString& groupId) {
    document_.selectGroup(groupId);
    syncUiFromDocument(false);
  });
  connect(
      trackPanel_,
      &LayerTrackPanel::layersMoveRequested,
      this,
      &PaintingWorkspace::moveLayers);
  connect(
      trackPanel_,
      &LayerTrackPanel::layersDeleteRequested,
      this,
      &PaintingWorkspace::deleteLayers);
  connect(
      trackPanel_,
      &LayerTrackPanel::duplicateLayersRequested,
      this,
      &PaintingWorkspace::duplicateSelection);
  connect(
      trackPanel_,
      &LayerTrackPanel::layerVisibilityToggled,
      this,
      &PaintingWorkspace::setLayerVisible);
  connect(
      trackPanel_,
      &LayerTrackPanel::layerSoloRequested,
      this,
      &PaintingWorkspace::soloLayerVisibility);
  connect(
      trackPanel_,
      &LayerTrackPanel::layerLockToggled,
      this,
      &PaintingWorkspace::setLayerLocked);
  connect(
      trackPanel_,
      &LayerTrackPanel::layerOpacityChanged,
      this,
      &PaintingWorkspace::setLayerOpacity);
  connect(
      trackPanel_,
      &LayerTrackPanel::layerBlendModeChanged,
      this,
      &PaintingWorkspace::setLayerBlendMode);
  connect(
      trackPanel_,
      &LayerTrackPanel::layerRenameRequested,
      this,
      &PaintingWorkspace::promptRenameLayer);
  connect(
      trackPanel_,
      &LayerTrackPanel::layersArrangeRequested,
      this,
      &PaintingWorkspace::arrangeSelectedLayers);
  connect(trackPanel_, &LayerTrackPanel::groupSelectedLayersRequested, this, [this]() {
    createNewGroup(true);
  });
  connect(
      trackPanel_,
      &LayerTrackPanel::mergeDownOrSelectedRequested,
      this,
      &PaintingWorkspace::mergeDownOrSelected);
  connect(
      trackPanel_,
      &LayerTrackPanel::mergeVisibleRequested,
      this,
      &PaintingWorkspace::mergeVisibleLayers);
  connect(
      trackPanel_,
      &LayerTrackPanel::stampVisibleRequested,
      this,
      &PaintingWorkspace::stampVisibleLayers);
  connect(
      trackPanel_,
      &LayerTrackPanel::flattenImageRequested,
      this,
      &PaintingWorkspace::flattenImage);
  connect(
      trackPanel_,
      &LayerTrackPanel::groupVisibilityToggled,
      this,
      &PaintingWorkspace::setGroupVisible);
  connect(
      trackPanel_,
      &LayerTrackPanel::groupLockToggled,
      this,
      &PaintingWorkspace::setGroupLocked);
  connect(
      trackPanel_,
      &LayerTrackPanel::groupOpacityChanged,
      this,
      &PaintingWorkspace::setGroupOpacity);
  connect(
      trackPanel_,
      &LayerTrackPanel::groupBlendModeChanged,
      this,
      &PaintingWorkspace::setGroupBlendMode);
  connect(
      trackPanel_,
      &LayerTrackPanel::groupRenameRequested,
      this,
      &PaintingWorkspace::promptRenameGroup);
  connect(
      trackPanel_,
      &LayerTrackPanel::groupMoveRequested,
      this,
      &PaintingWorkspace::moveGroup);
  connect(trackPanel_, &LayerTrackPanel::groupCreateLayerRequested, this, [this](const QString& gid) {
    document_.selectGroup(gid);
    createNewLayer();
  });
  connect(trackPanel_, &LayerTrackPanel::groupDuplicateRequested, this, [this](const QString& gid) {
    document_.selectGroup(gid);
    duplicateSelection();
  });
  connect(
      trackPanel_,
      &LayerTrackPanel::groupUngroupRequested,
      this,
      &PaintingWorkspace::ungroupLayers);
  connect(
      trackPanel_,
      &LayerTrackPanel::groupMergeRequested,
      this,
      &PaintingWorkspace::mergeGroup);
  connect(
      trackPanel_,
      &LayerTrackPanel::groupDeleteRequested,
      this,
      &PaintingWorkspace::deleteGroup);

  rootLayout->addWidget(verticalSplitter_, 1);
}

void PaintingWorkspace::setupShortcuts() {
  auto* openShortcut = new QShortcut(QKeySequence::Open, this);
  openShortcut->setContext(Qt::WidgetWithChildrenShortcut);
  connect(openShortcut, &QShortcut::activated, this, &PaintingWorkspace::openFilesDialog);

  auto* saveShortcut = new QShortcut(QKeySequence::Save, this);
  saveShortcut->setContext(Qt::WidgetWithChildrenShortcut);
  connect(saveShortcut, &QShortcut::activated, this, &PaintingWorkspace::saveProject);

  auto* saveAsShortcut = new QShortcut(QKeySequence(Qt::CTRL | Qt::SHIFT | Qt::Key_S), this);
  saveAsShortcut->setContext(Qt::WidgetWithChildrenShortcut);
  connect(saveAsShortcut, &QShortcut::activated, this, &PaintingWorkspace::saveProjectAs);

  auto* exportImgShortcut =
      new QShortcut(QKeySequence(Qt::CTRL | Qt::ALT | Qt::SHIFT | Qt::Key_S), this);
  exportImgShortcut->setContext(Qt::WidgetWithChildrenShortcut);
  connect(exportImgShortcut, &QShortcut::activated, this, &PaintingWorkspace::exportImageDialog);

  // Photoshop standard layer & group shortcuts
  auto* newLayerShortcut = new QShortcut(QKeySequence(Qt::CTRL | Qt::SHIFT | Qt::Key_N), this);
  newLayerShortcut->setContext(Qt::WidgetWithChildrenShortcut);
  connect(newLayerShortcut, &QShortcut::activated, this, &PaintingWorkspace::createNewLayer);

  auto* duplicateShortcut = new QShortcut(QKeySequence(Qt::CTRL | Qt::Key_J), this);
  duplicateShortcut->setContext(Qt::WidgetWithChildrenShortcut);
  connect(duplicateShortcut, &QShortcut::activated, this, [this]() {
    if (document_.hasPixelSelection()) {
      layerViaCopy();
    } else {
      duplicateSelection();
    }
  });

  auto* layerViaCutShortcut = new QShortcut(QKeySequence(Qt::CTRL | Qt::SHIFT | Qt::Key_J), this);
  layerViaCutShortcut->setContext(Qt::WidgetWithChildrenShortcut);
  connect(layerViaCutShortcut, &QShortcut::activated, this, &PaintingWorkspace::layerViaCut);

  auto* selectAllShortcut = new QShortcut(QKeySequence(Qt::CTRL | Qt::Key_A), this);
  selectAllShortcut->setContext(Qt::WidgetWithChildrenShortcut);
  connect(selectAllShortcut, &QShortcut::activated, this, &PaintingWorkspace::selectAllSelection);

  auto* deselectShortcut = new QShortcut(QKeySequence(Qt::CTRL | Qt::Key_D), this);
  deselectShortcut->setContext(Qt::WidgetWithChildrenShortcut);
  connect(deselectShortcut, &QShortcut::activated, this, &PaintingWorkspace::deselectSelection);

  auto* invertSelectionShortcut =
      new QShortcut(QKeySequence(Qt::CTRL | Qt::SHIFT | Qt::Key_I), this);
  invertSelectionShortcut->setContext(Qt::WidgetWithChildrenShortcut);
  connect(
      invertSelectionShortcut, &QShortcut::activated, this, &PaintingWorkspace::invertSelection);

  auto* deleteSelectionShortcut = new QShortcut(QKeySequence(Qt::Key_Delete), this);
  deleteSelectionShortcut->setContext(Qt::WidgetWithChildrenShortcut);
  connect(
      deleteSelectionShortcut, &QShortcut::activated, this, &PaintingWorkspace::clearSelectedPixels);

  auto* backspaceSelectionShortcut = new QShortcut(QKeySequence(Qt::Key_Backspace), this);
  backspaceSelectionShortcut->setContext(Qt::WidgetWithChildrenShortcut);
  connect(
      backspaceSelectionShortcut,
      &QShortcut::activated,
      this,
      &PaintingWorkspace::clearSelectedPixels);

  auto* groupLayersShortcut = new QShortcut(QKeySequence(Qt::CTRL | Qt::Key_G), this);
  groupLayersShortcut->setContext(Qt::WidgetWithChildrenShortcut);
  connect(groupLayersShortcut, &QShortcut::activated, this, [this]() {
    createNewGroup(true);
  });

  auto* ungroupShortcut = new QShortcut(QKeySequence(Qt::CTRL | Qt::SHIFT | Qt::Key_G), this);
  ungroupShortcut->setContext(Qt::WidgetWithChildrenShortcut);
  connect(ungroupShortcut, &QShortcut::activated, this, &PaintingWorkspace::ungroupActive);

  auto* mergeDownShortcut = new QShortcut(QKeySequence(Qt::CTRL | Qt::Key_E), this);
  mergeDownShortcut->setContext(Qt::WidgetWithChildrenShortcut);
  connect(mergeDownShortcut, &QShortcut::activated, this, &PaintingWorkspace::mergeDownOrSelected);

  auto* mergeVisibleShortcut = new QShortcut(QKeySequence(Qt::CTRL | Qt::SHIFT | Qt::Key_E), this);
  mergeVisibleShortcut->setContext(Qt::WidgetWithChildrenShortcut);
  connect(mergeVisibleShortcut, &QShortcut::activated, this, &PaintingWorkspace::mergeVisibleLayers);

  auto* stampVisibleShortcut =
      new QShortcut(QKeySequence(Qt::CTRL | Qt::ALT | Qt::SHIFT | Qt::Key_E), this);
  stampVisibleShortcut->setContext(Qt::WidgetWithChildrenShortcut);
  connect(stampVisibleShortcut, &QShortcut::activated, this, &PaintingWorkspace::stampVisibleLayers);

  auto* stepForwardShortcut = new QShortcut(QKeySequence(Qt::CTRL | Qt::Key_BracketRight), this);
  stepForwardShortcut->setContext(Qt::WidgetWithChildrenShortcut);
  connect(stepForwardShortcut, &QShortcut::activated, this, [this]() {
    arrangeSelectedLayers(LayerArrangeAction::StepForward);
  });

  auto* stepBackwardShortcut = new QShortcut(QKeySequence(Qt::CTRL | Qt::Key_BracketLeft), this);
  stepBackwardShortcut->setContext(Qt::WidgetWithChildrenShortcut);
  connect(stepBackwardShortcut, &QShortcut::activated, this, [this]() {
    arrangeSelectedLayers(LayerArrangeAction::StepBackward);
  });

  auto* bringFrontShortcut =
      new QShortcut(QKeySequence(Qt::CTRL | Qt::SHIFT | Qt::Key_BracketRight), this);
  bringFrontShortcut->setContext(Qt::WidgetWithChildrenShortcut);
  connect(bringFrontShortcut, &QShortcut::activated, this, [this]() {
    arrangeSelectedLayers(LayerArrangeAction::BringToFront);
  });

  auto* sendBackShortcut =
      new QShortcut(QKeySequence(Qt::CTRL | Qt::SHIFT | Qt::Key_BracketLeft), this);
  sendBackShortcut->setContext(Qt::WidgetWithChildrenShortcut);
  connect(sendBackShortcut, &QShortcut::activated, this, [this]() {
    arrangeSelectedLayers(LayerArrangeAction::SendToBack);
  });

  // Photoshop tool & Clone Stamp brush shortcuts
  auto* moveShortcut = new QShortcut(QKeySequence(Qt::Key_V), this);
  moveShortcut->setContext(Qt::WidgetWithChildrenShortcut);
  connect(moveShortcut, &QShortcut::activated, this, [this]() {
    toggleTool(PaintingActiveTool::Move);
  });

  auto* lassoShortcut = new QShortcut(QKeySequence(Qt::Key_L), this);
  lassoShortcut->setContext(Qt::WidgetWithChildrenShortcut);
  connect(lassoShortcut, &QShortcut::activated, this, [this]() {
    toggleTool(PaintingActiveTool::Lasso);
  });

  auto* cloneShortcut = new QShortcut(QKeySequence(Qt::Key_S), this);
  cloneShortcut->setContext(Qt::WidgetWithChildrenShortcut);
  connect(cloneShortcut, &QShortcut::activated, this, [this]() {
    toggleTool(PaintingActiveTool::CloneStamp);
  });

  auto* spotHealingShortcut = new QShortcut(QKeySequence(Qt::Key_J), this);
  spotHealingShortcut->setContext(Qt::WidgetWithChildrenShortcut);
  connect(spotHealingShortcut, &QShortcut::activated, this, [this]() {
    toggleTool(PaintingActiveTool::SpotHealing);
  });

  auto* eyedropperShortcut = new QShortcut(QKeySequence(Qt::Key_I), this);
  eyedropperShortcut->setContext(Qt::WidgetWithChildrenShortcut);
  connect(eyedropperShortcut, &QShortcut::activated, this, [this]() {
    toggleTool(PaintingActiveTool::Eyedropper);
  });

  auto* brushSmallerShortcut = new QShortcut(QKeySequence(Qt::Key_BracketLeft), this);
  brushSmallerShortcut->setContext(Qt::WidgetWithChildrenShortcut);
  connect(brushSmallerShortcut, &QShortcut::activated, this, [this]() {
    if (activeTool_ == PaintingActiveTool::CloneStamp) {
      stepCloneBrushSize(false);
    } else if (activeTool_ == PaintingActiveTool::SpotHealing) {
      stepSpotBrushSize(false);
    }
  });

  auto* brushLargerShortcut = new QShortcut(QKeySequence(Qt::Key_BracketRight), this);
  brushLargerShortcut->setContext(Qt::WidgetWithChildrenShortcut);
  connect(brushLargerShortcut, &QShortcut::activated, this, [this]() {
    if (activeTool_ == PaintingActiveTool::CloneStamp) {
      stepCloneBrushSize(true);
    } else if (activeTool_ == PaintingActiveTool::SpotHealing) {
      stepSpotBrushSize(true);
    }
  });

  auto* hardnessDownShortcut =
      new QShortcut(QKeySequence(Qt::SHIFT | Qt::Key_BracketLeft), this);
  hardnessDownShortcut->setContext(Qt::WidgetWithChildrenShortcut);
  connect(hardnessDownShortcut, &QShortcut::activated, this, [this]() {
    if (activeTool_ == PaintingActiveTool::CloneStamp) {
      stepCloneBrushHardness(false);
    } else if (activeTool_ == PaintingActiveTool::SpotHealing) {
      stepSpotBrushHardness(false);
    }
  });

  auto* hardnessUpShortcut =
      new QShortcut(QKeySequence(Qt::SHIFT | Qt::Key_BracketRight), this);
  hardnessUpShortcut->setContext(Qt::WidgetWithChildrenShortcut);
  connect(hardnessUpShortcut, &QShortcut::activated, this, [this]() {
    if (activeTool_ == PaintingActiveTool::CloneStamp) {
      stepCloneBrushHardness(true);
    } else if (activeTool_ == PaintingActiveTool::SpotHealing) {
      stepSpotBrushHardness(true);
    }
  });

  // Viewport camera shortcuts
  auto* fitShortcut = new QShortcut(QKeySequence(Qt::CTRL | Qt::Key_0), this);
  fitShortcut->setContext(Qt::WidgetWithChildrenShortcut);
  connect(fitShortcut, &QShortcut::activated, canvas_, &PaintingCanvas::fitToScreen);

  auto* actualShortcut = new QShortcut(QKeySequence(Qt::CTRL | Qt::Key_1), this);
  actualShortcut->setContext(Qt::WidgetWithChildrenShortcut);
  connect(actualShortcut, &QShortcut::activated, canvas_, &PaintingCanvas::zoomToActualPixels);

  auto* zoomInShortcut = new QShortcut(QKeySequence(Qt::CTRL | Qt::Key_Equal), this);
  zoomInShortcut->setContext(Qt::WidgetWithChildrenShortcut);
  connect(zoomInShortcut, &QShortcut::activated, this, [this]() {
    canvas_->zoomByFactor(1.25);
  });

  auto* zoomOutShortcut = new QShortcut(QKeySequence(Qt::CTRL | Qt::Key_Minus), this);
  zoomOutShortcut->setContext(Qt::WidgetWithChildrenShortcut);
  connect(zoomOutShortcut, &QShortcut::activated, this, [this]() {
    canvas_->zoomByFactor(1.0 / 1.25);
  });
}

void PaintingWorkspace::applyStyleSheet() {
  const QString qss = QStringLiteral(
      "QWidget#paintingWorkspace, QWidget#paintingTopSection, QSplitter#paintingVerticalSplitter {"
      "  background-color: %1;"
      "  color: %2;"
      "}")
                          .arg(QString::fromLatin1(theme::kColorBgWorkspace))
                          .arg(QString::fromLatin1(theme::kColorTextPrimary));
  setStyleSheet(qss);
}

void PaintingWorkspace::setActiveTool(PaintingActiveTool tool) {
  if (activeTool_ == tool) {
    return;
  }
  activeTool_ = tool;
  if (tools_) {
    tools_->setActiveTool(tool);
  }
  if (inspector_) {
    inspector_->setActiveTool(tool);
    inspector_->setCloneNotice({});
  }
  if (canvas_) {
    const bool moveActive = (tool == PaintingActiveTool::Move);
    const bool cloneActive = (tool == PaintingActiveTool::CloneStamp);
    const bool lassoActive =
        (tool == PaintingActiveTool::Lasso || tool == PaintingActiveTool::AiRestoration);
    const bool spotActive = (tool == PaintingActiveTool::SpotHealing);
    const bool eyedropperActive =
        (tool == PaintingActiveTool::Eyedropper || tool == PaintingActiveTool::ColorCalibration);
    canvas_->setMoveActive(moveActive);
    canvas_->setCloneStampActive(cloneActive);
    canvas_->setLassoActive(lassoActive);
    canvas_->setSpotHealingActive(spotActive);
    canvas_->setEyedropperActive(eyedropperActive);
    canvas_->setEyedropperPinMode(eyedropperPinMode_);
    if (cloneActive || spotActive) {
      refreshCloneSources();
    }
  }
  if (tool == PaintingActiveTool::AiRestoration) {
    refreshAiSettingsState();
  }
  if (tool == PaintingActiveTool::ColorCalibration || tool == PaintingActiveTool::Eyedropper) {
    syncColorCalibrationUi();
    refreshColorCalibrationLutAndSamplers();
  }
  applyResponsiveLayout(width(), height());
}

bool PaintingWorkspace::runBusyTask(
    const QString& title,
    const QString& item,
    const QString& initialStage,
    double initialFraction,
    const std::function<void(const std::function<void(const QString&, double)>& report)>& work) {
  if (isBusy()) {
    return false;
  }
  busy_ = true;
  struct BusyGuard {
    bool& flag;
    ~BusyGuard() { flag = false; }
  } guard{busy_};

  TaskProgressConfig cfg;
  cfg.title = title;
  cfg.item = item;
  cfg.initialStage = initialStage;
  cfg.initialFraction = initialFraction;
  cfg.showDelayMs = 120;
  runTaskWithProgress(this, cfg, work);
  return true;
}

void PaintingWorkspace::createNewLayer() {
  if (isBusy()) {
    return;
  }
  if (document_.createNewLayer() != nullptr) {
    syncUiFromDocument(true);
    emitHistoryState();
  }
}

void PaintingWorkspace::duplicateSelection() {
  if (isBusy()) {
    return;
  }
  if (document_.duplicateSelection()) {
    syncUiFromDocument(true);
    emitHistoryState();
  }
}

void PaintingWorkspace::createNewGroup(bool groupSelectedLayers) {
  if (isBusy()) {
    return;
  }
  if (document_.createNewGroup(groupSelectedLayers) != nullptr) {
    syncUiFromDocument(true);
    emitHistoryState();
  }
}

void PaintingWorkspace::moveLayers(
    const std::vector<QString>& layerIds,
    const QString& targetGroupId,
    int targetIndex) {
  if (isBusy()) {
    return;
  }
  if (document_.moveLayers(layerIds, targetGroupId, targetIndex)) {
    syncUiFromDocument(true);
    emitHistoryState();
  }
}

void PaintingWorkspace::deleteLayers(const std::vector<QString>& layerIds) {
  if (isBusy()) {
    return;
  }
  closeColorRangeSession();
  if (document_.deleteLayers(layerIds)) {
    syncUiFromDocument(true);
    emitHistoryState();
  }
}

void PaintingWorkspace::selectAllSelection() {
  if (isBusy()) {
    return;
  }
  bool ok = false;
  runBusyTask(
      QStringLiteral("全选"),
      QStringLiteral("正在生成全画布选区"),
      QStringLiteral("正在分配选区蒙版..."),
      -1.0,
      [&](const TaskProgressCallback&) { ok = document_.selectAllSelection(); });
  if (ok) {
    syncUiFromDocument(false);
    emitHistoryState();
  }
}

void PaintingWorkspace::deselectSelection() {
  if (isBusy()) {
    return;
  }
  bool ok = false;
  if (document_.hasFloatingSelection()) {
    runBusyTask(
        QStringLiteral("取消选区"),
        QStringLiteral("正在合并浮动选区像素"),
        QStringLiteral("正在写入图层并更新金字塔..."),
        -1.0,
        [&](const TaskProgressCallback&) { ok = document_.clearPixelSelection(); });
  } else {
    ok = document_.clearPixelSelection();
  }
  if (ok) {
    syncUiFromDocument(false);
    emitHistoryState();
  }
}

void PaintingWorkspace::invertSelection() {
  if (isBusy()) {
    return;
  }
  bool ok = false;
  runBusyTask(
      QStringLiteral("反选"),
      QStringLiteral("正在计算反向选区"),
      QStringLiteral("正在反转选区蒙版..."),
      -1.0,
      [&](const TaskProgressCallback&) { ok = document_.invertPixelSelection(); });
  if (ok) {
    syncUiFromDocument(false);
    emitHistoryState();
  }
}

void PaintingWorkspace::clearSelectedPixels() {
  if (isBusy()) {
    return;
  }
  bool ok = false;
  runBusyTask(
      QStringLiteral("清除选区内容"),
      QStringLiteral("正在清除所选区域像素"),
      QStringLiteral("正在读写图像区域..."),
      -1.0,
      [&](const TaskProgressCallback&) { ok = document_.clearSelectedPixels(); });
  if (ok) {
    syncUiFromDocument(true);
    emitHistoryState();
  }
}

void PaintingWorkspace::layerViaCopy() {
  if (isBusy()) {
    return;
  }
  bool ok = false;
  runBusyTask(
      QStringLiteral("通过拷贝的图层"),
      QStringLiteral("正在提取选区内容并新建图层"),
      QStringLiteral("正在复制所选像素..."),
      -1.0,
      [&](const TaskProgressCallback&) { ok = (document_.layerViaSelection(false) != nullptr); });
  if (ok) {
    syncUiFromDocument(true);
    emitHistoryState();
  }
}

void PaintingWorkspace::layerViaCut() {
  if (isBusy()) {
    return;
  }
  bool ok = false;
  runBusyTask(
      QStringLiteral("通过剪切的图层"),
      QStringLiteral("正在剪切选区内容并新建图层"),
      QStringLiteral("正在剪切像素并更新原图层..."),
      -1.0,
      [&](const TaskProgressCallback&) { ok = (document_.layerViaSelection(true) != nullptr); });
  if (ok) {
    syncUiFromDocument(true);
    emitHistoryState();
  }
}

void PaintingWorkspace::beginSelectionTransform(SelectionTransformMode mode) {
  if (isBusy() || !canvas_ || !document_.hasPixelSelection()) {
    return;
  }
  closeColorRangeSession();
  canvas_->beginSelectionTransform(mode);
  if (inspector_) {
    inspector_->setSelectionTransformState(canvas_->isSelectionTransformActive(), mode);
  }
}

void PaintingWorkspace::setSelectionTransformMode(SelectionTransformMode mode) {
  if (!canvas_ || !canvas_->isSelectionTransformActive()) {
    return;
  }
  canvas_->setSelectionTransformMode(mode);
  if (inspector_) {
    inspector_->setSelectionTransformState(true, mode);
  }
}

void PaintingWorkspace::commitSelectionTransform() {
  if (canvas_ && canvas_->isSelectionTransformActive()) {
    canvas_->commitSelectionTransform();
  }
}

void PaintingWorkspace::cancelSelectionTransform() {
  if (canvas_ && canvas_->isSelectionTransformActive()) {
    canvas_->cancelSelectionTransform();
  }
  if (inspector_) {
    inspector_->setSelectionTransformState(false, SelectionTransformMode::Distort);
  }
}

bool PaintingWorkspace::isSelectionTransformActive() const {
  return canvas_ != nullptr && canvas_->isSelectionTransformActive();
}

void PaintingWorkspace::handleSelectionTransformCommitted(
    const std::array<QPointF, 4>& destQuad) {
  if (inspector_) {
    inspector_->setSelectionTransformState(false, SelectionTransformMode::Distort);
  }
  if (isBusy()) {
    return;
  }
  bool ok = false;
  runBusyTask(
      QStringLiteral("变换选区"),
      QStringLiteral("正在应用选区扭曲变形"),
      QStringLiteral("正在执行透视重采样..."),
      -1.0,
      [&](const TaskProgressCallback&) { ok = document_.transformPixelSelection(destQuad); });
  if (ok) {
    syncUiFromDocument(false);
    emitHistoryState();
  }
}

bool PaintingWorkspace::canOpenColorRange() const {
  if (isBusy()) {
    return false;
  }
  const PaintingLayerRecord* active = document_.activeLayer();
  return active != nullptr && active->surface != nullptr && active->surface->isValid();
}

void PaintingWorkspace::openColorRangeDialog() {
  if (!canOpenColorRange()) {
    return;
  }
  const PaintingLayerRecord* active = document_.activeLayer();
  if (!colorRangeDialog_) {
    colorRangeDialog_ = new ColorRangeDialog(this);
    connect(
        colorRangeDialog_,
        &ColorRangeDialog::previewImageUpdated,
        canvas_,
        &PaintingCanvas::setColorRangePreviewImage);
    connect(
        colorRangeDialog_,
        &ColorRangeDialog::eyedropperModeChanged,
        this,
        [this](ColorRangeEyedropperMode mode) {
          if (canvas_ && colorRangeDialog_ && colorRangeDialog_->isVisible()) {
            canvas_->setColorRangeSampling(true, mode);
          }
        });
    connect(
        colorRangeDialog_,
        &ColorRangeDialog::sampledColorChanged,
        this,
        [this](const QColor& color) {
          if (tools_) {
            tools_->setSelectedColor(color);
          }
        });
    connect(
        colorRangeDialog_,
        &ColorRangeDialog::colorRangeAccepted,
        this,
        [this](const ColorRangeParams& params) {
          closeColorRangeSession();
          applyColorRangeSelection(params);
        });
    connect(colorRangeDialog_, &ColorRangeDialog::colorRangeCancelled, this, [this]() {
      closeColorRangeSession();
    });
  }

  const QString activeId = active->id;
  QImage targetImg;
  runBusyTask(
      QStringLiteral("色彩范围"),
      QStringLiteral("正在准备色彩采样视图"),
      QStringLiteral("正在读取图层图像数据..."),
      -1.0,
      [&](const TaskProgressCallback&) { targetImg = document_.buildLayerTargetImage(activeId); });
  colorRangeDialog_->setSourceImage(targetImg);
  if (canvas_) {
    canvas_->setColorRangeSampling(true, colorRangeDialog_->eyedropperMode());
  }
  colorRangeDialog_->show();
  colorRangeDialog_->raise();
  colorRangeDialog_->activateWindow();
}

bool PaintingWorkspace::applyColorRangeSelection(const ColorRangeParams& params) {
  if (isBusy()) {
    return false;
  }
  if (tools_ && !params.samples.empty() && params.samples.back().color.isValid()) {
    tools_->setSelectedColor(params.samples.back().color);
  }
  bool ok = false;
  runBusyTask(
      QStringLiteral("色彩范围"),
      QStringLiteral("正在计算色彩选区"),
      QStringLiteral("正在准备图像色彩数据..."),
      0.08,
      [&](const TaskProgressCallback& report) {
        ok = document_.applyColorRangeSelection(params, report);
      });
  if (ok) {
    syncUiFromDocument(false);
    emitHistoryState();
    return true;
  }
  return false;
}

void PaintingWorkspace::closeColorRangeSession() {
  if (canvas_) {
    canvas_->setColorRangeSampling(false);
    canvas_->setColorRangePreviewImage({});
  }
}

void PaintingWorkspace::refreshAiSettingsState() {
  if (inspector_) {
    const bool hasKey = hasApiKeyForModel(aiOptions_.modelId);
    inspector_->setAiApiKeyConfigured(hasKey);
    if (hasKey) {
      inspector_->setAiFeedbackMessage({}, false);
    }
    inspector_->setAiSelectionEvaluation(
        document_.evaluateAiSelection(aiOptions_.contextPaddingPct, aiOptions_.modelId));
  }
}

void PaintingWorkspace::startAiRestoration() {
  if (isBusy()) {
    return;
  }

  const AiModelSpec* modelSpec = findAiModelSpec(aiOptions_.modelId);
  const AiProvider targetProvider =
      modelSpec ? modelSpec->provider : AiProvider::QwenDashScope;
  const QString targetProviderLabel = providerDisplayName(targetProvider);

  AiSettings settings = loadAiSettings();
  if (apiKeyForProvider(settings, targetProvider).isEmpty()) {
    AiSettingsDialog dialog(window());
    if (dialog.exec() != QDialog::Accepted) {
      refreshAiSettingsState();
      return;
    }
    refreshAiSettingsState();
    settings = loadAiSettings();
    if (apiKeyForProvider(settings, targetProvider).isEmpty()) {
      if (inspector_) {
        inspector_->setAiFeedbackMessage(
            QStringLiteral("未填写 %1 API Key，无法发起 AI 修复。").arg(targetProviderLabel), true);
      }
      return;
    }
  }

  const PaintingLayerRecord* active = document_.activeLayer();
  if (!active || !active->surface || !active->surface->isValid()) {
    if (inspector_) {
      inspector_->setAiFeedbackMessage(QStringLiteral("请先打开一幅有效的书画图像。"), true);
    }
    return;
  }

  const AiSelectionEvaluation eval =
      document_.evaluateAiSelection(aiOptions_.contextPaddingPct, aiOptions_.modelId);
  if (!eval.canRun()) {
    if (inspector_) {
      inspector_->setAiSelectionEvaluation(eval);
      inspector_->setAiFeedbackMessage(eval.statusText, true);
    }
    return;
  }

  if (inspector_) {
    inspector_->setAiFeedbackMessage({}, false);
  }

  PreparedAiRestorationJob job;
  QString prepError;
  runBusyTask(
      QStringLiteral("AI 自动修复"),
      QString{},
      QStringLiteral("正在准备修复图像…"),
      -1.0,
      [&](const TaskProgressCallback&) {
        job = document_.prepareAiRestorationJob(aiOptions_, &prepError);
      });

  if (!job.isValid()) {
    const QString errMsg =
        prepError.isEmpty() ? QStringLiteral("准备 AI 修复数据失败。") : prepError;
    if (inspector_) {
      inspector_->setAiFeedbackMessage(errMsg, true);
    }
    return;
  }

  if (!aiClient_) {
    aiClient_ = new QwenImageEditClient(this);
    connect(
        aiClient_,
        &QwenImageEditClient::progressChanged,
        this,
        [this](const QString& stage, double /*fraction*/) {
          if (aiProgressDialog_) {
            aiProgressDialog_->setProgress(
                QStringLiteral("AI 自动修复"), QString{}, stage, -1.0);
          }
        });
    connect(
        aiClient_,
        &QwenImageEditClient::finished,
        this,
        &PaintingWorkspace::handleAiClientFinished);
    connect(
        aiClient_,
        &QwenImageEditClient::failed,
        this,
        &PaintingWorkspace::handleAiClientFailed);
  }

  pendingAiTargetLayerId_ = active->id;
  pendingAiJob_ = std::move(job);
  aiRunning_ = true;
  if (inspector_) {
    inspector_->setAiRunning(true);
  }
  emitHistoryState();

  QWidget* modalHost = window();
  if (modalHost && modalHost->isVisible()) {
    if (!aiProgressDialog_) {
      aiProgressDialog_ = new ImageProgressDialog(modalHost);
      connect(
          aiProgressDialog_,
          &ImageProgressDialog::cancelRequested,
          this,
          &PaintingWorkspace::cancelAiRestoration);
    }
    aiProgressDialog_->setCancellable(true);
    aiProgressDialog_->setProgress(
        QStringLiteral("AI 自动修复"),
        QString{},
        QStringLiteral("正在进行自动修复…"),
        -1.0);
    aiProgressDialog_->show();
    aiProgressDialog_->raise();
  }

  QwenImageEditRequest req;
  req.provider = pendingAiJob_.provider;
  req.endpointUrl = endpointForProvider(settings, pendingAiJob_.provider);
  req.apiKey = apiKeyForProvider(settings, pendingAiJob_.provider);
  req.modelId = pendingAiJob_.modelId;
  req.primaryImageDataUri = pendingAiJob_.primaryDataUri;
  req.prompt = pendingAiJob_.effectivePrompt;
  req.sizeParam = pendingAiJob_.sizeParam;
  aiClient_->startEdit(req);
}

void PaintingWorkspace::cancelAiRestoration() {
  if (aiClient_ && aiClient_->isRunning()) {
    aiClient_->cancel();
  }
}

void PaintingWorkspace::finishAiProgressDialog() {
  if (aiProgressDialog_) {
    aiProgressDialog_->hide();
    aiProgressDialog_->deleteLater();
    aiProgressDialog_ = nullptr;
  }
}

void PaintingWorkspace::handleAiClientFinished(
    const QImage& restoredImage,
    const QString& /*requestId*/) {
  finishAiProgressDialog();
  aiRunning_ = false;
  if (inspector_) {
    inspector_->setAiRunning(false);
  }

  const PreparedAiRestorationJob job = std::move(pendingAiJob_);
  const QString targetLayerId = pendingAiTargetLayerId_;
  pendingAiJob_ = {};
  pendingAiTargetLayerId_.clear();

  QString composeError;
  bool committed = false;

  runBusyTask(
      QStringLiteral("AI 自动修复"),
      QString{},
      QStringLiteral("正在应用修复结果…"),
      -1.0,
      [&](const TaskProgressCallback&) {
        const ComposedAiRestorationPatch composed =
            composeAiRestorationPatch(job, restoredImage, &composeError);
        if (!composed.isValid()) {
          return;
        }
        committed = document_.commitAiRestoredPatch(targetLayerId, composed);
        if (!committed) {
          composeError = QStringLiteral("无法将 AI 修复结果应用到当前图层。");
        }
      });

  if (committed) {
    syncUiFromDocument(true);
    emitHistoryState();
    if (inspector_) {
      inspector_->setAiFeedbackMessage(
          QStringLiteral("AI 修复完成，已应用到当前图层（可按 Ctrl+Z 撤销）。"), false);
    }
  } else {
    emitHistoryState();
    const QString errMsg =
        composeError.isEmpty() ? QStringLiteral("合成 AI 修复结果失败。") : composeError;
    if (inspector_) {
      inspector_->setAiFeedbackMessage(errMsg, true);
    }
    if (isVisible()) {
      QMessageBox::warning(this, QStringLiteral("AI 自动修复"), errMsg);
    }
  }
}

void PaintingWorkspace::handleAiClientFailed(const QString& errorMessage, bool cancelled) {
  finishAiProgressDialog();
  aiRunning_ = false;
  pendingAiJob_ = {};
  pendingAiTargetLayerId_.clear();
  if (inspector_) {
    inspector_->setAiRunning(false);
    if (cancelled) {
      inspector_->setAiFeedbackMessage(QStringLiteral("已取消 AI 修复任务。"), false);
    } else {
      inspector_->setAiFeedbackMessage(errorMessage, true);
    }
  }
  emitHistoryState();
  if (!cancelled && isVisible()) {
    QMessageBox::warning(this, QStringLiteral("AI 自动修复失败"), errorMessage);
  }
}

void PaintingWorkspace::moveActiveContent(int dx, int dy, bool duplicate) {
  if (isBusy()) {
    return;
  }
  bool ok = false;
  if (document_.hasPixelSelection() || document_.hasFloatingSelection()) {
    runBusyTask(
        duplicate ? QStringLiteral("复制并移动选区") : QStringLiteral("移动选区内容"),
        QStringLiteral("正在更新选区像素"),
        QStringLiteral("正在读写图层分块..."),
        -1.0,
        [&](const TaskProgressCallback&) { ok = document_.moveActiveContent(dx, dy, duplicate); });
  } else {
    ok = document_.moveActiveContent(dx, dy, duplicate);
  }
  if (ok) {
    syncUiFromDocument(true);
    emitHistoryState();
  }
}

void PaintingWorkspace::alignActiveContent(MoveAlignMode mode) {
  if (isBusy()) {
    return;
  }
  bool ok = false;
  if (document_.hasPixelSelection() || document_.hasFloatingSelection()) {
    runBusyTask(
        QStringLiteral("对齐内容"),
        QStringLiteral("正在对齐选区像素"),
        QStringLiteral("正在读写图层分块..."),
        -1.0,
        [&](const TaskProgressCallback&) { ok = document_.alignActiveContent(mode); });
  } else {
    ok = document_.alignActiveContent(mode);
  }
  if (ok) {
    syncUiFromDocument(true);
    emitHistoryState();
  }
}

void PaintingWorkspace::syncMoveOptionsToUi() {
  if (inspector_) {
    inspector_->setMoveToolOptions(moveOptions_);
  }
  if (canvas_) {
    canvas_->setMoveOptions(moveOptions_);
  }
}

void PaintingWorkspace::stepCloneBrushSize(bool increase) {
  cloneOptions_.sizePx = xuandu::stepCloneBrushSize(cloneOptions_.sizePx, increase);
  syncCloneOptionsToUi();
}

void PaintingWorkspace::stepCloneBrushHardness(bool increase) {
  cloneOptions_.hardness = xuandu::stepCloneBrushHardness(cloneOptions_.hardness, increase);
  syncCloneOptionsToUi();
}

void PaintingWorkspace::stepSpotBrushSize(bool increase) {
  spotOptions_.sizePx = xuandu::stepCloneBrushSize(spotOptions_.sizePx, increase);
  syncSpotHealingOptionsToUi();
}

void PaintingWorkspace::stepSpotBrushHardness(bool increase) {
  spotOptions_.hardness = xuandu::stepCloneBrushHardness(spotOptions_.hardness, increase);
  syncSpotHealingOptionsToUi();
}

void PaintingWorkspace::undo() {
  if (isBusy()) {
    return;
  }
  if (document_.undo()) {
    syncUiFromDocument(true);
    emitHistoryState();
  }
}

void PaintingWorkspace::redo() {
  if (isBusy()) {
    return;
  }
  if (document_.redo()) {
    syncUiFromDocument(true);
    emitHistoryState();
  }
}

void PaintingWorkspace::openFilesDialog() {
  if (isBusy()) {
    return;
  }

  const QStringList selectedPaths = QFileDialog::getOpenFileNames(
      this,
      QStringLiteral("打开书画图像"),
      lastOpenDirectory_,
      supportedImageFileDialogFilter());

  if (selectedPaths.isEmpty()) {
    return;
  }

  lastOpenDirectory_ = QFileInfo(selectedPaths.front()).absolutePath();
  importFiles(selectedPaths);
}

void PaintingWorkspace::importFiles(const QStringList& filePaths) {
  if (isBusy() || filePaths.isEmpty()) {
    return;
  }
  if (filePaths.size() == 1 &&
      filePaths.front().endsWith(QString::fromLatin1(kYunhuaFileExtension), Qt::CaseInsensitive)) {
    openProjectFile(filePaths.front(), true);
    return;
  }

  importing_ = true;
  suppressDirtyOnNextHistoryEmit_ = true;
  emitHistoryState();
  if (tools_) {
    tools_->setImporting(true);
    tools_->setImportError({});
  }

  if (isVisible()) {
    if (!progressDialog_) {
      progressDialog_ = new ImageProgressDialog(this);
    }
    const QString firstLabel = QFileInfo(filePaths.front()).fileName();
    progressDialog_->setProgress(
        QStringLiteral("正在打开书画图像"),
        filePaths.size() > 1
            ? QStringLiteral("1 / %1 · %2").arg(filePaths.size()).arg(firstLabel)
            : firstLabel,
        QStringLiteral("正在准备读取"),
        0.0);
    progressDialog_->show();
  }

  QPointer<PaintingWorkspace> self(this);
  QThreadPool::globalInstance()->start([self, filePaths]() {
    std::vector<ImageLoadResult> loaded;
    loaded.reserve(static_cast<std::size_t>(filePaths.size()));
    QStringList failedNames;

    const int total = static_cast<int>(filePaths.size());
    for (int index = 0; index < total; ++index) {
      const QString& path = filePaths[index];
      const QString fileName = QFileInfo(path).fileName();
      const QString itemLabel =
          total > 1 ? QStringLiteral("%1 / %2 · %3").arg(index + 1).arg(total).arg(fileName)
                    : fileName;

      auto report = [self, itemLabel, index, total](const ImageLoadProgress& progress) {
        if (!self) {
          return;
        }
        const double overall = (static_cast<double>(index) + progress.fraction) / total;
        QMetaObject::invokeMethod(
            self,
            [self, itemLabel, stage = progress.stage, overall]() {
              if (self) {
                self->updateImportProgress(itemLabel, stage, overall);
              }
            },
            Qt::QueuedConnection);
      };

      report({QStringLiteral("正在准备读取"), 0.0});
      ImageLoadResult result = loadImageFromFile(path, report);
      if (result.ok()) {
        loaded.push_back(std::move(result));
      } else {
        failedNames.push_back(fileName.isEmpty() ? path : fileName);
      }
    }

    if (!self) {
      return;
    }
    QMetaObject::invokeMethod(
        self,
        [self, loaded = std::move(loaded), failedNames]() mutable {
          if (self) {
            self->finishImport(loaded, failedNames);
          }
        },
        Qt::QueuedConnection);
  });
}

void PaintingWorkspace::updateImportProgress(
    const QString& item,
    const QString& stage,
    double fraction) {
  if (progressDialog_ && progressDialog_->isVisible()) {
    progressDialog_->setProgress(QStringLiteral("正在打开书画图像"), item, stage, fraction);
  }
}

void PaintingWorkspace::finishImport(
    const std::vector<ImageLoadResult>& loadedResults,
    const QStringList& failedNames) {
  if (progressDialog_) {
    progressDialog_->hide();
  }

  importing_ = false;
  if (tools_) {
    tools_->setImporting(false);
  }

  const int addedCount = document_.appendImageLayers(loadedResults);
  if (addedCount > 0) {
    syncUiFromDocument(true);
  }

  if (!failedNames.isEmpty() && tools_) {
    tools_->setImportError(
        QStringLiteral("无法打开：%1").arg(failedNames.join(QStringLiteral("、"))));
  }

  emitHistoryState();
  emit importFinished(addedCount, static_cast<int>(failedNames.size()));
}

void PaintingWorkspace::handleCloneStrokePatchCommitted(const CloneStrokePatch& patch) {
  if (isBusy()) {
    return;
  }
  const PaintingLayerRecord* active = document_.activeLayer();
  if (!active || !patch.isValid()) {
    return;
  }
  const QString activeId = active->id;
  bool ok = false;
  runBusyTask(
      QStringLiteral("应用画笔修改"),
      QStringLiteral("正在更新图像与分块金字塔"),
      QStringLiteral("正在准备图层快照..."),
      0.10,
      [&](const TaskProgressCallback& report) {
        ok = document_.commitLayerPatch(activeId, patch, report);
      });
  if (ok) {
    syncUiFromDocument(true);
    emitHistoryState();
  }
}

void PaintingWorkspace::handleLassoPolygonCompleted(
    const std::vector<QPointF>& imagePoints,
    LassoSelectionMode effectiveMode) {
  if (isBusy()) {
    return;
  }
  bool ok = false;
  runBusyTask(
      QStringLiteral("套索选区"),
      QStringLiteral("正在生成与羽化选区"),
      QStringLiteral("正在光栅化选区路径..."),
      0.20,
      [&](const TaskProgressCallback& report) {
        ok = document_.applyLassoPolygon(
            imagePoints, effectiveMode, lassoOptions_.antiAlias, lassoOptions_.featherPx, report);
      });
  if (ok) {
    syncUiFromDocument(false);
    emitHistoryState();
  }
}

void PaintingWorkspace::handleSelectionTranslateRequested(int dx, int dy) {
  if (isBusy()) {
    return;
  }
  if (document_.translatePixelSelection(dx, dy)) {
    syncUiFromDocument(false);
    emitHistoryState();
  }
}

void PaintingWorkspace::syncLassoOptionsToUi() {
  if (inspector_) {
    inspector_->setLassoOptions(lassoOptions_);
  }
  if (canvas_) {
    canvas_->setLassoOptions(lassoOptions_);
  }
}

void PaintingWorkspace::syncCloneOptionsToUi() {
  if (inspector_) {
    inspector_->setCloneStampOptions(cloneOptions_);
  }
  if (canvas_) {
    canvas_->setCloneStampOptions(cloneOptions_);
  }
}

void PaintingWorkspace::syncSpotHealingOptionsToUi() {
  if (inspector_) {
    inspector_->setSpotHealingOptions(spotOptions_);
  }
  if (canvas_) {
    canvas_->setSpotHealingOptions(spotOptions_);
  }
}

void PaintingWorkspace::syncAiOptionsToUi() {
  if (inspector_) {
    inspector_->setAiRestorationOptions(aiOptions_);
    inspector_->setAiApiKeyConfigured(hasApiKeyForModel(aiOptions_.modelId));
    inspector_->setAiSelectionEvaluation(
        document_.evaluateAiSelection(aiOptions_.contextPaddingPct, aiOptions_.modelId));
  }
}

void PaintingWorkspace::refreshCloneSources() {
  if (!canvas_) {
    return;
  }
  if (!document_.activeLayer()) {
    canvas_->setCloneSources({}, {});
    canvas_->setCloneSourceReader({});
    return;
  }

  if (activeTool_ == PaintingActiveTool::CloneStamp) {
    const CloneSampleMode mode = cloneOptions_.sampleMode;
    QImage sourceImg = document_.buildCloneSourceImage(mode);
    QImage underlayImg =
        (mode == CloneSampleMode::AllLayers) ? document_.buildUnderlayImage() : QImage{};
    canvas_->setCloneSources(std::move(sourceImg), std::move(underlayImg));
    canvas_->setCloneSourceReader([this, mode](const QRect& canvasRect) {
      return document_.readCompositeRegion(canvasRect, mode);
    });
    return;
  }

  if (activeTool_ == PaintingActiveTool::SpotHealing) {
    const CloneSampleMode mode =
        spotOptions_.sampleAllLayers ? CloneSampleMode::AllLayers : CloneSampleMode::CurrentLayer;
    QImage sourceImg = document_.buildCloneSourceImage(mode);
    QImage underlayImg =
        spotOptions_.sampleAllLayers ? document_.buildUnderlayImage() : QImage{};
    canvas_->setCloneSources(std::move(sourceImg), std::move(underlayImg));
    canvas_->setCloneSourceReader([this, mode](const QRect& canvasRect) {
      return document_.readCompositeRegion(canvasRect, mode);
    });
    return;
  }

  canvas_->setCloneSources({}, {});
  canvas_->setCloneSourceReader({});
}

void PaintingWorkspace::syncUiFromDocument(bool rebuildTracks) {
  if (trackPanel_) {
    if (rebuildTracks) {
      trackPanel_->setGroups(document_.toTrackGroupUiItems());
    }
    trackPanel_->setSelection(
        document_.selection().selectedLayerIds, document_.selection().selectedGroupId);
  }

  if (tools_) {
    tools_->setCanDuplicateLayer(document_.canDuplicateSelection());
  }

  syncCanvasFromActiveLayer();
  const QRect moveBounds = document_.activeContentBounds();
  if (canvas_) {
    canvas_->setSelectionMask(document_.selectionMask());
    canvas_->setMoveContentBounds(moveBounds);
  }
  if (inspector_) {
    const PaintingLayerRecord* active = document_.activeLayer();
    const auto mask = document_.selectionMask();
    const bool hasSel = (mask != nullptr && !mask->isEmpty());
    const bool canExtract =
        active != nullptr && active->surface != nullptr && active->surface->isValid();
    inspector_->setMoveTargetState(canExtract || hasSel, hasSel, moveBounds);
    inspector_->setLassoSelectionState(
        active != nullptr,
        hasSel,
        hasSel ? mask->bounds() : QRect{},
        hasSel && mask->hasVisibleContour(),
        canExtract);
    inspector_->setAiSelectionEvaluation(
        document_.evaluateAiSelection(aiOptions_.contextPaddingPct, aiOptions_.modelId));
    inspector_->setAiApiKeyConfigured(hasApiKeyForModel(aiOptions_.modelId));
    emit selectionActionsStateChanged(active != nullptr, hasSel, canOpenColorRange());
  }
  syncColorCalibrationUi();
  refreshColorCalibrationLutAndSamplers();
  refreshCloneSources();
  emit layerActionsStateChanged();
}

void PaintingWorkspace::syncCanvasFromActiveLayer() {
  if (!canvas_) {
    return;
  }
  const PaintingLayerRecord* layer = document_.activeLayer();
  if (!layer) {
    lastCanvasLayerId_.clear();
    lastCanvasDisplaySize_ = {};
    canvas_->clearCanvas();
    return;
  }

  const bool sameLayer = (layer->id == lastCanvasLayerId_);
  if (!sameLayer && colorRangeDialog_ && colorRangeDialog_->isVisible()) {
    colorRangeDialog_->hide();
    closeColorRangeSession();
  }

  const QSize dispSize = document_.layerCanvasDisplaySize(layer->id);
  const bool preserveCamera =
      sameLayer || (!lastCanvasLayerId_.isEmpty() && !dispSize.isEmpty() &&
                    lastCanvasDisplaySize_ == dispSize);
  lastCanvasLayerId_ = layer->id;
  lastCanvasDisplaySize_ = dispSize;

  QPoint surfaceOffset;
  auto displaySurface = document_.buildCompositeDisplaySurface(surfaceOffset);
  if (displaySurface && displaySurface->isValid()) {
    canvas_->setSurface(displaySurface, preserveCamera);
    canvas_->setLayerGeometry(dispSize.width(), dispSize.height(), surfaceOffset);
  } else {
    canvas_->setBlankCanvas(
        dispSize.width() > 0 ? dispSize.width() : layer->width,
        dispSize.height() > 0 ? dispSize.height() : layer->height,
        preserveCamera);
  }

  // Always point brush tools (Clone Stamp / Spot Healing) at the TRUE active layer pixels
  canvas_->setTargetLayerSurface(layer->surface, QPoint(layer->offsetX, layer->offsetY));

  const auto& floating = document_.floatingSelection();
  const bool singleLayerDirect = (displaySurface != nullptr && displaySurface == layer->surface);
  if (singleLayerDirect && floating.isActive() && floating.layerId == layer->id) {
    canvas_->setCommittedFloatingSelection(floating.pixels, floating.currentRect());
  } else {
    canvas_->setCommittedFloatingSelection({}, {});
  }
}

void PaintingWorkspace::markDocumentModified() {
  ++documentRevision_;
  if (!projectDirty_) {
    projectDirty_ = true;
    emit projectStateChanged(currentProjectPath_, projectDirty_);
  }
}

void PaintingWorkspace::emitHistoryState() {
  if (suppressDirtyOnNextHistoryEmit_) {
    suppressDirtyOnNextHistoryEmit_ = false;
  } else if (!importing_ && !aiRunning_) {
    markDocumentModified();
  }
  emit historyStateChanged(canUndo(), canRedo());
}

void PaintingWorkspace::toggleTool(PaintingActiveTool tool) {
  setActiveTool(activeTool_ == tool ? PaintingActiveTool::None : tool);
}

void PaintingWorkspace::resizeEvent(QResizeEvent* event) {
  QWidget::resizeEvent(event);
  applyResponsiveLayout(event->size().width(), event->size().height());
}

void PaintingWorkspace::applyResponsiveLayout(int viewportWidth, int viewportHeight) {
  const PaintingLayoutMetrics metrics = computePaintingLayoutMetrics(viewportWidth, viewportHeight);

  if (inspector_) {
    const int inspectorW =
        (activeTool_ == PaintingActiveTool::ColorCalibration)
            ? std::clamp(static_cast<int>(std::lround(viewportWidth * 0.24)), 272, 332)
            : metrics.inspectorWidth;
    inspector_->applyResponsiveMetrics(inspectorW);
  }
  if (tools_) {
    tools_->applyResponsiveMetrics(metrics.toolsWidth, metrics.backButtonMinHeight);
  }
  if (trackPanel_) {
    trackPanel_->applyResponsiveMetrics(metrics.trackRowHeight, metrics.trackHeaderWidth);
  }

  const int innerHeight = std::max(0, viewportHeight - 2 * kWorkspacePadding);
  if (customTrackHeight_.has_value()) {
    customTrackHeight_ = clampTrackPanelHeight(*customTrackHeight_, viewportHeight);
    applyTrackHeight(*customTrackHeight_, innerHeight);
  } else {
    applyTrackHeight(metrics.defaultTrackPanelHeight, innerHeight);
  }
}

void PaintingWorkspace::applyTrackHeight(int targetTrackHeight, int availableHeight) {
  if (!verticalSplitter_ || availableHeight <= kTrackSplitterHandleHeight) {
    return;
  }
  const int usable = availableHeight - kTrackSplitterHandleHeight;
  const int trackH = std::clamp(
      targetTrackHeight,
      kMinTrackPanelHeight,
      std::max(kMinTrackPanelHeight, usable - kMinWorkspaceTopHeight));
  const int topH = std::max(kMinWorkspaceTopHeight, usable - trackH);
  verticalSplitter_->setSizes({topH, trackH});
}

void PaintingWorkspace::handleSplitterMoved(int /*pos*/, int /*index*/) {
  if (!verticalSplitter_) {
    return;
  }
  const QList<int> sizes = verticalSplitter_->sizes();
  if (sizes.size() < 2) {
    return;
  }
  const int clamped = clampTrackPanelHeight(sizes[1], height());
  customTrackHeight_ = clamped;
  if (clamped != sizes[1]) {
    applyTrackHeight(clamped, std::max(0, height() - 2 * kWorkspacePadding));
  }
}

void PaintingWorkspace::resetTrackPanelHeight() {
  customTrackHeight_.reset();
  applyResponsiveLayout(width(), height());
}

void PaintingWorkspace::openColorCalibrationInfoPanel() {
  if (!colorCalibrationInfoDialog_) {
    colorCalibrationInfoDialog_ = new ColorCalibrationInfoDialog(this);
    connect(
        colorCalibrationInfoDialog_,
        &ColorCalibrationInfoDialog::sampleSizeChanged,
        this,
        [this](EyedropperSampleSize sz) {
          eyedropperSampleSize_ = sz;
          if (inspector_) {
            inspector_->setEyedropperSampleSize(sz);
          }
          refreshColorCalibrationLutAndSamplers();
        });
    connect(
        colorCalibrationInfoDialog_,
        &ColorCalibrationInfoDialog::tolerancePctChanged,
        this,
        [this](double tol) {
          colorTolerancePct_ = tol;
          refreshColorCalibrationLutAndSamplers();
        });
    connect(
        colorCalibrationInfoDialog_,
        &ColorCalibrationInfoDialog::togglePinModeRequested,
        this,
        [this](bool pinMode) {
          eyedropperPinMode_ = pinMode;
          if (activeTool_ != PaintingActiveTool::ColorCalibration &&
              activeTool_ != PaintingActiveTool::Eyedropper && pinMode) {
            setActiveTool(PaintingActiveTool::Eyedropper);
          }
          if (canvas_) {
            canvas_->setEyedropperPinMode(pinMode);
          }
          if (inspector_) {
            inspector_->setEyedropperPinMode(pinMode);
          }
        });
    connect(
        colorCalibrationInfoDialog_,
        &ColorCalibrationInfoDialog::samplerTargetUpdated,
        this,
        [this](
            int index,
            const QString& label,
            bool hasTarget,
            const CmykColor& targetCmyk,
            const HsbColor& targetHsb,
            const QColor& displayColor) {
          if (document_.updateColorSamplerTarget(
                  index, label, hasTarget, targetCmyk, targetHsb, displayColor)) {
            refreshColorCalibrationLutAndSamplers();
          }
        });
    connect(
        colorCalibrationInfoDialog_,
        &ColorCalibrationInfoDialog::removeSamplerRequested,
        this,
        &PaintingWorkspace::handleColorSamplerPinRemoved);
    connect(colorCalibrationInfoDialog_, &ColorCalibrationInfoDialog::clearSamplersRequested, this, [this]() {
      document_.clearColorSamplers();
      refreshColorCalibrationLutAndSamplers();
    });
  }
  colorCalibrationInfoDialog_->setSampleSize(eyedropperSampleSize_);
  colorCalibrationInfoDialog_->setTolerancePct(colorTolerancePct_);
  colorCalibrationInfoDialog_->setPinModeActive(eyedropperPinMode_);
  refreshColorCalibrationLutAndSamplers();
  colorCalibrationInfoDialog_->show();
  colorCalibrationInfoDialog_->raise();
  colorCalibrationInfoDialog_->activateWindow();
}

void PaintingWorkspace::bakeColorAdjustments() {
  if (isBusy() || !document_.colorAdjustments().hasActiveEffect()) {
    return;
  }
  bool baked = false;
  runBusyTask(
      QStringLiteral("应用手动校色"),
      QStringLiteral("合并非破坏性调整图层到当前图层"),
      QStringLiteral("正在应用校色参数…"),
      -1.0,
      [&](const auto& report) {
        report(QStringLiteral("正在将调整图层写入当前图层…"), 0.5);
        baked = document_.bakeColorAdjustmentsToActiveLayer();
        report(QStringLiteral("完成"), 1.0);
      });
  if (baked) {
    syncUiFromDocument(true);
    emitHistoryState();
  }
}

void PaintingWorkspace::saveColorCalibrationPreset() {
  if (document_.colorAdjustments().layers.empty()) {
    QMessageBox::information(
        this, QStringLiteral("保存校色预设"), QStringLiteral("当前没有可保存的调整图层。"));
    return;
  }
  const QString path = QFileDialog::getSaveFileName(
      this,
      QStringLiteral("保存手动校色预设"),
      lastOpenDirectory_.isEmpty() ? QStringLiteral("color_calibration_preset.json")
                                   : lastOpenDirectory_ + QStringLiteral("/color_calibration_preset.json"),
      QStringLiteral("校色预设文件 (*.json)"));
  if (path.isEmpty()) {
    return;
  }
  QFile file(path);
  if (!file.open(QIODevice::WriteOnly | QIODevice::Truncate)) {
    QMessageBox::warning(
        this, QStringLiteral("保存失败"), QStringLiteral("无法写入预设文件：%1").arg(file.errorString()));
    return;
  }
  const QJsonDocument doc(serializeColorAdjustmentStack(document_.colorAdjustments()));
  file.write(doc.toJson(QJsonDocument::Indented));
}

void PaintingWorkspace::loadColorCalibrationPreset() {
  const QString path = QFileDialog::getOpenFileName(
      this,
      QStringLiteral("加载手动校色预设"),
      lastOpenDirectory_,
      QStringLiteral("校色预设文件 (*.json)"));
  if (path.isEmpty()) {
    return;
  }
  QFile file(path);
  if (!file.open(QIODevice::ReadOnly)) {
    QMessageBox::warning(
        this, QStringLiteral("加载失败"), QStringLiteral("无法读取预设文件：%1").arg(file.errorString()));
    return;
  }
  QJsonParseError parseErr;
  const QJsonDocument doc = QJsonDocument::fromJson(file.readAll(), &parseErr);
  if (parseErr.error != QJsonParseError::NoError || !doc.isObject()) {
    QMessageBox::warning(
        this, QStringLiteral("加载失败"), QStringLiteral("预设文件 JSON 格式无效：%1").arg(parseErr.errorString()));
    return;
  }
  ColorAdjustmentStack loaded;
  QString err;
  if (!deserializeColorAdjustmentStack(doc.object(), loaded, &err)) {
    QMessageBox::warning(this, QStringLiteral("加载失败"), err);
    return;
  }
  if (document_.replaceColorAdjustmentStack(std::move(loaded), QStringLiteral("加载校色预设"))) {
    syncColorCalibrationUi();
    refreshColorCalibrationLutAndSamplers();
    emitHistoryState();
  }
}

void PaintingWorkspace::syncColorCalibrationUi(const QString& preferSelectLayerId) {
  if (!inspector_) {
    return;
  }
  const PaintingLayerRecord* active = document_.activeLayer();
  const bool hasImg = active != nullptr && active->kind == PaintingLayerKind::Image &&
                      active->surface != nullptr && active->surface->isValid();
  inspector_->setColorCalibrationHasImage(hasImg);
  inspector_->setColorAdjustmentStack(document_.colorAdjustments(), preferSelectLayerId);
  inspector_->setColorCalibrationHistogram(
      hasImg ? document_.computeActiveLayerHistogram() : std::array<int, 256>{});
  inspector_->setEyedropperPinMode(eyedropperPinMode_);
  inspector_->setEyedropperSampleSize(eyedropperSampleSize_);
  inspector_->setEyedropperPinCount(static_cast<int>(document_.colorSamplers().size()));
}

void PaintingWorkspace::refreshColorCalibrationLutAndSamplers() {
  const DisplayColorLut lut = buildColorAdjustmentLut(document_.colorAdjustments());
  if (canvas_) {
    canvas_->setColorAdjustmentLut(lut);
  }

  std::vector<ColorCalibrationInfoDialog::SamplerRowData> dialogRows;
  std::vector<CanvasOverlayState::ColorSamplerPinVisual> canvasPins;
  const auto& samplers = document_.colorSamplers();
  dialogRows.reserve(samplers.size());
  canvasPins.reserve(samplers.size());

  for (const ColorSamplerPoint& pt : samplers) {
    const SampledColorReading reading = document_.sampleCanvasReading(
        pt.imagePos, eyedropperSampleSize_, &pt, colorTolerancePct_);
    dialogRows.push_back({pt, reading});
    CanvasOverlayState::ColorSamplerPinVisual vis;
    vis.index = pt.index;
    vis.imagePos = pt.imagePos;
    vis.hasTarget = pt.hasTarget;
    vis.withinTolerance = reading.valid && reading.withinTolerance;
    canvasPins.push_back(vis);
  }

  if (canvas_) {
    canvas_->setColorSamplerPins(std::move(canvasPins));
  }
  if (inspector_) {
    inspector_->setEyedropperPinCount(static_cast<int>(samplers.size()));
  }
  if (colorCalibrationInfoDialog_) {
    colorCalibrationInfoDialog_->setSamplers(dialogRows);
  }
  if (lastEyedropperHoverImg_.has_value()) {
    const SampledColorReading live =
        document_.sampleCanvasReading(*lastEyedropperHoverImg_, eyedropperSampleSize_);
    if (live.valid) {
      if (inspector_) {
        inspector_->setEyedropperLiveReading(live);
      }
      if (colorCalibrationInfoDialog_) {
        colorCalibrationInfoDialog_->setLiveReading(live);
      }
      if (canvas_) {
        canvas_->setEyedropperHoverColors(true, live.beforeRgb, live.afterRgb);
      }
    }
  }
}

void PaintingWorkspace::handleEyedropperHovered(const QPointF& imagePoint) {
  lastEyedropperHoverImg_ = imagePoint;
  const SampledColorReading reading =
      document_.sampleCanvasReading(imagePoint, eyedropperSampleSize_);
  if (canvas_) {
    canvas_->setEyedropperHoverColors(reading.valid, reading.beforeRgb, reading.afterRgb);
  }
  if (reading.valid) {
    if (inspector_) {
      inspector_->setEyedropperLiveReading(reading);
    }
    if (colorCalibrationInfoDialog_) {
      colorCalibrationInfoDialog_->setLiveReading(reading);
    }
  }
}

void PaintingWorkspace::handleEyedropperClicked(const QPointF& imagePoint, bool dropPin) {
  lastEyedropperHoverImg_ = imagePoint;
  if (dropPin) {
    const int newIdx = document_.addColorSampler(imagePoint);
    if (newIdx > 0) {
      refreshColorCalibrationLutAndSamplers();
      markDocumentModified();
      if (!colorCalibrationInfoDialog_ || !colorCalibrationInfoDialog_->isVisible()) {
        openColorCalibrationInfoPanel();
      }
    }
    return;
  }

  const SampledColorReading reading =
      document_.sampleCanvasReading(imagePoint, eyedropperSampleSize_);
  if (reading.valid) {
    if (tools_) {
      tools_->setSelectedColor(reading.afterRgb);
    }
    if (inspector_) {
      inspector_->setEyedropperLiveReading(reading);
    }
    if (colorCalibrationInfoDialog_) {
      colorCalibrationInfoDialog_->setLiveReading(reading);
    }
    if (canvas_) {
      canvas_->setEyedropperHoverColors(true, reading.beforeRgb, reading.afterRgb);
    }
  }
}

void PaintingWorkspace::handleColorSamplerPinMoved(int pinIndex, const QPointF& imagePoint) {
  if (document_.moveColorSampler(pinIndex, imagePoint)) {
    refreshColorCalibrationLutAndSamplers();
    markDocumentModified();
  }
}

void PaintingWorkspace::handleColorSamplerPinRemoved(int pinIndex) {
  if (document_.removeColorSampler(pinIndex)) {
    refreshColorCalibrationLutAndSamplers();
    markDocumentModified();
  }
}

void PaintingWorkspace::setLayerVisible(const QString& layerId, bool visible) {
  if (isBusy()) {
    return;
  }
  if (document_.setLayerVisible(layerId, visible)) {
    syncUiFromDocument(true);
    emitHistoryState();
  }
}

void PaintingWorkspace::soloLayerVisibility(const QString& layerId) {
  if (isBusy()) {
    return;
  }
  if (document_.soloLayerVisibility(layerId)) {
    syncUiFromDocument(true);
    emitHistoryState();
  }
}

void PaintingWorkspace::setLayerLocked(const QString& layerId, bool locked) {
  if (isBusy()) {
    return;
  }
  if (document_.setLayerLocked(layerId, locked)) {
    syncUiFromDocument(true);
    emitHistoryState();
  }
}

void PaintingWorkspace::setLayerOpacity(const QString& layerId, int opacity) {
  if (isBusy()) {
    return;
  }
  if (document_.setLayerOpacity(layerId, opacity)) {
    syncUiFromDocument(true);
    emitHistoryState();
  }
}

void PaintingWorkspace::setLayerBlendMode(const QString& layerId, LayerBlendMode mode) {
  if (isBusy()) {
    return;
  }
  if (document_.setLayerBlendMode(layerId, mode)) {
    syncUiFromDocument(true);
    emitHistoryState();
  }
}

void PaintingWorkspace::promptRenameLayer(const QString& layerId) {
  if (isBusy()) {
    return;
  }
  const PaintingLayerRecord* layer = document_.findLayerById(layerId);
  if (!layer) {
    return;
  }
  bool ok = false;
  const QString nextName = QInputDialog::getText(
      this,
      QStringLiteral("重命名图层"),
      QStringLiteral("图层名称："),
      QLineEdit::Normal,
      layer->name,
      &ok);
  if (ok && document_.renameLayer(layerId, nextName)) {
    syncUiFromDocument(true);
    emitHistoryState();
  }
}

void PaintingWorkspace::arrangeSelectedLayers(LayerArrangeAction action) {
  if (isBusy()) {
    return;
  }
  if (document_.arrangeSelectedLayers(action)) {
    syncUiFromDocument(true);
    emitHistoryState();
  }
}

void PaintingWorkspace::setGroupVisible(const QString& groupId, bool visible) {
  if (isBusy()) {
    return;
  }
  if (document_.setGroupVisible(groupId, visible)) {
    syncUiFromDocument(true);
    emitHistoryState();
  }
}

void PaintingWorkspace::setGroupLocked(const QString& groupId, bool locked) {
  if (isBusy()) {
    return;
  }
  if (document_.setGroupLocked(groupId, locked)) {
    syncUiFromDocument(true);
    emitHistoryState();
  }
}

void PaintingWorkspace::setGroupOpacity(const QString& groupId, int opacity) {
  if (isBusy()) {
    return;
  }
  if (document_.setGroupOpacity(groupId, opacity)) {
    syncUiFromDocument(true);
    emitHistoryState();
  }
}

void PaintingWorkspace::setGroupBlendMode(const QString& groupId, LayerBlendMode mode) {
  if (isBusy()) {
    return;
  }
  if (document_.setGroupBlendMode(groupId, mode)) {
    syncUiFromDocument(true);
    emitHistoryState();
  }
}

void PaintingWorkspace::promptRenameGroup(const QString& groupId) {
  if (isBusy()) {
    return;
  }
  const PaintingGroupRecord* grp = document_.findGroupById(groupId);
  if (!grp) {
    return;
  }
  bool ok = false;
  const QString nextLabel = QInputDialog::getText(
      this,
      QStringLiteral("重命名图层组"),
      QStringLiteral("图层组名称："),
      QLineEdit::Normal,
      grp->label,
      &ok);
  if (ok && document_.renameGroup(groupId, nextLabel)) {
    syncUiFromDocument(true);
    emitHistoryState();
  }
}

void PaintingWorkspace::moveGroup(const QString& groupId, int targetIndex) {
  if (isBusy()) {
    return;
  }
  if (document_.moveGroup(groupId, targetIndex)) {
    syncUiFromDocument(true);
    emitHistoryState();
  }
}

void PaintingWorkspace::ungroupLayers(const QString& groupId) {
  if (isBusy()) {
    return;
  }
  if (document_.ungroupLayers(groupId)) {
    syncUiFromDocument(true);
    emitHistoryState();
  }
}

void PaintingWorkspace::ungroupActive() {
  if (isBusy()) {
    return;
  }
  QString targetGid = document_.selection().selectedGroupId;
  if (targetGid.isEmpty()) {
    if (const auto* active = document_.activeLayer()) {
      targetGid = active->groupId;
    }
  }
  if (!targetGid.isEmpty()) {
    ungroupLayers(targetGid);
  }
}

void PaintingWorkspace::mergeGroup(const QString& groupId) {
  if (isBusy()) {
    return;
  }
  if (document_.mergeGroup(groupId)) {
    syncUiFromDocument(true);
    emitHistoryState();
  }
}

void PaintingWorkspace::deleteGroup(const QString& groupId, bool deleteContents) {
  if (isBusy()) {
    return;
  }
  if (document_.deleteGroup(groupId, deleteContents)) {
    syncUiFromDocument(true);
    emitHistoryState();
  }
}

void PaintingWorkspace::mergeDownOrSelected() {
  if (isBusy()) {
    return;
  }
  if (document_.mergeDownOrSelected()) {
    syncUiFromDocument(true);
    emitHistoryState();
  }
}

void PaintingWorkspace::mergeVisibleLayers() {
  if (isBusy()) {
    return;
  }
  if (document_.mergeVisibleLayers()) {
    syncUiFromDocument(true);
    emitHistoryState();
  }
}

void PaintingWorkspace::stampVisibleLayers() {
  if (isBusy()) {
    return;
  }
  if (document_.stampVisibleLayers()) {
    syncUiFromDocument(true);
    emitHistoryState();
  }
}

void PaintingWorkspace::flattenImage() {
  if (isBusy()) {
    return;
  }
  if (document_.flattenImage()) {
    syncUiFromDocument(true);
    emitHistoryState();
  }
}

void PaintingWorkspace::toggleActiveVisibility() {
  if (!document_.selection().selectedGroupId.isEmpty() &&
      document_.selection().selectedLayerIds.empty()) {
    if (const auto* g = document_.findGroupById(document_.selection().selectedGroupId)) {
      setGroupVisible(g->id, !g->visible);
    }
    return;
  }
  if (const auto* l = document_.activeLayer()) {
    setLayerVisible(l->id, !l->visible);
  }
}

void PaintingWorkspace::toggleActiveLock() {
  if (!document_.selection().selectedGroupId.isEmpty() &&
      document_.selection().selectedLayerIds.empty()) {
    if (const auto* g = document_.findGroupById(document_.selection().selectedGroupId)) {
      setGroupLocked(g->id, !g->locked);
    }
    return;
  }
  if (const auto* l = document_.activeLayer()) {
    setLayerLocked(l->id, !l->locked);
  }
}

void PaintingWorkspace::renameActiveLayerOrGroup() {
  if (!document_.selection().selectedGroupId.isEmpty() &&
      document_.selection().selectedLayerIds.empty()) {
    promptRenameGroup(document_.selection().selectedGroupId);
    return;
  }
  if (const auto* l = document_.activeLayer()) {
    promptRenameLayer(l->id);
  }
}

void PaintingWorkspace::deleteActiveSelection() {
  if (!document_.selection().selectedLayerIds.empty()) {
    deleteLayers(document_.selection().selectedLayerIds);
    return;
  }
  if (!document_.selection().selectedGroupId.isEmpty()) {
    deleteGroup(document_.selection().selectedGroupId, true);
  }
}

void PaintingWorkspace::openProjectDialog() {
  if (isBusy()) {
    return;
  }
  const QString path = QFileDialog::getOpenFileName(
      this,
      QStringLiteral("打开云画项目"),
      lastOpenDirectory_,
      QStringLiteral("云画项目 (*.yunhua)"));
  if (path.isEmpty()) {
    return;
  }
  lastOpenDirectory_ = QFileInfo(path).absolutePath();
  openProjectFile(path, true);
}

bool PaintingWorkspace::waitForBackgroundSave() {
  if (!backgroundSaver_) {
    return true;
  }
  const bool ok = backgroundSaver_->waitForIdle();
  savingInBackground_ = backgroundSaver_->isSaving();
  if (!savingInBackground_) {
    backgroundSaveStage_.clear();
    emit backgroundSaveStateChanged(false, ok ? 1.0 : 0.0, {});
  }
  return ok;
}

bool PaintingWorkspace::openProjectFile(const QString& filePath, bool promptIfDirty) {
  if (isBusy() || filePath.trimmed().isEmpty()) {
    return false;
  }
  if (promptIfDirty) {
    if (!maybeSaveUnsavedChanges()) {
      return false;
    }
  } else {
    waitForBackgroundSave();
  }

  closeColorRangeSession();
  if (colorRangeDialog_ && colorRangeDialog_->isVisible()) {
    colorRangeDialog_->hide();
  }

  LoadedYunhuaProject loaded;
  QString loadErr;
  bool ok = false;
  const QString fname = QFileInfo(filePath).fileName();
  runBusyTask(
      QStringLiteral("打开项目"),
      fname,
      QStringLiteral("正在打开 .yunhua 项目…"),
      0.04,
      [&](const TaskProgressCallback& report) {
        ok = loadYunhuaProject(filePath, loaded, report, &loadErr);
      });

  if (!ok) {
    if (isVisible()) {
      QMessageBox::warning(
          this,
          QStringLiteral("打开项目失败"),
          loadErr.isEmpty() ? QStringLiteral("无法打开该项目文件。") : loadErr);
    }
    return false;
  }

  lastOpenDirectory_ = QFileInfo(filePath).absolutePath();
  lastCanvasLayerId_.clear();
  lastCanvasDisplaySize_ = {};
  document_.loadFromProjectSnapshot(std::move(loaded.snapshot), std::move(loaded.colorSamplers));
  if (backgroundSaver_) {
    backgroundSaver_->resetSession(std::move(loaded.saveSession));
  }
  currentProjectPath_ = QFileInfo(filePath).absoluteFilePath();
  ++documentRevision_;
  savedRevision_ = documentRevision_;
  projectDirty_ = false;
  syncUiFromDocument(true);
  suppressDirtyOnNextHistoryEmit_ = true;
  emitHistoryState();
  emit projectStateChanged(currentProjectPath_, projectDirty_);
  return true;
}

bool PaintingWorkspace::saveProject() {
  if (isBusy()) {
    return false;
  }
  if (currentProjectPath_.isEmpty()) {
    return saveProjectAs();
  }
  return saveProjectToFile(currentProjectPath_, false);
}

bool PaintingWorkspace::saveProjectAs() {
  if (isBusy()) {
    return false;
  }
  QString suggested = currentProjectPath_;
  if (suggested.isEmpty()) {
    QString baseName = QStringLiteral("未命名项目");
    if (const auto* active = document_.activeLayer(); active && !active->name.trimmed().isEmpty()) {
      baseName = QFileInfo(active->name).completeBaseName();
      if (baseName.isEmpty()) {
        baseName = active->name.trimmed();
      }
    }
    QString directory = lastOpenDirectory_;
    if (directory.isEmpty()) {
      directory = QStandardPaths::writableLocation(QStandardPaths::DesktopLocation);
      if (directory.isEmpty() || !QDir(directory).exists()) {
        directory = QDir::homePath();
      }
    }
    suggested = QDir(directory).filePath(baseName + QString::fromLatin1(kYunhuaFileExtension));
  }

  QString path = QFileDialog::getSaveFileName(
      this,
      QStringLiteral("项目另存为"),
      suggested,
      QStringLiteral("云画项目 (*.yunhua)"));
  if (path.isEmpty()) {
    return false;
  }
  if (!path.endsWith(QString::fromLatin1(kYunhuaFileExtension), Qt::CaseInsensitive)) {
    path += QString::fromLatin1(kYunhuaFileExtension);
  }
  return saveProjectToFile(path, false);
}

bool PaintingWorkspace::saveProjectToFile(const QString& filePath, bool waitForCompletion) {
  if (isBusy() || filePath.trimmed().isEmpty() || !backgroundSaver_) {
    return false;
  }

  // O(1) immutable COW snapshot on UI thread (< 1 ms); user immediately resumes editing!
  BackgroundSaveRequest req;
  req.snapshot = document_.exportSnapshotForSave();
  req.colorSamplers = document_.colorSamplers();
  req.filePath = QFileInfo(filePath).absoluteFilePath();
  req.documentRevision = documentRevision_;

  savingInBackground_ = true;
  backgroundSaveProgress_ = 0.0;
  backgroundSaveStage_ = QStringLiteral("正在后台保存…");
  emit backgroundSaveStateChanged(true, 0.0, backgroundSaveStage_);

  backgroundSaver_->enqueueSave(std::move(req));
  if (waitForCompletion) {
    return waitForBackgroundSave();
  }
  return true;
}

void PaintingWorkspace::exportImageDialog() {
  if (isBusy()) {
    return;
  }
  auto compSurf = document_.buildExportCompositeSurface();
  if (!compSurf || !compSurf->isValid()) {
    QMessageBox::information(
        this, QStringLiteral("导出成品图片"), QStringLiteral("当前画布没有可导出的可见图像。"));
    return;
  }

  QString baseName = QStringLiteral("成品导出");
  if (!currentProjectPath_.isEmpty()) {
    baseName = QFileInfo(currentProjectPath_).completeBaseName();
  } else if (const auto* active = document_.activeLayer(); active && !active->name.isEmpty()) {
    baseName = QFileInfo(active->name).completeBaseName();
  }
  const QString initialPath =
      lastOpenDirectory_.isEmpty() ? (baseName + QStringLiteral(".png"))
                                   : (lastOpenDirectory_ + QLatin1Char('/') + baseName + QStringLiteral(".png"));

  QString selectedFilter;
  QString path = QFileDialog::getSaveFileName(
      this,
      QStringLiteral("导出成品图片"),
      initialPath,
      QStringLiteral("PNG 图像 (*.png);;JPEG 图像 (*.jpg *.jpeg);;TIFF 图像 (*.tif *.tiff)"),
      &selectedFilter);
  if (path.isEmpty()) {
    return;
  }

  ExportImageFormat fmt = ExportImageFormat::Png;
  const QString lower = path.toLower();
  if (lower.endsWith(QStringLiteral(".jpg")) || lower.endsWith(QStringLiteral(".jpeg")) ||
      selectedFilter.contains(QStringLiteral("JPEG"))) {
    fmt = ExportImageFormat::Jpeg;
    if (!lower.endsWith(QStringLiteral(".jpg")) && !lower.endsWith(QStringLiteral(".jpeg"))) {
      path += QStringLiteral(".jpg");
    }
  } else if (
      lower.endsWith(QStringLiteral(".tif")) || lower.endsWith(QStringLiteral(".tiff")) ||
      selectedFilter.contains(QStringLiteral("TIFF"))) {
    fmt = ExportImageFormat::Tiff;
    if (!lower.endsWith(QStringLiteral(".tif")) && !lower.endsWith(QStringLiteral(".tiff"))) {
      path += QStringLiteral(".tif");
    }
  } else {
    fmt = ExportImageFormat::Png;
    if (!lower.endsWith(QStringLiteral(".png"))) {
      path += QStringLiteral(".png");
    }
  }

  exportImageToFile(path, fmt, 95);
}

bool PaintingWorkspace::exportImageToFile(
    const QString& filePath,
    ExportImageFormat format,
    int jpegQuality) {
  if (isBusy() || filePath.trimmed().isEmpty()) {
    return false;
  }
  auto compSurf = document_.buildExportCompositeSurface();
  if (!compSurf || !compSurf->isValid()) {
    return false;
  }

  const ColorAdjustmentStack adjustments = document_.colorAdjustments();
  const QString fname = QFileInfo(filePath).fileName();
  QString exportErr;
  bool ok = false;
  runBusyTask(
      QStringLiteral("导出成品图片"),
      fname,
      QStringLiteral("正在导出成品图片…"),
      0.05,
      [&](const TaskProgressCallback& report) {
        ok = exportImageSurface(
            *compSurf, adjustments, filePath, format, jpegQuality, report, &exportErr);
      });

  if (!ok) {
    if (isVisible()) {
      QMessageBox::warning(
          this,
          QStringLiteral("导出失败"),
          exportErr.isEmpty() ? QStringLiteral("导出成品图片失败。") : exportErr);
    }
    return false;
  }

  lastOpenDirectory_ = QFileInfo(filePath).absolutePath();
  return true;
}

bool PaintingWorkspace::maybeSaveUnsavedChanges() {
  // First let any in-flight background save complete cleanly before leaving or prompting
  if (isSavingInBackground()) {
    if (!waitForBackgroundSave()) {
      return false;
    }
  }
  if (!projectDirty_) {
    return true;
  }
  const QMessageBox::StandardButton choice = QMessageBox::question(
      this,
      QStringLiteral("保存更改"),
      QStringLiteral("当前项目有尚未保存的修改，是否在离开前保存为 .yunhua 项目？"),
      QMessageBox::Save | QMessageBox::Discard | QMessageBox::Cancel,
      QMessageBox::Save);
  if (choice == QMessageBox::Save) {
    if (!saveProject()) {
      return false;
    }
    return waitForBackgroundSave();
  }
  return choice == QMessageBox::Discard;
}

}  // namespace xuandu
