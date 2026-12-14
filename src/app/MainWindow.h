#pragma once

#include <QMainWindow>

#include <functional>
#include <unordered_map>

#include "app/AppRoutes.h"

class QAction;
class QCloseEvent;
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

 protected:
  void closeEvent(QCloseEvent* event) override;

 private:
  void setupMenuBar();
  void setupViewStack();
  void applyViewChrome(AppView view);
  void updateEditActionsState();
  void updateWindowTitle();

  AppView activeView_ = AppView::Home;
  QStackedWidget* viewStack_ = nullptr;
  HomePage* homePage_ = nullptr;
  QAction* openProjectAction_ = nullptr;
  QAction* openImageAction_ = nullptr;
  QAction* saveProjectAction_ = nullptr;
  QAction* saveProjectAsAction_ = nullptr;
  QAction* exportImageAction_ = nullptr;
  QAction* undoAction_ = nullptr;
  QAction* redoAction_ = nullptr;
  QAction* layerNewAction_ = nullptr;
  QAction* layerDuplicateAction_ = nullptr;
  QAction* layerNewGroupAction_ = nullptr;
  QAction* layerGroupSelAction_ = nullptr;
  QAction* layerUngroupAction_ = nullptr;
  QAction* layerToggleVisAction_ = nullptr;
  QAction* layerToggleLockAction_ = nullptr;
  QAction* layerRenameAction_ = nullptr;
  QAction* layerArrangeFrontAction_ = nullptr;
  QAction* layerArrangeForwardAction_ = nullptr;
  QAction* layerArrangeBackwardAction_ = nullptr;
  QAction* layerArrangeBackAction_ = nullptr;
  QAction* layerMergeDownAction_ = nullptr;
  QAction* layerMergeVisibleAction_ = nullptr;
  QAction* layerStampVisibleAction_ = nullptr;
  QAction* layerFlattenAction_ = nullptr;
  QAction* layerDeleteAction_ = nullptr;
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
