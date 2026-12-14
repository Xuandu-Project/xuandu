#include <QFile>
#include <QFileInfo>
#include <QGuiApplication>
#include <QImage>
#include <QString>
#include <QTemporaryDir>

#include <cmath>
#include <cstdlib>
#include <iostream>

#include "common/TestHelpers.h"
#include "core/config/MemoryBudget.h"
#include "core/imaging/CloneStampEngine.h"
#include "core/imaging/ColorManagement.h"
#include "core/imaging/ColorRangeEngine.h"
#include "core/imaging/ImageSurface.h"
#include "core/imaging/ImageExporter.h"
#include "core/imaging/TiledImagePyramid.h"
#include "core/io/Lz4Codec.h"
#include "core/io/YunhuaTileStore.h"
#include "pages/painting-restoration/BackgroundSaveManager.h"
#include "pages/painting-restoration/PaintingDocumentModel.h"
#include "pages/painting-restoration/YunhuaProjectSerializer.h"
#include "pages/painting-restoration/PaintingLayoutMetrics.h"
#include "pages/painting-restoration/ViewportCamera.h"

namespace {
using xuandu_test::makeSyntheticScrollImage;
using xuandu_test::writeTestTiffRgb8;

void testPaintingLayoutMetrics() {
  using namespace xuandu;

  const auto mid = computePaintingLayoutMetrics(1440, 900);
  CHECK(mid.inspectorWidth == 216);
  CHECK(mid.toolsWidth == 173);
  CHECK(mid.defaultTrackPanelHeight == 153);
  CHECK(mid.backButtonMinHeight == 50);
  CHECK(mid.trackRowHeight == 95);
  CHECK(mid.trackHeaderWidth == 101);

  const auto small = computePaintingLayoutMetrics(900, 600);
  CHECK(small.inspectorWidth == 192);
  CHECK(small.toolsWidth == 152);
  CHECK(small.defaultTrackPanelHeight == 118);

  const auto large = computePaintingLayoutMetrics(2560, 1440);
  CHECK(large.inspectorWidth == 236);
  CHECK(large.toolsWidth == 192);
  CHECK(large.defaultTrackPanelHeight == 176);

  const auto bounds = computeTrackPanelBounds(900);
  CHECK(bounds.minHeight == 84);
  CHECK(bounds.maxHeight == 585);
  CHECK(clampTrackPanelHeight(40, 900) == 84);
  CHECK(clampTrackPanelHeight(300, 900) == 300);
  CHECK(clampTrackPanelHeight(800, 900) == 585);
}

void testViewportCameraMath() {
  using namespace xuandu;

  CHECK(std::abs(clampViewportZoom(0.001) - kMinViewportZoom) < 1e-9);
  CHECK(std::abs(clampViewportZoom(99.0) - kMaxViewportZoom) < 1e-9);
  CHECK(std::abs(clampViewportZoom(1.5) - 1.5) < 1e-9);

  // Ultra-tall 10GB TIFF proxy (5330 x 12006) fits completely inside a 900x600 viewport without bottom clipping!
  const ViewportCamera tallFit = computeFitCamera(900.0, 600.0, 5330.0, 12006.0, 24.0);
  const ArtboardRect tallArt = computeArtboardRect(tallFit, 900.0, 600.0, 5330.0, 12006.0, 1.0);
  CHECK(tallArt.height <= 600.0 - 47.0);
  CHECK(tallArt.y >= 23.0 && tallArt.y + tallArt.height <= 600.0 - 23.0);

  const ViewportCamera fit = computeFitCamera(1048, 848, 2000, 1000, 24);
  CHECK(fit.isFitted);
  CHECK(std::abs(fit.scale - 0.5) < 1e-6);
  CHECK(std::abs(fit.panX) < 1e-6);
  CHECK(std::abs(fit.panY) < 1e-6);

  const ViewportCamera smallFit = computeFitCamera(1000, 800, 400, 300, 24);
  CHECK(std::abs(smallFit.scale - 1.0) < 1e-6);

  const ViewportCamera zoomed = zoomCameraAtPoint(fit, 1.0, 724.0, 424.0, 1048.0, 848.0);
  CHECK(!zoomed.isFitted);
  CHECK(std::abs(zoomed.scale - 1.0) < 1e-6);
  CHECK(std::abs(zoomed.panX - (-200.0)) < 1e-6);

  const ArtboardRect rect = computeArtboardRect(fit, 1048.0, 848.0, 2000.0, 1000.0, 1.0);
  CHECK(std::abs(rect.width - 1000.0) < 1e-6);
  CHECK(std::abs(rect.height - 500.0) < 1e-6);
}

void testPhotoshopDocumentModel() {
  using namespace xuandu;

  // 1. Naming conventions (Photoshop Chinese edition)
  CHECK(makeSequentialName(QStringLiteral("图层"), {}) == QStringLiteral("图层 1"));
  CHECK(
      makeSequentialName(QStringLiteral("图层"), {QStringLiteral("图层 1"), QStringLiteral("图层 3")}) ==
      QStringLiteral("图层 2"));
  CHECK(
      makeDuplicateName(QStringLiteral("图层 1"), {QStringLiteral("图层 1")}) ==
      QStringLiteral("图层 1 拷贝"));
  CHECK(
      makeDuplicateName(
          QStringLiteral("图层 1 拷贝"), {QStringLiteral("图层 1"), QStringLiteral("图层 1 拷贝")}) ==
      QStringLiteral("图层 1 拷贝 2"));
  CHECK(
      makeDuplicateName(
          QStringLiteral("图层 1 拷贝 2"),
          {QStringLiteral("图层 1"), QStringLiteral("图层 1 拷贝"), QStringLiteral("图层 1 拷贝 2")}) ==
      QStringLiteral("图层 1 拷贝 3"));

  PaintingDocumentModel doc;
  CHECK(doc.groupCount() == 1);
  CHECK(doc.layerCount() == 0);
  CHECK(!doc.canDuplicateSelection());
  CHECK(!doc.canUndo());
  CHECK(!doc.canRedo());

  // 2. New Layer on empty document -> 1600x1200 blank "图层 1" in "组 1"
  const auto* l1 = doc.createNewLayer();
  CHECK(l1 != nullptr);
  CHECK(l1->name == QStringLiteral("图层 1"));
  CHECK(l1->kind == PaintingLayerKind::Blank);
  CHECK(l1->width == kDefaultBlankCanvasWidth && l1->height == kDefaultBlankCanvasHeight);
  CHECK(doc.canDuplicateSelection());
  const QString l1Id = l1->id;

  // 3. New Layer while "图层 1" selected -> inserts "图层 2" right after "图层 1"
  const auto* l2 = doc.createNewLayer();
  CHECK(l2 != nullptr && l2->name == QStringLiteral("图层 2"));
  CHECK(doc.groups()[0].layers.size() == 2);
  CHECK(doc.groups()[0].layers[1].id == l2->id);
  const QString l2Id = l2->id;

  // 4. Select "图层 1" and create New Layer -> inserts "图层 3" directly above "图层 1" (index 1, before "图层 2")
  doc.selectLayer(l1Id);
  const auto* l3 = doc.createNewLayer();
  CHECK(l3 != nullptr && l3->name == QStringLiteral("图层 3"));
  CHECK(doc.groups()[0].layers.size() == 3);
  CHECK(doc.groups()[0].layers[0].id == l1Id);
  CHECK(doc.groups()[0].layers[1].id == l3->id);
  CHECK(doc.groups()[0].layers[2].id == l2Id);

  // 5. Duplicate single layer -> "图层 3 拷贝" inserted right after "图层 3" (index 2)
  CHECK(doc.duplicateSelection());
  CHECK(doc.groups()[0].layers.size() == 4);
  CHECK(doc.groups()[0].layers[2].name == QStringLiteral("图层 3 拷贝"));
  CHECK(doc.activeLayer() && doc.activeLayer()->name == QStringLiteral("图层 3 拷贝"));

  // 6. Multi-select ("图层 1" + Ctrl+Click "图层 3") -> Duplicate both preserving order above selection
  doc.selectLayer(l1Id);
  doc.selectLayer(l3->id, {true, false});
  CHECK(doc.selection().selectedLayerIds.size() == 2);
  CHECK(doc.duplicateSelection());
  CHECK(doc.groups()[0].layers.size() == 6);
  CHECK(doc.groups()[0].layers[2].name == QStringLiteral("图层 1 拷贝"));
  CHECK(doc.groups()[0].layers[3].name == QStringLiteral("图层 3 拷贝 2"));
  CHECK(doc.selection().selectedLayerIds.size() == 2);

  // 7. New Group (button click -> empty group "组 2" above active group, selected)
  const auto* g2 = doc.createNewGroup(false);
  CHECK(g2 != nullptr && g2->label == QStringLiteral("组 2"));
  CHECK(g2->layers.empty());
  CHECK(doc.groupCount() == 2);
  CHECK(doc.selection().selectedGroupId == g2->id);

  // 8. New Layer while "组 2" is selected -> inserted inside "组 2"
  const auto* lInG2 = doc.createNewLayer();
  CHECK(lInG2 != nullptr && lInG2->groupId == g2->id);
  CHECK(doc.groups()[1].layers.size() == 1);

  // 9. Duplicate selected group ("组 2") -> "组 2 拷贝" with cloned child layer (new layer ID)
  doc.selectGroup(g2->id);
  CHECK(doc.canDuplicateSelection());
  CHECK(doc.duplicateSelection());
  CHECK(doc.groupCount() == 3);
  CHECK(doc.groups()[2].label == QStringLiteral("组 2 拷贝"));
  CHECK(doc.groups()[2].layers.size() == 1);
  CHECK(doc.groups()[2].layers[0].id != doc.groups()[1].layers[0].id);
  CHECK(doc.groups()[2].layers[0].groupId == doc.groups()[2].id);

  // 10. Photoshop Ctrl+G (groupSelectedLayers=true): multi-select two layers in "组 1" -> moved into "组 3"
  const QString g1L0 = doc.groups()[0].layers[0].id;
  const QString g1L1 = doc.groups()[0].layers[1].id;
  doc.selectLayer(g1L0);
  doc.selectLayer(g1L1, {false, true});  // Shift+Click range select
  CHECK(doc.selection().selectedLayerIds.size() == 2);
  const auto* g3 = doc.createNewGroup(true);
  CHECK(g3 != nullptr && g3->label == QStringLiteral("组 3"));
  CHECK(g3->layers.size() == 2);
  CHECK(g3->layers[0].id == g1L0 && g3->layers[1].id == g1L1);
  CHECK(doc.groups()[0].layers.size() == 4);

  // 11. Undo & Redo restores previous group/layer structure cleanly
  CHECK(doc.canUndo());
  CHECK(doc.undo());
  CHECK(doc.groupCount() == 3);
  CHECK(doc.groups()[0].layers.size() == 6);
  CHECK(doc.canRedo());
  CHECK(doc.redo());
  CHECK(doc.groupCount() == 4);
  CHECK(doc.groups()[0].layers.size() == 4);

  // 12. Intra-group layer move & no-op detection
  const QString g0Id = doc.groups()[0].id;
  const QString g0First = doc.groups()[0].layers[0].id;
  const QString g0Last = doc.groups()[0].layers[3].id;
  CHECK(!doc.moveLayers({g0First}, g0Id, 0));  // no-op before self
  CHECK(!doc.moveLayers({g0First}, g0Id, 1));  // no-op right after self
  CHECK(doc.moveLayers({g0First}, g0Id, 4));   // move first layer to end of group 0
  CHECK(doc.groups()[0].layers[3].id == g0First);
  CHECK(doc.groups()[0].layers[2].id == g0Last);

  // 13. Cross-group multi-layer move + Undo/Redo (groups()[2] is "组 2" with 1 layer)
  const QString g2Id = doc.groups()[2].id;
  const QString mvA = doc.groups()[0].layers[0].id;
  const QString mvB = doc.groups()[0].layers[1].id;
  CHECK(doc.moveLayers({mvA, mvB}, g2Id, 0));
  CHECK(doc.groups()[0].layers.size() == 2);
  CHECK(doc.groups()[2].layers.size() == 3);
  CHECK(doc.groups()[2].layers[0].id == mvA && doc.groups()[2].layers[0].groupId == g2Id);
  CHECK(doc.groups()[2].layers[1].id == mvB && doc.groups()[2].layers[1].groupId == g2Id);
  CHECK(doc.undo());
  CHECK(doc.groups()[0].layers.size() == 4);
  CHECK(doc.groups()[2].layers.size() == 1);
  CHECK(doc.redo());
  CHECK(doc.groups()[2].layers.size() == 3);

  // 14. Delete single & multiple layers + fallback selection + Undo
  const int countBeforeDel = doc.layerCount();
  CHECK(doc.deleteLayers({mvA, mvB}));
  CHECK(doc.layerCount() == countBeforeDel - 2);
  CHECK(doc.groups()[2].layers.size() == 1);
  CHECK(doc.activeLayer() != nullptr && doc.activeLayer()->groupId == g2Id);
  CHECK(doc.undo());
  CHECK(doc.layerCount() == countBeforeDel);
  CHECK(doc.groups()[2].layers.size() == 3);

  // 15. Giant HD Proxy TIFF (e.g. 10GB 12472x28091 decoded as 533x1200 proxy):
  // Canvas display dimensions MUST match proxy display size so image fills 100% of artboard (zero empty margin),
  // even after non-destructive Move Tool offset, while retaining original 12472x28091 metadata!
  {
    PaintingDocumentModel proxyDoc;
    QImage proxyImg(533, 1200, QImage::Format_ARGB32_Premultiplied);
    proxyImg.fill(QColor(0xc8, 0x9e, 0x5c, 255));
    auto proxySurf = ImageSurface::fromDecodedImage(
        proxyImg, 12472, 28091, true, QStringLiteral("tif"), 10'737'418'240LL);
    CHECK(proxySurf != nullptr && proxySurf->isProxy());
    ImageLoadResult proxyRes;
    proxyRes.surface = proxySurf;
    proxyRes.displayName = QStringLiteral("千手千眼观世音菩萨.tif");
    proxyRes.sourcePath = QStringLiteral("giant.tif");
    CHECK(proxyDoc.appendImageLayers({proxyRes}) == 1);
    const auto* proxyLayer = proxyDoc.activeLayer();
    CHECK(proxyLayer != nullptr);
    CHECK(proxyLayer->width == 12472 && proxyLayer->height == 28091);
    CHECK(proxyDoc.layerCanvasDisplaySize(proxyLayer->id) == QSize(533, 1200));

    // Rendered target fills edge-to-edge (bottom-right corner opaque, not empty checkerboard!)
    const QImage rendered0 = proxyDoc.buildLayerTargetImage(proxyLayer->id);
    CHECK(rendered0.size() == QSize(533, 1200));
    CHECK(rendered0.pixelColor(532, 1199).alpha() == 255);

    // Moving proxy layer keeps canvasDisplaySize == (533, 1200) (does NOT jump to 12472x28091!)
    CHECK(proxyDoc.moveActiveContent(80, 40, false));
    CHECK(proxyDoc.layerCanvasDisplaySize(proxyLayer->id) == QSize(533, 1200));
    CHECK(proxyDoc.moveActiveContent(-80, -40, false));
    CHECK(proxyDoc.buildLayerTargetImage(proxyLayer->id).pixelColor(532, 1199).alpha() == 255);
  }
}

void testTiledDocumentUndoBranching() {
  using namespace xuandu;
  const QByteArray adobeIcc = makeAdobeRgb1998IccProfile();
  QTemporaryDir tempDir;
  CHECK(tempDir.isValid());
  const QString tiledPath = tempDir.filePath(QStringLiteral("千手千眼_文档分块测试.tif"));
  CHECK(writeTestTiffRgb8(tiledPath, 1200, 900, true, adobeIcc));
  QString err;
  auto pyramid = TiledImagePyramid::openTiff(tiledPath, {}, &err);
  CHECK(pyramid != nullptr);
  auto tiledSurface = ImageSurface::fromTiledPyramid(pyramid, QStringLiteral("tif"));
  CHECK(tiledSurface != nullptr && tiledSurface->isTiled());
  const QColor tile00Green = tiledSurface->readRegion(QRect(500, 500, 1, 1)).pixelColor(0, 0);

  PaintingDocumentModel doc;
  ImageLoadResult loadRes;
  loadRes.sourcePath = tiledPath;
  loadRes.displayName = QStringLiteral("千手千眼_文档分块测试");
  loadRes.surface = tiledSurface;
  CHECK(doc.appendImageLayers({loadRes}) == 1);
  CHECK(doc.activeContentBounds() == QRect(0, 0, 1200, 900));
  CHECK(doc.moveActiveContent(50, -30, false));
  CHECK(doc.activeContentBounds() == QRect(50, -30, 1200, 900));
  CHECK(doc.undo());
  CHECK(doc.activeContentBounds() == QRect(0, 0, 1200, 900));

  const QString tiledLayerId = doc.activeLayer()->id;
  const QColor srcCinnabar = tiledSurface->readRegion(QRect(40, 40, 1, 1)).pixelColor(0, 0);
  CloneStampEngine tiledClone;
  CloneStampUiOptions cloneOpts;
  cloneOpts.sizePx = 30; cloneOpts.hardness = 100; cloneOpts.opacity = 100; cloneOpts.flow = 100;
  tiledClone.setOptions(cloneOpts);
  tiledClone.setSamplePoint(QPointF(40.0, 40.0));
  auto readDoc = [&doc](const QRect& r) { return doc.readCompositeRegion(r, CloneSampleMode::CurrentLayer); };
  CHECK(!tiledClone.beginStrokeTiled(1200, 900, readDoc, readDoc, QPointF(510.0, 510.0)).isEmpty());
  CHECK(!tiledClone.continueStroke(QPointF(526.0, 510.0)).isEmpty());
  const CloneStrokePatch clonePatch = tiledClone.endStrokePatch();
  CHECK(clonePatch.isValid());
  CHECK(doc.commitLayerPatch(tiledLayerId, clonePatch));
  const std::uint64_t revStrokeA = doc.activeLayer()->surface->dirtyTileRevision();
  const QColor clonedPx = doc.activeLayer()->surface->readRegion(QRect(514, 510, 1, 1)).pixelColor(0, 0);
  CHECK(std::abs(clonedPx.red() - srcCinnabar.red()) <= 2);
  CHECK(doc.undo());
  CHECK(doc.activeLayer()->surface->readRegion(QRect(514, 510, 1, 1)).pixelColor(0, 0) == tile00Green);

  // Undo -> new branch stroke MUST allocate strictly newer dirtyTileRevision()
  QImage branchPatchImg(24, 24, QImage::Format_ARGB32_Premultiplied);
  branchPatchImg.fill(QColor(20, 180, 240, 255));
  CHECK(doc.commitLayerPatch(tiledLayerId, CloneStrokePatch{QRect(200, 200, 24, 24), branchPatchImg}));
  const std::uint64_t revStrokeB = doc.activeLayer()->surface->dirtyTileRevision();
  CHECK(revStrokeB > revStrokeA);
  CHECK(doc.activeLayer()->surface->readRegion(QRect(514, 510, 1, 1)).pixelColor(0, 0) == tile00Green);
  CHECK(doc.activeLayer()->surface->readRegion(QRect(210, 210, 1, 1)).pixelColor(0, 0) == QColor(20, 180, 240, 255));
  CHECK(doc.undo());
  CHECK(doc.undoLabel() == QStringLiteral("导入图像"));
  CHECK(doc.redoLabel() == QStringLiteral("绘制修复"));
}

void testNamedHistoryLabels() {
  xuandu::PaintingDocumentModel doc;
  CHECK(doc.undoLabel().isEmpty());
  CHECK(doc.redoLabel().isEmpty());

  CHECK(doc.createNewLayer() != nullptr);
  CHECK(doc.undoLabel() == QStringLiteral("新建图层"));
  CHECK(doc.redoLabel().isEmpty());

  CHECK(doc.duplicateSelection());
  CHECK(doc.undoLabel() == QStringLiteral("复制图层"));

  CHECK(doc.undo());
  CHECK(doc.undoLabel() == QStringLiteral("新建图层"));
  CHECK(doc.redoLabel() == QStringLiteral("复制图层"));

  CHECK(doc.redo());
  CHECK(doc.undoLabel() == QStringLiteral("复制图层"));
  CHECK(doc.redoLabel().isEmpty());
}

void testTiledColorRangeLayerViaCopyAndCut() {
  using namespace xuandu;

  // Lower in-memory canvas pixel budget to 1 MP so a 1600x1200 (1.92 MP) tiled TIFF
  // triggers the exact same ultra-large BigTIFF (> 64 MP) out-of-core code path!
  const MemoryBudget prevBudget = memoryBudget();
  struct BudgetGuard {
    MemoryBudget saved;
    ~BudgetGuard() { setMemoryBudget(saved); }
  } guard{prevBudget};
  MemoryBudget tightBudget = prevBudget;
  tightBudget.maxInMemoryCanvasPixels = 1LL * 1024 * 1024;
  setMemoryBudget(tightBudget);

  QTemporaryDir tempDir;
  CHECK(tempDir.isValid());
  const QString tiledPath = tempDir.filePath(QStringLiteral("超大图色彩范围测试.tif"));
  CHECK(writeTestTiffRgb8(tiledPath, 1600, 1200, true, {}));

  QString err;
  auto pyramid = TiledImagePyramid::openTiff(tiledPath, {}, &err);
  CHECK(pyramid != nullptr);
  auto tiledSurface = ImageSurface::fromTiledPyramid(pyramid, QStringLiteral("tif"));
  CHECK(tiledSurface != nullptr && tiledSurface->isTiled());

  PaintingDocumentModel doc;
  ImageLoadResult loadRes;
  loadRes.sourcePath = tiledPath;
  loadRes.displayName = QStringLiteral("超大图色彩范围测试");
  loadRes.surface = tiledSurface;
  CHECK(doc.appendImageLayers({loadRes}) == 1);
  const QString srcLayerId = doc.activeLayer()->id;

  // Pick a cinnabar red tile (present from top-left to bottom-right -> bounds span > 1 MP!)
  const QImage targetImg = doc.buildLayerTargetImage(srcLayerId);
  CHECK(!targetImg.isNull());
  ColorRangeParams params;
  params.mode = ColorRangeMode::SampledColors;
  params.fuzziness = 24;
  params.samples = {makeColorRangeSample(targetImg, QPointF(32.0, 32.0))};

  CHECK(doc.applyColorRangeSelection(params));
  CHECK(doc.hasPixelSelection());
  const QRect selBounds = doc.selectionMask()->bounds();
  CHECK(static_cast<std::int64_t>(selBounds.width()) * selBounds.height() >
        memoryBudget().maxInMemoryCanvasPixels);

  const QColor redOrig = tiledSurface->readRegion(QRect(32, 32, 1, 1)).pixelColor(0, 0);
  const QColor paperOrig = tiledSurface->readRegion(QRect(160, 32, 1, 1)).pixelColor(0, 0);
  CHECK(redOrig.alpha() == 255 && paperOrig.alpha() == 255);

  // 1. Layer via Copy (拷贝图层) on > budget tiled selection MUST succeed!
  const auto* copied = doc.layerViaSelection(false);
  CHECK(copied != nullptr);
  CHECK(doc.layerCount() == 2);
  CHECK(!doc.hasPixelSelection());
  CHECK(copied->surface != nullptr && copied->surface->isValid() && copied->surface->isTiled());
  CHECK(copied->surface->tiledPyramid()->pyramidId() != tiledSurface->tiledPyramid()->pyramidId());
  CHECK(copied->surface->readRegion(QRect(32, 32, 1, 1)).pixelColor(0, 0).alpha() == 255);
  CHECK(copied->surface->readRegion(QRect(160, 32, 1, 1)).pixelColor(0, 0).alpha() == 0);
  CHECK(copied->surface->readRegion(QRect(512, 512, 1, 1)).pixelColor(0, 0).alpha() == 0);
  // Original source layer must remain untouched
  const auto* srcAfterCopy = doc.findLayerById(srcLayerId);
  CHECK(srcAfterCopy != nullptr);
  CHECK(srcAfterCopy->surface->readRegion(QRect(32, 32, 1, 1)).pixelColor(0, 0) == redOrig);
  CHECK(doc.undoLabel() == QStringLiteral("通过拷贝的图层"));

  // Undo restores original single layer + selection cleanly
  CHECK(doc.undo());
  CHECK(doc.layerCount() == 1);
  CHECK(doc.hasPixelSelection());

  // 2. Layer via Cut (剪切图层) on > budget tiled selection MUST succeed and erase source!
  const auto* cutLayer = doc.layerViaSelection(true);
  CHECK(cutLayer != nullptr);
  CHECK(doc.layerCount() == 2);
  CHECK(!doc.hasPixelSelection());
  CHECK(cutLayer->surface != nullptr && cutLayer->surface->isValid() && cutLayer->surface->isTiled());
  CHECK(cutLayer->surface->readRegion(QRect(32, 32, 1, 1)).pixelColor(0, 0).alpha() == 255);
  CHECK(cutLayer->surface->readRegion(QRect(160, 32, 1, 1)).pixelColor(0, 0).alpha() == 0);

  const auto* srcAfterCut = doc.findLayerById(srcLayerId);
  CHECK(srcAfterCut != nullptr && srcAfterCut->surface != nullptr && srcAfterCut->surface->isTiled());
  CHECK(srcAfterCut->surface->readRegion(QRect(32, 32, 1, 1)).pixelColor(0, 0).alpha() == 0);
  CHECK(srcAfterCut->surface->readRegion(QRect(160, 32, 1, 1)).pixelColor(0, 0) == paperOrig);
  CHECK(doc.undoLabel() == QStringLiteral("通过剪切的图层"));

  // Undo restores source pixels cleanly
  CHECK(doc.undo());
  CHECK(doc.layerCount() == 1);
  CHECK(doc.findLayerById(srcLayerId)->surface->readRegion(QRect(32, 32, 1, 1)).pixelColor(0, 0) ==
        redOrig);

  // 3. Clear Selected Pixels (清除内容 / Delete) on > budget tiled selection MUST also succeed!
  CHECK(doc.hasPixelSelection());
  CHECK(doc.clearSelectedPixels());
  CHECK(doc.findLayerById(srcLayerId)->surface->readRegion(QRect(32, 32, 1, 1)).pixelColor(0, 0)
            .alpha() == 0);
  CHECK(doc.findLayerById(srcLayerId)->surface->readRegion(QRect(160, 32, 1, 1)).pixelColor(0, 0) ==
        paperOrig);
  CHECK(doc.undo());
  CHECK(doc.findLayerById(srcLayerId)->surface->readRegion(QRect(32, 32, 1, 1)).pixelColor(0, 0) ==
        redOrig);

  // 4. Multi-level tiled pyramid (overviewLevel > 0 via width > 8192) + Color Range upscaling + Copy/Cut
  {
    const QString widePath = tempDir.filePath(QStringLiteral("超宽多级金字塔测试.tif"));
    CHECK(writeTestTiffRgb8(widePath, 9000, 256, true, {}));
    QString wideErr;
    auto widePyr = TiledImagePyramid::openTiff(widePath, {}, &wideErr);
    CHECK(widePyr != nullptr && widePyr->overviewLevel() >= 1);
    auto wideSurf = ImageSurface::fromTiledPyramid(widePyr, QStringLiteral("tif"));
    CHECK(wideSurf != nullptr && wideSurf->isTiled());

    PaintingDocumentModel wideDoc;
    ImageLoadResult wideRes;
    wideRes.sourcePath = widePath;
    wideRes.displayName = QStringLiteral("超宽多级金字塔测试");
    wideRes.surface = wideSurf;
    CHECK(wideDoc.appendImageLayers({wideRes}) == 1);
    const QString wideId = wideDoc.activeLayer()->id;

    // Overview is downsampled (4500x128); Color Range must upscale cleanly to 9000x256
    const QImage ovImg = wideDoc.buildLayerTargetImage(wideId);
    CHECK(ovImg.size() == wideSurf->overviewImage().size());
    ColorRangeParams wideParams;
    wideParams.mode = ColorRangeMode::SampledColors;
    wideParams.fuzziness = 24;
    wideParams.samples = {makeColorRangeSample(ovImg, QPointF(16.0, 16.0))};
    CHECK(wideDoc.applyColorRangeSelection(wideParams));
    CHECK(wideDoc.hasPixelSelection());
    CHECK(wideDoc.selectionMask()->width() == 9000 && wideDoc.selectionMask()->height() == 256);

    const auto* wideCut = wideDoc.layerViaSelection(true);
    CHECK(wideCut != nullptr);
    CHECK(wideCut->surface != nullptr && wideCut->surface->isTiled());
    CHECK(wideCut->surface->tiledPyramid()->overviewLevel() == widePyr->overviewLevel());
    CHECK(wideCut->surface->readRegion(QRect(32, 32, 1, 1)).pixelColor(0, 0).alpha() == 255);
    CHECK(wideCut->surface->readRegion(QRect(160, 32, 1, 1)).pixelColor(0, 0).alpha() == 0);
    // Overview image of extracted layer must also match selection
    CHECK(wideCut->surface->overviewImage().pixelColor(16, 16).alpha() == 255);
    CHECK(wideCut->surface->overviewImage().pixelColor(80, 16).alpha() == 0);
    // Source layer cut at 1:1 native resolution and in overview
    const auto* wideSrc = wideDoc.findLayerById(wideId);
    CHECK(wideSrc != nullptr && wideSrc->surface->isTiled());
    CHECK(wideSrc->surface->readRegion(QRect(32, 32, 1, 1)).pixelColor(0, 0).alpha() == 0);
    CHECK(wideSrc->surface->readRegion(QRect(160, 32, 1, 1)).pixelColor(0, 0).alpha() == 255);
    CHECK(wideSrc->surface->overviewImage().pixelColor(16, 16).alpha() == 0);
    CHECK(wideSrc->surface->overviewImage().pixelColor(80, 16).alpha() == 255);
  }

  // 5. AI local-ROI non-destructive COW merge on a tiled BigTIFF layer
  {
    const QString aiTiffPath = tempDir.filePath(QStringLiteral("AI局部修复分块测试.tif"));
    CHECK(writeTestTiffRgb8(aiTiffPath, 1200, 900, true, {}));
    QString aiErr;
    auto aiPyr = TiledImagePyramid::openTiff(aiTiffPath, {}, &aiErr);
    CHECK(aiPyr != nullptr);
    auto aiSurf = ImageSurface::fromTiledPyramid(aiPyr, QStringLiteral("tif"));
    CHECK(aiSurf != nullptr && aiSurf->isTiled());

    PaintingDocumentModel aiDoc;
    ImageLoadResult aiLoad;
    aiLoad.sourcePath = aiTiffPath;
    aiLoad.displayName = QStringLiteral("AI局部修复分块测试");
    aiLoad.surface = aiSurf;
    CHECK(aiDoc.appendImageLayers({aiLoad}) == 1);
    const QString origId = aiDoc.activeLayer()->id;

    // Select the green square (480..560, 480..560)
    CHECK(aiDoc.applyLassoPolygon(
        {QPointF(480, 480), QPointF(560, 480), QPointF(560, 560), QPointF(480, 560)},
        LassoSelectionMode::Replace,
        false,
        0));
    const AiSelectionEvaluation eval = aiDoc.evaluateAiSelection();
    CHECK(eval.status == AiSelectionStatus::Ready && eval.canRun());

    AiRestorationOptions opts;
    opts.colorMatchBoundary = false;  // Disable drift shift so we verify exact repaired color
    opts.edgeFeatherPx = 0;
    const PreparedAiRestorationJob job = aiDoc.prepareAiRestorationJob(opts, &aiErr);
    CHECK(job.isValid());

    QImage fakeRestored(job.apiSize, QImage::Format_ARGB32_Premultiplied);
    fakeRestored.fill(QColor(196, 158, 96, 255));  // Clean warm paper tone
    const ComposedAiRestorationPatch patch = composeAiRestorationPatch(job, fakeRestored, &aiErr);
    CHECK(patch.isValid());

    const QColor origCenter = aiSurf->readRegion(QRect(520, 520, 1, 1)).pixelColor(0, 0);
    const QColor origOutside = aiSurf->readRegion(QRect(32, 32, 1, 1)).pixelColor(0, 0);

    // Apply AI restoration directly onto the active tiled layer (no extra layer created!)
    CHECK(aiDoc.commitAiRestoredPatch(origId, patch));
    CHECK(aiDoc.layerCount() == 1);
    const PaintingLayerRecord* repairedLayer = aiDoc.activeLayer();
    CHECK(repairedLayer != nullptr && repairedLayer->id == origId);
    CHECK(repairedLayer->surface != nullptr && repairedLayer->surface->isTiled());
    CHECK(!aiDoc.hasPixelSelection());
    CHECK(aiDoc.undoLabel() == QStringLiteral("AI 自动修复"));

    // Active layer now has repaired pixels inside selection and original pixels outside selection
    const QColor newCenter =
        repairedLayer->surface->readRegion(QRect(520, 520, 1, 1)).pixelColor(0, 0);
    const QColor newOutside =
        repairedLayer->surface->readRegion(QRect(32, 32, 1, 1)).pixelColor(0, 0);
    CHECK(std::abs(newCenter.red() - 196) <= 2 && std::abs(newCenter.green() - 158) <= 2);
    CHECK(newOutside == origOutside);

    // Undo restores original pixels and selection cleanly
    CHECK(aiDoc.undo());
    CHECK(aiDoc.layerCount() == 1);
    CHECK(aiDoc.hasPixelSelection());
    const QColor restoredOrigCenter =
        aiDoc.findLayerById(origId)->surface->readRegion(QRect(520, 520, 1, 1)).pixelColor(0, 0);
    CHECK(restoredOrigCenter == origCenter);
  }
}

void testManualColorCalibrationDocumentFlow() {
  using namespace xuandu;

  QImage img(160, 120, QImage::Format_ARGB32_Premultiplied);
  img.fill(QColor(40, 70, 150, 255));
  auto surf = ImageSurface::fromDecodedImage(img, 160, 120, false, QStringLiteral("png"), 1024);
  CHECK(surf != nullptr);

  PaintingDocumentModel doc;
  ImageLoadResult res;
  res.displayName = QStringLiteral("校色测试图");
  res.surface = surf;
  CHECK(doc.appendImageLayers({res}) == 1);

  // 1. Add non-destructive adjustment stack & verify undo/redo
  doc.loadStandardCalibrationStack();
  CHECK(doc.colorAdjustments().layers.size() == 4);
  CHECK(doc.canUndo());

  ColorAdjustmentLayer beforeBc = doc.colorAdjustments().layers[1];
  ColorAdjustmentLayer afterBc = beforeBc;
  afterBc.brightnessContrast.brightness = 40;
  CHECK(doc.previewColorAdjustmentLayer(afterBc));
  CHECK(doc.commitColorAdjustmentLayer(beforeBc, afterBc, QStringLiteral("调整亮度")));
  CHECK(doc.colorAdjustments().hasActiveEffect());

  // 2. Exact sampling Before vs After
  const int pinIdx = doc.addColorSampler(QPointF(50, 50));
  CHECK(pinIdx == 1 && doc.colorSamplers().size() == 1);
  const SampledColorReading reading =
      doc.sampleCanvasReading(QPointF(50, 50), EyedropperSampleSize::Average5x5);
  CHECK(reading.valid);
  CHECK(reading.beforeRgb == QColor(40, 70, 150, 255));
  CHECK(reading.afterRgb.blue() > reading.beforeRgb.blue());

  // 3. Reorder & toggle visibility
  const QString bcId = afterBc.id;
  CHECK(doc.setColorAdjustmentLayerEnabled(bcId, false));
  CHECK(!doc.colorAdjustments().hasActiveEffect());
  CHECK(doc.undo());  // Re-enables layer
  CHECK(doc.colorAdjustments().hasActiveEffect());
  CHECK(doc.moveColorAdjustmentLayer(bcId, +1));
  CHECK(doc.colorAdjustments().layers[2].id == bcId);

  // 4. Bake non-destructive adjustments into active image layer & undo
  const QString layerId = doc.activeLayer()->id;
  CHECK(doc.bakeColorAdjustmentsToActiveLayer());
  CHECK(doc.colorAdjustments().layers.empty());
  CHECK(doc.activeLayer()->id == layerId);
  const QColor bakedPx = doc.sampleRawCanvasColor(QPointF(50, 50), EyedropperSampleSize::Point1x1);
  CHECK(bakedPx == reading.afterRgb);

  // Undo bake restores original raw pixels AND the non-destructive adjustment stack!
  CHECK(doc.undo());
  CHECK(doc.colorAdjustments().layers.size() == 4);
  CHECK(doc.sampleRawCanvasColor(QPointF(50, 50), EyedropperSampleSize::Point1x1) ==
        QColor(40, 70, 150, 255));

  // 5. Verify tiled BigTIFF baking works cleanly without materializing full image
  QTemporaryDir tempDir;
  CHECK(tempDir.isValid());
  const QString tifPath = tempDir.filePath(QStringLiteral("calib_tiled.tif"));
  CHECK(writeTestTiffRgb8(tifPath, 1024, 1024, true, {}));
  auto pyr = TiledImagePyramid::openTiff(tifPath);
  CHECK(pyr != nullptr);
  auto tiledSurf = ImageSurface::fromTiledPyramid(pyr, QStringLiteral("tif"));
  CHECK(tiledSurf != nullptr && tiledSurf->isTiled());

  PaintingDocumentModel tiledDoc;
  ImageLoadResult tRes;
  tRes.sourcePath = tifPath;
  tRes.displayName = QStringLiteral("超大图校色测试");
  tRes.surface = tiledSurf;
  CHECK(tiledDoc.appendImageLayers({tRes}) == 1);
  const QColor beforeTiledPx =
      tiledDoc.sampleRawCanvasColor(QPointF(600, 600), EyedropperSampleSize::Point1x1);
  const QString crvId = tiledDoc.addColorAdjustmentLayer(ColorAdjustmentType::Curves);
  ColorAdjustmentLayer crvBefore = tiledDoc.colorAdjustments().layers[0];
  ColorAdjustmentLayer crvAfter = crvBefore;
  crvAfter.curves.points(CurveChannel::Rgb) = {{0, 20}, {128, 160}, {255, 255}};
  CHECK(tiledDoc.previewColorAdjustmentLayer(crvAfter));
  CHECK(tiledDoc.commitColorAdjustmentLayer(crvBefore, crvAfter));
  CHECK(!crvId.isEmpty());
  CHECK(tiledDoc.bakeColorAdjustmentsToActiveLayer());
  CHECK(tiledDoc.activeLayer()->surface->isTiled());
  const QColor afterTiledPx =
      tiledDoc.sampleRawCanvasColor(QPointF(600, 600), EyedropperSampleSize::Point1x1);
  CHECK(afterTiledPx.red() > beforeTiledPx.red() || afterTiledPx.green() > beforeTiledPx.green());
}

void testPhotoshopLayerAndGroupLogic() {
  using namespace xuandu;

  // Build two distinct layers: bottom = solid red (200, 40, 40), top = solid blue (40, 80, 220)
  QImage redImg(100, 100, QImage::Format_ARGB32_Premultiplied);
  redImg.fill(QColor(200, 40, 40, 255));
  QImage blueImg(100, 100, QImage::Format_ARGB32_Premultiplied);
  blueImg.fill(QColor(40, 80, 220, 255));

  auto redSurf = ImageSurface::fromDecodedImage(redImg, 100, 100, false, QStringLiteral("png"), 512);
  auto blueSurf = ImageSurface::fromDecodedImage(blueImg, 100, 100, false, QStringLiteral("png"), 512);

  PaintingDocumentModel doc;
  ImageLoadResult r1;
  r1.displayName = QStringLiteral("底层红");
  r1.surface = redSurf;
  ImageLoadResult r2;
  r2.displayName = QStringLiteral("顶层蓝");
  r2.surface = blueSurf;
  CHECK(doc.appendImageLayers({r1, r2}) == 2);

  const QString redId = doc.groups()[0].layers[0].id;
  const QString blueId = doc.groups()[0].layers[1].id;

  // 1. Multi-layer compositing: top blue covers bottom red
  QPoint off;
  auto comp1 = doc.buildCompositeDisplaySurface(off);
  CHECK(comp1 != nullptr && comp1->fullImage().pixelColor(50, 50) == QColor(40, 80, 220, 255));

  // 2. Opacity 50% blends top blue over bottom red
  CHECK(doc.setLayerOpacity(blueId, 50));
  auto compHalf = doc.buildCompositeDisplaySurface(off);
  const QColor halfPx = compHalf->fullImage().pixelColor(50, 50);
  CHECK(halfPx.red() > 95 && halfPx.red() < 145 && halfPx.blue() > 110 && halfPx.blue() < 155);

  // 3. Blend mode Multiply darkens both channels
  CHECK(doc.setLayerOpacity(blueId, 100));
  CHECK(doc.setLayerBlendMode(blueId, LayerBlendMode::Multiply));
  auto compMul = doc.buildCompositeDisplaySurface(off);
  const QColor mulPx = compMul->fullImage().pixelColor(50, 50);
  CHECK(mulPx.red() < 45 && mulPx.blue() < 45);
  CHECK(doc.setLayerBlendMode(blueId, LayerBlendMode::Normal));

  // 4. Visibility & Solo toggle
  CHECK(doc.setLayerVisible(blueId, false));
  auto compHiddenTop = doc.buildCompositeDisplaySurface(off);
  CHECK(compHiddenTop->fullImage().pixelColor(50, 50) == QColor(200, 40, 40, 255));
  CHECK(doc.soloLayerVisibility(blueId));
  CHECK(doc.isLayerEffectivelyVisible(blueId) && !doc.isLayerEffectivelyVisible(redId));
  // Calling solo again restores all layers visible
  CHECK(doc.soloLayerVisibility(blueId));
  CHECK(doc.isLayerEffectivelyVisible(blueId) && doc.isLayerEffectivelyVisible(redId));

  // 5. Lock protection: locked layer blocks move & delete, unlocking re-enables
  CHECK(doc.setLayerLocked(blueId, true));
  CHECK(doc.isLayerEffectivelyLocked(blueId));
  CHECK(!doc.moveActiveContent(10, 10, false));
  CHECK(!doc.deleteLayers({blueId}));
  CHECK(doc.setLayerLocked(blueId, false));
  CHECK(doc.moveActiveContent(10, 0, false));
  CHECK(doc.undo());

  // 6. Rename & Arrange (StepBackward moves blue below red -> red now on top!)
  CHECK(doc.renameLayer(blueId, QStringLiteral("青蓝罩染")));
  CHECK(doc.findLayerById(blueId)->name == QStringLiteral("青蓝罩染"));
  CHECK(doc.arrangeSelectedLayers(LayerArrangeAction::StepBackward));
  CHECK(doc.groups()[0].layers[0].id == blueId && doc.groups()[0].layers[1].id == redId);
  auto compSwapped = doc.buildCompositeDisplaySurface(off);
  CHECK(compSwapped->fullImage().pixelColor(50, 50) == QColor(200, 40, 40, 255));
  CHECK(doc.arrangeSelectedLayers(LayerArrangeAction::BringToFront));
  CHECK(doc.groups()[0].layers[1].id == blueId);

  // 7. Stamp Visible (Ctrl+Alt+Shift+E) preserves original 2 layers & adds merged 3rd layer
  CHECK(doc.stampVisibleLayers());
  CHECK(doc.layerCount() == 3);
  CHECK(doc.undo());
  CHECK(doc.layerCount() == 2);

  // 8. Group operations: Ctrl+G group, group visibility/opacity/lock, rename, moveGroup, ungroup, deleteGroup
  doc.selectLayer(blueId);
  const auto* grp2 = doc.createNewGroup(true);
  CHECK(grp2 != nullptr && doc.groupCount() == 2);
  const QString g2Id = grp2->id;
  CHECK(doc.renameGroup(g2Id, QStringLiteral("修补组")));
  CHECK(doc.findGroupById(g2Id)->label == QStringLiteral("修补组"));

  // Hiding group hides its child layer in composite!
  CHECK(doc.setGroupVisible(g2Id, false));
  CHECK(!doc.isLayerEffectivelyVisible(blueId));
  auto compGrpHidden = doc.buildCompositeDisplaySurface(off);
  CHECK(compGrpHidden->fullImage().pixelColor(50, 50) == QColor(200, 40, 40, 255));
  CHECK(doc.setGroupVisible(g2Id, true));

  // Group opacity 50% isolates & blends group
  CHECK(doc.setGroupOpacity(g2Id, 50));
  auto compGrpHalf = doc.buildCompositeDisplaySurface(off);
  CHECK(compGrpHalf->fullImage().pixelColor(50, 50).red() > 95);
  CHECK(doc.setGroupOpacity(g2Id, 100));

  // Group lock protects child layers
  CHECK(doc.setGroupLocked(g2Id, true));
  CHECK(doc.isLayerEffectivelyLocked(blueId));
  CHECK(!doc.deleteGroup(g2Id, true));
  CHECK(doc.setGroupLocked(g2Id, false));

  // Move group order (g2 -> index 0, so g1 red is now above g2 blue!)
  CHECK(doc.moveGroup(g2Id, 0));
  CHECK(doc.groups()[0].id == g2Id);
  CHECK(doc.buildCompositeDisplaySurface(off)->fullImage().pixelColor(50, 50) ==
        QColor(200, 40, 40, 255));
  CHECK(doc.moveGroup(g2Id, 1));

  // Ungroup (Ctrl+Shift+G) releases blue back into group 1
  CHECK(doc.ungroupLayers(g2Id));
  CHECK(doc.groupCount() == 1 && doc.groups()[0].layers.size() == 2);

  // 9. Merge Down (Ctrl+E) combines blue over red into 1 layer, undo restores both
  doc.selectLayer(blueId);
  CHECK(doc.canMergeDownOrSelected());
  CHECK(doc.mergeDownOrSelected());
  CHECK(doc.layerCount() == 1);
  CHECK(doc.activeLayer()->surface->fullImage().pixelColor(50, 50) == QColor(40, 80, 220, 255));
  CHECK(doc.undo());
  CHECK(doc.layerCount() == 2);

  // 10. Merge Visible preserves hidden layers; Flatten Image removes hidden layers
  CHECK(doc.setLayerVisible(redId, false));
  CHECK(doc.mergeVisibleLayers());
  CHECK(doc.layerCount() == 2);  // hidden red + merged blue
  CHECK(doc.flattenImage());
  CHECK(doc.layerCount() == 1 && doc.groupCount() == 1);
  CHECK(doc.activeLayer()->name == QStringLiteral("背景"));
}

void testYunhuaProjectRoundTripAndExport() {
  using namespace xuandu;

  QTemporaryDir tempDir;
  CHECK(tempDir.isValid());

  // 1. Direct Lz4Codec + YunhuaTileStore dual-slot superblock, append-only commit & crash fallback
  {
    QByteArray sample(4096, '\0');
    for (int i = 0; i < sample.size(); ++i) {
      sample[i] = static_cast<char>((i / 7) & 0xff);
    }
    const QByteArray compressed = lz4CompressBlock(sample.constData(), static_cast<std::size_t>(sample.size()));
    CHECK(!compressed.isEmpty() && compressed.size() < sample.size());
    QByteArray roundTrip(sample.size(), '\0');
    CHECK(lz4DecompressBlock(
        compressed.constData(),
        static_cast<std::size_t>(compressed.size()),
        roundTrip.data(),
        static_cast<std::size_t>(roundTrip.size())));
    CHECK(roundTrip == sample);

    QImage tileImg(128, 96, QImage::Format_ARGB32_Premultiplied);
    for (int y = 0; y < tileImg.height(); ++y) {
      auto* row = reinterpret_cast<QRgb*>(tileImg.scanLine(y));
      for (int x = 0; x < tileImg.width(); ++x) {
        row[x] = qRgba((x * 2) & 0xff, (y * 2) & 0xff, 180, 255);
      }
    }
    const QByteArray tileComp = compressBgraDeltaLz4(
        tileImg.constBits(), tileImg.width(), tileImg.height(), static_cast<int>(tileImg.bytesPerLine()));
    CHECK(!tileComp.isEmpty());
    QImage tileDec(128, 96, QImage::Format_ARGB32_Premultiplied);
    CHECK(decompressBgraDeltaLz4(
        tileComp.constData(),
        static_cast<std::size_t>(tileComp.size()),
        tileDec.bits(),
        tileDec.width(),
        tileDec.height(),
        static_cast<int>(tileDec.bytesPerLine())));
    CHECK(tileDec == tileImg);
  }

  const QString storePath = tempDir.filePath(QStringLiteral("块存储测试.yunhua"));
  YunhuaChunkRef chunk1;
  YunhuaChunkRef chunk2;
  {
    YunhuaTileStoreWriter w;
    CHECK(w.openCreateNew(storePath));
    CHECK(w.appendBlobAutoCompress(QByteArray("第一代数据内容123456"), chunk1));
    YunhuaSuperblock sb;
    CHECK(w.commit(QByteArray("{\"gen\":1}"), chunk1.storedSize, &sb));
    CHECK(sb.generation == 1 && sb.activeSlot == 0);
  }
  {
    // Open reader concurrently while appending generation 2 (verifies shared read/write on Windows!)
    YunhuaTileStoreReader concurrentReader;
    CHECK(concurrentReader.open(storePath));
    CHECK(concurrentReader.superblock().generation == 1);

    YunhuaTileStoreWriter w;
    CHECK(w.openForAppend(storePath));
    CHECK(w.baseSuperblock().generation == 1);
    CHECK(w.appendBlobAutoCompress(QByteArray("第二代增量数据ABCDEF"), chunk2));
    YunhuaSuperblock sb2;
    CHECK(w.commit(QByteArray("{\"gen\":2}"), chunk1.storedSize + chunk2.storedSize, &sb2));
    CHECK(sb2.generation == 2 && sb2.activeSlot == 1);

    // Original reader still reads generation 1 chunk cleanly with zero error
    QByteArray readBack1;
    CHECK(concurrentReader.readChunkBytes(chunk1, readBack1));
    CHECK(readBack1 == QByteArray("第一代数据内容123456"));
  }
  {
    YunhuaTileStoreReader r;
    CHECK(r.open(storePath));
    CHECK(r.superblock().generation == 2 && r.superblock().activeSlot == 1);
    QByteArray out1, out2, man;
    CHECK(r.readChunkBytes(chunk1, out1) && out1 == QByteArray("第一代数据内容123456"));
    CHECK(r.readChunkBytes(chunk2, out2) && out2 == QByteArray("第二代增量数据ABCDEF"));
    CHECK(r.readManifestJson(man) && man == QByteArray("{\"gen\":2}"));
  }
  {
    // Simulate power loss corrupting superblock slot 1 -> reader must recover slot 0 (generation 1)!
    QFile f(storePath);
    CHECK(f.open(QIODevice::ReadWrite));
    CHECK(f.seek(static_cast<qint64>(kYunhuaSuperblockSlotSize + 16)));
    CHECK(f.write("CORRUPT!", 8) == 8);
    f.close();

    YunhuaTileStoreReader recovered;
    CHECK(recovered.open(storePath));
    CHECK(recovered.superblock().generation == 1 && recovered.superblock().activeSlot == 0);
    QByteArray man;
    CHECK(recovered.readManifestJson(man) && man == QByteArray("{\"gen\":1}"));
  }

  // 2. Full .yunhua v2 project round-trip: normal layer + tiled BigTIFF + groups + blend/opacity/lock +
  //    non-destructive color adjustments + color card pins + active selection mask + incremental saves!
  const QString srcTifPath = tempDir.filePath(QStringLiteral("原大画.tif"));
  CHECK(writeTestTiffRgb8(srcTifPath, 1024, 768, true, {}));
  auto pyr = TiledImagePyramid::openTiff(srcTifPath);
  CHECK(pyr != nullptr);
  auto tiledSurf = ImageSurface::fromTiledPyramid(pyr, QStringLiteral("tif"));
  CHECK(tiledSurf != nullptr && tiledSurf->isTiled());

  QImage overlayImg(200, 150, QImage::Format_ARGB32_Premultiplied);
  overlayImg.fill(QColor(30, 120, 210, 255));
  auto overlaySurf =
      ImageSurface::fromDecodedImage(overlayImg, 200, 150, false, QStringLiteral("png"), 256);

  PaintingDocumentModel doc;
  ImageLoadResult r1;
  r1.sourcePath = srcTifPath;
  r1.displayName = QStringLiteral("分块底图");
  r1.surface = tiledSurf;
  ImageLoadResult r2;
  r2.displayName = QStringLiteral("局部修补层");
  r2.surface = overlaySurf;
  CHECK(doc.appendImageLayers({r1, r2}) == 2);

  const QString baseId = doc.groups()[0].layers[0].id;
  const QString ovId = doc.groups()[0].layers[1].id;
  CHECK(doc.setLayerOpacity(ovId, 65));
  CHECK(doc.setLayerBlendMode(ovId, LayerBlendMode::Multiply));
  CHECK(doc.setLayerLocked(baseId, true));
  doc.selectLayer(ovId);
  const auto* g2 = doc.createNewGroup(true);
  CHECK(g2 != nullptr);
  CHECK(doc.renameGroup(g2->id, QStringLiteral("修补组")));
  CHECK(doc.setGroupOpacity(g2->id, 80));

  // Add non-destructive color calibration stack + color card pin
  doc.loadStandardCalibrationStack();
  ColorAdjustmentLayer bcBefore = doc.colorAdjustments().layers[1];
  ColorAdjustmentLayer bcAfter = bcBefore;
  bcAfter.brightnessContrast.brightness = 25;
  CHECK(doc.previewColorAdjustmentLayer(bcAfter));
  CHECK(doc.commitColorAdjustmentLayer(bcBefore, bcAfter));
  const int pin1 = doc.addColorSampler(QPointF(120, 120));
  CHECK(pin1 == 1);
  CHECK(doc.updateColorSamplerTarget(
      1, QStringLiteral("色卡 a"), true, {96, 95, 22, 0}, {237, 67, 50}, QColor(42, 48, 128)));

  // Active selection mask
  CHECK(doc.applyLassoPolygon(
      {QPointF(50, 50), QPointF(150, 50), QPointF(150, 150), QPointF(50, 150)},
      LassoSelectionMode::Replace,
      false,
      0));

  const QColor expectedTiledPx =
      tiledSurf->readRegion(QRect(500, 500, 1, 1)).pixelColor(0, 0);

  const QString projPath = tempDir.filePath(QStringLiteral("古画完整单文件.yunhua"));
  QString ioErr;
  YunhuaSaveSession firstSession;
  YunhuaSaveStats firstStats;
  CHECK(saveYunhuaProject(
      doc.exportSnapshotForSave(),
      doc.colorSamplers(),
      projPath,
      {},
      &ioErr,
      &firstSession,
      &firstStats));
  CHECK(ioErr.isEmpty());
  CHECK(!firstStats.incrementalAppend && firstStats.generation == 1 && firstStats.tilesEncoded >= 4);

  // Release original pyramid and DELETE the original source TIF file to PROVE 100% self-contained single-file!
  r1.surface.reset();
  pyr.reset();
  tiledSurf.reset();
  doc.loadFromProjectSnapshot({}, {});
  CHECK(QFile::remove(srcTifPath));
  CHECK(!QFileInfo::exists(srcTifPath));

  LoadedYunhuaProject loaded;
  CHECK(loadYunhuaProject(projPath, loaded, {}, &ioErr));
  CHECK(ioErr.isEmpty());
  CHECK(loaded.saveSession != nullptr && loaded.saveSession->generation == 1);

  PaintingDocumentModel restored;
  restored.loadFromProjectSnapshot(std::move(loaded.snapshot), std::move(loaded.colorSamplers));
  CHECK(restored.groupCount() == 2);
  CHECK(restored.layerCount() == 2);
  CHECK(restored.groups()[1].label == QStringLiteral("修补组"));
  CHECK(restored.groups()[1].opacity == 80);

  const auto* rBase = restored.findLayerById(baseId);
  const auto* rOv = restored.findLayerById(ovId);
  CHECK(rBase != nullptr && rBase->locked && rBase->surface != nullptr && rBase->surface->isTiled());
  CHECK(rOv != nullptr && rOv->opacity == 65 && rOv->blendMode == LayerBlendMode::Multiply);
  CHECK(rBase->surface->readRegion(QRect(500, 500, 1, 1)).pixelColor(0, 0) == expectedTiledPx);
  CHECK(restored.colorAdjustments().layers.size() == 4);
  CHECK(restored.colorAdjustments().layers[1].brightnessContrast.brightness == 25);
  CHECK(restored.colorSamplers().size() == 1 &&
        restored.colorSamplers()[0].label == QStringLiteral("色卡 a"));
  CHECK(restored.hasPixelSelection());

  // 2b. Incremental Append-Only save: unlock base, edit ONLY 1 tile (80,80), verify ONLY 1 tile is encoded!
  CHECK(restored.setLayerLocked(baseId, false));
  restored.selectLayer(baseId);
  QImage patchImg(32, 32, QImage::Format_ARGB32_Premultiplied);
  patchImg.fill(QColor(220, 40, 60, 255));
  CloneStrokePatch patch;
  patch.dirtyRect = QRect(80, 80, 32, 32);
  patch.patchedRegion = patchImg;
  CHECK(restored.commitLayerPatch(baseId, patch));

  YunhuaSaveStats incStats;
  CHECK(saveYunhuaProject(
      restored.exportSnapshotForSave(),
      restored.colorSamplers(),
      projPath,
      {},
      &ioErr,
      loaded.saveSession.get(),
      &incStats));
  CHECK(ioErr.isEmpty());
  CHECK(incStats.incrementalAppend);
  CHECK(incStats.generation == 2);
  CHECK(incStats.tilesEncoded == 1);   // ONLY the single modified 512x512 tile was compressed & appended!
  CHECK(incStats.tilesReused >= 4);    // 3 untouched base tiles + 1 untouched overlay tile reused with zero I/O!

  // Re-open generation 2 and verify BOTH the newly edited pixel and untouched pixels!
  LoadedYunhuaProject loadedGen2;
  CHECK(loadYunhuaProject(projPath, loadedGen2, {}, &ioErr));
  CHECK(loadedGen2.saveSession != nullptr && loadedGen2.saveSession->generation == 2);
  PaintingDocumentModel restoredGen2;
  restoredGen2.loadFromProjectSnapshot(std::move(loadedGen2.snapshot), std::move(loadedGen2.colorSamplers));
  const auto* rBase2 = restoredGen2.findLayerById(baseId);
  CHECK(rBase2 != nullptr && rBase2->surface != nullptr);
  CHECK(rBase2->surface->readRegion(QRect(90, 90, 1, 1)).pixelColor(0, 0) == QColor(220, 40, 60, 255));
  CHECK(rBase2->surface->readRegion(QRect(700, 600, 1, 1)).pixelColor(0, 0).alpha() == 255);

  // 2c. Zero-reencode Save-As: copies unchanged compressed tiles verbatim without re-encoding!
  const QString saveAsPath = tempDir.filePath(QStringLiteral("另存为紧凑副本.yunhua"));
  YunhuaSaveStats saveAsStats;
  CHECK(saveYunhuaProject(
      restoredGen2.exportSnapshotForSave(),
      restoredGen2.colorSamplers(),
      saveAsPath,
      {},
      &ioErr,
      loadedGen2.saveSession.get(),
      &saveAsStats));
  CHECK(!saveAsStats.incrementalAppend);
  CHECK(saveAsStats.generation == 1);
  CHECK(saveAsStats.tilesEncoded == 0);
  CHECK(saveAsStats.tilesCopiedRaw >= 5);

  // 2d. BackgroundSaveManager non-blocking queue & session reuse
  {
    BackgroundSaveManager bg;
    bg.resetSession(loadedGen2.saveSession);
    bool gotSuccess = false;
    bool gotIncremental = false;
    QObject::connect(
        &bg,
        &BackgroundSaveManager::saveSucceeded,
        [&](const QString&, std::uint64_t, bool inc, std::uint64_t) {
          gotSuccess = true;
          gotIncremental = inc;
        });
    bg.enqueueSave({restoredGen2.exportSnapshotForSave(), restoredGen2.colorSamplers(), saveAsPath, 7});
    CHECK(bg.waitForIdle());
    CHECK(gotSuccess && gotIncremental);
  }

  // 3. Export flattened image to PNG, JPG, and TIFF (with color adjustments baked!)
  auto compSurf = restored.buildExportCompositeSurface();
  CHECK(compSurf != nullptr && compSurf->isValid());

  const QString pngOut = tempDir.filePath(QStringLiteral("export.png"));
  const QString jpgOut = tempDir.filePath(QStringLiteral("export.jpg"));
  const QString tifOut = tempDir.filePath(QStringLiteral("export.tif"));
  CHECK(exportImageSurface(*compSurf, restored.colorAdjustments(), pngOut, ExportImageFormat::Png, 95, {}, &ioErr));
  CHECK(exportImageSurface(*compSurf, restored.colorAdjustments(), jpgOut, ExportImageFormat::Jpeg, 92, {}, &ioErr));
  CHECK(exportImageSurface(*compSurf, restored.colorAdjustments(), tifOut, ExportImageFormat::Tiff, 95, {}, &ioErr));

  QImage pngLoaded(pngOut);
  QImage jpgLoaded(jpgOut);
  CHECK(!pngLoaded.isNull() && pngLoaded.size() == QSize(1024, 768));
  CHECK(!jpgLoaded.isNull() && jpgLoaded.size() == QSize(1024, 768));
  int tifW = 0;
  int tifH = 0;
  CHECK(TiledImagePyramid::probeTiffDimensions(tifOut, tifW, tifH));
  CHECK(tifW == 1024 && tifH == 768);
}

void testMoveDragVisualLayersSeparation() {
  using namespace xuandu;

  // Build 3-layer stack in one 400x300 document (matching real selection copy/cut workflow):
  //   Layer 1 (bottom): solid red 400x300
  //   Layer 2 (middle): green 100x100 region copied via selection & moved to (50, 50)
  //   Layer 3 (top):    blue  80x80   region copied via selection & moved to (70, 70)
  PaintingDocumentModel doc;

  QImage img1(400, 300, QImage::Format_ARGB32_Premultiplied);
  img1.fill(QColor(220, 30, 30, 255));
  {
    QPainter p(&img1);
    p.fillRect(0, 0, 100, 100, QColor(30, 200, 40, 255));
    p.fillRect(200, 0, 80, 80, QColor(30, 60, 220, 255));
  }
  ImageLoadResult r1;
  r1.displayName = QStringLiteral("原图.png");
  r1.surface = ImageSurface::fromDecodedImage(img1, 400, 300, false, QStringLiteral("png"), 1024);
  CHECK(doc.appendImageLayers({r1}) == 1);
  const QString id1 = doc.activeLayer()->id;

  // Create Layer 2 (green 100x100) via Layer Via Copy and move it to (50, 50)
  CHECK(doc.applyLassoPolygon(
      {{0.0, 0.0}, {100.0, 0.0}, {100.0, 100.0}, {0.0, 100.0}},
      LassoSelectionMode::Replace,
      false,
      0));
  CHECK(doc.layerViaSelection(false) != nullptr);
  const QString id2 = doc.activeLayer()->id;
  CHECK(id2 != id1);
  CHECK(doc.moveActiveContent(50, 50, false));

  // Create Layer 3 (blue 80x80) from Layer 1 via Layer Via Copy and move it to (70, 70)
  doc.selectLayer(id1);
  CHECK(doc.applyLassoPolygon(
      {{200.0, 0.0}, {280.0, 0.0}, {280.0, 80.0}, {200.0, 80.0}},
      LassoSelectionMode::Replace,
      false,
      0));
  CHECK(doc.layerViaSelection(false) != nullptr);
  const QString id3 = doc.activeLayer()->id;
  CHECK(id3 != id1 && id3 != id2);
  // Move Layer 3 to top of group (above Layer 2) and position at (70, 70)
  CHECK(doc.arrangeSelectedLayers(LayerArrangeAction::BringToFront));
  CHECK(doc.moveActiveContent(-130, 70, false));

  // Restore Layer 1 to pure solid red so pixel assertions are unmistakable
  QImage pureRed(400, 300, QImage::Format_ARGB32_Premultiplied);
  pureRed.fill(QColor(220, 30, 30, 255));
  CHECK(doc.commitLayerImage(id1, pureRed));

  // 1. Middle layer active: below == Layer 1 (zero-copy!), active == Layer 2, above == Layer 3
  doc.selectLayer(id2);
  const MoveDragVisualLayers mid = doc.buildMoveDragVisualLayers();
  CHECK(!mid.activeLayerLocked && mid.activeLayerVisible && mid.hasOtherVisibleLayers);
  CHECK(mid.belowSurface == doc.findLayerById(id1)->surface);
  CHECK(mid.belowOffset == QPoint(0, 0));
  CHECK(mid.activeSurface == doc.findLayerById(id2)->surface);
  CHECK(mid.activeOffset == QPoint(50, 50));
  CHECK(!mid.aboveImage.isNull() && mid.aboveRectImg.contains(QPoint(80, 80)));
  CHECK(mid.aboveImage.pixelColor(QPoint(80, 80) - mid.aboveRectImg.topLeft()) ==
        QColor(30, 60, 220, 255));
  // Transparent outside Layer 3's blue region
  CHECK(mid.aboveImage.pixelColor(QPoint(10, 80) - mid.aboveRectImg.topLeft()).alpha() == 0);

  // 2. Top layer active: below == composite(Layer 1 + Layer 2), above == null
  doc.selectLayer(id3);
  const MoveDragVisualLayers top = doc.buildMoveDragVisualLayers();
  CHECK(top.hasOtherVisibleLayers && top.belowSurface != nullptr && top.aboveImage.isNull());
  CHECK(top.belowSurface->readRegion(QRect(10, 10, 1, 1)).pixelColor(0, 0) ==
        QColor(220, 30, 30, 255));
  CHECK(top.belowSurface->readRegion(QRect(80, 80, 1, 1)).pixelColor(0, 0) ==
        QColor(30, 200, 40, 255));

  // 3. Bottom layer active: below == null, above == composite(Layer 2 + Layer 3)
  doc.selectLayer(id1);
  const MoveDragVisualLayers bot = doc.buildMoveDragVisualLayers();
  CHECK(bot.hasOtherVisibleLayers && bot.belowSurface == nullptr && !bot.aboveImage.isNull());
  CHECK(bot.aboveRectImg.contains(QPoint(55, 55)) && bot.aboveRectImg.contains(QPoint(80, 80)));
  CHECK(bot.aboveImage.pixelColor(QPoint(55, 55) - bot.aboveRectImg.topLeft()) ==
        QColor(30, 200, 40, 255));
  CHECK(bot.aboveImage.pixelColor(QPoint(80, 80) - bot.aboveRectImg.topLeft()) ==
        QColor(30, 60, 220, 255));

  // 4. Locked active layer reports activeLayerLocked == true
  CHECK(doc.setLayerLocked(id2, true));
  doc.selectLayer(id2);
  const MoveDragVisualLayers locked = doc.buildMoveDragVisualLayers();
  CHECK(locked.activeLayerLocked);
}

}  // namespace

int main(int argc, char* argv[]) {
  QGuiApplication app(argc, argv);
  testPaintingLayoutMetrics();
  testViewportCameraMath();
  testPhotoshopDocumentModel();
  testTiledDocumentUndoBranching();
  testNamedHistoryLabels();
  testTiledColorRangeLayerViaCopyAndCut();
  testManualColorCalibrationDocumentFlow();
  testPhotoshopLayerAndGroupLogic();
  testYunhuaProjectRoundTripAndExport();
  testMoveDragVisualLayersSeparation();
  if (xuandu_test::gFailures > 0) {
    std::cerr << xuandu_test::gFailures << " document check(s) failed.\n";
    return EXIT_FAILURE;
  }
  std::cout << "All document model checks passed.\n";
  return EXIT_SUCCESS;
}
