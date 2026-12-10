#pragma once

#include <QFrame>
#include <QPoint>
#include <QString>

#include <array>
#include <optional>

#include "pages/painting-restoration/PaintingTypes.h"

class QCheckBox;
class QLabel;
class QPushButton;
class QSlider;

namespace xuandu {

class CloneStampInspectorCard : public QFrame {
  Q_OBJECT

 public:
  explicit CloneStampInspectorCard(QWidget* parent = nullptr);

  void setOptions(const CloneStampUiOptions& options);
  void setSamplePoint(std::optional<QPoint> samplePoint);
  void setNotice(const QString& notice);

 signals:
  void sizeChanged(int sizePx);
  void hardnessChanged(int hardness);
  void opacityChanged(int opacity);
  void flowChanged(int flow);
  void alignedChanged(bool aligned);
  void sampleModeChanged(xuandu::CloneSampleMode mode);

 private:
  void updateSampleButtons();

  CloneStampUiOptions options_;
  QSlider* sizeSlider_ = nullptr;
  QSlider* hardnessSlider_ = nullptr;
  QSlider* opacitySlider_ = nullptr;
  QSlider* flowSlider_ = nullptr;
  QCheckBox* alignedCheck_ = nullptr;
  QLabel* statusBox_ = nullptr;
  QLabel* noticeLabel_ = nullptr;
  std::array<QPushButton*, 2> sampleButtons_ = {};
};

}  // namespace xuandu
