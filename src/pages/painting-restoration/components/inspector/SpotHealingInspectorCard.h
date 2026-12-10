#pragma once

#include <QFrame>

#include <array>

#include "pages/painting-restoration/PaintingTypes.h"

class QCheckBox;
class QPushButton;
class QSlider;

namespace xuandu {

class SpotHealingInspectorCard : public QFrame {
  Q_OBJECT

 public:
  explicit SpotHealingInspectorCard(QWidget* parent = nullptr);

  void setOptions(const SpotHealingUiOptions& options);

 signals:
  void sizeChanged(int sizePx);
  void hardnessChanged(int hardness);
  void typeChanged(xuandu::SpotHealingType type);
  void sampleAllChanged(bool sampleAll);

 private:
  void updateTypeButtons();

  SpotHealingUiOptions options_;
  QSlider* sizeSlider_ = nullptr;
  QSlider* hardnessSlider_ = nullptr;
  QCheckBox* sampleAllCheck_ = nullptr;
  std::array<QPushButton*, 3> typeButtons_ = {};
};

}  // namespace xuandu
