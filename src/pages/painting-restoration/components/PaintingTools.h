#pragma once

#include <QColor>
#include <QFrame>

#include "pages/painting-restoration/PaintingTypes.h"

class QLabel;
class QPushButton;

namespace xuandu {

class ColorWheel;

class PaintingTools : public QFrame {
  Q_OBJECT

 public:
  explicit PaintingTools(QWidget* parent = nullptr);

  void setActiveTool(PaintingActiveTool tool);
  void setCanDuplicateLayer(bool enabled);
  void setImporting(bool importing);
  void setImportError(const QString& errorMessage);
  void setSelectedColor(const QColor& color);
  QColor selectedColor() const;
  void applyResponsiveMetrics(int panelWidth, int backButtonMinHeight);

 signals:
  void backRequested();
  void saveProjectRequested();
  void saveProjectAsRequested();
  void openFileRequested();
  void createLayerRequested();
  void duplicateLayerRequested();
  void createGroupRequested();
  void toggleMoveRequested();
  void toggleLassoRequested();
  void toggleCloneStampRequested();
  void toggleSpotHealingRequested();
  void toggleAiRestorationRequested();
  void toggleColorCalibrationRequested();
  void toggleEyedropperRequested();

 private:
  void buildUi();
  void applyStyleSheet();
  void updateToolButtonStates();
  void syncColorReadout(const QColor& color);

  PaintingActiveTool activeTool_ = PaintingActiveTool::None;
  QPushButton* backButton_ = nullptr;
  QPushButton* saveProjectButton_ = nullptr;
  QPushButton* saveAsProjectButton_ = nullptr;
  QPushButton* openButton_ = nullptr;
  QLabel* importErrorLabel_ = nullptr;
  ColorWheel* colorWheel_ = nullptr;
  QFrame* colorSwatch_ = nullptr;
  QLabel* colorHexLabel_ = nullptr;
  QPushButton* duplicateLayerButton_ = nullptr;
  QPushButton* moveButton_ = nullptr;
  QPushButton* lassoButton_ = nullptr;
  QPushButton* cloneStampButton_ = nullptr;
  QPushButton* spotHealingButton_ = nullptr;
  QPushButton* aiRestorationButton_ = nullptr;
  QPushButton* colorCalibrationButton_ = nullptr;
  QPushButton* eyedropperButton_ = nullptr;
};

}  // namespace xuandu
