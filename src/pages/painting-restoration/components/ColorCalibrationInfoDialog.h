#pragma once

#include <QDialog>
#include <QString>

#include <vector>

#include "core/imaging/ColorAdjustmentEngine.h"

class QCheckBox;
class QComboBox;
class QDoubleSpinBox;
class QFrame;
class QLabel;
class QLineEdit;
class QPushButton;
class QSpinBox;
class QTableWidget;

namespace xuandu {

class ColorCalibrationInfoDialog : public QDialog {
  Q_OBJECT

 public:
  struct SamplerRowData {
    ColorSamplerPoint point;
    SampledColorReading reading;
  };

  explicit ColorCalibrationInfoDialog(QWidget* parent = nullptr);

  void setLiveReading(const SampledColorReading& reading);
  void setSamplers(const std::vector<SamplerRowData>& rows);
  void setSampleSize(EyedropperSampleSize size);
  void setPinModeActive(bool active);
  void setTolerancePct(double tolerancePct);
  double tolerancePct() const;

 signals:
  void sampleSizeChanged(xuandu::EyedropperSampleSize size);
  void tolerancePctChanged(double tolerancePct);
  void togglePinModeRequested(bool active);
  void samplerTargetUpdated(
      int index,
      const QString& label,
      bool hasTarget,
      const xuandu::CmykColor& targetCmyk,
      const xuandu::HsbColor& targetHsb,
      const QColor& displayColor);
  void removeSamplerRequested(int index);
  void clearSamplersRequested();

 private:
  void buildUi();
  void applyStyleSheet();
  void loadSelectedSamplerToEditor();
  void emitCurrentTargetUpdate();

  bool syncingUi_ = false;
  SampledColorReading lastLiveReading_;
  std::vector<SamplerRowData> rows_;
  int selectedPinIndex_ = -1;

  // Live readout widgets
  QFrame* liveBeforeSwatch_ = nullptr;
  QFrame* liveAfterSwatch_ = nullptr;
  QLabel* liveBeforeText_ = nullptr;
  QLabel* liveAfterText_ = nullptr;
  QLabel* iccProfileLabel_ = nullptr;

  // Toolbar widgets
  QComboBox* sampleSizeCombo_ = nullptr;
  QDoubleSpinBox* toleranceSpin_ = nullptr;
  QPushButton* pinToggleBtn_ = nullptr;
  QPushButton* removePinBtn_ = nullptr;
  QPushButton* clearPinsBtn_ = nullptr;

  // Color card verification table
  QTableWidget* table_ = nullptr;

  // Selected pin target editor
  QWidget* targetEditorBox_ = nullptr;
  QLineEdit* pinLabelEdit_ = nullptr;
  QCheckBox* hasTargetCheck_ = nullptr;
  QSpinBox* targetCSpin_ = nullptr;
  QSpinBox* targetMSpin_ = nullptr;
  QSpinBox* targetYSpin_ = nullptr;
  QSpinBox* targetKSpin_ = nullptr;
  QSpinBox* targetHSpin_ = nullptr;
  QSpinBox* targetSSpin_ = nullptr;
  QSpinBox* targetBSpin_ = nullptr;
  QPushButton* useLiveAsTargetBtn_ = nullptr;
};

}  // namespace xuandu
