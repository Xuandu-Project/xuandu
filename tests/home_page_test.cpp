#include <QApplication>
#include <QLabel>
#include <QMenuBar>
#include <QPixmap>
#include <QPushButton>
#include <QString>
#include <QWidget>

#include <cmath>
#include <cstdlib>
#include <iostream>
#include <vector>

#include "app/AppRoutes.h"
#include "app/AppTheme.h"
#include "app/MainWindow.h"
#include "pages/home/HomeLayoutMetrics.h"
#include "pages/home/HomePage.h"

namespace {

int gFailures = 0;

void check(bool condition, const char* expr, int line) {
  if (!condition) {
    std::cerr << "[FAIL] line " << line << ": " << expr << '\n';
    ++gFailures;
  }
}

#define CHECK(expr) check((expr), #expr, __LINE__)

void testAppRoutes() {
  using namespace xuandu;
  CHECK(appTitle() == QStringLiteral("玄牍"));
  CHECK(!isWorkspaceView(AppView::Home));
  CHECK(isWorkspaceView(AppView::BookRestoration));
  CHECK(isWorkspaceView(AppView::PaintingRestoration));
  CHECK(toAppView(WorkspaceId::BookRestoration) == AppView::BookRestoration);
  CHECK(toAppView(WorkspaceId::PaintingRestoration) == AppView::PaintingRestoration);
  CHECK(workspaceLabel(WorkspaceId::BookRestoration) == QStringLiteral("古籍修复"));
  CHECK(workspaceLabel(WorkspaceId::PaintingRestoration) == QStringLiteral("书画修复"));
  CHECK(viewTitle(AppView::Home) == QStringLiteral("玄牍"));
  CHECK(viewTitle(AppView::BookRestoration) == QStringLiteral("玄牍 - 古籍修复"));
  CHECK(viewTitle(AppView::PaintingRestoration) == QStringLiteral("玄牍 - 书画修复"));
}

void testHomeLayoutMetrics() {
  using namespace xuandu;

  // Default 900x670 home window
  const auto def = computeHomeLayoutMetrics(900, 670);
  CHECK(def.edgePadding == 27);
  CHECK(def.wordmarkPixelSize == 60);
  CHECK(std::abs(def.wordmarkLetterSpacingPx - 9.6) < 0.01);
  CHECK(def.wordmarkOpticalLeftPadding == 10);
  CHECK(def.actionGroupWidth == 160);
  CHECK(def.actionsRowHeight == 110);

  // Small viewport hits lower clamps (16px edge, 56px font, 45% width < 160px)
  const auto small = computeHomeLayoutMetrics(320, 320);
  CHECK(small.edgePadding == 16);
  CHECK(small.wordmarkPixelSize == 56);
  CHECK(small.actionGroupWidth == 130);

  // Large 4K viewport hits upper clamps (56px edge, 108px font, 160px max group width)
  const auto large = computeHomeLayoutMetrics(2560, 1600);
  CHECK(large.edgePadding == 56);
  CHECK(large.wordmarkPixelSize == 108);
  CHECK(large.actionGroupWidth == 160);
}

void testHomePageAndMainWindow(const QString& screenshotPath) {
  using namespace xuandu;

  HomePage page;
  page.resize(kHomeDefaultWidth, kHomeDefaultHeight);
  page.ensurePolished();

  auto* wordmark = page.findChild<QLabel*>(QStringLiteral("homeWordmark"));
  CHECK(wordmark != nullptr);
  if (wordmark) {
    CHECK(wordmark->text() == QStringLiteral("古籍书画修复"));
  }

  const auto buttons = page.findChildren<QPushButton*>(QStringLiteral("homeActionButton"));
  CHECK(buttons.size() == 4);
  if (buttons.size() == 4) {
    CHECK(buttons[0]->text() == QStringLiteral("古籍修复"));
    CHECK(buttons[1]->text() == QStringLiteral("古籍修复教程"));
    CHECK(buttons[2]->text() == QStringLiteral("书画修复"));
    CHECK(buttons[3]->text() == QStringLiteral("书画修复教程"));
  }

  std::vector<WorkspaceId> openedWorkspaces;
  QStringList openedTutorials;
  QObject::connect(&page, &HomePage::openWorkspaceRequested, [&](WorkspaceId id) {
    openedWorkspaces.push_back(id);
  });
  QObject::connect(&page, &HomePage::tutorialRequested, [&](const QString& title) {
    openedTutorials.push_back(title);
  });

  if (buttons.size() == 4) {
    buttons[0]->click();
    buttons[1]->click();
    buttons[2]->click();
    buttons[3]->click();
  }

  CHECK(openedWorkspaces.size() == 2);
  if (openedWorkspaces.size() == 2) {
    CHECK(openedWorkspaces[0] == WorkspaceId::BookRestoration);
    CHECK(openedWorkspaces[1] == WorkspaceId::PaintingRestoration);
  }
  CHECK(openedTutorials.size() == 2);

  if (!screenshotPath.isEmpty()) {
    const QPixmap snapshot = page.grab();
    CHECK(!snapshot.isNull());
    CHECK(snapshot.save(screenshotPath));
  }

  // Verify MainWindow chrome transitions (menu bar hidden on Home, visible in workspace)
  MainWindow window;
  CHECK(window.windowTitle() == QStringLiteral("玄牍"));
  CHECK(window.size().width() == kHomeDefaultWidth);
  CHECK(window.size().height() == kHomeDefaultHeight);
  CHECK(window.menuBar()->isHidden());

  int factoryCalls = 0;
  window.registerWorkspaceFactory(WorkspaceId::BookRestoration, [&](QWidget* parent) {
    ++factoryCalls;
    return new QWidget(parent);
  });

  window.openWorkspace(WorkspaceId::BookRestoration);
  CHECK(factoryCalls == 1);
  CHECK(window.windowTitle() == QStringLiteral("玄牍 - 古籍修复"));
  CHECK(!window.menuBar()->isHidden());

  // Re-opening same workspace reuses mounted instance
  window.openWorkspace(WorkspaceId::BookRestoration);
  CHECK(factoryCalls == 1);

  window.returnToHome();
  CHECK(window.windowTitle() == QStringLiteral("玄牍"));
  CHECK(window.menuBar()->isHidden());
}

}  // namespace

int main(int argc, char* argv[]) {
  QApplication app(argc, argv);
  xuandu::applyDarkTheme(app);

  QString screenshotPath;
  for (int i = 1; i + 1 < argc; ++i) {
    if (QString::fromLocal8Bit(argv[i]) == QStringLiteral("--screenshot")) {
      screenshotPath = QString::fromLocal8Bit(argv[i + 1]);
    }
  }

  testAppRoutes();
  testHomeLayoutMetrics();
  testHomePageAndMainWindow(screenshotPath);

  if (gFailures > 0) {
    std::cerr << gFailures << " check(s) failed.\n";
    return EXIT_FAILURE;
  }
  std::cout << "All home page checks passed.\n";
  return EXIT_SUCCESS;
}
