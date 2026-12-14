#include "app/MainWindow.h"

#include <QAction>
#include <QApplication>
#include <QCloseEvent>
#include <QCoreApplication>
#include <QFileInfo>
#include <QKeySequence>
#include <QMenuBar>
#include <QMessageBox>
#include <QStackedWidget>

#include <algorithm>
#include <cmath>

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
    connect(workspace, &PaintingWorkspace::backRequested, this, [this, workspace]() {
      if (workspace->maybeSaveUnsavedChanges()) {
        returnToHome();
      }
    });
    connect(
        workspace,
        &PaintingWorkspace::projectStateChanged,
        this,
        [this](const QString&, bool) {
          updateWindowTitle();
          updateEditActionsState();
        });
    connect(
        workspace,
        &PaintingWorkspace::backgroundSaveStateChanged,
        this,
        [this](bool, double, const QString&) { updateWindowTitle(); });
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
    connect(
        workspace,
        &PaintingWorkspace::layerActionsStateChanged,
        this,
        &MainWindow::updateEditActionsState);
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

  openProjectAction_ = fileMenu->addAction(QStringLiteral("打开项目(&P)…"));
  openProjectAction_->setObjectName(QStringLiteral("menuFileOpenProjectAction"));
  connect(openProjectAction_, &QAction::triggered, this, [this]() {
    if (activeView_ != AppView::PaintingRestoration) {
      openWorkspace(WorkspaceId::PaintingRestoration);
    }
    if (auto* ws = qobject_cast<PaintingWorkspace*>(viewStack_->currentWidget())) {
      ws->openProjectDialog();
    }
  });

  openImageAction_ = fileMenu->addAction(QStringLiteral("打开图片(&I)…\tCtrl+O"));
  openImageAction_->setObjectName(QStringLiteral("menuFileOpenImageAction"));
  connect(openImageAction_, &QAction::triggered, this, [this]() {
    if (activeView_ == AppView::PaintingRestoration) {
      if (auto* ws = qobject_cast<PaintingWorkspace*>(viewStack_->currentWidget())) {
        ws->openFilesDialog();
      }
    }
  });

  fileMenu->addSeparator();
  saveProjectAction_ = fileMenu->addAction(QStringLiteral("保存项目(&S)\tCtrl+S"));
  saveProjectAction_->setObjectName(QStringLiteral("menuFileSaveProjectAction"));
  connect(saveProjectAction_, &QAction::triggered, this, [this]() {
    if (activeView_ == AppView::PaintingRestoration) {
      if (auto* ws = qobject_cast<PaintingWorkspace*>(viewStack_->currentWidget())) {
        ws->saveProject();
      }
    }
  });

  saveProjectAsAction_ = fileMenu->addAction(QStringLiteral("项目另存为(&A)…\tCtrl+Shift+S"));
  saveProjectAsAction_->setObjectName(QStringLiteral("menuFileSaveProjectAsAction"));
  connect(saveProjectAsAction_, &QAction::triggered, this, [this]() {
    if (activeView_ == AppView::PaintingRestoration) {
      if (auto* ws = qobject_cast<PaintingWorkspace*>(viewStack_->currentWidget())) {
        ws->saveProjectAs();
      }
    }
  });

  fileMenu->addSeparator();
  exportImageAction_ = fileMenu->addAction(QStringLiteral("导出成品图片(&E)…\tCtrl+Alt+Shift+S"));
  exportImageAction_->setObjectName(QStringLiteral("menuFileExportImageAction"));
  connect(exportImageAction_, &QAction::triggered, this, [this]() {
    if (activeView_ == AppView::PaintingRestoration) {
      if (auto* ws = qobject_cast<PaintingWorkspace*>(viewStack_->currentWidget())) {
        ws->exportImageDialog();
      }
    }
  });

  fileMenu->addSeparator();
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

  auto* layerMenu = menuBar()->addMenu(QStringLiteral("图层(&L)"));
  layerMenu->setObjectName(QStringLiteral("menuLayer"));

  auto withWorkspace = [this](auto fn) {
    return [this, fn]() {
      if (activeView_ == AppView::PaintingRestoration) {
        if (auto* ws = qobject_cast<PaintingWorkspace*>(viewStack_->currentWidget())) {
          fn(ws);
        }
      }
    };
  };

  layerNewAction_ = layerMenu->addAction(QStringLiteral("新建图层(&N)\tCtrl+Shift+N"));
  connect(layerNewAction_, &QAction::triggered, this, withWorkspace([](PaintingWorkspace* ws) {
            ws->createNewLayer();
          }));
  layerDuplicateAction_ = layerMenu->addAction(QStringLiteral("复制图层/组(&J)\tCtrl+J"));
  connect(layerDuplicateAction_, &QAction::triggered, this, withWorkspace([](PaintingWorkspace* ws) {
            ws->duplicateSelection();
          }));
  layerMenu->addSeparator();

  layerNewGroupAction_ = layerMenu->addAction(QStringLiteral("新建图层组(&G)"));
  connect(layerNewGroupAction_, &QAction::triggered, this, withWorkspace([](PaintingWorkspace* ws) {
            ws->createNewGroup(false);
          }));
  layerGroupSelAction_ = layerMenu->addAction(QStringLiteral("图层编组(&B)\tCtrl+G"));
  connect(layerGroupSelAction_, &QAction::triggered, this, withWorkspace([](PaintingWorkspace* ws) {
            ws->createNewGroup(true);
          }));
  layerUngroupAction_ = layerMenu->addAction(QStringLiteral("取消图层编组(&U)\tCtrl+Shift+G"));
  connect(layerUngroupAction_, &QAction::triggered, this, withWorkspace([](PaintingWorkspace* ws) {
            ws->ungroupActive();
          }));
  layerMenu->addSeparator();

  layerToggleVisAction_ = layerMenu->addAction(QStringLiteral("显示 / 隐藏图层或组(&V)"));
  connect(layerToggleVisAction_, &QAction::triggered, this, withWorkspace([](PaintingWorkspace* ws) {
            ws->toggleActiveVisibility();
          }));
  layerToggleLockAction_ = layerMenu->addAction(QStringLiteral("锁定 / 解锁图层或组(&K)"));
  connect(layerToggleLockAction_, &QAction::triggered, this, withWorkspace([](PaintingWorkspace* ws) {
            ws->toggleActiveLock();
          }));
  layerRenameAction_ = layerMenu->addAction(QStringLiteral("重命名图层或组(&R)…"));
  connect(layerRenameAction_, &QAction::triggered, this, withWorkspace([](PaintingWorkspace* ws) {
            ws->renameActiveLayerOrGroup();
          }));
  layerMenu->addSeparator();

  auto* arrangeMenu = layerMenu->addMenu(QStringLiteral("排列(&A)"));
  layerArrangeFrontAction_ = arrangeMenu->addAction(QStringLiteral("置为顶层\tCtrl+Shift+]"));
  connect(layerArrangeFrontAction_, &QAction::triggered, this, withWorkspace([](PaintingWorkspace* ws) {
            ws->arrangeSelectedLayers(LayerArrangeAction::BringToFront);
          }));
  layerArrangeForwardAction_ = arrangeMenu->addAction(QStringLiteral("上移一层\tCtrl+]"));
  connect(layerArrangeForwardAction_, &QAction::triggered, this, withWorkspace([](PaintingWorkspace* ws) {
            ws->arrangeSelectedLayers(LayerArrangeAction::StepForward);
          }));
  layerArrangeBackwardAction_ = arrangeMenu->addAction(QStringLiteral("下移一层\tCtrl+["));
  connect(layerArrangeBackwardAction_, &QAction::triggered, this, withWorkspace([](PaintingWorkspace* ws) {
            ws->arrangeSelectedLayers(LayerArrangeAction::StepBackward);
          }));
  layerArrangeBackAction_ = arrangeMenu->addAction(QStringLiteral("置为底层\tCtrl+Shift+["));
  connect(layerArrangeBackAction_, &QAction::triggered, this, withWorkspace([](PaintingWorkspace* ws) {
            ws->arrangeSelectedLayers(LayerArrangeAction::SendToBack);
          }));
  layerMenu->addSeparator();

  layerMergeDownAction_ = layerMenu->addAction(QStringLiteral("向下合并 / 合并图层(&E)\tCtrl+E"));
  connect(layerMergeDownAction_, &QAction::triggered, this, withWorkspace([](PaintingWorkspace* ws) {
            ws->mergeDownOrSelected();
          }));
  layerMergeVisibleAction_ = layerMenu->addAction(QStringLiteral("合并可见图层(&M)\tCtrl+Shift+E"));
  connect(layerMergeVisibleAction_, &QAction::triggered, this, withWorkspace([](PaintingWorkspace* ws) {
            ws->mergeVisibleLayers();
          }));
  layerStampVisibleAction_ = layerMenu->addAction(QStringLiteral("盖印可见图层(&S)\tCtrl+Alt+Shift+E"));
  connect(layerStampVisibleAction_, &QAction::triggered, this, withWorkspace([](PaintingWorkspace* ws) {
            ws->stampVisibleLayers();
          }));
  layerFlattenAction_ = layerMenu->addAction(QStringLiteral("拼合图像(&F)"));
  connect(layerFlattenAction_, &QAction::triggered, this, withWorkspace([](PaintingWorkspace* ws) {
            ws->flattenImage();
          }));
  layerMenu->addSeparator();

  layerDeleteAction_ = layerMenu->addAction(QStringLiteral("删除选中图层或组(&D)"));
  connect(layerDeleteAction_, &QAction::triggered, this, withWorkspace([](PaintingWorkspace* ws) {
            ws->deleteActiveSelection();
          }));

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

  updateWindowTitle();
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
  bool inPainting = false;
  bool canDup = false;
  bool hasLayerSel = false;
  bool hasLayerOrGroup = false;
  bool canUngroup = false;
  bool canMergeDown = false;
  bool canMergeVis = false;
  if (activeView_ == AppView::PaintingRestoration && viewStack_) {
    if (auto* ws = qobject_cast<PaintingWorkspace*>(viewStack_->currentWidget())) {
      inPainting = true;
      canUndo = ws->canUndo();
      canRedo = ws->canRedo();
      hasCanvas = ws->document().activeLayer() != nullptr;
      hasSelection = ws->document().hasPixelSelection();
      canColorRange = ws->canOpenColorRange();
      canDup = ws->document().canDuplicateSelection();
      hasLayerSel = !ws->document().selection().selectedLayerIds.empty();
      hasLayerOrGroup = hasLayerSel || !ws->document().selection().selectedGroupId.isEmpty();
      canUngroup = ws->document().canUngroupActive();
      canMergeDown = ws->document().canMergeDownOrSelected();
      canMergeVis = ws->document().canMergeVisible();
    }
  }
  if (undoAction_) {
    undoAction_->setEnabled(canUndo);
  }
  if (redoAction_) {
    redoAction_->setEnabled(canRedo);
  }
  if (openProjectAction_) openProjectAction_->setEnabled(inPainting);
  if (openImageAction_) openImageAction_->setEnabled(inPainting);
  if (saveProjectAction_) saveProjectAction_->setEnabled(inPainting);
  if (saveProjectAsAction_) saveProjectAsAction_->setEnabled(inPainting);
  if (exportImageAction_) exportImageAction_->setEnabled(inPainting && hasCanvas);
  if (layerNewAction_) layerNewAction_->setEnabled(inPainting);
  if (layerDuplicateAction_) layerDuplicateAction_->setEnabled(canDup);
  if (layerNewGroupAction_) layerNewGroupAction_->setEnabled(inPainting);
  if (layerGroupSelAction_) layerGroupSelAction_->setEnabled(hasLayerSel);
  if (layerUngroupAction_) layerUngroupAction_->setEnabled(canUngroup);
  if (layerToggleVisAction_) layerToggleVisAction_->setEnabled(hasLayerOrGroup);
  if (layerToggleLockAction_) layerToggleLockAction_->setEnabled(hasLayerOrGroup);
  if (layerRenameAction_) layerRenameAction_->setEnabled(hasLayerOrGroup);
  if (layerArrangeFrontAction_) layerArrangeFrontAction_->setEnabled(hasLayerSel);
  if (layerArrangeForwardAction_) layerArrangeForwardAction_->setEnabled(hasLayerSel);
  if (layerArrangeBackwardAction_) layerArrangeBackwardAction_->setEnabled(hasLayerSel);
  if (layerArrangeBackAction_) layerArrangeBackAction_->setEnabled(hasLayerSel);
  if (layerMergeDownAction_) layerMergeDownAction_->setEnabled(canMergeDown);
  if (layerMergeVisibleAction_) layerMergeVisibleAction_->setEnabled(canMergeVis);
  if (layerStampVisibleAction_) layerStampVisibleAction_->setEnabled(canMergeVis);
  if (layerFlattenAction_) layerFlattenAction_->setEnabled(canMergeVis);
  if (layerDeleteAction_) layerDeleteAction_->setEnabled(hasLayerOrGroup);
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

