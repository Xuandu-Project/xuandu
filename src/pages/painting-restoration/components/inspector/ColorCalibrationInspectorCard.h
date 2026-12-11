#pragma once

#include <QFrame>
#include <QString>

#include <array>
#include <optional>
#include <vector>

#include "core/imaging/ColorAdjustmentEngine.h"

class QCheckBox;
class QComboBox;
class QLabel;
class QListWidget;
class QPushButton;
class QRadioButton;
class QSlider;
class QSpinBox;
class QStackedWidget;
class QWidget;

namespace xuandu {

class CurveEditorWidget;

class ColorCalibrationInspectorCard : public QFrame {
  Q_OBJECT

 public:
  explicit ColorCalibrationInspectorCard(QWidget* parent = nullptr);

  void setAdjustmentStack(const ColorAdjustmentStack& stack, const QString& preferSelectLayerId = {});
  void setHistogram(const std::array<int, 256>& histogram);
  void setHasCanvasImage(bool hasImage);
  void setPinModeActive(bool active);
  QString selectedAdjustmentLayerId() const { return selectedLayerId_; }

 signals:
  void previewEnabledChanged(bool enabled);
  void addAdjustmentLayerRequested(xuandu::ColorAdjustmentType type);
  void createStandardStackRequested();
  void adjustmentLayerPreviewed(const xuandu::ColorAdjustmentLayer& layer);
  void adjustmentLayerCommitted(
      const xuandu::ColorAdjustmentLayer& beforeLayer,
      const xuandu::ColorAdjustmentLayer& afterLayer,
      const QString& historyLabel);
  void adjustmentLayerEnabledChanged(const QString& layerId, bool enabled);
  void adjustmentLayerMoveRequested(const QString& layerId, int delta);
  void adjustmentLayerDeleteRequested(const QString& layerId);
  void clearAllAdjustmentsRequested();
  void bakeAdjustmentsRequested();
  void savePresetRequested();
  void loadPresetRequested();
  void openInfoPanelRequested();
  void togglePinModeRequested(bool active);

 private:
  void buildUi();
  void buildStackSection(QWidget* parent);
  void buildBrightnessEditor();
  void buildCurvesEditor();
  void buildHueSatEditor();
  void buildSelectiveColorEditor();

  const ColorAdjustmentLayer* findLayer(const QString& id) const;
  ColorAdjustmentLayer* findLayerMutable(const QString& id);
  void refreshLayerList();
  void loadSelectedLayerIntoEditor();
  void refreshHueSatChannelLabels();
  void refreshSelectiveChannelLabels();
  void syncCurveControlsFromLayer();
  void syncHueSatControlsFromLayer();
  void syncSelectiveControlsFromLayer();

  void beginInteractiveEdit();
  void emitLiveLayerPreview();
  void commitInteractiveEdit(const QString& label);

  ColorAdjustmentStack stack_;
  QString selectedLayerId_;
  std::optional<ColorAdjustmentLayer> editBaseline_;
  bool syncingUi_ = false;
  bool hasCanvasImage_ = false;

  // Header & stack controls
  QCheckBox* previewCheck_ = nullptr;
  QPushButton* infoPanelBtn_ = nullptr;
  QPushButton* pinModeBtn_ = nullptr;
  QListWidget* layerList_ = nullptr;
  QPushButton* moveUpBtn_ = nullptr;
  QPushButton* moveDownBtn_ = nullptr;
  QPushButton* deleteLayerBtn_ = nullptr;
  QSlider* opacitySlider_ = nullptr;
  QLabel* opacityValueLabel_ = nullptr;

  // Parameter editors stack (0=empty, 1=BrightnessContrast, 2=Curves, 3=HueSat, 4=SelectiveColor)
  QStackedWidget* editorStack_ = nullptr;

  // 1. Brightness / Contrast
  QSlider* bcBrightnessSlider_ = nullptr;
  QSpinBox* bcBrightnessSpin_ = nullptr;
  QSlider* bcContrastSlider_ = nullptr;
  QSpinBox* bcContrastSpin_ = nullptr;
  QCheckBox* bcLegacyCheck_ = nullptr;

  // 2. Curves
  QComboBox* curveChannelCombo_ = nullptr;
  CurveEditorWidget* curveEditor_ = nullptr;
  QSpinBox* curveInputSpin_ = nullptr;
  QSpinBox* curveOutputSpin_ = nullptr;
  QPushButton* curveDeletePtBtn_ = nullptr;

  // 3. Hue / Saturation
  QComboBox* hsChannelCombo_ = nullptr;
  QSlider* hsHueSlider_ = nullptr;
  QSpinBox* hsHueSpin_ = nullptr;
  QSlider* hsSatSlider_ = nullptr;
  QSpinBox* hsSatSpin_ = nullptr;
  QSlider* hsLightSlider_ = nullptr;
  QSpinBox* hsLightSpin_ = nullptr;

  // 4. Selective Color
  QComboBox* scChannelCombo_ = nullptr;
  QSlider* scCyanSlider_ = nullptr;
  QSpinBox* scCyanSpin_ = nullptr;
  QSlider* scMagentaSlider_ = nullptr;
  QSpinBox* scMagentaSpin_ = nullptr;
  QSlider* scYellowSlider_ = nullptr;
  QSpinBox* scYellowSpin_ = nullptr;
  QSlider* scBlackSlider_ = nullptr;
  QSpinBox* scBlackSpin_ = nullptr;
  QRadioButton* scRelativeRadio_ = nullptr;
  QRadioButton* scAbsoluteRadio_ = nullptr;

  // Footer actions
  QPushButton* bakeBtn_ = nullptr;
  QPushButton* clearAllBtn_ = nullptr;
};

}  // namespace xuandu
