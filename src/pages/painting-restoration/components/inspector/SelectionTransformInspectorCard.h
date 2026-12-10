#pragma once

#include <QFrame>

#include <array>

#include "pages/painting-restoration/PaintingTypes.h"

class QPushButton;

namespace xuandu {

class SelectionTransformInspectorCard : public QFrame {
  Q_OBJECT

 public:
  explicit SelectionTransformInspectorCard(QWidget* parent = nullptr);

  void setMode(SelectionTransformMode mode);

 signals:
  void modeChanged(xuandu::SelectionTransformMode mode);
  void flipHRequested();
  void flipVRequested();
  void rotate90Requested(bool clockwise);
  void resetRequested();
  void commitRequested();
  void cancelRequested();

 private:
  void updateModeButtons();

  SelectionTransformMode mode_ = SelectionTransformMode::Distort;
  std::array<QPushButton*, 2> modeButtons_ = {};
};

}  // namespace xuandu
