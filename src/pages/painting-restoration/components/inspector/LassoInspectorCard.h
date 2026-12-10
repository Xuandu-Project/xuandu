#pragma once

#include <QFrame>
#include <QRect>

#include <array>

#include "pages/painting-restoration/PaintingTypes.h"

class QCheckBox;
class QLabel;
class QPushButton;
class QSlider;

namespace xuandu {

class LassoInspectorCard : public QFrame {
  Q_OBJECT

 public:
  explicit LassoInspectorCard(QWidget* parent = nullptr);

  void setOptions(const LassoUiOptions& options);
  void setSelectionState(
      bool hasCanvas,
      bool hasSelection,
      const QRect& bounds,
      bool hasVisibleContour,
      bool canExtractPixels);

 signals:
  void modeChanged(xuandu::LassoSelectionMode mode);
  void featherChanged(int featherPx);
  void antiAliasChanged(bool antiAlias);
  void selectAllRequested();
  void invertRequested();
  void deselectRequested();
  void clearContentRequested();
  void layerViaCopyRequested();
  void layerViaCutRequested();
  void colorRangeRequested();
  void transformSelectionRequested(xuandu::SelectionTransformMode mode);

 private:
  void updateModeButtons();

  LassoUiOptions options_;
  QSlider* featherSlider_ = nullptr;
  QCheckBox* antiAliasCheck_ = nullptr;
  QLabel* statusBox_ = nullptr;
  QLabel* noticeLabel_ = nullptr;
  QPushButton* colorRangeQuickButton_ = nullptr;
  QPushButton* transformSelectionQuickButton_ = nullptr;
  std::array<QPushButton*, 4> modeButtons_ = {};
  std::array<QPushButton*, 6> actionButtons_ = {};
};

}  // namespace xuandu
