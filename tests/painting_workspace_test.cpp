#include <QAbstractButton>
#include <QAction>
#include <QApplication>
#include <QComboBox>
#include <QDir>
#include <QDragEnterEvent>
#include <QDropEvent>
#include <QEnterEvent>
#include <QEventLoop>
#include <QFile>
#include <QFileDialog>
#include <QFrame>
#include <QImage>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QLabel>
#include <QLayout>
#include <QLineEdit>
#include <QMenu>
#include <QMenuBar>
#include <QMimeData>
#include <QMouseEvent>
#include <QPainter>
#include <QPixmap>
#include <QPushButton>
#include <QScrollBar>
#include <QStandardPaths>
#include <QString>
#include <QTemporaryDir>
#include <QThreadPool>
#include <QTimer>

#include <chrono>
#include <cmath>
#include <cstdlib>
#include <iostream>
#include <thread>

#include "app/AppRoutes.h"
#include "app/AppTheme.h"
#include "app/MainWindow.h"
#include "common/TestHelpers.h"
#include "components/AiSettingsDialog.h"
#include "components/TaskProgressRunner.h"
#include "core/ai/QwenImageEditClient.h"
#include "core/config/AiSettings.h"
#include "core/imaging/ColorManagement.h"
#include "core/imaging/ImageSurface.h"
#include "core/imaging/TiledImagePyramid.h"
#include "pages/painting-restoration/PaintingWorkspace.h"
#include "pages/painting-restoration/components/ColorRangeDialog.h"
#include "pages/painting-restoration/components/ColorWheel.h"
#include "pages/painting-restoration/components/PaintingCanvas.h"

