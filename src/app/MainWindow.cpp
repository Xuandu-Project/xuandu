#include "app/MainWindow.h"

#include <QAction>
#include <QApplication>
#include <QCoreApplication>
#include <QKeySequence>
#include <QMenuBar>
#include <QMessageBox>
#include <QStackedWidget>

#include "components/AiSettingsDialog.h"
#include "pages/home/HomeLayoutMetrics.h"
#include "pages/home/HomePage.h"
#include "pages/painting-restoration/PaintingWorkspace.h"

namespace xuandu {

MainWindow::MainWindow(QWidget* parent) : QMainWindow(parent) {
  setMinimumSize(kHomeMinimumWidth, kHomeMinimumHeight);
  resize(kHomeDefaultWidth, kHomeDefaultHeight);

  setupMenuBar();
  setupViewStack();
  registerWorkspaceFactory(WorkspaceId::PaintingRestoration, [this](QWidget* stackParent) {
    auto* workspace = new PaintingWorkspace(stackParent);
    connect(workspace, &PaintingWorkspace::backRequested, this, &MainWindow::returnToHome);
    connect(
        workspace,
        &PaintingWorkspace::aiSettingsRequested,
        this,
        &MainWindow::openAiSettingsDialog);
    connect(
        workspace,
        &PaintingWorkspace::historyStateChanged,
        this,
        [this](bool canUndo, bool canRedo) {
          if (activeView_ == AppView::PaintingRestoration) {
            if (undoAction_) {
              undoAction_->setEnabled(canUndo);
            }
            if (redoAction_) {
              redoAction_->setEnabled(canRedo);
            }
          }
        });
    connect(
        workspace,
        &PaintingWorkspace::selectionActionsStateChanged,
        this,
        [this](bool hasCanvas, bool hasSelection, bool canColorRange) {
          if (activeView_ == AppView::PaintingRestoration) {
            if (selectAllAction_) selectAllAction_->setEnabled(hasCanvas);
            if (deselectAction_) deselectAction_->setEnabled(hasSelection);
            if (invertSelectAction_) invertSelectAction_->setEnabled(hasSelection);
            if (transformSelectFreeAction_) transformSelectFreeAction_->setEnabled(hasSelection);
            if (transformSelectDistortAction_) transformSelectDistortAction_->setEnabled(hasSelection);
            if (colorRangeAction_) colorRangeAction_->setEnabled(canColorRange);
          }
        });
    return workspace;
  });
  applyViewChrome(AppView::Home);
}

void MainWindow::registerWorkspaceFactory(WorkspaceId id, WorkspaceFactory factory) {
  workspaceFactories_[id] = std::move(factory);
}

void MainWindow::openWorkspace(WorkspaceId id) {
  QWidget* workspaceWidget = nullptr;
  if (auto mountedIt = mountedWorkspaces_.find(id); mountedIt != mountedWorkspaces_.end()) {
    workspaceWidget = mountedIt->second;
  } else if (auto factoryIt = workspaceFactories_.find(id);
             factoryIt != workspaceFactories_.end() && factoryIt->second) {
    workspaceWidget = factoryIt->second(viewStack_);
    if (workspaceWidget) {
      mountedWorkspaces_.emplace(id, workspaceWidget);
      viewStack_->addWidget(workspaceWidget);
    }
  }

  if (!workspaceWidget) {
    const QString label = workspaceLabel(id);
    QMessageBox::information(
        this,
        label,
        QStringLiteral("「%1」工作区尚未在 Qt 版本中实现。").arg(label));
    return;
  }

  viewStack_->setCurrentWidget(workspaceWidget);
  applyViewChrome(toAppView(id));
}

void MainWindow::returnToHome() {
  viewStack_->setCurrentWidget(homePage_);
  applyViewChrome(AppView::Home);
}

void MainWindow::openAiSettingsDialog() {
  AiSettingsDialog dialog(this);
  if (dialog.exec() == QDialog::Accepted) {
    if (auto it = mountedWorkspaces_.find(WorkspaceId::PaintingRestoration);
        it != mountedWorkspaces_.end()) {
      if (auto* ws = qobject_cast<PaintingWorkspace*>(it->second)) {
        ws->refreshAiSettingsState();
      }
    }
  }
}

void MainWindow::setupMenuBar() {
  auto* fileMenu = menuBar()->addMenu(QStringLiteral("文件(&F)"));

  auto* aboutAction = fileMenu->addAction(QStringLiteral("关于(&A)"));
  connect(aboutAction, &QAction::triggered, this, [this]() {
    QMessageBox::about(
        this,
        QStringLiteral("关于"),
        QStringLiteral("%1\n版本 %2\n\n基于 Qt 6（LGPLv3 动态链接）构建。")
            .arg(appTitle(), QCoreApplication::applicationVersion()));
  });

  auto* aboutQtAction = fileMenu->addAction(QStringLiteral("关于 Qt(&Q)"));
  connect(aboutQtAction, &QAction::triggered, qApp, &QApplication::aboutQt);

  fileMenu->addSeparator();
  auto* quitAction = fileMenu->addAction(QStringLiteral("退出(&X)"));
  quitAction->setShortcut(QKeySequence::Quit);
  connect(quitAction, &QAction::triggered, this, &QWidget::close);

  auto* editMenu = menuBar()->addMenu(QStringLiteral("编辑(&E)"));
  undoAction_ = editMenu->addAction(QStringLiteral("撤销(&U)"));
  undoAction_->setShortcut(QKeySequence::Undo);
  undoAction_->setEnabled(false);
  connect(undoAction_, &QAction::triggered, this, [this]() {
    if (activeView_ == AppView::PaintingRestoration) {
      if (auto* ws = qobject_cast<PaintingWorkspace*>(viewStack_->currentWidget())) {
        ws->undo();
      }
    }
  });

  redoAction_ = editMenu->addAction(QStringLiteral("重做(&R)"));
  redoAction_->setShortcuts({QKeySequence(Qt::CTRL | Qt::SHIFT | Qt::Key_Z), QKeySequence::Redo});
  redoAction_->setEnabled(false);
  connect(redoAction_, &QAction::triggered, this, [this]() {
    if (activeView_ == AppView::PaintingRestoration) {
      if (auto* ws = qobject_cast<PaintingWorkspace*>(viewStack_->currentWidget())) {
        ws->redo();
      }
    }
  });

  auto* selectMenu = menuBar()->addMenu(QStringLiteral("选择(&S)"));
  selectAllAction_ = selectMenu->addAction(QStringLiteral("全选(&A)\tCtrl+A"));
  selectAllAction_->setEnabled(false);
  connect(selectAllAction_, &QAction::triggered, this, [this]() {
    if (activeView_ == AppView::PaintingRestoration) {
      if (auto* ws = qobject_cast<PaintingWorkspace*>(viewStack_->currentWidget())) {
        ws->selectAllSelection();
      }
    }
  });

  deselectAction_ = selectMenu->addAction(QStringLiteral("取消选择(&D)\tCtrl+D"));
  deselectAction_->setEnabled(false);
  connect(deselectAction_, &QAction::triggered, this, [this]() {
    if (activeView_ == AppView::PaintingRestoration) {
      if (auto* ws = qobject_cast<PaintingWorkspace*>(viewStack_->currentWidget())) {
        ws->deselectSelection();
      }
    }
  });

  invertSelectAction_ = selectMenu->addAction(QStringLiteral("反向(&I)\tCtrl+Shift+I"));
  invertSelectAction_->setEnabled(false);
  connect(invertSelectAction_, &QAction::triggered, this, [this]() {
    if (activeView_ == AppView::PaintingRestoration) {
      if (auto* ws = qobject_cast<PaintingWorkspace*>(viewStack_->currentWidget())) {
        ws->invertSelection();
      }
    }
  });

  selectMenu->addSeparator();
  auto* transformSelectMenu = selectMenu->addMenu(QStringLiteral("变换选区(&T)"));
  transformSelectMenu->setObjectName(QStringLiteral("menuSelectTransformSubmenu"));

  transformSelectFreeAction_ =
      transformSelectMenu->addAction(QStringLiteral("自由变换选区(&F)"));
  transformSelectFreeAction_->setObjectName(QStringLiteral("menuSelectTransformFreeAction"));
  transformSelectFreeAction_->setEnabled(false);
  connect(transformSelectFreeAction_, &QAction::triggered, this, [this]() {
    if (activeView_ == AppView::PaintingRestoration) {
      if (auto* ws = qobject_cast<PaintingWorkspace*>(viewStack_->currentWidget())) {
        ws->beginSelectionTransform(SelectionTransformMode::FreeTransform);
      }
    }
  });

  transformSelectDistortAction_ = transformSelectMenu->addAction(QStringLiteral("扭曲(&D)"));
  transformSelectDistortAction_->setObjectName(QStringLiteral("menuSelectTransformDistortAction"));
  transformSelectDistortAction_->setEnabled(false);
  connect(transformSelectDistortAction_, &QAction::triggered, this, [this]() {
    if (activeView_ == AppView::PaintingRestoration) {
      if (auto* ws = qobject_cast<PaintingWorkspace*>(viewStack_->currentWidget())) {
        ws->beginSelectionTransform(SelectionTransformMode::Distort);
      }
    }
  });

  selectMenu->addSeparator();
  colorRangeAction_ = selectMenu->addAction(QStringLiteral("色彩范围(&C)…"));
  colorRangeAction_->setObjectName(QStringLiteral("menuSelectColorRangeAction"));
  colorRangeAction_->setEnabled(false);
  connect(colorRangeAction_, &QAction::triggered, this, [this]() {
    if (activeView_ == AppView::PaintingRestoration) {
      if (auto* ws = qobject_cast<PaintingWorkspace*>(viewStack_->currentWidget())) {
        ws->openColorRangeDialog();
      }
    }
  });

  auto* settingsMenu = menuBar()->addMenu(QStringLiteral("设置(&T)"));
  settingsMenu->setObjectName(QStringLiteral("menuSettings"));
  aiSettingsAction_ = settingsMenu->addAction(QStringLiteral("AI 模型设置(&A)…"));
  aiSettingsAction_->setObjectName(QStringLiteral("menuSettingsAiAction"));
  connect(aiSettingsAction_, &QAction::triggered, this, &MainWindow::openAiSettingsDialog);
}

void MainWindow::setupViewStack() {
  viewStack_ = new QStackedWidget(this);
  homePage_ = new HomePage(viewStack_);
  viewStack_->addWidget(homePage_);
  viewStack_->setCurrentWidget(homePage_);

  connect(homePage_, &HomePage::openWorkspaceRequested, this, &MainWindow::openWorkspace);

  setCentralWidget(viewStack_);
}

void MainWindow::applyViewChrome(AppView view) {
  const bool wasInWorkspace = isWorkspaceView(activeView_);
  const bool inWorkspace = isWorkspaceView(view);
  activeView_ = view;

  setWindowTitle(viewTitle(view));
  menuBar()->setVisible(inWorkspace);
  updateEditActionsState();

  if (inWorkspace && !wasInWorkspace) {
    showMaximized();
  } else if (!inWorkspace && wasInWorkspace) {
    if (isMaximized()) {
      showNormal();
    }
    resize(kHomeDefaultWidth, kHomeDefaultHeight);
  }
}

void MainWindow::updateEditActionsState() {
  bool canUndo = false;
  bool canRedo = false;
  bool hasCanvas = false;
  bool hasSelection = false;
  bool canColorRange = false;
  if (activeView_ == AppView::PaintingRestoration && viewStack_) {
    if (auto* ws = qobject_cast<PaintingWorkspace*>(viewStack_->currentWidget())) {
      canUndo = ws->canUndo();
      canRedo = ws->canRedo();
      hasCanvas = ws->document().activeLayer() != nullptr;
      hasSelection = ws->document().hasPixelSelection();
      canColorRange = ws->canOpenColorRange();
    }
  }
  if (undoAction_) {
    undoAction_->setEnabled(canUndo);
  }
  if (redoAction_) {
    redoAction_->setEnabled(canRedo);
  }
  if (selectAllAction_) {
    selectAllAction_->setEnabled(hasCanvas);
  }
  if (deselectAction_) {
    deselectAction_->setEnabled(hasSelection);
  }
  if (invertSelectAction_) {
    invertSelectAction_->setEnabled(hasSelection);
  }
  if (transformSelectFreeAction_) {
    transformSelectFreeAction_->setEnabled(hasSelection);
  }
  if (transformSelectDistortAction_) {
    transformSelectDistortAction_->setEnabled(hasSelection);
  }
  if (colorRangeAction_) {
    colorRangeAction_->setEnabled(canColorRange);
  }
}

}  // namespace xuandu
