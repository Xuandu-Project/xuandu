#pragma once

#include <QMainWindow>

#include <functional>
#include <unordered_map>

#include "app/AppRoutes.h"

class QAction;
class QStackedWidget;
class QWidget;

namespace xuandu {

class HomePage;

class MainWindow : public QMainWindow {
  Q_OBJECT

 public:
  using WorkspaceFactory = std::function<QWidget*(QWidget* parent)>;

  explicit MainWindow(QWidget* parent = nullptr);

  void registerWorkspaceFactory(WorkspaceId id, WorkspaceFactory factory);
  void openWorkspace(WorkspaceId id);
  void returnToHome();
  void openAiSettingsDialog();

 private:
  void setupMenuBar();
  void setupViewStack();
  void applyViewChrome(AppView view);
  void updateEditActionsState();

  AppView activeView_ = AppView::Home;
  QStackedWidget* viewStack_ = nullptr;
  HomePage* homePage_ = nullptr;
  QAction* undoAction_ = nullptr;
  QAction* redoAction_ = nullptr;
  QAction* selectAllAction_ = nullptr;
  QAction* deselectAction_ = nullptr;
  QAction* invertSelectAction_ = nullptr;
  QAction* transformSelectFreeAction_ = nullptr;
  QAction* transformSelectDistortAction_ = nullptr;
  QAction* colorRangeAction_ = nullptr;
  QAction* aiSettingsAction_ = nullptr;
  std::unordered_map<WorkspaceId, WorkspaceFactory> workspaceFactories_;
  std::unordered_map<WorkspaceId, QWidget*> mountedWorkspaces_;
};

}  // namespace xuandu