namespace {
using xuandu_test::makeSyntheticScrollImage;
using xuandu_test::writeTestTiffRgb8;

// Drive the modal picker from its nested event loop. An empty path simulates Cancel.
void clickProjectButtonWithPath(
    QPushButton* button, const QString& expectedDirectory, const QString& path = {}) {
  QTimer::singleShot(0, button, [expectedDirectory, path]() {
    auto* dialog = qobject_cast<QFileDialog*>(QApplication::activeModalWidget());
    CHECK(dialog && dialog->acceptMode() == QFileDialog::AcceptSave);
    if (!dialog) {
      return;
    }
    CHECK(dialog->directory().absolutePath() == QDir(expectedDirectory).absolutePath());
    if (path.isEmpty()) {
      dialog->reject();
      return;
    }
    dialog->setFocus();
    dialog->selectFile(path);
    const bool selected = dialog->selectedFiles() == QStringList{path};
    CHECK(selected);
    if (selected) {
      static_cast<QDialog*>(dialog)->accept();
    } else {
      dialog->reject();
    }
  });
  button->click();
}

void testPaintingWorkspaceUiAndImport(
    const QString& loadedScreenshot,
    const QString& alphaScreenshot,
    const QString& cloneScreenshot) {
  using namespace xuandu;

  PaintingWorkspace workspace;
  workspace.resize(1366, 820);
  workspace.ensurePolished();
  if (workspace.layout()) {
    workspace.layout()->activate();
  }
  QCoreApplication::processEvents();

  CHECK(workspace.findChild<QWidget*>(QStringLiteral("paintingInspector")) != nullptr);
  auto* canvas = workspace.findChild<PaintingCanvas*>(QStringLiteral("paintingViewport"));
  CHECK(canvas != nullptr);
  if (auto* topSection = workspace.findChild<QWidget*>(QStringLiteral("paintingTopSection"))) {
    topSection->resize(1350, 640);
    if (topSection->layout()) {
      topSection->layout()->activate();
    }
  }
  CHECK(workspace.findChild<QWidget*>(QStringLiteral("paintingTools")) != nullptr);
  CHECK(workspace.findChild<QWidget*>(QStringLiteral("layerTrackPanel")) != nullptr);
  CHECK(workspace.findChild<QWidget*>(QStringLiteral("colorWheel")) != nullptr);

  const auto toolButtons =
      workspace.findChildren<QPushButton*>(QStringLiteral("paintingToolButton"));
  CHECK(toolButtons.size() == 10);
  CHECK(toolButtons[7]->text() == QStringLiteral("AI 自动修复"));
  CHECK(toolButtons[8]->text() == QStringLiteral("手动校色"));
  CHECK(toolButtons[9]->text() == QStringLiteral("吸管工具"));
  CHECK(!toolButtons[1]->isEnabled());

  QTemporaryDir tempDir;
  CHECK(tempDir.isValid());
  const QString firstPath = tempDir.filePath(QStringLiteral("song_painting.png"));
  const QString secondPath = tempDir.filePath(QStringLiteral("calligraphy_alpha.png"));
  const QString brokenPath = tempDir.filePath(QStringLiteral("corrupt.png"));

  CHECK(makeSyntheticScrollImage(1400, 900, false).save(firstPath, "PNG"));
  CHECK(makeSyntheticScrollImage(1000, 1200, true).save(secondPath, "PNG"));
  {
    QFile broken(brokenPath);
    CHECK(broken.open(QIODevice::WriteOnly));
    broken.write("not a valid png file");
  }

  int importedCount = -1;
  int failedCount = -1;
  QEventLoop loop;
  QTimer timeout;
  timeout.setSingleShot(true);
  QObject::connect(&timeout, &QTimer::timeout, &loop, &QEventLoop::quit);
  QObject::connect(
      &workspace,
      &PaintingWorkspace::importFinished,
      &loop,
      [&](int imported, int failed) {
        importedCount = imported;
        failedCount = failed;
        loop.quit();
      });

  timeout.start(10000);
  workspace.importFiles({firstPath, secondPath, brokenPath});
  loop.exec();
  QThreadPool::globalInstance()->waitForDone();

  CHECK(importedCount == 2);
  CHECK(failedCount == 1);
  CHECK(!workspace.isImporting());
  CHECK(workspace.layerCount() == 2);
  CHECK(toolButtons[1]->isEnabled());

  auto* errorLabel = workspace.findChild<QLabel*>(QStringLiteral("paintingImportError"));
  CHECK(errorLabel != nullptr && !errorLabel->isHidden());
  CHECK(errorLabel->text().contains(QStringLiteral("corrupt.png")));

  const auto tiles = workspace.findChildren<QAbstractButton*>(QStringLiteral("layerTileButton"));
  CHECK(tiles.size() == 2);
  CHECK(canvas && canvas->surface() != nullptr);
  if (canvas && canvas->surface()) {
    CHECK(canvas->surface()->originalWidth() == 1000);
    CHECK(canvas->surface()->originalHeight() == 1200);
  }

  auto* statusOverlay = workspace.findChild<QWidget*>(QStringLiteral("paintingViewportStatus"));
  CHECK(statusOverlay != nullptr && !statusOverlay->isHidden());

  if (!alphaScreenshot.isEmpty()) {
    const QPixmap snap = workspace.grab();
    CHECK(!snap.isNull());
    CHECK(snap.save(alphaScreenshot));
  }

  if (tiles.size() == 2 && canvas) {
    // True PS multi-layer compositing: top layer (tiles[1]) covers bottom layer (tiles[0]) until hidden!
    const QString topLayerId = workspace.document().groups()[0].layers[1].id;
    tiles[0]->click();
    CHECK(canvas->surface() != nullptr);
    if (canvas->surface()) {
      CHECK(canvas->surface()->originalWidth() == 1400);
      CHECK(canvas->surface()->originalHeight() == 900);
    }
    // Hide top layer so subsequent single-layer Clone Stamp / Lasso tests see song_painting.png directly
    workspace.setLayerVisible(topLayerId, false);
  }

  if (!loadedScreenshot.isEmpty()) {
    const QPixmap snap = workspace.grab();
    CHECK(!snap.isNull());
    CHECK(snap.save(loadedScreenshot));
  }

  // Test Clone Stamp end-to-end on the loaded 1400x900 painting
  toolButtons[5]->click();  // Activate 仿制图章
  CHECK(workspace.activeTool() == PaintingActiveTool::CloneStamp);

  // Clicking canvas before Alt-sampling raises Photoshop warning notice
  {
    QMouseEvent pressNoSample(
        QEvent::MouseButtonPress,
        QPointF(canvas->width() * 0.5, canvas->height() * 0.5),
        canvas->mapToGlobal(QPointF(canvas->width() * 0.5, canvas->height() * 0.5)),
        Qt::LeftButton,
        Qt::LeftButton,
        Qt::NoModifier);
    QApplication::sendEvent(canvas, &pressNoSample);
  }
  auto* cloneNotice = workspace.findChild<QLabel*>(QStringLiteral("cloneNoticeBox"));
  CHECK(cloneNotice != nullptr && !cloneNotice->isHidden());

  // Compute viewport coordinates of the cinnabar red seal (~79%, 71%) and clean cream paper (~12%, 30%)
  const ArtboardRect art = computeArtboardRect(
      canvas->camera(), canvas->width(), canvas->height(), 1400.0, 900.0, 1.0);
  const QPointF sealVp(art.x + art.width * 0.79, art.y + art.height * 0.71);
  const QPointF destVp(art.x + art.width * 0.12, art.y + art.height * 0.30);

  // Alt+LeftClick on the cinnabar red seal defines sample point & clears notice
  {
    QMouseEvent altSample(
        QEvent::MouseButtonPress,
        sealVp,
        canvas->mapToGlobal(sealVp),
        Qt::LeftButton,
        Qt::LeftButton,
        Qt::AltModifier);
    QApplication::sendEvent(canvas, &altSample);
  }
  CHECK(canvas->cloneSamplePoint().has_value());
  CHECK(cloneNotice->isHidden());
  auto* cloneStatus = workspace.findChild<QLabel*>(QStringLiteral("cloneStatusBox"));
  CHECK(cloneStatus != nullptr && cloneStatus->text().contains(QStringLiteral("已定义源点")));

  // Stamp the red seal onto top-left cream area (1400*0.12 = 168, 900*0.30 = 270)
  const QColor beforePixel = canvas->surface()->fullImage().pixelColor(168, 270);
  workspace.stepCloneBrushSize(true);  // 48 -> 53 px
  {
    QMouseEvent press(
        QEvent::MouseButtonPress,
        destVp,
        canvas->mapToGlobal(destVp),
        Qt::LeftButton,
        Qt::LeftButton,
        Qt::NoModifier);
    QMouseEvent move(
        QEvent::MouseMove,
        destVp + QPointF(26.0, 14.0),
        canvas->mapToGlobal(destVp + QPointF(26.0, 14.0)),
        Qt::NoButton,
        Qt::LeftButton,
        Qt::NoModifier);
    QMouseEvent release(
        QEvent::MouseButtonRelease,
        destVp + QPointF(26.0, 14.0),
        canvas->mapToGlobal(destVp + QPointF(26.0, 14.0)),
        Qt::LeftButton,
        Qt::NoButton,
        Qt::NoModifier);
    QApplication::sendEvent(canvas, &press);
    QApplication::sendEvent(canvas, &move);
    QApplication::sendEvent(canvas, &release);
  }
  const QColor afterPixel = canvas->surface()->fullImage().pixelColor(168, 270);
  // Before was warm cream (r~216, g~201, b~168); after should be cinnabar red (r~184, g~42, b~32)
  CHECK(beforePixel.green() > 180);
  CHECK(afterPixel.red() > 160 && afterPixel.green() < 70);

  // Move cursor to show live overlay preview & capture visual verification screenshot
  if (!cloneScreenshot.isEmpty()) {
    const QPointF hoverVp(art.x + art.width * 0.45, art.y + art.height * 0.50);
    QMouseEvent hover(
        QEvent::MouseMove,
        hoverVp,
        canvas->mapToGlobal(hoverVp),
        Qt::NoButton,
        Qt::NoButton,
        Qt::NoModifier);
    QApplication::sendEvent(canvas, &hover);
    const QPixmap snap = workspace.grab();
    CHECK(!snap.isNull());
    CHECK(snap.save(cloneScreenshot));
  }

  // Undo restores original cream paper pixel cleanly!
  workspace.undo();
  CHECK(canvas->surface()->fullImage().pixelColor(168, 270).green() > 180);
  workspace.redo();
  CHECK(canvas->surface()->fullImage().pixelColor(168, 270).green() < 70);

  // Deactivate Clone Stamp before testing Lasso Tool end-to-end
  toolButtons[5]->click();
  CHECK(workspace.activeTool() == PaintingActiveTool::None);

  // Test Photoshop Lasso Tool end-to-end on the loaded 1400x900 painting
  toolButtons[4]->click();  // Activate 套索工具
  CHECK(workspace.activeTool() == PaintingActiveTool::Lasso);

  const auto lassoActionButtons =
      workspace.findChildren<QPushButton*>(QStringLiteral("inspectorActionButton"));
  CHECK(lassoActionButtons.size() == 6);
  CHECK(lassoActionButtons[0]->isEnabled());   // 全选 enabled when canvas has content
  CHECK(!lassoActionButtons[2]->isEnabled());  // 取消选区 disabled before drawing selection

  // Draw a freehand rectangle selection around the cinnabar red seal (x: 74%..84%, y: 65%..80%)
  const auto imgToVp = [&](double fx, double fy) {
    return QPointF(art.x + art.width * fx, art.y + art.height * fy);
  };
  {
    const QPointF p0 = imgToVp(0.74, 0.65);
    const QPointF p1 = imgToVp(0.84, 0.65);
    const QPointF p2 = imgToVp(0.84, 0.80);
    const QPointF p3 = imgToVp(0.74, 0.80);
    QMouseEvent press(
        QEvent::MouseButtonPress, p0, canvas->mapToGlobal(p0), Qt::LeftButton, Qt::LeftButton, Qt::NoModifier);
    QMouseEvent m1(
        QEvent::MouseMove, p1, canvas->mapToGlobal(p1), Qt::NoButton, Qt::LeftButton, Qt::NoModifier);
    QMouseEvent m2(
        QEvent::MouseMove, p2, canvas->mapToGlobal(p2), Qt::NoButton, Qt::LeftButton, Qt::NoModifier);
    QMouseEvent m3(
        QEvent::MouseMove, p3, canvas->mapToGlobal(p3), Qt::NoButton, Qt::LeftButton, Qt::NoModifier);
    QMouseEvent rel(
        QEvent::MouseButtonRelease, p3, canvas->mapToGlobal(p3), Qt::LeftButton, Qt::NoButton, Qt::NoModifier);
    QApplication::sendEvent(canvas, &press);
    QApplication::sendEvent(canvas, &m1);
    QApplication::sendEvent(canvas, &m2);
    QApplication::sendEvent(canvas, &m3);
    QApplication::sendEvent(canvas, &rel);
  }
  CHECK(workspace.document().hasPixelSelection());
  CHECK(lassoActionButtons[1]->isEnabled());  // 反选
  CHECK(lassoActionButtons[2]->isEnabled());  // 取消选区
  CHECK(lassoActionButtons[3]->isEnabled());  // 清除内容
  CHECK(lassoActionButtons[4]->isEnabled());  // 拷贝图层
  CHECK(lassoActionButtons[5]->isEnabled());  // 剪切图层
  const QRect initialSelBounds = workspace.document().selectionMask()->bounds();
  CHECK(initialSelBounds.width() > 80 && initialSelBounds.height() > 80);

  // Shift+Drag adds a second region on the left (x: 10%..20%, y: 65%..80%)
  {
    const QPointF p0 = imgToVp(0.10, 0.65);
    const QPointF p1 = imgToVp(0.20, 0.65);
    const QPointF p2 = imgToVp(0.20, 0.80);
    const QPointF p3 = imgToVp(0.10, 0.80);
    QMouseEvent press(
        QEvent::MouseButtonPress, p0, canvas->mapToGlobal(p0), Qt::LeftButton, Qt::LeftButton, Qt::ShiftModifier);
    QMouseEvent m1(
        QEvent::MouseMove, p1, canvas->mapToGlobal(p1), Qt::NoButton, Qt::LeftButton, Qt::ShiftModifier);
    QMouseEvent m2(
        QEvent::MouseMove, p2, canvas->mapToGlobal(p2), Qt::NoButton, Qt::LeftButton, Qt::ShiftModifier);
    QMouseEvent m3(
        QEvent::MouseMove, p3, canvas->mapToGlobal(p3), Qt::NoButton, Qt::LeftButton, Qt::ShiftModifier);
    QMouseEvent rel(
        QEvent::MouseButtonRelease, p3, canvas->mapToGlobal(p3), Qt::LeftButton, Qt::NoButton, Qt::ShiftModifier);
    QApplication::sendEvent(canvas, &press);
    QApplication::sendEvent(canvas, &m1);
    QApplication::sendEvent(canvas, &m2);
    QApplication::sendEvent(canvas, &m3);
    QApplication::sendEvent(canvas, &rel);
  }
  CHECK(workspace.document().selectionMask()->bounds().width() > initialSelBounds.width() + 500);
  // Undo Shift+Add returns to seal-only selection
  workspace.undo();
  CHECK(workspace.document().selectionMask()->bounds() == initialSelBounds);

  // Drag inside selection marquee moves the selection without mutating pixels
  {
    const QPointF insideStart = imgToVp(0.79, 0.72);
    const QPointF insideEnd = insideStart + QPointF(-20.0, -15.0);
    QMouseEvent press(
        QEvent::MouseButtonPress, insideStart, canvas->mapToGlobal(insideStart), Qt::LeftButton, Qt::LeftButton, Qt::NoModifier);
    QMouseEvent drag(
        QEvent::MouseMove, insideEnd, canvas->mapToGlobal(insideEnd), Qt::NoButton, Qt::LeftButton, Qt::NoModifier);
    QMouseEvent rel(
        QEvent::MouseButtonRelease, insideEnd, canvas->mapToGlobal(insideEnd), Qt::LeftButton, Qt::NoButton, Qt::NoModifier);
    QApplication::sendEvent(canvas, &press);
    QApplication::sendEvent(canvas, &drag);
    QApplication::sendEvent(canvas, &rel);
  }
  CHECK(workspace.document().selectionMask()->bounds().left() < initialSelBounds.left());
  workspace.undo();
  CHECK(workspace.document().selectionMask()->bounds() == initialSelBounds);

  // Layer via Copy (Ctrl+J / 拷贝图层): isolates seal onto a new transparent layer & deselects
  const int layersBeforeCopy = workspace.layerCount();
  workspace.layerViaCopy();
  CHECK(workspace.layerCount() == layersBeforeCopy + 1);
  CHECK(!workspace.document().hasPixelSelection());
  const auto* copiedLayer = workspace.document().activeLayer();
  CHECK(copiedLayer != nullptr && copiedLayer->surface != nullptr);
  CHECK(copiedLayer->surface->fullImage().pixelColor(1106, 639).alpha() == 255);  // seal pixel copied
  CHECK(copiedLayer->surface->fullImage().pixelColor(40, 40).alpha() == 0);       // outside transparent on new layer
  // Meanwhile the PS composite viewport still displays the underlying painting at (40, 40)!
  CHECK(canvas->surface()->fullImage().pixelColor(40, 40).alpha() == 255);
  workspace.undo();
  CHECK(workspace.layerCount() == layersBeforeCopy);
  CHECK(workspace.document().hasPixelSelection());

  // Layer via Cut (Ctrl+Shift+J / 剪切图层): isolates seal AND erases it from source layer atomically
  const QString srcLayerId = workspace.document().activeLayer()->id;
  workspace.layerViaCut();
  CHECK(workspace.layerCount() == layersBeforeCopy + 1);
  CHECK(!workspace.document().hasPixelSelection());
  CHECK(canvas->surface()->fullImage().pixelColor(1106, 639).alpha() == 255);
  const auto* cutSrcLayer = workspace.document().findLayerById(srcLayerId);
  CHECK(cutSrcLayer != nullptr && cutSrcLayer->surface != nullptr);
  CHECK(cutSrcLayer->surface->fullImage().pixelColor(1106, 639).alpha() == 0);
  workspace.undo();
  CHECK(workspace.layerCount() == layersBeforeCopy);
  CHECK(workspace.document().findLayerById(srcLayerId)->surface->fullImage().pixelColor(1106, 639).alpha() == 255);

  // Clear Selected Pixels (Delete / 清除内容): erases selected pixels while preserving marquee
  workspace.clearSelectedPixels();
  CHECK(workspace.document().hasPixelSelection());
  CHECK(canvas->surface()->fullImage().pixelColor(1106, 639).alpha() == 0);
  workspace.undo();
  CHECK(canvas->surface()->fullImage().pixelColor(1106, 639).alpha() == 255);

  // Invert, Select All, and Deselect
  workspace.invertSelection();
  CHECK(workspace.document().selectionMask()->alphaAt(1106, 639) == 0);
  CHECK(workspace.document().selectionMask()->alphaAt(20, 20) == 255);
  workspace.selectAllSelection();
  CHECK(workspace.document().selectionMask()->bounds() == QRect(0, 0, 1400, 900));
  workspace.deselectSelection();
  CHECK(!workspace.document().hasPixelSelection());

  // Deactivate Lasso and test Spot Healing Brush end-to-end on the loaded 1400x900 painting
  toolButtons[4]->click();
  CHECK(workspace.activeTool() == PaintingActiveTool::None);

  toolButtons[6]->click();  // Activate 污点修复画笔
  CHECK(workspace.activeTool() == PaintingActiveTool::SpotHealing);
  workspace.stepSpotBrushSize(true);  // 40 -> 45 px
  CHECK(workspace.spotHealingOptions().sizePx == 45);
  // Expand Spot Healing brush slightly wider than the 53px cloned mark (45 -> 50 -> 60 -> 70 px)
  workspace.stepSpotBrushSize(true);
  workspace.stepSpotBrushSize(true);
  workspace.stepSpotBrushSize(true);
  CHECK(workspace.spotHealingOptions().sizePx == 70);

  // Heal over the cloned red mark at (168, 270) (surrounded by clean cream paper!)
  const QColor spotBefore = canvas->surface()->fullImage().pixelColor(168, 270);
  CHECK(spotBefore.green() < 70);  // currently cinnabar red from earlier clone stamp test
  {
    const QPointF p0 = destVp;
    const QPointF p1 = destVp + QPointF(26.0, 14.0);
    QMouseEvent press(
        QEvent::MouseButtonPress, p0, canvas->mapToGlobal(p0), Qt::LeftButton, Qt::LeftButton, Qt::NoModifier);
    QMouseEvent drag(
        QEvent::MouseMove, p1, canvas->mapToGlobal(p1), Qt::NoButton, Qt::LeftButton, Qt::NoModifier);
    QMouseEvent rel(
        QEvent::MouseButtonRelease, p1, canvas->mapToGlobal(p1), Qt::LeftButton, Qt::NoButton, Qt::NoModifier);
    QApplication::sendEvent(canvas, &press);
    QApplication::sendEvent(canvas, &drag);
    QApplication::sendEvent(canvas, &rel);
  }
  const QColor spotAfter = canvas->surface()->fullImage().pixelColor(168, 270);
  // Healed seamlessly back to warm cream paper (g ~ 201)!
  CHECK(spotAfter.green() > 175 && spotAfter.red() > 190);

  // Undo restores the red mark cleanly
  workspace.undo();
  CHECK(canvas->surface()->fullImage().pixelColor(168, 270).green() < 70);

  toolButtons[6]->click();
  CHECK(workspace.activeTool() == PaintingActiveTool::None);

  // Test Photoshop Color Range (色彩范围) end-to-end: open dialog -> sample seal on main canvas -> OK -> Ctrl+J extract seal!
  CHECK(workspace.canOpenColorRange());
  workspace.openColorRangeDialog();
  auto* colorDialog = workspace.findChild<ColorRangeDialog*>(QStringLiteral("colorRangeDialog"));
  CHECK(colorDialog != nullptr && colorDialog->isVisible());
  if (colorDialog) {
    auto* wheel = workspace.findChild<ColorWheel*>(QStringLiteral("colorWheel"));
    auto* hexLabel = workspace.findChild<QLabel*>(QStringLiteral("colorWheelHexLabel"));
    CHECK(wheel != nullptr && hexLabel != nullptr);

    // First sample clean warm cream paper at (40, 40) -> ColorWheel updates immediately to warm cream!
    const QPointF creamVp(art.x + art.width * (40.0 / 1400.0), art.y + art.height * (40.0 / 900.0));
    {
      QMouseEvent creamPress(
          QEvent::MouseButtonPress, creamVp, canvas->mapToGlobal(creamVp), Qt::LeftButton, Qt::LeftButton, Qt::NoModifier);
      QMouseEvent creamRel(
          QEvent::MouseButtonRelease, creamVp, canvas->mapToGlobal(creamVp), Qt::LeftButton, Qt::NoButton, Qt::NoModifier);
      QApplication::sendEvent(canvas, &creamPress);
      QApplication::sendEvent(canvas, &creamRel);
    }
    if (wheel && hexLabel) {
      CHECK(wheel->color().red() > 190 && wheel->color().green() > 175 && wheel->color().blue() > 140);
      CHECK(hexLabel->text() == wheel->color().name(QColor::HexRgb).toUpper());
    }

    // Click on the cinnabar red seal on the main canvas while dialog is open -> ColorWheel updates to cinnabar red (#B82A20)!
    QMouseEvent samplePress(
        QEvent::MouseButtonPress,
        sealVp,
        canvas->mapToGlobal(sealVp),
        Qt::LeftButton,
        Qt::LeftButton,
        Qt::NoModifier);
    QMouseEvent sampleRel(
        QEvent::MouseButtonRelease,
        sealVp,
        canvas->mapToGlobal(sealVp),
        Qt::LeftButton,
        Qt::NoButton,
        Qt::NoModifier);
    QApplication::sendEvent(canvas, &samplePress);
    QApplication::sendEvent(canvas, &sampleRel);
    if (wheel && hexLabel) {
      CHECK(wheel->color().red() > 160 && wheel->color().green() < 70 && wheel->color().blue() < 60);
      CHECK(hexLabel->text() == wheel->color().name(QColor::HexRgb).toUpper());
    }

    auto* okBtn = colorDialog->findChild<QPushButton*>(QStringLiteral("colorRangeOkButton"));
    CHECK(okBtn != nullptr);
    if (okBtn) {
      okBtn->click();
    }
    CHECK(!colorDialog->isVisible());
  }
  CHECK(workspace.document().hasPixelSelection());
  CHECK(workspace.document().selectionMask()->alphaAt(1106, 639) == 255);
  CHECK(workspace.document().selectionMask()->alphaAt(40, 40) == 0);

  // Extract ONLY the Color Range selected red seal onto a new transparent layer, then undo both cleanly
  const int layersBeforeCr = workspace.layerCount();
  workspace.layerViaCopy();
  CHECK(workspace.layerCount() == layersBeforeCr + 1);
  const auto* crLayer = workspace.document().activeLayer();
  CHECK(crLayer != nullptr && crLayer->surface != nullptr);
  CHECK(crLayer->surface->fullImage().pixelColor(1106, 639).alpha() == 255);
  CHECK(crLayer->surface->fullImage().pixelColor(40, 40).alpha() == 0);
  CHECK(canvas->surface()->fullImage().pixelColor(40, 40).alpha() == 255);
  workspace.undo();  // Undo Layer via Copy
  workspace.undo();  // Undo Color Range selection
  CHECK(workspace.layerCount() == layersBeforeCr);
  CHECK(!workspace.document().hasPixelSelection());

  // Test Photoshop Move Tool (V) end-to-end (Photoshop non-destructive layer & selection offsets):
  // 1) Move whole active layer (no selection) via mouse drag -> non-destructive offset exposes transparent margin
  toolButtons[3]->click();  // Activate 移动工具 (V)
  CHECK(workspace.activeTool() == PaintingActiveTool::Move);
  const QString moveLayerId = workspace.document().activeLayer()->id;
  CHECK(workspace.document().activeLayer()->offsetX == 0 && workspace.document().activeLayer()->offsetY == 0);
  {
    const QPointF p0 = imgToVp(0.50, 0.50);
    const QPointF p1 = imgToVp(0.55, 0.55);  // +70px X, +45px Y
    QMouseEvent press(
        QEvent::MouseButtonPress, p0, canvas->mapToGlobal(p0), Qt::LeftButton, Qt::LeftButton, Qt::NoModifier);
    QMouseEvent drag(
        QEvent::MouseMove, p1, canvas->mapToGlobal(p1), Qt::NoButton, Qt::LeftButton, Qt::NoModifier);
    QMouseEvent rel(
        QEvent::MouseButtonRelease, p1, canvas->mapToGlobal(p1), Qt::LeftButton, Qt::NoButton, Qt::NoModifier);
    QApplication::sendEvent(canvas, &press);
    QApplication::sendEvent(canvas, &drag);
    QApplication::sendEvent(canvas, &rel);
  }
  CHECK(workspace.document().activeLayer()->offsetX > 0 && workspace.document().activeLayer()->offsetY > 0);
  {
    const QImage rendered = workspace.document().buildLayerTargetImage(moveLayerId);
    CHECK(rendered.pixelColor(10, 10).alpha() == 0);
    CHECK(rendered.pixelColor(100, 100).alpha() == 255);
  }
  workspace.undo();
  CHECK(workspace.document().activeLayer()->offsetX == 0 && workspace.document().activeLayer()->offsetY == 0);
  CHECK(workspace.document().buildLayerTargetImage(moveLayerId).pixelColor(10, 10).alpha() == 255);

  // 1b) Non-destructive off-canvas whole-layer round-trip: move (+1200, +700) off-canvas & back (-1200, -700)
  workspace.moveActiveContent(1200, 700, false);
  CHECK(workspace.document().activeLayer()->offsetX == 1200 && workspace.document().activeLayer()->offsetY == 700);
  CHECK(workspace.document().buildLayerTargetImage(moveLayerId).pixelColor(100, 100).alpha() == 0);
  workspace.moveActiveContent(-1200, -700, false);
  CHECK(workspace.document().activeLayer()->offsetX == 0 && workspace.document().activeLayer()->offsetY == 0);
  {
    const QImage restoredWhole = workspace.document().buildLayerTargetImage(moveLayerId);
    CHECK(restoredWhole.pixelColor(1106, 639).red() > 160);
    CHECK(restoredWhole.pixelColor(1106, 639).green() < 70);
  }
  workspace.undo();
  workspace.undo();
  CHECK(workspace.document().activeLayer()->offsetX == 0 && workspace.document().activeLayer()->offsetY == 0);

  // 2) Alt+Drag whole layer creates a shifted duplicate layer cleanly (non-destructive offset)
  const int layersBeforeAltMove = workspace.layerCount();
  workspace.moveActiveContent(40, 20, true);
  CHECK(workspace.layerCount() == layersBeforeAltMove + 1);
  CHECK(workspace.document().activeLayer()->offsetX == 40 && workspace.document().activeLayer()->offsetY == 20);
  CHECK(workspace.document().buildLayerTargetImage(workspace.document().activeLayer()->id).pixelColor(10, 10).alpha() == 0);
  workspace.undo();
  CHECK(workspace.layerCount() == layersBeforeAltMove);

  // 3) Move active selection pixels non-destructively (off-canvas round-trip + floating flatten + nudge + align)
  ColorRangeParams sealCr;
  sealCr.mode = ColorRangeMode::SampledColors;
  sealCr.fuzziness = 40;
  sealCr.samples.push_back(
      makeColorRangeSample(workspace.document().buildLayerTargetImage(moveLayerId), QPointF(1106.0, 639.0)));
  CHECK(workspace.applyColorRangeSelection(sealCr));
  CHECK(workspace.document().selectionMask()->alphaAt(1106, 639) == 255);

  // Move selected seal (+400, 0) completely PAST the right canvas edge (x=1400), then bring it back (-600, -100)!
  workspace.moveActiveContent(400, 0, false);
  CHECK(workspace.document().hasFloatingSelection());
  CHECK(workspace.document().buildLayerTargetImage(moveLayerId).pixelColor(1106, 639).alpha() == 0);
  CHECK(workspace.document().selectionMask()->alphaAt(1506, 639) == 255);

  workspace.moveActiveContent(-600, -100, false);
  CHECK(workspace.document().hasFloatingSelection());
  {
    const QImage movedSelImg = workspace.document().buildLayerTargetImage(moveLayerId);
    CHECK(movedSelImg.pixelColor(1106, 639).alpha() == 0);
    CHECK(movedSelImg.pixelColor(906, 539).red() > 160);
    CHECK(movedSelImg.pixelColor(906, 539).green() < 70);
  }
  CHECK(workspace.document().selectionMask()->alphaAt(906, 539) == 255);
  CHECK(workspace.document().selectionMask()->alphaAt(1106, 639) == 0);

  // Shift+Right Arrow nudges floating selection + pixels by +10 px
  {
    QKeyEvent nudgeRight(QEvent::KeyPress, Qt::Key_Right, Qt::ShiftModifier);
    QApplication::sendEvent(canvas, &nudgeRight);
  }
  CHECK(workspace.document().selectionMask()->alphaAt(916, 539) == 255);

  // Align Left snaps floating selection to x=0
  const int alignDeltaX = -workspace.document().selectionMask()->bounds().left();
  const int sealXAfterAlign = 916 + alignDeltaX;
  workspace.alignActiveContent(MoveAlignMode::Left);
  CHECK(workspace.document().selectionMask()->bounds().left() == 0);

  // Deselect while selection overhangs right canvas edge -> non-destructive layer expansion!
  // Push the seal pixel to x=1500 (100px past the 1400px right edge), deselect to flatten,
  // then slide the whole layer left by -500px -> seal arrives back on canvas at EXACTLY (1000, 539)!
  const int pushOffCanvasX = 1500 - sealXAfterAlign;
  workspace.moveActiveContent(pushOffCanvasX, 0, false);
  CHECK(workspace.document().selectionMask()->alphaAt(1500, 539) == 255);
  workspace.deselectSelection();
  CHECK(!workspace.document().hasPixelSelection());
  CHECK(!workspace.document().hasFloatingSelection());
  CHECK(workspace.document().activeLayer()->surface->displayWidth() > 1400);
  workspace.moveActiveContent(-500, 0, false);
  {
    const QImage expandedImg = workspace.document().buildLayerTargetImage(moveLayerId);
    const QColor restoredSealPx = expandedImg.pixelColor(1000, 539);
    CHECK(restoredSealPx.alpha() > 200 && restoredSealPx.red() > 160 && restoredSealPx.green() < 70);
  }

  // Undo back through layer move, deselect, off-canvas move, align, nudge, two selection moves, and color range
  for (int u = 0; u < 8; ++u) {
    workspace.undo();
  }
  CHECK(!workspace.document().hasPixelSelection());
  CHECK(!workspace.document().hasFloatingSelection());
  CHECK(workspace.document().activeLayer()->offsetX == 0 && workspace.document().activeLayer()->offsetY == 0);
  CHECK(workspace.document().buildLayerTargetImage(moveLayerId).pixelColor(1106, 639).red() > 160);

  toolButtons[3]->click();
  CHECK(workspace.activeTool() == PaintingActiveTool::None);

  // Test Photoshop UI buttons: 新建图层 (inherits 1400x900), 复制图层, 新建组
  toolButtons[0]->click();  // 新建图层
  CHECK(workspace.layerCount() == 3);
  CHECK(workspace.document().activeLayer() != nullptr);
  CHECK(workspace.document().activeLayer()->kind == PaintingLayerKind::Blank);
  CHECK(workspace.document().activeLayer()->surface == nullptr);
  // In PS multi-layer compositing, a blank top layer reveals the visible painting underneath!
  CHECK(canvas->surface() != nullptr);
  CHECK(canvas->canvasWidth() == 1400 && canvas->canvasHeight() == 900);

  toolButtons[1]->click();  // 复制图层
  CHECK(workspace.layerCount() == 4);
  CHECK(workspace.document().activeLayer()->name == QStringLiteral("图层 1 拷贝"));

  toolButtons[2]->click();  // 新建组 -> "组 2"
  CHECK(workspace.groupCount() == 2);
  CHECK(workspace.document().groups()[1].label == QStringLiteral("组 2"));

  // New Layer inside newly selected "组 2"
  toolButtons[0]->click();
  CHECK(workspace.layerCount() == 5);
  CHECK(workspace.document().groups()[1].layers.size() == 1);

  // Undo reverts New Layer in "组 2"
  CHECK(workspace.canUndo());
  workspace.undo();
  CHECK(workspace.layerCount() == 4);
  CHECK(workspace.canRedo());
  workspace.redo();
  CHECK(workspace.layerCount() == 5);

  // Test Canvas horizontal & vertical scrollbars when image exceeds canvas panel!
  canvas->fitToScreen();
  QApplication::processEvents();
  CHECK(!canvas->isHorizontalScrollBarVisible());
  CHECK(!canvas->isVerticalScrollBarVisible());

  // At 100% zoom, 1400x900 exceeds the ~850x550 canvas panel -> both scrollbars appear!
  canvas->zoomToActualPixels();
  QApplication::processEvents();
  CHECK(canvas->isHorizontalScrollBarVisible());
  CHECK(canvas->isVerticalScrollBarVisible());
  CHECK(canvas->horizontalScrollBar() != nullptr && canvas->verticalScrollBar() != nullptr);
  {
    const double panXBefore = canvas->camera().panX;
    const double panYBefore = canvas->camera().panY;
    const int hValBefore = canvas->horizontalScrollBar()->value();
    const int vValBefore = canvas->verticalScrollBar()->value();
    canvas->horizontalScrollBar()->setValue(hValBefore + 80);
    canvas->verticalScrollBar()->setValue(vValBefore + 60);
    CHECK(std::abs((canvas->camera().panX - panXBefore) - (-80.0)) < 1.5);
    CHECK(std::abs((canvas->camera().panY - panYBefore) - (-60.0)) < 1.5);
  }
  canvas->fitToScreen();
  QApplication::processEvents();
  CHECK(!canvas->isHorizontalScrollBarVisible());
  CHECK(!canvas->isVerticalScrollBarVisible());

  // Test TrackPanel cross-group Drag-and-Drop (QDropEvent onto 组 2 row) + Right-click Delete + Undo!
  {
    const QString draggedLayerId = workspace.document().groups()[0].layers.back().id;
    const QString targetGroupId = workspace.document().groups()[1].id;
    const auto rows = workspace.findChildren<QFrame*>(QStringLiteral("layerTrackRow"));
    QFrame* targetRow = nullptr;
    for (QFrame* row : rows) {
      if (row->property("groupId").toString() == targetGroupId) {
        targetRow = row;
        break;
      }
    }
    CHECK(targetRow != nullptr);
    if (targetRow) {
      QMimeData mime;
      mime.setData(QStringLiteral("application/x-xuandu-layer-ids"), draggedLayerId.toUtf8());
      const QPointF dropPos(targetRow->width() - 10.0, targetRow->height() * 0.5);
      QDragEnterEvent enterEvt(dropPos.toPoint(), Qt::MoveAction, &mime, Qt::LeftButton, Qt::NoModifier);
      static_cast<QObject*>(targetRow)->event(&enterEvt);
      CHECK(enterEvt.isAccepted());
      QDropEvent dropEvt(dropPos, Qt::MoveAction, &mime, Qt::LeftButton, Qt::NoModifier);
      static_cast<QObject*>(targetRow)->event(&dropEvt);
      CHECK(dropEvt.isAccepted());
    }
    CHECK(workspace.document().groups()[1].layers.size() == 2);
    CHECK(workspace.document().findLayerById(draggedLayerId)->groupId == targetGroupId);

    // Undo cross-group move restores layer to "组 1"
    workspace.undo();
    CHECK(workspace.document().groups()[1].layers.size() == 1);
    CHECK(workspace.document().findLayerById(draggedLayerId)->groupId ==
          workspace.document().groups()[0].id);

    // Delete layer via workspace.deleteLayers (backed by context menu) + Undo restores it cleanly
    const int layersBeforeDelete = workspace.layerCount();
    workspace.deleteLayers({draggedLayerId});
    CHECK(workspace.layerCount() == layersBeforeDelete - 1);
    CHECK(workspace.document().findLayerById(draggedLayerId) == nullptr);
    workspace.undo();
    CHECK(workspace.layerCount() == layersBeforeDelete);
    CHECK(workspace.document().findLayerById(draggedLayerId) != nullptr);
  }

  // Test Photoshop "变换选区 -> 扭曲" (Select -> Transform Selection -> Distort) end-to-end!
  {
    // Switch back to the 1400x900 painting layer and select a clean central box via Select All -> Transform
    const QString paintingLayerId = workspace.document().groups()[0].layers[0].id;
    const auto allTiles = workspace.findChildren<QAbstractButton*>(QStringLiteral("layerTileButton"));
    for (auto* tile : allTiles) {
      if (tile->property("layerId").toString() == paintingLayerId) {
        tile->click();
        break;
      }
    }
    canvas->fitToScreen();
    QApplication::processEvents();
    const QColor sealPxBefore =
        workspace.document().buildLayerTargetImage(paintingLayerId).pixelColor(1106, 639);

    workspace.selectAllSelection();
    CHECK(workspace.document().hasPixelSelection());
    const QRect origBounds = workspace.document().selectionMask()->bounds();

    // Enter Transform Selection -> Distort mode
    workspace.beginSelectionTransform(SelectionTransformMode::Distort);
    CHECK(workspace.isSelectionTransformActive());
    CHECK(canvas->selectionTransformMode() == SelectionTransformMode::Distort);

    const ArtboardRect tfArt = computeArtboardRect(
        canvas->camera(), canvas->width(), canvas->height(), 1400.0, 900.0, 1.0);
    auto imgPtToVp = [&](const QPointF& pt) -> QPointF {
      return {
          tfArt.x + (pt.x() / 1400.0) * tfArt.width,
          tfArt.y + (pt.y() / 900.0) * tfArt.height,
      };
    };

    // 1) Drag TL corner inward by (+300, +200) -> ONLY corner[0] moves, other 3 stay pinned!
    const auto quadBefore = canvas->selectionTransformQuad();
    const QPointF tlStartVp = imgPtToVp(quadBefore[0]);
    const QPointF tlEndVp = imgPtToVp(quadBefore[0] + QPointF(300.0, 200.0));
    {
      QMouseEvent press(
          QEvent::MouseButtonPress, tlStartVp, canvas->mapToGlobal(tlStartVp), Qt::LeftButton, Qt::LeftButton, Qt::NoModifier);
      QMouseEvent move(
          QEvent::MouseMove, tlEndVp, canvas->mapToGlobal(tlEndVp), Qt::NoButton, Qt::LeftButton, Qt::NoModifier);
      QMouseEvent rel(
          QEvent::MouseButtonRelease, tlEndVp, canvas->mapToGlobal(tlEndVp), Qt::LeftButton, Qt::NoButton, Qt::NoModifier);
      QApplication::sendEvent(canvas, &press);
      QApplication::sendEvent(canvas, &move);
      QApplication::sendEvent(canvas, &rel);
    }
    const auto quadAfterCorner = canvas->selectionTransformQuad();
    CHECK(quadAfterCorner[0].x() > 250.0 && quadAfterCorner[0].y() > 160.0);
    CHECK(std::abs(quadAfterCorner[1].x() - quadBefore[1].x()) < 1.0);
    CHECK(std::abs(quadAfterCorner[2].x() - quadBefore[2].x()) < 1.0);
    CHECK(std::abs(quadAfterCorner[3].x() - quadBefore[3].x()) < 1.0);

    // 2) Esc cancels without altering selectionMask and without deselecting!
    {
      QKeyEvent escKey(QEvent::KeyPress, Qt::Key_Escape, Qt::NoModifier);
      QApplication::sendEvent(canvas, &escKey);
    }
    CHECK(!workspace.isSelectionTransformActive());
    CHECK(workspace.document().hasPixelSelection());
    CHECK(workspace.document().selectionMask()->bounds() == origBounds);
    CHECK(workspace.document().selectionMask()->alphaAt(20, 20) == 255);

    // 3) Re-enter Distort, drag TL corner inward (+350, +250), drag Top-Mid edge (+60, +40), commit via Enter!
    workspace.beginSelectionTransform(SelectionTransformMode::Distort);
    const QPointF tlEnd2Vp = imgPtToVp(QPointF(350.0, 250.0));
    {
      QMouseEvent press(
          QEvent::MouseButtonPress, tlStartVp, canvas->mapToGlobal(tlStartVp), Qt::LeftButton, Qt::LeftButton, Qt::NoModifier);
      QMouseEvent move(
          QEvent::MouseMove, tlEnd2Vp, canvas->mapToGlobal(tlEnd2Vp), Qt::NoButton, Qt::LeftButton, Qt::NoModifier);
      QMouseEvent rel(
          QEvent::MouseButtonRelease, tlEnd2Vp, canvas->mapToGlobal(tlEnd2Vp), Qt::LeftButton, Qt::NoButton, Qt::NoModifier);
      QApplication::sendEvent(canvas, &press);
      QApplication::sendEvent(canvas, &move);
      QApplication::sendEvent(canvas, &rel);
    }
    // Drag top edge midpoint -> shifts both TL and TR together (Photoshop Distort edge shear/move)
    const auto qBeforeEdge = canvas->selectionTransformQuad();
    const QPointF topMidImg = (qBeforeEdge[0] + qBeforeEdge[1]) * 0.5;
    const QPointF topMidStartVp = imgPtToVp(topMidImg);
    const QPointF topMidEndVp = imgPtToVp(topMidImg + QPointF(60.0, 40.0));
    {
      QMouseEvent press(
          QEvent::MouseButtonPress, topMidStartVp, canvas->mapToGlobal(topMidStartVp), Qt::LeftButton, Qt::LeftButton, Qt::NoModifier);
      QMouseEvent move(
          QEvent::MouseMove, topMidEndVp, canvas->mapToGlobal(topMidEndVp), Qt::NoButton, Qt::LeftButton, Qt::NoModifier);
      QMouseEvent rel(
          QEvent::MouseButtonRelease, topMidEndVp, canvas->mapToGlobal(topMidEndVp), Qt::LeftButton, Qt::NoButton, Qt::NoModifier);
      QApplication::sendEvent(canvas, &press);
      QApplication::sendEvent(canvas, &move);
      QApplication::sendEvent(canvas, &rel);
    }
    const auto qAfterEdge = canvas->selectionTransformQuad();
    CHECK(qAfterEdge[0].x() > qBeforeEdge[0].x() + 40.0);
    CHECK(qAfterEdge[1].x() > qBeforeEdge[1].x() + 40.0);
    CHECK(std::abs(qAfterEdge[2].x() - qBeforeEdge[2].x()) < 1.0);

    // Commit via Enter key
    {
      QKeyEvent enterKey(QEvent::KeyPress, Qt::Key_Return, Qt::NoModifier);
      QApplication::sendEvent(canvas, &enterKey);
    }
    CHECK(!workspace.isSelectionTransformActive());
    CHECK(workspace.document().hasPixelSelection());
    // Top-left (20, 20) is now OUTSIDE the distorted selection; interior center (800, 600) is INSIDE!
    CHECK(workspace.document().selectionMask()->alphaAt(20, 20) == 0);
    CHECK(workspace.document().selectionMask()->alphaAt(800, 600) >= 200);
    // Underlying image pixels are 100% untouched (Transform Selection ONLY transforms marquee!)
    CHECK(workspace.document().buildLayerTargetImage(paintingLayerId).pixelColor(1106, 639) ==
          sealPxBefore);

    // Undo restores exact original rectangular selection; deselect cleanly
    workspace.undo();
    CHECK(workspace.document().selectionMask()->alphaAt(20, 20) == 255);
    workspace.deselectSelection();
  }

  // Capture screenshot showing multi-group tracks + blank transparent layer artboard
  if (!alphaScreenshot.isEmpty()) {
    const QPixmap snap = workspace.grab();
    CHECK(!snap.isNull());
    CHECK(snap.save(alphaScreenshot));
  }

  // Verify MainWindow routing & Edit / Select menu state sync (including 变换选区 -> 扭曲!)
  MainWindow window;
  window.openWorkspace(WorkspaceId::PaintingRestoration);
  CHECK(window.windowTitle() == QStringLiteral("云画 - 书画修复"));
  CHECK(!window.menuBar()->isHidden());
  CHECK(window.findChild<QAction*>(QStringLiteral("menuSelectColorRangeAction")) != nullptr);
  auto* tfFreeAct = window.findChild<QAction*>(QStringLiteral("menuSelectTransformFreeAction"));
  auto* tfDistortAct =
      window.findChild<QAction*>(QStringLiteral("menuSelectTransformDistortAction"));
  CHECK(tfFreeAct != nullptr && !tfFreeAct->isEnabled());
  CHECK(tfDistortAct != nullptr && !tfDistortAct->isEnabled());

  auto* mountedWorkspace =
      window.findChild<PaintingWorkspace*>(QStringLiteral("paintingWorkspace"));
  CHECK(mountedWorkspace != nullptr);
  if (mountedWorkspace) {
    mountedWorkspace->createNewLayer();
    CHECK(mountedWorkspace->canUndo());
    mountedWorkspace->selectAllSelection();
    CHECK(tfFreeAct->isEnabled());
    CHECK(tfDistortAct->isEnabled());
    tfDistortAct->trigger();
    CHECK(mountedWorkspace->isSelectionTransformActive());
    mountedWorkspace->cancelSelectionTransform();
    CHECK(!mountedWorkspace->isSelectionTransformActive());
    // Save the modified document before navigating back to avoid a modal save prompt.
    CHECK(mountedWorkspace->saveProjectToFile(
        tempDir.filePath(QStringLiteral("返回前保存.yunhua")), true));
    auto* mountedBack =
        mountedWorkspace->findChild<QPushButton*>(QStringLiteral("paintingBackButton"));
    CHECK(mountedBack != nullptr);
    if (mountedBack) {
      mountedBack->click();
    }
  }
  CHECK(window.windowTitle() == QStringLiteral("云画"));
  CHECK(window.menuBar()->isHidden());
}

void testTiledCanvasAndProgressRunnerUi() {
  using namespace xuandu;
  const QByteArray adobeIcc = makeAdobeRgb1998IccProfile();
  QTemporaryDir tempDir;
  CHECK(tempDir.isValid());
  const QString tiledPath = tempDir.filePath(QStringLiteral("千手千眼_画布测试.tif"));
  CHECK(writeTestTiffRgb8(tiledPath, 1200, 900, true, adobeIcc));
  QString err;
  auto pyramid = TiledImagePyramid::openTiff(tiledPath, {}, &err);
  CHECK(pyramid != nullptr);
  auto tiledSurface = ImageSurface::fromTiledPyramid(pyramid, QStringLiteral("tif"));
  CHECK(tiledSurface != nullptr && tiledSurface->isTiled());

  QImage blemish(16, 16, QImage::Format_ARGB32_Premultiplied);
  blemish.fill(QColor(255, 0, 255, 255));
  auto blemishedSurface = tiledSurface->withPatchedRegion(QRect(504, 504, 16, 16), blemish);

  PaintingCanvas canvas;
  canvas.resize(800, 600);
  canvas.setSurface(tiledSurface, false);
  CHECK(canvas.canvasWidth() == 1200 && canvas.canvasHeight() == 900);
  canvas.zoomToActualPixels();
  canvas.zoomByFactor(1.58);
  canvas.show();
  QApplication::processEvents();
  QThreadPool::globalInstance()->waitForDone(3000);
  QApplication::processEvents();

  int committedPatches = 0;
  CloneStrokePatch lastCanvasPatch;
  QObject::connect(&canvas, &PaintingCanvas::cloneStrokePatchCommitted, [&](const CloneStrokePatch& p) {
    ++committedPatches;
    lastCanvasPatch = p;
  });

  canvas.setSurface(blemishedSurface, false);
  canvas.setSpotHealingActive(true);
  const QPointF centerVp(canvas.width() * 0.5, canvas.height() * 0.5);
  {
    QMouseEvent press(QEvent::MouseButtonPress, centerVp, canvas.mapToGlobal(centerVp), Qt::LeftButton, Qt::LeftButton, Qt::NoModifier);
    QMouseEvent move(QEvent::MouseMove, centerVp + QPointF(4.0, 0.0), canvas.mapToGlobal(centerVp + QPointF(4.0, 0.0)), Qt::NoButton, Qt::LeftButton, Qt::NoModifier);
    QMouseEvent rel(QEvent::MouseButtonRelease, centerVp + QPointF(4.0, 0.0), canvas.mapToGlobal(centerVp + QPointF(4.0, 0.0)), Qt::LeftButton, Qt::NoButton, Qt::NoModifier);
    QApplication::sendEvent(&canvas, &press);
    QApplication::sendEvent(&canvas, &move);
    QApplication::sendEvent(&canvas, &rel);
  }
  CHECK(committedPatches == 1 && lastCanvasPatch.isValid());
  canvas.setSpotHealingActive(false);

  canvas.setCloneStampActive(true);
  {
    QMouseEvent altPress(QEvent::MouseButtonPress, centerVp - QPointF(40.0, 0.0), canvas.mapToGlobal(centerVp - QPointF(40.0, 0.0)), Qt::LeftButton, Qt::LeftButton, Qt::AltModifier);
    QApplication::sendEvent(&canvas, &altPress);
  }
  CHECK(canvas.cloneSamplePoint().has_value());
  {
    QMouseEvent press(QEvent::MouseButtonPress, centerVp, canvas.mapToGlobal(centerVp), Qt::LeftButton, Qt::LeftButton, Qt::NoModifier);
    QMouseEvent move(QEvent::MouseMove, centerVp + QPointF(8.0, 4.0), canvas.mapToGlobal(centerVp + QPointF(8.0, 4.0)), Qt::NoButton, Qt::LeftButton, Qt::NoModifier);
    QMouseEvent rel(QEvent::MouseButtonRelease, centerVp + QPointF(8.0, 4.0), canvas.mapToGlobal(centerVp + QPointF(8.0, 4.0)), Qt::LeftButton, Qt::NoButton, Qt::NoModifier);
    QApplication::sendEvent(&canvas, &press);
    QApplication::sendEvent(&canvas, &move);
    QApplication::sendEvent(&canvas, &rel);
  }
  CHECK(committedPatches == 2 && lastCanvasPatch.isValid());
  canvas.setCloneStampActive(false);

  // Verify TaskProgressRunner fast anti-flicker + slow modal + UI heartbeat
  const std::thread::id uiThreadId = std::this_thread::get_id();
  std::thread::id workerThreadId;
  TaskProgressConfig fastCfg{QStringLiteral("快速操作"), QStringLiteral("防闪烁"), QStringLiteral("..."), -1.0, 200};
  CHECK(!runTaskWithProgress(&canvas, fastCfg, [&](const TaskProgressCallback& r) {
    workerThreadId = std::this_thread::get_id();
    r(QStringLiteral("完成"), 1.0);
  }));
  CHECK(workerThreadId != uiThreadId);

  int uiTimerTicks = 0;
  QTimer uiHeartbeat;
  QObject::connect(&uiHeartbeat, &QTimer::timeout, [&]() { ++uiTimerTicks; });
  uiHeartbeat.start(15);
  TaskProgressConfig slowCfg{QStringLiteral("耗时图像处理"), QStringLiteral("后台进度测试"), QStringLiteral("初始化..."), -1.0, 25};
  const bool slowShown = runTaskWithProgress(&canvas, slowCfg, [&](const TaskProgressCallback& r) {
    std::this_thread::sleep_for(std::chrono::milliseconds(45));
    r(QStringLiteral("阶段 1"), 0.35);
    std::this_thread::sleep_for(std::chrono::milliseconds(55));
    r(QStringLiteral("完成"), 1.0);
  });
  uiHeartbeat.stop();
  CHECK(slowShown && uiTimerTicks >= 2);
  canvas.hide();

  // End-to-end Press vs Release consistency test on a 3200x2000 image in BOTH CPU & GPU modes!
  const QImage scroll3200 = makeSyntheticScrollImage(3200, 2000, false);
  auto surface = ImageSurface::fromDecodedImage(
      scroll3200, 3200, 2000, false, QStringLiteral("png"), 0);
  CHECK(surface != nullptr && surface->mipLevelCount() >= 3);

  auto runPressReleaseConsistency = [&](bool forceCpu) {
    const QByteArray prevEnv = qgetenv("XUANDU_FORCE_CPU_CANVAS");
    if (forceCpu) {
      qputenv("XUANDU_FORCE_CPU_CANVAS", "1");
    } else {
      qunsetenv("XUANDU_FORCE_CPU_CANVAS");
    }

    PaintingCanvas c;
    if (forceCpu) {
      CHECK(!c.isUsingGpuBackend());
    }
    c.resize(960, 620);
    c.setSurface(surface);
    c.setCloneStampActive(true);
    CloneStampUiOptions opts;
    opts.sizePx = 80;
    opts.hardness = 70;
    opts.opacity = 100;
    opts.flow = 100;
    c.setCloneStampOptions(opts);
    c.setCloneSources(surface->fullImage(), {});

    const ArtboardRect art =
        computeArtboardRect(c.camera(), c.width(), c.height(), 3200.0, 2000.0, 1.0);
    const QPointF sealVp(art.x + art.width * 0.79, art.y + art.height * 0.71);
    const QPointF stampVp(art.x + art.width * 0.14, art.y + art.height * 0.25);

    {
      QMouseEvent altSample(
          QEvent::MouseButtonPress, sealVp, c.mapToGlobal(sealVp), Qt::LeftButton, Qt::LeftButton, Qt::AltModifier);
      QApplication::sendEvent(&c, &altSample);
    }

    CloneStrokePatch committedPatch;
    QObject::connect(
        &c, &PaintingCanvas::cloneStrokePatchCommitted, [&](const CloneStrokePatch& patch) {
          committedPatch = patch;
          auto nextSurface = surface->withPatchedRegion(patch.dirtyRect, patch.patchedRegion);
          c.setSurface(nextSurface, true);
        });

    {
      QMouseEvent press(
          QEvent::MouseButtonPress, stampVp, c.mapToGlobal(stampVp), Qt::LeftButton, Qt::LeftButton, Qt::NoModifier);
      QApplication::sendEvent(&c, &press);
    }
    QCoreApplication::processEvents();
    const QImage duringStrokeFrame = c.grab().toImage();

    {
      QMouseEvent release(
          QEvent::MouseButtonRelease, stampVp, c.mapToGlobal(stampVp), Qt::LeftButton, Qt::NoButton, Qt::NoModifier);
      QApplication::sendEvent(&c, &release);
    }
    CHECK(committedPatch.isValid());
    QCoreApplication::processEvents();
    const QImage afterReleaseFrame = c.grab().toImage();

    const QRect compareBand(
        static_cast<int>(art.x + art.width * 0.30),
        static_cast<int>(art.y + art.height * 0.20),
        static_cast<int>(art.width * 0.35),
        static_cast<int>(art.height * 0.60));
    int maxPressReleaseDiff = 0;
    for (int y = compareBand.top(); y <= compareBand.bottom(); ++y) {
      for (int x = compareBand.left(); x <= compareBand.right(); ++x) {
        const QRgb a = duringStrokeFrame.pixel(x, y);
        const QRgb b = afterReleaseFrame.pixel(x, y);
        maxPressReleaseDiff = std::max(maxPressReleaseDiff, std::abs(qRed(a) - qRed(b)));
        maxPressReleaseDiff = std::max(maxPressReleaseDiff, std::abs(qGreen(a) - qGreen(b)));
        maxPressReleaseDiff = std::max(maxPressReleaseDiff, std::abs(qBlue(a) - qBlue(b)));
      }
    }
    CHECK(maxPressReleaseDiff == 0);

    if (prevEnv.isEmpty()) {
      qunsetenv("XUANDU_FORCE_CPU_CANVAS");
    } else {
      qputenv("XUANDU_FORCE_CPU_CANVAS", prevEnv);
    }
  };

  runPressReleaseConsistency(true);
  runPressReleaseConsistency(false);

  // Verify PaintingCanvas keeps original 12472x28091 readout while fitting proxy edge-to-edge
  {
    QImage proxyImg(533, 1200, QImage::Format_ARGB32_Premultiplied);
    proxyImg.fill(QColor(180, 145, 95, 255));
    auto proxySurf =
        ImageSurface::fromDecodedImage(proxyImg, 12472, 28091, true, QStringLiteral("tif"), 1000000);
    PaintingCanvas proxyCanvas;
    proxyCanvas.resize(900, 600);
    proxyCanvas.setSurface(proxySurf, false);
    proxyCanvas.setLayerGeometry(533, 1200, QPoint(0, 0));
    CHECK(proxyCanvas.canvasWidth() == 12472 && proxyCanvas.canvasHeight() == 28091);
  }
}

void testAiRestorationClientAndUi() {
  using namespace xuandu;

  // 1. Offline Qwen API single-image JSON payload builder & response parser verification
  QwenImageEditRequest req;
  req.provider = AiProvider::QwenDashScope;
  req.modelId = QStringLiteral("qwen-image-3.0-pro");
  req.primaryImageDataUri = QStringLiteral("data:image/png;base64,AAAA");
  req.prompt = QStringLiteral("修复古画虫蛀");
  req.sizeParam = QStringLiteral("1024*768");

  const QByteArray payload = QwenImageEditClient::buildRequestPayload(req);
  const QJsonObject root = QJsonDocument::fromJson(payload).object();
  CHECK(root.value(QStringLiteral("model")).toString() == QStringLiteral("qwen-image-3.0-pro"));
  const QJsonArray content = root.value(QStringLiteral("input"))
                                 .toObject()
                                 .value(QStringLiteral("messages"))
                                 .toArray()[0]
                                 .toObject()
                                 .value(QStringLiteral("content"))
                                 .toArray();
  CHECK(content.size() == 2);
  CHECK(content[0].toObject().value(QStringLiteral("image")).toString() == req.primaryImageDataUri);
  CHECK(content[1].toObject().value(QStringLiteral("text")).toString() == req.prompt);
  const QJsonObject params = root.value(QStringLiteral("parameters")).toObject();
  CHECK(params.value(QStringLiteral("size")).toString() == QStringLiteral("1024*768"));
  CHECK(params.value(QStringLiteral("prompt_extend")).toBool() == false);
  CHECK(params.value(QStringLiteral("watermark")).toBool() == false);

  const QByteArray dashScopeOk = R"({
    "request_id": "req-001",
    "output": {
      "choices": [{
        "message": {
          "role": "assistant",
          "content": [{"image": "https://dashscope-result.oss.example/restored.png"}]
        }
      }]
    }
  })";
  const auto parsedOk = QwenImageEditClient::parseGenerationResponse(dashScopeOk, 200);
  CHECK(parsedOk.ok);
  CHECK(parsedOk.requestId == QStringLiteral("req-001"));
  CHECK(parsedOk.imageUrl == QStringLiteral("https://dashscope-result.oss.example/restored.png"));

  const QByteArray dashScopeErr = R"({
    "code": "InvalidApiKey",
    "message": "Invalid API-key provided."
  })";
  const auto parsedErr = QwenImageEditClient::parseGenerationResponse(dashScopeErr, 401);
  CHECK(!parsedErr.ok);
  CHECK(parsedErr.errorCode == QStringLiteral("InvalidApiKey"));
  CHECK(parsedErr.errorMessage.contains(QStringLiteral("API Key")));

  // 1b. Volcengine Ark Seedream 5.5 single-image payload & response parsing
  QwenImageEditRequest seedreamReq;
  seedreamReq.provider = AiProvider::VolcengineArk;
  seedreamReq.modelId = QStringLiteral("doubao-seedream-5-5-261028");
  seedreamReq.primaryImageDataUri = QStringLiteral("data:image/png;base64,CCCC");
  seedreamReq.prompt = QStringLiteral("修复古画水渍");
  seedreamReq.sizeParam = QStringLiteral("1280x1024");

  const QByteArray sdPayload = QwenImageEditClient::buildRequestPayload(seedreamReq);
  const QJsonObject sdRoot = QJsonDocument::fromJson(sdPayload).object();
  CHECK(sdRoot.value(QStringLiteral("model")).toString() ==
        QStringLiteral("doubao-seedream-5-5-261028"));
  CHECK(sdRoot.value(QStringLiteral("prompt")).toString() == seedreamReq.prompt);
  CHECK(sdRoot.value(QStringLiteral("image")).toString() == seedreamReq.primaryImageDataUri);
  CHECK(sdRoot.value(QStringLiteral("size")).toString() == QStringLiteral("1280x1024"));
  CHECK(sdRoot.value(QStringLiteral("output_format")).toString() == QStringLiteral("png"));
  CHECK(sdRoot.value(QStringLiteral("watermark")).toBool() == false);

  const QByteArray arkOk = R"({
    "created": 1760000000,
    "data": [{"url": "https://ark-content.tos-cn-beijing.volces.com/seedream_out.png"}]
  })";
  const auto parsedArkOk =
      QwenImageEditClient::parseGenerationResponse(arkOk, 200, AiProvider::VolcengineArk);
  CHECK(parsedArkOk.ok);
  CHECK(parsedArkOk.imageUrl ==
        QStringLiteral("https://ark-content.tos-cn-beijing.volces.com/seedream_out.png"));

  const QByteArray arkErr = R"({
    "error": {
      "code": "AuthenticationError",
      "message": "The API key format is incorrect."
    }
  })";
  const auto parsedArkErr =
      QwenImageEditClient::parseGenerationResponse(arkErr, 401, AiProvider::VolcengineArk);
  CHECK(!parsedArkErr.ok);
  CHECK(parsedArkErr.errorMessage.contains(QStringLiteral("火山方舟")));

  // 2. MainWindow menu bar has "设置" -> "AI 模型设置" action & Workspace right tool panel opens AI card
  QTemporaryDir tempDir;
  CHECK(tempDir.isValid());
  const QString settingsPath = tempDir.filePath(QStringLiteral("ui_ai_settings.json"));
  struct StorageGuard {
    ~StorageGuard() { setAiSettingsStoragePathOverride({}); }
  } guard;
  setAiSettingsStoragePathOverride(settingsPath);

  MainWindow win;
  win.resize(1280, 800);
  win.openWorkspace(WorkspaceId::PaintingRestoration);
  QCoreApplication::processEvents();
  auto* aiSettingsAct = win.findChild<QAction*>(QStringLiteral("menuSettingsAiAction"));
  CHECK(aiSettingsAct != nullptr);

  auto* ws = win.findChild<PaintingWorkspace*>(QStringLiteral("paintingWorkspace"));
  CHECK(ws != nullptr);
  ws->resize(1280, 800);
  ws->setActiveTool(PaintingActiveTool::AiRestoration);
  QCoreApplication::processEvents();
  CHECK(ws->activeTool() == PaintingActiveTool::AiRestoration);

  auto* inspector = ws->findChild<QWidget*>(QStringLiteral("paintingInspector"));
  auto* body = ws->findChild<QWidget*>(QStringLiteral("inspectorBody"));
  auto* modelCombo = ws->findChild<QComboBox*>(QStringLiteral("inspectorComboBox"));
  CHECK(inspector != nullptr && body != nullptr && modelCombo != nullptr);
  CHECK(ws->findChild<QComboBox*>(QStringLiteral("inspectorAiOutputModeCombo")) == nullptr);
  CHECK(modelCombo->count() == 2);
  CHECK(modelCombo->itemData(0).toString() == QStringLiteral("doubao-seedream-5-5-261028"));
  CHECK(modelCombo->itemData(1).toString() == QStringLiteral("qwen-image-3.0-pro"));
  CHECK(modelCombo->currentIndex() == 0);

  // Verify in-place surface update preserves canvas zoom level unchanged
  {
    auto* canvas = ws->findChild<PaintingCanvas*>(QStringLiteral("paintingViewport"));
    CHECK(canvas != nullptr);
    QImage baseImg(1200, 900, QImage::Format_ARGB32_Premultiplied);
    baseImg.fill(QColor(200, 180, 140, 255));
    auto surf1 = ImageSurface::fromDecodedImage(baseImg, 1200, 900, false, QStringLiteral("png"), 0);
    canvas->setSurface(surf1, false);
    canvas->zoomToActualPixels();  // Start at 100% regardless of the test screen's fit scale.
    canvas->zoomByFactor(2.5);
    const ViewportCamera zoomedCam = canvas->camera();
    CHECK(zoomedCam.scale > 1.0 && !zoomedCam.isFitted);
    QImage patchImg(100, 100, QImage::Format_ARGB32_Premultiplied);
    patchImg.fill(QColor(180, 160, 120, 255));
    auto surf2 = surf1->withPatchedRegion(QRect(200, 200, 100, 100), patchImg);
    canvas->setSurface(surf2, true);
    CHECK(std::abs(canvas->camera().scale - zoomedCam.scale) < 1e-6);
    CHECK(std::abs(canvas->camera().panX - zoomedCam.panX) < 1e-6);
    CHECK(std::abs(canvas->camera().panY - zoomedCam.panY) < 1e-6);
  }

  // Regression 1: AI inspector card must NEVER overflow the inspector container width (even at 900x600!)
  if (inspector->layout()) {
    inspector->layout()->activate();
  }
  QCoreApplication::processEvents();
  QWidget* aiCard = modelCombo->parentWidget();
  CHECK(aiCard != nullptr);
  CHECK(aiCard->minimumSizeHint().width() <= inspector->width());
  CHECK(aiCard->width() <= inspector->width());
  CHECK(body->width() <= inspector->width());
  ws->resize(900, 600);
  QCoreApplication::processEvents();
  CHECK(aiCard->minimumSizeHint().width() <= inspector->width());
  CHECK(aiCard->width() <= inspector->width());

  // Regression 2: Saving Qwen & Seedream API Keys via AiSettingsDialog takes effect immediately & persists
  CHECK(!hasQwenImageEditApiKey());
  CHECK(!hasApiKeyForModel(QStringLiteral("doubao-seedream-5-5-261028")));
  {
    AiSettingsDialog dlg(&win);
    auto* keyEdit = dlg.findChild<QLineEdit*>(QStringLiteral("aiSettingsApiKeyEdit"));
    auto* sdKeyEdit = dlg.findChild<QLineEdit*>(QStringLiteral("aiSettingsSeedreamApiKeyEdit"));
    auto* saveBtn = dlg.findChild<QPushButton*>(QStringLiteral("aiSettingsSaveButton"));
    CHECK(keyEdit != nullptr && sdKeyEdit != nullptr && saveBtn != nullptr);
    keyEdit->setText(QStringLiteral("sk-live-test-987654"));
    sdKeyEdit->setText(QStringLiteral("ark-live-test-654321"));
    saveBtn->click();
    CHECK(dlg.result() == QDialog::Accepted);
  }
  CHECK(hasQwenImageEditApiKey());
  CHECK(hasApiKeyForModel(QStringLiteral("doubao-seedream-5-5-261028")));
  CHECK(loadAiSettings().qwenImageEditApiKey == QStringLiteral("sk-live-test-987654"));
  CHECK(loadAiSettings().seedreamApiKey == QStringLiteral("ark-live-test-654321"));

  // Simulate app restart by clearing in-memory cache and re-reading from JSON file on disk
  setAiSettingsStoragePathOverride(settingsPath);
  CHECK(hasQwenImageEditApiKey());
  CHECK(hasApiKeyForModel(QStringLiteral("doubao-seedream-5-5-261028")));
  CHECK(loadAiSettings().qwenImageEditApiKey == QStringLiteral("sk-live-test-987654"));
  CHECK(loadAiSettings().seedreamApiKey == QStringLiteral("ark-live-test-654321"));

  ws->refreshAiSettingsState();
  QCoreApplication::processEvents();
  auto* openSettingsBtn = aiCard->findChild<QPushButton*>(QStringLiteral("inspectorAiActionButton"));
  CHECK(openSettingsBtn != nullptr && openSettingsBtn->isHidden());
}