void MainWindow::updateWindowTitle() {
  QString title = viewTitle(activeView_);
  if (activeView_ == AppView::PaintingRestoration && viewStack_) {
    if (auto* ws = qobject_cast<PaintingWorkspace*>(viewStack_->currentWidget())) {
      const QString projPath = ws->currentProjectPath();
      if (!projPath.isEmpty()) {
        title += QStringLiteral(" - %1").arg(QFileInfo(projPath).fileName());
      }
      if (ws->isProjectDirty()) {
        title += QStringLiteral(" *");
      }
      if (ws->isSavingInBackground()) {
        const int pct =
            std::clamp(static_cast<int>(std::lround(ws->backgroundSaveProgress() * 100.0)), 0, 99);
        title += QStringLiteral(" (正在后台保存 %1%)").arg(pct);
      }
    }
  }
  setWindowTitle(title);
}

void MainWindow::closeEvent(QCloseEvent* event) {
  if (auto it = mountedWorkspaces_.find(WorkspaceId::PaintingRestoration);
      it != mountedWorkspaces_.end()) {
    if (auto* ws = qobject_cast<PaintingWorkspace*>(it->second)) {
      if (!ws->maybeSaveUnsavedChanges()) {
        event->ignore();
        return;
      }
    }
  }
  QMainWindow::closeEvent(event);
}

}  // namespace xuandu
