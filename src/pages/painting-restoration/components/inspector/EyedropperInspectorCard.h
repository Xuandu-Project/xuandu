#pragma once

#include <QFrame>

#include "core/imaging/ColorAdjustmentEngine.h"

class QComboBox;
class QLabel;
class QPushButton;
class QRadioButton;

namespace xuandu {

class EyedropperInspectorCard : public QFrame {
  Q_OBJECT

 public:
  explicit EyedropperInspectorCard(QWidget* parent = nullptr);

  void setPinMode(bool pinMode);
  void setSampleSize(EyedropperSampleSize size);
  void setLiveReading(const SampledColorReading& reading);
  void setPinCount(int count);

 signals:
  void pinModeChanged(bool pinMode);
  void sampleSizeChanged(xuandu::EyedropperSampleSize size);
  void openInfoPanelRequested();
  void clearPinsRequested();

 private:
  void buildUi();

  bool syncingUi_ = false;
  QRadioButton* liveRadio_ = nullptr;
  QRadioButton* pinRadio_ = nullptr;
  QComboBox* sampleSizeCombo_ = nullptr;
  QFrame* beforeSwatch_ = nullptr;
  QFrame* afterSwatch_ = nullptr;
  QLabel* cmykLabel_ = nullptr;
  QLabel* hsbLabel_ = nullptr;
  QLabel* rgbLabel_ = nullptr;
  QLabel* pinCountLabel_ = nullptr;
  QPushButton* clearPinsBtn_ = nullptr;
};

}  // namespace xuandu