void testManualColorCalibrationUi() {
  using namespace xuandu;

  PaintingWorkspace ws;
  ws.resize(1280, 800);
  ws.show();
  QCoreApplication::processEvents();

  // Import a synthetic scroll image
  QTemporaryDir tmpDir;
  CHECK(tmpDir.isValid());
  const QString imgPath = tmpDir.filePath(QStringLiteral("calib_ui.png"));
  CHECK(makeSyntheticScrollImage(640, 480, false).save(imgPath, "PNG"));
  QEventLoop loop;
  QObject::connect(&ws, &PaintingWorkspace::importFinished, &loop, &QEventLoop::quit);
  ws.importFiles({imgPath});
  loop.exec();
  QThreadPool::globalInstance()->waitForDone();
  CHECK(ws.layerCount() == 1);

  // Activate Manual Color Calibration tool
  ws.setActiveTool(PaintingActiveTool::ColorCalibration);
  QCoreApplication::processEvents();
  CHECK(ws.activeTool() == PaintingActiveTool::ColorCalibration);

  auto* inspector = ws.findChild<QWidget*>(QStringLiteral("paintingInspector"));
  auto* layerList = ws.findChild<QWidget*>(QStringLiteral("inspectorCalibLayerList"));
  CHECK(inspector != nullptr && layerList != nullptr && !layerList->isHidden());

  // Click "一键标准校色组" to create Curves + Brightness/Contrast + Hue/Sat + Selective Color
  QPushButton* stdBtn = nullptr;
  for (auto* btn : inspector->findChildren<QPushButton*>(QStringLiteral("inspectorCalibToolButton"))) {
    if (btn->text() == QStringLiteral("一键标准校色组")) {
      stdBtn = btn;
      break;
    }
  }
  CHECK(stdBtn != nullptr);
  stdBtn->click();
  QCoreApplication::processEvents();
  CHECK(ws.document().colorAdjustments().layers.size() == 4);

  // Verify inspector card never overflows inspector width at 1280x800 and 900x600
  QWidget* calibCard = layerList->parentWidget();
  CHECK(calibCard != nullptr);
  CHECK(calibCard->width() <= inspector->width());
  ws.resize(900, 600);
  QCoreApplication::processEvents();
  CHECK(calibCard->width() <= inspector->width());

  // Activate Eyedropper & open Color Info / Swatch Calibration dialog
  ws.setActiveTool(PaintingActiveTool::Eyedropper);
  QCoreApplication::processEvents();
  CHECK(ws.activeTool() == PaintingActiveTool::Eyedropper);
  ws.openColorCalibrationInfoPanel();
  QCoreApplication::processEvents();
  auto* infoDlg = ws.findChild<QDialog*>(QStringLiteral("colorCalibrationInfoDialog"));
  CHECK(infoDlg != nullptr && infoDlg->isVisible());
  infoDlg->close();
  // Verify MainWindow File & Layer menus + PaintingTools Save/SaveAs/OpenImage buttons + .yunhua E2E
  MainWindow mw;
  mw.openWorkspace(WorkspaceId::PaintingRestoration);
  QCoreApplication::processEvents();
  CHECK(mw.findChild<QMenu*>(QStringLiteral("menuLayer")) != nullptr);
  CHECK(mw.findChild<QAction*>(QStringLiteral("menuFileOpenProjectAction")) != nullptr);
  CHECK(mw.findChild<QAction*>(QStringLiteral("menuFileOpenImageAction")) != nullptr);
  CHECK(mw.findChild<QAction*>(QStringLiteral("menuFileSaveProjectAction")) != nullptr);
  CHECK(mw.findChild<QAction*>(QStringLiteral("menuFileSaveProjectAsAction")) != nullptr);
  CHECK(mw.findChild<QAction*>(QStringLiteral("menuFileExportImageAction")) != nullptr);

  auto* openBtn = ws.findChild<QPushButton*>(QStringLiteral("paintingOpenButton"));
  auto* saveBtn = ws.findChild<QPushButton*>(QStringLiteral("paintingSaveProjectButton"));
  auto* saveAsBtn = ws.findChild<QPushButton*>(QStringLiteral("paintingSaveAsProjectButton"));
  CHECK(openBtn != nullptr && openBtn->text() == QStringLiteral("打开图片"));
  CHECK(saveBtn != nullptr && saveBtn->text() == QStringLiteral("保存项目"));
  CHECK(saveAsBtn != nullptr && saveAsBtn->text() == QStringLiteral("另存为"));

  const QString projFile = tmpDir.filePath(QStringLiteral("修复原稿.yunhua"));
  const QString copyFile = tmpDir.filePath(QStringLiteral("修复副本.yunhua"));
  if (!saveBtn || !saveAsBtn) {
    return;
  }
  const QString desktop = QStandardPaths::writableLocation(QStandardPaths::DesktopLocation);
  const QString firstDirectory =
      !desktop.isEmpty() && QDir(desktop).exists() ? desktop : QDir::homePath();
  clickProjectButtonWithPath(saveBtn, firstDirectory, projFile);
  CHECK(ws.waitForBackgroundSave());
  CHECK(ws.currentProjectPath() == projFile && !ws.isProjectDirty());
  ws.createNewLayer();
  clickProjectButtonWithPath(saveAsBtn, tmpDir.path());
  CHECK(ws.waitForBackgroundSave());
  CHECK(ws.currentProjectPath() == projFile && ws.isProjectDirty());
  clickProjectButtonWithPath(saveAsBtn, tmpDir.path(), copyFile);
  CHECK(ws.waitForBackgroundSave());
  CHECK(ws.currentProjectPath() == copyFile && !ws.isProjectDirty());
  if (ws.currentProjectPath() != copyFile) {
    return;
  }
  ws.createNewLayer();
  // Trigger non-blocking background save and immediately continue editing while it saves!
  saveBtn->click();
  ws.createNewLayer();
  CHECK(ws.waitForBackgroundSave());
  // Because an edit occurred AFTER the background save snapshot was taken, dirty must remain true!
  CHECK(ws.isProjectDirty());
  saveBtn->click();
  CHECK(ws.waitForBackgroundSave());
  CHECK(!ws.isProjectDirty());
  CHECK(ws.currentProjectPath() == copyFile);
  CHECK(ws.openProjectFile(copyFile, false));
  CHECK(ws.layerCount() == 4 && !ws.isProjectDirty());
  CHECK(ws.openProjectFile(projFile, false));
  CHECK(ws.layerCount() == 1 && !ws.isProjectDirty());

  const QString pngExport = tmpDir.filePath(QStringLiteral("ui_export.png"));
  CHECK(ws.exportImageToFile(pngExport, ExportImageFormat::Png));
  CHECK(QImage(pngExport).size() == QSize(640, 480));
}

