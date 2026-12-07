#pragma once

#include <QWidget>

#include <vector>

#include "app/AppRoutes.h"

class QLabel;
class QResizeEvent;
class QVBoxLayout;

namespace xuandu {

class HomePage : public QWidget {
  Q_OBJECT

 public:
  explicit HomePage(QWidget* parent = nullptr);

 signals:
  void openWorkspaceRequested(xuandu::WorkspaceId workspace);
  void tutorialRequested(const QString& title);

 protected:
  void resizeEvent(QResizeEvent* event) override;

 private:
  void buildUi();
  void applyStyleSheet();
  void updateResponsiveMetrics(int viewportWidth, int viewportHeight);

  QVBoxLayout* rootLayout_ = nullptr;
  QWidget* topBalanceSlot_ = nullptr;
  QLabel* wordmarkLabel_ = nullptr;
  QWidget* bottomBalanceSlot_ = nullptr;
  std::vector<QWidget*> actionGroupWidgets_;
};

}  // namespace xuandu
