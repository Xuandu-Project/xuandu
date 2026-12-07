#pragma once

#include <QDialog>
#include <QImage>
#include <QPointF>

#include <array>

#include "core/imaging/ColorRangeEngine.h"
#include "pages/painting-restoration/PaintingTypes.h"

class QCheckBox;
class QComboBox;
class QLabel;
class QPushButton;
class QRadioButton;
class QSlider;
class QWidget;

namespace xuandu {

class ColorRangeDialog : public QDialog {
  Q_OBJECT

 public:
  explicit ColorRangeDialog(QWidget* parent = nullptr);

  void setSourceImage(const QImage& fullImage);
  const ColorRangeParams& params() const { return params_; }
  ColorRangeEyedropperMode eyedropperMode() const { return eyedropperMode_; }
  ColorRangePreviewMode canvasPreviewMode() const { return canvasPreviewMode_; }

  // Called when the user clicks or drags with the eyedropper on the main PaintingCanvas.
  void applySampleFromImage(
      const QPointF& imagePoint,
      ColorRangeEyedropperMode effectiveMode);

 signals:
  void previewImageUpdated(const QImage& canvasPreviewOverlay);
  void eyedropperModeChanged(xuandu::ColorRangeEyedropperMode mode);
  void sampledColorChanged(const QColor& color);
  void colorRangeAccepted(const xuandu::ColorRangeParams& params);
  void colorRangeCancelled();

 protected:
  void closeEvent(QCloseEvent* event) override;
  void reject() override;

 private:
  class PreviewCanvasWidget;

  void buildUi();
  void applyStyleSheet();
  void updateControlVisibility();
  void updateEyedropperButtons();
  void updateSampleSummary();
  void recomputePreview();

  QImage fullSourceImage_;
  ColorRangePreparedImage prepared_;
  ColorRangeParams params_;
  ColorRangeEyedropperMode eyedropperMode_ = ColorRangeEyedropperMode::Sample;
  ColorRangePreviewMode canvasPreviewMode_ = ColorRangePreviewMode::None;
  bool showImageInBox_ = false;
  bool accepted_ = false;

  QComboBox* modeCombo_ = nullptr;
  QCheckBox* localizedCheck_ = nullptr;
  QWidget* fuzzinessRow_ = nullptr;
  QSlider* fuzzinessSlider_ = nullptr;
  QLabel* fuzzinessValueLabel_ = nullptr;

  QWidget* rangeRow_ = nullptr;
  QLabel* rangeNameLabel_ = nullptr;
  QSlider* rangeSlider_ = nullptr;
  QLabel* rangeValueLabel_ = nullptr;

  QWidget* midtoneMaxRow_ = nullptr;
  QSlider* midtoneMaxSlider_ = nullptr;
  QLabel* midtoneMaxValueLabel_ = nullptr;

  PreviewCanvasWidget* previewBox_ = nullptr;
  QRadioButton* selectionRadio_ = nullptr;
  QRadioButton* imageRadio_ = nullptr;
  QComboBox* canvasPreviewCombo_ = nullptr;
  QCheckBox* invertCheck_ = nullptr;

  std::array<QPushButton*, 3> eyedropperButtons_ = {};
  QPushButton* resetSamplesBtn_ = nullptr;
  QLabel* sampleSummaryLabel_ = nullptr;
};

}  // namespace xuandu