void testHoverSpacePanWithoutCanvasFocus() {
  using namespace xuandu;

  QTemporaryDir tmpDir;
  CHECK(tmpDir.isValid());
  const QString imgPath = tmpDir.filePath(QStringLiteral("pan_focus_test.png"));
  CHECK(makeSyntheticScrollImage(1600, 1000, false).save(imgPath, "PNG"));

  PaintingWorkspace ws;
  ws.resize(1280, 800);
  ws.show();
  ws.activateWindow();
  QApplication::processEvents();
  ws.importFiles({imgPath});
  const auto importDeadline = std::chrono::steady_clock::now() + std::chrono::seconds(10);
  while (ws.isImporting() && std::chrono::steady_clock::now() < importDeadline) {
    QApplication::processEvents();
    std::this_thread::sleep_for(std::chrono::milliseconds(10));
  }
  CHECK(!ws.isImporting() && ws.layerCount() == 1);
  QApplication::processEvents();

  auto* canvas = ws.findChild<PaintingCanvas*>(QStringLiteral("paintingViewport"));
  CHECK(canvas != nullptr);
  if (!canvas) {
    return;
  }

  canvas->zoomToActualPixels();
  QApplication::processEvents();

  // Focus a non-text button in the workspace (simulating clicking another control)
  auto* otherBtn = new QPushButton(QStringLiteral("测试按钮"), &ws);
  otherBtn->setGeometry(10, 10, 80, 28);
  otherBtn->show();
  int otherBtnClicks = 0;
  QObject::connect(otherBtn, &QPushButton::clicked, [&]() { ++otherBtnClicks; });
  otherBtn->setFocus();
  QApplication::processEvents();
  CHECK(ws.focusWidget() == otherBtn);
  CHECK(!canvas->hasFocus());

  // 1. Hover mouse over canvas WITHOUT clicking it, then hold Space and drag to pan!
  const QPointF center(canvas->width() * 0.5, canvas->height() * 0.5);
  {
    QEnterEvent enterEvt(center, center, canvas->mapToGlobal(center));
    QApplication::sendEvent(canvas, &enterEvt);
    QMouseEvent moveEvt(
        QEvent::MouseMove,
        center,
        canvas->mapToGlobal(center),
        Qt::NoButton,
        Qt::NoButton,
        Qt::NoModifier);
    QApplication::sendEvent(canvas, &moveEvt);
  }

  // Send Space press + auto-repeat to the currently focused button
  {
    QKeyEvent spaceDown(QEvent::KeyPress, Qt::Key_Space, Qt::NoModifier, QStringLiteral(" "));
    QApplication::sendEvent(otherBtn, &spaceDown);
    CHECK(spaceDown.isAccepted());

    QKeyEvent spaceRepeat(
        QEvent::KeyPress, Qt::Key_Space, Qt::NoModifier, QStringLiteral(" "), true);
    QApplication::sendEvent(otherBtn, &spaceRepeat);
    CHECK(spaceRepeat.isAccepted());
  }
  CHECK(otherBtnClicks == 0);
  CHECK(canvas->cursor().shape() == Qt::OpenHandCursor);

  const double panXBefore = canvas->camera().panX;
  const double panYBefore = canvas->camera().panY;
  const QPointF dragEnd = center + QPointF(80.0, 50.0);
  {
    QMouseEvent pressEvt(
        QEvent::MouseButtonPress,
        center,
        canvas->mapToGlobal(center),
        Qt::LeftButton,
        Qt::LeftButton,
        Qt::NoModifier);
    QMouseEvent dragEvt(
        QEvent::MouseMove,
        dragEnd,
        canvas->mapToGlobal(dragEnd),
        Qt::NoButton,
        Qt::LeftButton,
        Qt::NoModifier);
    QMouseEvent relEvt(
        QEvent::MouseButtonRelease,
        dragEnd,
        canvas->mapToGlobal(dragEnd),
        Qt::LeftButton,
        Qt::NoButton,
        Qt::NoModifier);
    QApplication::sendEvent(canvas, &pressEvt);
    CHECK(canvas->cursor().shape() == Qt::ClosedHandCursor);
    QApplication::sendEvent(canvas, &dragEvt);
    QApplication::sendEvent(canvas, &relEvt);
  }
  CHECK(std::abs((canvas->camera().panX - panXBefore) - 80.0) < 1.0);
  CHECK(std::abs((canvas->camera().panY - panYBefore) - 50.0) < 1.0);

  // Release Space cleanly restores non-hand cursor even if delivered to the non-canvas focus widget
  {
    QKeyEvent spaceUp(QEvent::KeyRelease, Qt::Key_Space, Qt::NoModifier, QStringLiteral(" "));
    QApplication::sendEvent(otherBtn, &spaceUp);
    CHECK(spaceUp.isAccepted());
  }
  CHECK(canvas->cursor().shape() != Qt::OpenHandCursor);
  CHECK(canvas->cursor().shape() != Qt::ClosedHandCursor);
  CHECK(otherBtnClicks == 0);

  // 2. When a QLineEdit has focus, Space MUST NOT be hijacked (user can still type spaces!)
  auto* textEdit = new QLineEdit(&ws);
  textEdit->setGeometry(100, 10, 120, 28);
  textEdit->show();
  textEdit->setFocus();
  QApplication::processEvents();
  CHECK(ws.focusWidget() == textEdit);
  {
    QKeyEvent spaceDown(QEvent::KeyPress, Qt::Key_Space, Qt::NoModifier, QStringLiteral(" "));
    QApplication::sendEvent(textEdit, &spaceDown);
    QKeyEvent spaceUp(QEvent::KeyRelease, Qt::Key_Space, Qt::NoModifier, QStringLiteral(" "));
    QApplication::sendEvent(textEdit, &spaceUp);
  }
  CHECK(textEdit->text() == QStringLiteral(" "));
  CHECK(canvas->cursor().shape() != Qt::OpenHandCursor);

  // 3. When cursor leaves the canvas and button has focus, Space activates the button normally
  {
    QEvent leaveEvt(QEvent::Leave);
    QApplication::sendEvent(canvas, &leaveEvt);
  }
  otherBtn->setFocus();
  QApplication::processEvents();
  {
    QKeyEvent spaceDown(QEvent::KeyPress, Qt::Key_Space, Qt::NoModifier, QStringLiteral(" "));
    QApplication::sendEvent(otherBtn, &spaceDown);
    QKeyEvent spaceUp(QEvent::KeyRelease, Qt::Key_Space, Qt::NoModifier, QStringLiteral(" "));
    QApplication::sendEvent(otherBtn, &spaceUp);
  }
  CHECK(otherBtnClicks == 1);
}

