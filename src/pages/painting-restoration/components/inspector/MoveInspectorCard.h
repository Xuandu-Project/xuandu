#pragma once

#include <QFrame>
#include <QRect>

#include <array>

#include "pages/painting-restoration/PaintingTypes.h"

class QCheckBox;
class QLabel;
class QPushButton;

namespace xuandu {

class MoveInspectorCard : public QFrame {
  Q_OBJECT

 public:
  explicit MoveInspectorCard(QWidget* parent = nullptr);

  void setOptions(const MoveToolUiOptions& options);
  void setTargetState(bool hasMovableContent, bool hasSelection, const QRect& bounds);

 signals:
  void showTransformChanged(bool show);
  void alignRequested(xuandu::MoveAlignMode mode);

 private:
  MoveToolUiOptions options_;
  QCheckBox* transformCheck_ = nullptr;
  QLabel* statusBox_ = nullptr;
  std::array<QPushButton*, 6> alignButtons_ = {};
};

}  // namespace xuandu