void testMultiLayerMoveLivePreviewIsolation() {
  using namespace xuandu;

  // Reproduces the exact user report:
  // Open an original image (Layer 1), create a new layer from a selection (Layer 2),
  // switch to Move Tool and drag Layer 2 -> during the drag, Layer 1 MUST remain 100% stationary
  // while ONLY Layer 2 moves smoothly, and releasing commits Layer 2's new offset cleanly.
  QTemporaryDir tmpDir;
  CHECK(tmpDir.isValid());

  QImage baseImg(400, 300, QImage::Format_ARGB32_Premultiplied);
  baseImg.fill(QColor(210, 30, 30, 255));  // Bright red Layer 1 background
  {
    QPainter p(&baseImg);
    p.fillRect(40, 40, 80, 80, QColor(30, 200, 50, 255));  // Bright green square at (40..120, 40..120)
  }
  const QString imgPath = tmpDir.filePath(QStringLiteral("move_isolation_base.png"));
  CHECK(baseImg.save(imgPath, "PNG"));

  PaintingWorkspace ws;
  ws.resize(1280, 800);
  ws.show();
  ws.activateWindow();
  QApplication::processEvents();
  ws.importFiles({imgPath});
  const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(10);
  while (ws.isImporting() && std::chrono::steady_clock::now() < deadline) {
    QApplication::processEvents();
    std::this_thread::sleep_for(std::chrono::milliseconds(10));
  }
  CHECK(!ws.isImporting() && ws.layerCount() == 1);
  const QString baseLayerId = ws.document().activeLayer()->id;

  auto* canvas = ws.findChild<PaintingCanvas*>(QStringLiteral("paintingViewport"));
  CHECK(canvas != nullptr);
  if (!canvas) {
    return;
  }

  // Select the green square (40,40,80,80) and copy it to a new layer via Layer Via Copy (Ctrl+J)
  QImage maskImg(400, 300, QImage::Format_Grayscale8);
  maskImg.fill(0);
  for (int y = 40; y < 120; ++y) {
    std::memset(maskImg.scanLine(y) + 40, 255, 80);
  }
  ws.setActiveTool(PaintingActiveTool::Lasso);
  // Use workspace's layer-via-copy path by selecting the region via polygon completion on canvas
  {
    const std::vector<QPointF> rectPoly = {
        {40.0, 40.0}, {120.0, 40.0}, {120.0, 120.0}, {40.0, 120.0}};
    QMetaObject::invokeMethod(
        canvas,
        "lassoPolygonCompleted",
        Qt::DirectConnection,
        Q_ARG(std::vector<QPointF>, rectPoly),
        Q_ARG(xuandu::LassoSelectionMode, LassoSelectionMode::Replace));
  }
  CHECK(ws.document().hasPixelSelection());
  ws.layerViaCut();  // Cut green square out of Layer 1 onto a new Layer 2!
  QApplication::processEvents();
  CHECK(ws.layerCount() == 2);
  const QString newLayerId = ws.document().activeLayer()->id;
  CHECK(newLayerId != baseLayerId);
  const QPoint origNewOffset(
      ws.document().findLayerById(newLayerId)->offsetX,
      ws.document().findLayerById(newLayerId)->offsetY);

  canvas->zoomToActualPixels();
  ws.setActiveTool(PaintingActiveTool::Move);
  QApplication::processEvents();

  const ArtboardRect ab = computeArtboardRect(
      canvas->camera(), canvas->width(), canvas->height(), 400.0, 300.0, 1.0);
  auto imgToVp = [&](double ix, double iy) -> QPointF {
    return {ab.x + ix * (ab.width / 400.0), ab.y + iy * (ab.height / 300.0)};
  };

  // Start dragging Layer 2 by (+140, +60) WITHOUT releasing the mouse yet!
  const QPointF startVp = imgToVp(80.0, 80.0);
  const QPointF dragVp = imgToVp(220.0, 140.0);
  {
    QMouseEvent pressEvt(
        QEvent::MouseButtonPress,
        startVp,
        canvas->mapToGlobal(startVp),
        Qt::LeftButton,
        Qt::LeftButton,
        Qt::NoModifier);
    QMouseEvent moveEvt(
        QEvent::MouseMove,
        dragVp,
        canvas->mapToGlobal(dragVp),
        Qt::NoButton,
        Qt::LeftButton,
        Qt::NoModifier);
    QApplication::sendEvent(canvas, &pressEvt);
    QApplication::sendEvent(canvas, &moveEvt);
    QApplication::processEvents();
  }

  // Inspect live pixels MID-DRAG (only meaningful in CPU/offscreen grab when QPainter draws canvas;
  // in GPU mode, grab() composites both QOpenGLWidget and CursorOverlayWidget on desktop).
  if (!canvas->isUsingGpuBackend()) {
    const QImage midDrag = canvas->grab().toImage();
    // 1. Far-left pixel (10, 10) of Layer 1 MUST remain bright red (Layer 1 did NOT move!)
    const QPoint ptL1 = imgToVp(10.0, 10.0).toPoint();
    const QColor cL1 = midDrag.pixelColor(ptL1);
    CHECK(cL1.red() > 170 && cL1.green() < 70 && cL1.blue() < 70);

    // 2. Dragged destination (220, 140) MUST show Layer 2's bright green pixels!
    const QPoint ptDest = imgToVp(220.0, 140.0).toPoint();
    const QColor cDest = midDrag.pixelColor(ptDest);
    CHECK(cDest.green() > 160 && cDest.red() < 70);

    // 3. Old Layer 2 spot (80, 80) MUST NOT ghost green (cut hole in Layer 1 shows checkerboard!)
    const QPoint ptOld = imgToVp(80.0, 80.0).toPoint();
    const QColor cOld = midDrag.pixelColor(ptOld);
    CHECK(cOld.green() < 90);
  }

  // Release mouse -> Layer 2 commits offset (+140, +60), Layer 1 stays at (0, 0)!
  {
    QMouseEvent relEvt(
        QEvent::MouseButtonRelease,
        dragVp,
        canvas->mapToGlobal(dragVp),
        Qt::LeftButton,
        Qt::NoButton,
        Qt::NoModifier);
    QApplication::sendEvent(canvas, &relEvt);
    QApplication::processEvents();
  }
  const auto* baseAfter = ws.document().findLayerById(baseLayerId);
  const auto* newAfter = ws.document().findLayerById(newLayerId);
  CHECK(baseAfter != nullptr && baseAfter->offsetX == 0 && baseAfter->offsetY == 0);
  CHECK(newAfter != nullptr && std::abs((newAfter->offsetX - origNewOffset.x()) - 140) <= 2);
  CHECK(newAfter != nullptr && std::abs((newAfter->offsetY - origNewOffset.y()) - 60) <= 2);

  // Also verify Esc mid-drag cancels cleanly and restores Layer 2 without moving Layer 1
  const int committedX = newAfter->offsetX;
  const int committedY = newAfter->offsetY;
  {
    QMouseEvent pressEvt(
        QEvent::MouseButtonPress,
        dragVp,
        canvas->mapToGlobal(dragVp),
        Qt::LeftButton,
        Qt::LeftButton,
        Qt::NoModifier);
    const QPointF drag2Vp = imgToVp(280.0, 180.0);
    QMouseEvent moveEvt(
        QEvent::MouseMove,
        drag2Vp,
        canvas->mapToGlobal(drag2Vp),
        Qt::NoButton,
        Qt::LeftButton,
        Qt::NoModifier);
    QKeyEvent escEvt(QEvent::KeyPress, Qt::Key_Escape, Qt::NoModifier);
    QApplication::sendEvent(canvas, &pressEvt);
    QApplication::sendEvent(canvas, &moveEvt);
    QApplication::sendEvent(canvas, &escEvt);
    QApplication::processEvents();
  }
  CHECK(ws.document().findLayerById(newLayerId)->offsetX == committedX);
  CHECK(ws.document().findLayerById(newLayerId)->offsetY == committedY);
}

}  // namespace

int main(int argc, char* argv[]) {
  // Keep save dialogs controllable by the test event loop on every platform.
  QCoreApplication::setAttribute(Qt::AA_DontUseNativeDialogs);
  QApplication app(argc, argv);
  xuandu::applyDarkTheme(app);
  QString loadedScreenshot, alphaScreenshot, cloneScreenshot;
  for (int i = 1; i + 1 < argc; ++i) {
    const QString flag = QString::fromLocal8Bit(argv[i]);
    if (flag == QStringLiteral("--screenshot-loaded")) loadedScreenshot = QString::fromLocal8Bit(argv[i + 1]);
    else if (flag == QStringLiteral("--screenshot-alpha")) alphaScreenshot = QString::fromLocal8Bit(argv[i + 1]);
    else if (flag == QStringLiteral("--screenshot-clone")) cloneScreenshot = QString::fromLocal8Bit(argv[i + 1]);
  }
  testPaintingWorkspaceUiAndImport(loadedScreenshot, alphaScreenshot, cloneScreenshot);
  testTiledCanvasAndProgressRunnerUi();
  testAiRestorationClientAndUi();
  testManualColorCalibrationUi();
  testHoverSpacePanWithoutCanvasFocus();
  testMultiLayerMoveLivePreviewIsolation();
  if (xuandu_test::gFailures > 0) {
    std::cerr << xuandu_test::gFailures << " UI check(s) failed.\n";
    return EXIT_FAILURE;
  }
  std::cout << "All painting workspace UI checks passed.\n";
  return EXIT_SUCCESS;
}
