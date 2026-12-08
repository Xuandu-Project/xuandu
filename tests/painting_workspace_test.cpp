#include <QAbstractButton>
#include <QApplication>
#include <QDragEnterEvent>
#include <QDropEvent>
#include <QEventLoop>
#include <QFile>
#include <QFrame>
#include <QImage>
#include <QLabel>
#include <QLayout>
#include <QMenuBar>
#include <QMimeData>
#include <QMouseEvent>
#include <QPainter>
#include <QPixmap>
#include <QPushButton>
#include <QScrollBar>
#include <QString>
#include <QTemporaryDir>
#include <QThreadPool>
#include <QTimer>

#include <chrono>
#include <cmath>
#include <cstdlib>
#include <iostream>
#include <thread>

#include <tiffio.h>

#include "app/AppRoutes.h"
#include "app/AppTheme.h"
#include "app/MainWindow.h"
#include "components/TaskProgressRunner.h"
#include "core/imaging/CloneStampEngine.h"
#include "core/imaging/ColorManagement.h"
#include "core/imaging/ColorRangeEngine.h"
#include "core/imaging/GpuProbe.h"
#include "core/imaging/ImageLoader.h"
#include "core/imaging/ImageSurface.h"
#include "core/imaging/SelectionMask.h"
#include "core/imaging/SpotHealingEngine.h"
#include "core/imaging/TiledImagePyramid.h"
#include "core/imaging/ViewportResampler.h"
#include "pages/painting-restoration/PaintingDocumentModel.h"
#include "pages/painting-restoration/PaintingLayoutMetrics.h"
#include "pages/painting-restoration/PaintingWorkspace.h"
#include "pages/painting-restoration/ViewportCamera.h"
#include "pages/painting-restoration/components/ColorRangeDialog.h"
#include "pages/painting-restoration/components/ColorWheel.h"
#include "pages/painting-restoration/components/PaintingCanvas.h"

namespace {

int gFailures = 0;

void check(bool condition, const char* expr, int line) {
  if (!condition) {
    std::cerr << "[FAIL] line " << line << ": " << expr << std::endl;
    ++gFailures;
  }
}

#define CHECK(expr) check((expr), #expr, __LINE__)

QImage makeSyntheticScrollImage(int width, int height, bool withTransparency) {
  QImage img(width, height, QImage::Format_ARGB32_Premultiplied);
  img.fill(withTransparency ? QColor(0, 0, 0, 0) : QColor(0xd8, 0xc9, 0xa8));

  QPainter p(&img);
  p.setRenderHint(QPainter::Antialiasing, true);

  if (withTransparency) {
    p.fillRect(width / 8, height / 8, width * 3 / 4, height * 3 / 4, QColor(0xde, 0xd0, 0xb2));
  }

  // Subtle ink lines
  p.setPen(QPen(QColor(0x28, 0x26, 0x24), std::max(2, width / 180)));
  for (int i = 0; i < 6; ++i) {
    const int x = width * (i + 2) / 9;
    p.drawLine(x, height / 5, x - width / 40, height * 4 / 5);
  }
  // Cinnabar red seal
  p.fillRect(width * 3 / 4, height * 2 / 3, width / 12, width / 12, QColor(0xb8, 0x2a, 0x20));
  return img;
}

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

void testImageLoaderAndSurface() {
  using namespace xuandu;

  CHECK(isSupportedImagePath(QStringLiteral("scroll.TIF")));
  CHECK(isSupportedImagePath(QStringLiteral("scroll.png")));
  CHECK(isSupportedImagePath(QStringLiteral("scroll.webp")));
  CHECK(!isSupportedImagePath(QStringLiteral("notes.txt")));

  const QStringList filtered = filterSupportedImagePaths(
      {QStringLiteral("a.png"), QStringLiteral("b.txt"), QStringLiteral("c.tiff")});
  CHECK(filtered.size() == 2);

  CHECK(formatByteSize(512) == QStringLiteral("512 B"));
  CHECK(formatByteSize(1536) == QStringLiteral("1.5 KB"));
  CHECK(formatByteSize(5LL * 1024 * 1024) == QStringLiteral("5.0 MB"));

  const auto normalDims = computeDisplayDimensions(4000, 3000);
  CHECK(!normalDims.isProxy);
  CHECK(normalDims.width == 4000 && normalDims.height == 3000);

  const auto giantDims = computeDisplayDimensions(12000, 10000);
  CHECK(giantDims.isProxy);
  CHECK(static_cast<std::int64_t>(giantDims.width) * giantDims.height <=
        kMaxNativeDisplayPixels + 50000);

  QTemporaryDir tempDir;
  CHECK(tempDir.isValid());
  const QString pngPath = tempDir.filePath(QStringLiteral("landscape_scroll.png"));
  const QImage src = makeSyntheticScrollImage(1600, 1000, false);
  CHECK(src.save(pngPath, "PNG"));

  int progressCalls = 0;
  const ImageLoadResult loaded = loadImageFromFile(pngPath, [&](const ImageLoadProgress&) {
    ++progressCalls;
  });
  CHECK(loaded.ok());
  if (!loaded.ok()) {
    return;
  }
  CHECK(progressCalls >= 3);
  CHECK(loaded.displayName == QStringLiteral("landscape_scroll.png"));
  CHECK(loaded.surface->originalWidth() == 1600);
  CHECK(loaded.surface->originalHeight() == 1000);
  CHECK(!loaded.surface->isProxy());
  CHECK(loaded.surface->mipLevelCount() >= 3);
  CHECK(!loaded.surface->thumbnail().isNull());
  CHECK(std::max(loaded.surface->thumbnail().width(), loaded.surface->thumbnail().height()) <=
        kLayerThumbnailMaxEdge);

  const QImage& downMip = loaded.surface->selectMipLevel(350.0, 220.0);
  CHECK(downMip.width() < loaded.surface->displayWidth());
  CHECK(downMip.width() >= 350);

  const ImageLoadResult missing = loadImageFromFile(tempDir.filePath(QStringLiteral("nope.png")));
  CHECK(!missing.ok());
  CHECK(!missing.errorMessage.isEmpty());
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

    // Verify PaintingCanvas keeps original 12472x28091 readout while fitting 533x1200 proxy edge-to-edge
    PaintingCanvas proxyCanvas;
    proxyCanvas.resize(900, 600);
    proxyCanvas.setSurface(proxySurf, false);
    const QSize disp = proxyDoc.layerCanvasDisplaySize(proxyLayer->id);
    proxyCanvas.setLayerGeometry(disp.width(), disp.height(), QPoint(0, 0));
    CHECK(proxyCanvas.canvasWidth() == 12472 && proxyCanvas.canvasHeight() == 28091);
  }
}

void testCloneStampEngine() {
  using namespace xuandu;

  // 1. Progressive brush size & hardness stepping (Photoshop style)
  CHECK(stepCloneBrushSize(8, true) == 9);
  CHECK(stepCloneBrushSize(10, true) == 15);
  CHECK(stepCloneBrushSize(50, true) == 60);
  CHECK(stepCloneBrushSize(100, true) == 125);
  CHECK(stepCloneBrushSize(50, false) == 45);
  CHECK(stepCloneBrushHardness(50, true) == 75);
  CHECK(stepCloneBrushHardness(70, false) == 50);

  // Build test image: left half bright red (255,0,0), right half solid blue (0,0,255)
  QImage base(200, 200, QImage::Format_ARGB32_Premultiplied);
  base.fill(QColor(0, 0, 255));
  {
    QPainter p(&base);
    p.fillRect(0, 0, 80, 100, QColor(255, 0, 0));    // top-left red
    p.fillRect(0, 100, 80, 100, QColor(0, 255, 0));  // bottom-left green
  }

  // 2. Full opacity + full flow hard brush clones exact red from (30,30) to (130,30)
  CloneStampEngine engine;
  CloneStampUiOptions opts;
  opts.sizePx = 24;
  opts.hardness = 100;
  opts.opacity = 100;
  opts.flow = 100;
  opts.aligned = true;
  engine.setOptions(opts);
  engine.setSamplePoint(QPointF(30.0, 30.0));

  const QRect dirty = engine.beginStroke(base, base, QPointF(130.0, 30.0));
  CHECK(!dirty.isEmpty());
  const QImage stamped = engine.endStroke();
  CHECK(!stamped.isNull());
  const QColor centerPx = stamped.pixelColor(130, 30);
  CHECK(centerPx.red() >= 250 && centerPx.blue() <= 5);

  // 3. Aligned mode: next stroke at (130, 130) pulls from (30, 130) which is GREEN!
  engine.beginStroke(base, base, QPointF(130.0, 130.0));
  const QImage alignedOut = engine.endStroke();
  const QColor alignedPx = alignedOut.pixelColor(130, 130);
  CHECK(alignedPx.green() >= 250 && alignedPx.red() <= 5);

  // 4. Unaligned mode: next stroke at (130, 130) resets back to samplePoint (30, 30) which is RED!
  opts.aligned = false;
  engine.setOptions(opts);
  engine.beginStroke(base, base, QPointF(130.0, 130.0));
  const QImage unalignedOut = engine.endStroke();
  const QColor unalignedPx = unalignedOut.pixelColor(130, 130);
  CHECK(unalignedPx.red() >= 250 && unalignedPx.green() <= 5);

  // 5. True Photoshop Opacity ceiling: opacity=50%, flow=100%, scrubbing repeatedly stays ~50%
  opts.opacity = 50;
  opts.flow = 100;
  engine.setOptions(opts);
  engine.setSamplePoint(QPointF(30.0, 30.0));
  engine.beginStroke(base, base, QPointF(130.0, 30.0));
  for (int i = 0; i < 6; ++i) {
    engine.continueStroke(QPointF(136.0, 30.0));
    engine.continueStroke(QPointF(130.0, 30.0));
  }
  const QImage halfOpacity = engine.endStroke();
  const QColor halfPx = halfOpacity.pixelColor(130, 30);
  CHECK(halfPx.red() >= 115 && halfPx.red() <= 140);
  CHECK(halfPx.blue() >= 115 && halfPx.blue() <= 140);

  // 6. True Photoshop Flow build-up: opacity=100%, flow=20%, single dab ~20%, repeated passes build up
  opts.opacity = 100;
  opts.flow = 20;
  engine.setOptions(opts);
  engine.beginStroke(base, base, QPointF(130.0, 30.0));
  const int singlePassRed = engine.sampleWorkingPixel(130, 30).red();
  for (int i = 0; i < 8; ++i) {
    engine.continueStroke(QPointF(134.0, 30.0));
    engine.continueStroke(QPointF(130.0, 30.0));
  }
  const QImage flowBuilt = engine.endStroke();
  const int multiPassRed = flowBuilt.pixelColor(130, 30).red();
  CHECK(singlePassRed >= 35 && singlePassRed <= 70);
  CHECK(multiPassRed > singlePassRed + 80);

  // 7. Soft brush (hardness=0%) has smooth falloff from center to edge
  opts.sizePx = 40;
  opts.hardness = 0;
  opts.opacity = 100;
  opts.flow = 100;
  engine.setOptions(opts);
  engine.beginStroke(base, base, QPointF(130.0, 30.0));
  const QImage softOut = engine.endStroke();
  CHECK(softOut.pixelColor(130, 30).red() > softOut.pixelColor(142, 30).red());
  CHECK(softOut.pixelColor(142, 30).red() > softOut.pixelColor(149, 30).red());

  // 8. Lazy 256x256 tile buffer allocation on a large 4096x3000 image + compact CloneStrokePatch
  QImage largeImg(4096, 3000, QImage::Format_ARGB32_Premultiplied);
  largeImg.fill(QColor(0xd8, 0xc9, 0xa8));
  {
    QPainter p(&largeImg);
    p.fillRect(100, 100, 120, 120, QColor(0xc0, 0x20, 0x20));
  }
  opts.sizePx = 36;
  opts.hardness = 100;
  opts.opacity = 100;
  opts.flow = 100;
  engine.setOptions(opts);
  engine.setSamplePoint(QPointF(160.0, 160.0));
  engine.beginStroke(largeImg, largeImg, QPointF(2100.0, 1500.0));
  CHECK(engine.allocatedTileCount() >= 1 && engine.allocatedTileCount() <= 4);
  const CloneStrokePatch patch = engine.endStrokePatch();
  CHECK(patch.isValid());
  CHECK(patch.dirtyRect.width() <= 80 && patch.dirtyRect.height() <= 80);
  const QColor patchCenter = patch.patchedRegion.pixelColor(
      2100 - patch.dirtyRect.x(), 1500 - patch.dirtyRect.y());
  CHECK(patchCenter.red() >= 180 && patchCenter.green() <= 45);
}

void testGpuProbeAndIncrementalMipmap() {
  using namespace xuandu;

  // 1. Software OpenGL renderer blacklist detection
  CHECK(isSoftwareOpenGlRenderer(QStringLiteral("GDI Generic"), QStringLiteral("Microsoft Corporation")));
  CHECK(isSoftwareOpenGlRenderer(QStringLiteral("llvmpipe (LLVM 15.0.7)"), QStringLiteral("Mesa")));
  CHECK(isSoftwareOpenGlRenderer(QStringLiteral("SwiftShader"), QStringLiteral("Google")));
  CHECK(isSoftwareOpenGlRenderer(QStringLiteral("Microsoft Basic Render Driver"), QStringLiteral("Microsoft")));
  CHECK(!isSoftwareOpenGlRenderer(QStringLiteral("NVIDIA GeForce RTX 4070"), QStringLiteral("NVIDIA Corporation")));
  CHECK(!isSoftwareOpenGlRenderer(QStringLiteral("Intel(R) UHD Graphics 770"), QStringLiteral("Intel")));

  // 2. XUANDU_FORCE_CPU_CANVAS environment variable override
  const GpuCapabilities hwCaps = probeHardwareGpu(true);
  std::cout << "[INFO] GPU Probe: hw=" << (hwCaps.hardwareAccelerated ? "yes" : "no")
            << " gl=" << hwCaps.majorVersion << "." << hwCaps.minorVersion
            << " maxTex=" << hwCaps.maxTextureSize
            << " renderer=\"" << hwCaps.renderer.toStdString() << "\"" << std::endl;
  const QByteArray prevEnv = qgetenv("XUANDU_FORCE_CPU_CANVAS");
  qputenv("XUANDU_FORCE_CPU_CANVAS", "1");
  CHECK(isForceCpuCanvasEnabled());
  const GpuCapabilities forced = probeHardwareGpu();
  CHECK(!forced.hardwareAccelerated && forced.forcedCpuFallback);
  if (prevEnv.isEmpty()) {
    qunsetenv("XUANDU_FORCE_CPU_CANVAS");
  } else {
    qputenv("XUANDU_FORCE_CPU_CANVAS", prevEnv);
  }

  // 3. Incremental ImageSurface::withPatchedRegion matches full mipmap rebuild bit-for-bit!
  const QImage base = makeSyntheticScrollImage(1600, 1000, false);
  auto surf = ImageSurface::fromDecodedImage(base, 1600, 1000, false, QStringLiteral("png"), 0);
  CHECK(surf != nullptr && surf->mipLevelCount() >= 3);

  const QRect patchRect(413, 277, 95, 83);
  QImage patchImg(patchRect.size(), QImage::Format_ARGB32_Premultiplied);
  patchImg.fill(QColor(0x22, 0x99, 0xee));

  auto patchedSurf = surf->withPatchedRegion(patchRect, patchImg);
  CHECK(patchedSurf != nullptr && patchedSurf->mipLevelCount() == surf->mipLevelCount());

  auto rebuiltSurf = ImageSurface::fromDecodedImage(
      patchedSurf->fullImage(), 1600, 1000, false, QStringLiteral("png"), 0);
  CHECK(rebuiltSurf != nullptr);

  int maxMipDiff = 0;
  for (std::size_t lvl = 0; lvl < patchedSurf->mipLevelCount(); ++lvl) {
    const QImage& a = patchedSurf->mipLevel(lvl);
    const QImage& b = rebuiltSurf->mipLevel(lvl);
    CHECK(a.size() == b.size());
    for (int y = 0; y < a.height(); ++y) {
      const auto* ra = reinterpret_cast<const QRgb*>(a.constScanLine(y));
      const auto* rb = reinterpret_cast<const QRgb*>(b.constScanLine(y));
      for (int x = 0; x < a.width(); ++x) {
        maxMipDiff = std::max(maxMipDiff, std::abs(qRed(ra[x]) - qRed(rb[x])));
        maxMipDiff = std::max(maxMipDiff, std::abs(qGreen(ra[x]) - qGreen(rb[x])));
        maxMipDiff = std::max(maxMipDiff, std::abs(qBlue(ra[x]) - qBlue(rb[x])));
        maxMipDiff = std::max(maxMipDiff, std::abs(qAlpha(ra[x]) - qAlpha(rb[x])));
      }
    }
  }
  CHECK(maxMipDiff == 0);
}

void testSelectionMaskAndLasso() {
  using namespace xuandu;

  // 1. Freehand polygon rasterization & closed contour extraction
  const std::vector<QPointF> rectA = {
      {50.0, 50.0}, {150.0, 50.0}, {150.0, 150.0}, {50.0, 150.0}};
  auto maskA = SelectionMask::fromPolygon(400, 300, rectA, true, 0);
  CHECK(maskA != nullptr && !maskA->isEmpty());
  CHECK(maskA->alphaAt(100, 100) == 255);
  CHECK(maskA->alphaAt(20, 20) == 0);
  CHECK(maskA->bounds().contains(QRect(51, 51, 98, 98)));
  CHECK(maskA->hasVisibleContour());
  CHECK(maskA->containsPoint(QPointF(100.0, 100.0)));
  CHECK(!maskA->containsPoint(QPointF(10.0, 10.0)));

  // 2. Add, Subtract (creating a hole -> 2 contours!), and Intersect boolean ops
  const std::vector<QPointF> rectB = {
      {120.0, 50.0}, {220.0, 50.0}, {220.0, 150.0}, {120.0, 150.0}};
  auto added = SelectionMask::combineWithPolygon(
      maskA, 400, 300, rectB, LassoSelectionMode::Add, true, 0);
  CHECK(added != nullptr);
  CHECK(added->alphaAt(80, 100) == 255);
  CHECK(added->alphaAt(190, 100) == 255);

  const std::vector<QPointF> hole = {
      {90.0, 80.0}, {180.0, 80.0}, {180.0, 120.0}, {90.0, 120.0}};
  auto subtracted = SelectionMask::combineWithPolygon(
      added, 400, 300, hole, LassoSelectionMode::Subtract, true, 0);
  CHECK(subtracted != nullptr);
  CHECK(subtracted->alphaAt(135, 100) == 0);
  CHECK(subtracted->alphaAt(65, 100) == 255);
  CHECK(subtracted->hasVisibleContour());

  const std::vector<QPointF> clipBox = {
      {40.0, 40.0}, {100.0, 40.0}, {100.0, 160.0}, {40.0, 160.0}};
  auto intersected = SelectionMask::combineWithPolygon(
      subtracted, 400, 300, clipBox, LassoSelectionMode::Intersect, true, 0);
  CHECK(intersected != nullptr);
  CHECK(intersected->alphaAt(70, 100) == 255);
  CHECK(intersected->alphaAt(190, 100) == 0);

  // 3. Gaussian feather produces smooth falloff across the polygon boundary
  auto feathered = SelectionMask::fromPolygon(400, 300, rectA, true, 12);
  CHECK(feathered != nullptr);
  CHECK(feathered->alphaAt(100, 100) == 255);
  const std::uint8_t nearEdgeIn = feathered->alphaAt(144, 100);
  const std::uint8_t onEdge = feathered->alphaAt(150, 100);
  const std::uint8_t nearEdgeOut = feathered->alphaAt(158, 100);
  CHECK(nearEdgeIn > onEdge && onEdge > nearEdgeOut);
  CHECK(onEdge > 60 && onEdge < 200);
  CHECK(feathered->alphaAt(200, 100) == 0);

  // 4. Invert and Translate
  auto inv = maskA->inverted();
  CHECK(inv != nullptr);
  CHECK(inv->alphaAt(100, 100) == 0);
  CHECK(inv->alphaAt(10, 10) == 255);

  auto moved = maskA->translated(40, 25);
  CHECK(moved != nullptr);
  CHECK(moved->alphaAt(60, 60) == 0);
  CHECK(moved->alphaAt(140, 125) == 255);

  // Non-destructive off-canvas SelectionMask round-trip: translate completely past right edge and back!
  auto offCanvasSel = maskA->translated(350, 0);
  CHECK(offCanvasSel != nullptr && !offCanvasSel->isEmpty());
  CHECK(offCanvasSel->origin() == QPoint(350, 0));
  CHECK(offCanvasSel->alphaAt(450, 100) == 255);
  auto restoredSel = offCanvasSel->translated(-350, 0);
  CHECK(restoredSel != nullptr && !restoredSel->isEmpty());
  CHECK(restoredSel->origin() == QPoint(0, 0));
  CHECK(restoredSel->bounds() == maskA->bounds());
  CHECK(restoredSel->alphaAt(100, 100) == 255);
  CHECK(restoredSel->alphaAt(20, 20) == 0);

  // 5. Clone Stamp constrained by SelectionMask protects pixels outside the selection
  QImage base(200, 200, QImage::Format_ARGB32_Premultiplied);
  base.fill(QColor(0, 0, 255));
  {
    QPainter p(&base);
    p.fillRect(0, 0, 80, 80, QColor(255, 0, 0));
  }
  const std::vector<QPointF> leftHalf = {
      {110.0, 10.0}, {130.0, 10.0}, {130.0, 60.0}, {110.0, 60.0}};
  auto clipSel = SelectionMask::fromPolygon(200, 200, leftHalf, false, 0);
  CHECK(clipSel != nullptr);

  CloneStampEngine engine;
  CloneStampUiOptions opts;
  opts.sizePx = 32;
  opts.hardness = 100;
  opts.opacity = 100;
  opts.flow = 100;
  engine.setOptions(opts);
  engine.setSamplePoint(QPointF(30.0, 30.0));
  engine.beginStroke(base, base, QPointF(130.0, 30.0), clipSel->alphaImage());
  const QImage maskedOut = engine.endStroke();
  CHECK(!maskedOut.isNull());
  // Inside selection (122, 30) -> stamped RED
  CHECK(maskedOut.pixelColor(122, 30).red() >= 250 && maskedOut.pixelColor(122, 30).blue() <= 5);
  // Outside selection (138, 30) -> protected BLUE!
  CHECK(maskedOut.pixelColor(138, 30).blue() >= 250 && maskedOut.pixelColor(138, 30).red() <= 5);

  // 6. Photoshop Transform Selection -> Distort (projective quad homography + off-canvas non-destructive)
  {
    const QRect b = maskA->bounds();
    const std::array<QPointF, 4> identityQuad = {
        QPointF(b.left(), b.top()),
        QPointF(b.left() + b.width(), b.top()),
        QPointF(b.left() + b.width(), b.top() + b.height()),
        QPointF(b.left(), b.top() + b.height()),
    };
    auto idWarped = maskA->transformedByQuad(identityQuad);
    CHECK(idWarped != nullptr && idWarped->bounds() == b);
    CHECK(idWarped->alphaAt(100, 100) == 255);

    // Perspective trapezoid: narrow top [90..110], wide bottom [10..190], height [50..170]
    const std::array<QPointF, 4> trapezoid = {
        QPointF(90.0, 50.0),
        QPointF(110.0, 50.0),
        QPointF(190.0, 170.0),
        QPointF(10.0, 170.0),
    };
    auto distorted = maskA->transformedByQuad(trapezoid);
    CHECK(distorted != nullptr && !distorted->isEmpty());
    CHECK(distorted->alphaAt(100, 58) >= 200);   // inside narrow top
    CHECK(distorted->alphaAt(60, 58) == 0);      // old TL is now outside the narrow top
    CHECK(distorted->alphaAt(35, 160) >= 200);   // expanded bottom-left is now inside
    CHECK(distorted->alphaAt(165, 160) >= 200);  // expanded bottom-right is now inside

    // Non-destructive off-canvas distortion: stretch right edge to x=460 (> 400px canvas)
    const std::array<QPointF, 4> offCanvasQuad = {
        QPointF(50.0, 50.0),
        QPointF(460.0, 50.0),
        QPointF(460.0, 150.0),
        QPointF(50.0, 150.0),
    };
    auto offWarped = maskA->transformedByQuad(offCanvasQuad);
    CHECK(offWarped != nullptr && !offWarped->isEmpty());
    CHECK(offWarped->bounds().right() >= 455);
    CHECK(offWarped->alphaAt(430, 100) >= 200);
  }
}

void testSpotHealingEngine() {
  using namespace xuandu;

  // Build synthetic Xuan paper gradient (left 200 -> right 230) + subtle fiber grain + stark dark blemish at (150, 150)
  auto makePaperWithStain = []() {
    QImage img(300, 300, QImage::Format_ARGB32_Premultiplied);
    for (int y = 0; y < 300; ++y) {
      auto* row = reinterpret_cast<QRgb*>(img.scanLine(y));
      for (int x = 0; x < 300; ++x) {
        const int grad = (x * 30) / 300;
        const int grain = (((x * 37 + y * 17) & 7) - 3);
        const int r = std::clamp(200 + grad + grain, 0, 255);
        const int g = std::clamp(185 + grad + grain, 0, 255);
        const int b = std::clamp(155 + grad + grain, 0, 255);
        row[x] = qRgba(r, g, b, 255);
      }
    }
    QPainter p(&img);
    p.setPen(Qt::NoPen);
    p.setBrush(QColor(15, 15, 15));
    p.drawEllipse(QPoint(150, 150), 9, 9);
    return img;
  };

  const QImage stained = makePaperWithStain();
  CHECK(stained.pixelColor(150, 150).red() < 25);

  // Expected local clean paper tone at x=150: r~215, g~200, b~170
  auto runHealMode = [&](SpotHealingType type) {
    SpotHealingEngine engine;
    SpotHealingUiOptions opts;
    opts.sizePx = 32;
    opts.hardness = 85;
    opts.type = type;
    engine.setOptions(opts);
    engine.beginStroke(stained, stained, QPointF(150.0, 150.0));
    const CloneStrokePatch patch = engine.endStrokeAndHeal();
    CHECK(patch.isValid());
    const QColor center = patch.patchedRegion.pixelColor(
        150 - patch.dirtyRect.x(), 150 - patch.dirtyRect.y());
    CHECK(std::abs(center.red() - 215) <= 14);
    CHECK(std::abs(center.green() - 200) <= 14);
    CHECK(std::abs(center.blue() - 170) <= 14);
  };

  runHealMode(SpotHealingType::ContentAware);
  runHealMode(SpotHealingType::ProximityMatch);
  runHealMode(SpotHealingType::CreateTexture);

  // Non-destructive healing onto a blank transparent layer (sampleAllLayers = true)
  QImage blankTarget(300, 300, QImage::Format_ARGB32_Premultiplied);
  blankTarget.fill(Qt::transparent);
  {
    SpotHealingEngine engine;
    SpotHealingUiOptions opts;
    opts.sizePx = 32;
    opts.hardness = 90;
    opts.type = SpotHealingType::ContentAware;
    opts.sampleAllLayers = true;
    engine.setOptions(opts);
    engine.beginStroke(blankTarget, stained, QPointF(150.0, 150.0));
    const CloneStrokePatch patch = engine.endStrokeAndHeal();
    CHECK(patch.isValid());
    const QColor center = patch.patchedRegion.pixelColor(
        150 - patch.dirtyRect.x(), 150 - patch.dirtyRect.y());
    CHECK(center.alpha() >= 250);
    CHECK(std::abs(center.red() - 215) <= 14);
    // Corner outside brush circle remains transparent on the blank layer
    CHECK(patch.patchedRegion.pixelColor(0, 0).alpha() == 0);
  }

  // Selection-masked Spot Healing: heals a black mold spot right next to a protected red seal
  // without touching the seal even though the 56px brush overlaps both!
  QImage stainedWithSeal = stained.copy();
  {
    QPainter p(&stainedWithSeal);
    p.fillRect(166, 140, 20, 20, QColor(220, 30, 30));  // protected red seal at x=166..185
  }
  const std::vector<QPointF> stainOnlyClip = {
      {120.0, 120.0}, {163.0, 120.0}, {163.0, 180.0}, {120.0, 180.0}};
  auto clipMask = SelectionMask::fromPolygon(300, 300, stainOnlyClip, false, 0);
  CHECK(clipMask != nullptr);
  {
    SpotHealingEngine engine;
    SpotHealingUiOptions opts;
    opts.sizePx = 56;
    opts.hardness = 100;
    opts.type = SpotHealingType::ContentAware;
    engine.setOptions(opts);
    engine.beginStroke(stainedWithSeal, stainedWithSeal, QPointF(150.0, 150.0), clipMask->alphaImage());
    const CloneStrokePatch patch = engine.endStrokeAndHeal();
    CHECK(patch.isValid());
    // Inside selection (150, 150) -> black stain healed to warm paper tone
    const QColor insidePx = patch.patchedRegion.pixelColor(
        150 - patch.dirtyRect.x(), 150 - patch.dirtyRect.y());
    CHECK(std::abs(insidePx.red() - 215) <= 18);
    // Outside selection (172, 150) -> red seal completely protected even though inside brush radius!
    const QPoint sealPt(172, 150);
    if (patch.dirtyRect.contains(sealPt)) {
      const QColor outPx = patch.patchedRegion.pixelColor(
          sealPt.x() - patch.dirtyRect.x(), sealPt.y() - patch.dirtyRect.y());
      CHECK(outPx.red() >= 210 && outPx.green() <= 40);
    }
  }

  // Timing & quality benchmark: normal 40px spot vs large 240px crease stroke on 900x900 paper
  {
    QImage largePaper(900, 900, QImage::Format_ARGB32_Premultiplied);
    for (int y = 0; y < 900; ++y) {
      auto* row = reinterpret_cast<QRgb*>(largePaper.scanLine(y));
      for (int x = 0; x < 900; ++x) {
        const int grad = (x * 24) / 900;
        const int grain = (((x * 37 + y * 17) & 7) - 3);
        row[x] = qRgba(
            std::clamp(205 + grad + grain, 0, 255),
            std::clamp(190 + grad + grain, 0, 255),
            std::clamp(160 + grad + grain, 0, 255),
            255);
      }
    }
    {
      QPainter p(&largePaper);
      p.setPen(Qt::NoPen);
      p.setBrush(QColor(20, 20, 20));
      p.drawEllipse(QPoint(200, 200), 12, 12);
      p.fillRect(360, 390, 180, 120, QColor(30, 25, 22));
    }

    SpotHealingEngine engine;
    SpotHealingUiOptions opts;
    opts.sizePx = 40;
    opts.hardness = 80;
    opts.type = SpotHealingType::ContentAware;
    engine.setOptions(opts);

    const auto t0 = std::chrono::steady_clock::now();
    engine.beginStroke(largePaper, largePaper, QPointF(200.0, 200.0));
    const CloneStrokePatch smallPatch = engine.endStrokeAndHeal();
    const auto t1 = std::chrono::steady_clock::now();
    CHECK(smallPatch.isValid());

    opts.sizePx = 140;
    engine.setOptions(opts);
    const auto t2 = std::chrono::steady_clock::now();
    engine.beginStroke(largePaper, largePaper, QPointF(380.0, 450.0));
    engine.continueStroke(QPointF(520.0, 450.0));
    const CloneStrokePatch largePatch = engine.endStrokeAndHeal();
    const auto t3 = std::chrono::steady_clock::now();
    CHECK(largePatch.isValid());
    const QColor healedLargeCenter = largePatch.patchedRegion.pixelColor(
        450 - largePatch.dirtyRect.x(), 450 - largePatch.dirtyRect.y());
    CHECK(healedLargeCenter.red() >= 190 && healedLargeCenter.green() >= 175);

    const double smallMs = std::chrono::duration<double, std::milli>(t1 - t0).count();
    const double largeMs = std::chrono::duration<double, std::milli>(t3 - t2).count();
    std::cout << "[BENCH] SpotHealing ContentAware: 40px=" << smallMs << " ms, "
              << largePatch.dirtyRect.width() << "x" << largePatch.dirtyRect.height() << "px="
              << largeMs << " ms" << std::endl;
  }

  // High-frequency antique silk weave preservation check (regression test against blurry ContentAware smear!)
  {
    QImage silk(360, 260, QImage::Format_ARGB32_Premultiplied);
    for (int y = 0; y < 260; ++y) {
      auto* row = reinterpret_cast<QRgb*>(silk.scanLine(y));
      for (int x = 0; x < 360; ++x) {
        // Strong 3px x 3px warp/weft silk weave pattern (~±30 luma contrast!)
        const int warp = ((x % 3) == 0) ? 24 : -12;
        const int weft = ((y % 3) == 0) ? 22 : -11;
        const int cross = (((x + y) & 1) == 0) ? 8 : -8;
        const int delta = warp + weft + cross;
        row[x] = qRgba(
            std::clamp(168 + delta, 0, 255),
            std::clamp(138 + delta, 0, 255),
            std::clamp(88 + delta, 0, 255),
            255);
      }
    }
    // Paint a bright white diagonal pearl-necklace blemish across the silk
    {
      QPainter p(&silk);
      p.setPen(QPen(QColor(242, 238, 228), 14, Qt::SolidLine, Qt::RoundCap));
      p.drawLine(QPoint(95, 145), QPoint(265, 115));
    }

    SpotHealingEngine engine;
    SpotHealingUiOptions opts;
    opts.sizePx = 40;
    opts.hardness = 75;
    opts.type = SpotHealingType::ContentAware;
    engine.setOptions(opts);
    engine.beginStroke(silk, silk, QPointF(110.0, 142.0));
    engine.continueStroke(QPointF(180.0, 130.0));
    engine.continueStroke(QPointF(250.0, 118.0));
    const CloneStrokePatch patch = engine.endStrokeAndHeal();
    CHECK(patch.isValid());

    // Measure high-frequency gradient energy inside healed stroke vs reference clean silk
    auto measureGradEnergy = [](const QImage& img, const QRect& box) -> double {
      double sum = 0.0;
      int cnt = 0;
      for (int y = box.top() + 1; y <= box.bottom(); ++y) {
        for (int x = box.left() + 1; x <= box.right(); ++x) {
          const int c = qGray(img.pixel(x, y));
          const int l = qGray(img.pixel(x - 1, y));
          const int u = qGray(img.pixel(x, y - 1));
          sum += std::abs(c - l) + std::abs(c - u);
          ++cnt;
        }
      }
      return (cnt > 0) ? (sum / cnt) : 0.0;
    };

    const double refEnergy = measureGradEnergy(silk, QRect(120, 30, 120, 40));
    // Measure strictly along the healed interior strip
    const QRect interiorLocal(
        140 - patch.dirtyRect.x(), 120 - patch.dirtyRect.y(), 80, 20);
    const QRect clampedLocal = interiorLocal.intersected(patch.patchedRegion.rect());
    CHECK(!clampedLocal.isEmpty());
    const double healedEnergy = measureGradEnergy(patch.patchedRegion, clampedLocal);
    const QColor midHealed = patch.patchedRegion.pixelColor(
        180 - patch.dirtyRect.x(), 130 - patch.dirtyRect.y());
    std::cout << "[QUALITY] Silk ContentAware texture preservation: healed=" << healedEnergy
              << " / ref=" << refEnergy << " (" << (healedEnergy / std::max(1e-6, refEnergy) * 100.0)
              << "%)" << std::endl;
    // White pearl stripe removed (warm silk tone restored) AND >= 75% high-frequency weave texture preserved!
    CHECK(midHealed.red() < 225);
    CHECK(healedEnergy >= refEnergy * 0.75);
  }
}

void testColorRangeEngine() {
  using namespace xuandu;

  // 1. CIE L*a*b* conversion accuracy
  const LabColor blackLab = srgbToLab(0, 0, 0);
  const LabColor whiteLab = srgbToLab(255, 255, 255);
  const LabColor redLab = srgbToLab(255, 0, 0);
  CHECK(blackLab.l < 0.5f);
  CHECK(whiteLab.l > 99.5f);
  CHECK(redLab.a > 60.0f);

  // Build synthetic scroll with bright cream paper, TWO red seals (top-left & bottom-right), and dark ink
  QImage img(300, 300, QImage::Format_ARGB32_Premultiplied);
  img.fill(QColor(225, 212, 185));
  {
    QPainter p(&img);
    p.fillRect(40, 40, 40, 40, QColor(188, 38, 30));    // Seal 1 at (60, 60)
    p.fillRect(220, 220, 40, 40, QColor(188, 38, 30));  // Seal 2 at (240, 240)
    p.fillRect(130, 130, 40, 40, QColor(28, 26, 24));   // Dark ink at (150, 150)
  }

  // 2. SampledColors selects both matching red seals and excludes paper & ink
  ColorRangeParams params;
  params.mode = ColorRangeMode::SampledColors;
  params.fuzziness = 40;
  params.samples.push_back(makeColorRangeSample(img, QPointF(60.0, 60.0)));

  const QImage maskBoth = computeColorRangeMaskFullRes(img, params);
  CHECK(maskBoth.size() == img.size());
  CHECK(maskBoth.constScanLine(60)[60] == 255);
  CHECK(maskBoth.constScanLine(240)[240] == 255);
  CHECK(maskBoth.constScanLine(15)[15] == 0);
  CHECK(maskBoth.constScanLine(150)[150] == 0);

  // 3. Localized Color Clusters isolates ONLY the nearby top-left seal
  params.localizedClusters = true;
  params.clusterRangePct = 35;
  const QImage maskLocal = computeColorRangeMaskFullRes(img, params);
  CHECK(maskLocal.constScanLine(60)[60] == 255);
  CHECK(maskLocal.constScanLine(240)[240] == 0);

  // 4. Add (+) ink sample selects both seal and ink; Subtract (-) removes ink again
  params.localizedClusters = false;
  params.samples.push_back(makeColorRangeSample(img, QPointF(150.0, 150.0)));
  const QImage maskAdd = computeColorRangeMaskFullRes(img, params);
  CHECK(maskAdd.constScanLine(60)[60] == 255);
  CHECK(maskAdd.constScanLine(150)[150] == 255);
  CHECK(maskAdd.constScanLine(15)[15] == 0);

  params.excludedSamples.push_back(makeColorRangeSample(img, QPointF(150.0, 150.0)));
  const QImage maskSub = computeColorRangeMaskFullRes(img, params);
  CHECK(maskSub.constScanLine(60)[60] == 255);
  CHECK(maskSub.constScanLine(150)[150] == 0);

  // 5. Invert flips mask cleanly
  params.invert = true;
  const QImage maskInv = computeColorRangeMaskFullRes(img, params);
  CHECK(maskInv.constScanLine(60)[60] == 0);
  CHECK(maskInv.constScanLine(15)[15] == 255);
  params.invert = false;

  // 6. Color preset (Reds) & Tonal presets (Shadows, Highlights)
  params.mode = ColorRangeMode::Reds;
  const QImage maskReds = computeColorRangeMaskFullRes(img, params);
  CHECK(maskReds.constScanLine(60)[60] >= 140);
  CHECK(maskReds.constScanLine(150)[150] <= 10);
  CHECK(maskReds.constScanLine(15)[15] <= 40);

  params.mode = ColorRangeMode::Shadows;
  params.shadowRangeMax = 65;
  params.fuzziness = 20;
  const QImage maskShadows = computeColorRangeMaskFullRes(img, params);
  CHECK(maskShadows.constScanLine(150)[150] == 255);
  CHECK(maskShadows.constScanLine(15)[15] == 0);

  params.mode = ColorRangeMode::Highlights;
  params.highlightRangeMin = 190;
  params.fuzziness = 20;
  const QImage maskHighlights = computeColorRangeMaskFullRes(img, params);
  CHECK(maskHighlights.constScanLine(15)[15] == 255);
  CHECK(maskHighlights.constScanLine(150)[150] == 0);

  // 7. Prepared preview cache + BlackMatte / WhiteMatte / QuickMask rendering
  const ColorRangePreparedImage prep = ColorRangePreparedImage::build(img, 300);
  CHECK(prep.isValid());
  params.mode = ColorRangeMode::SampledColors;
  params.fuzziness = 40;
  params.samples = {makeColorRangeSample(img, QPointF(60.0, 60.0))};
  params.excludedSamples.clear();
  const QImage prepMask = prep.computeMask(params);

  const QImage blackMatte = prep.renderPreview(prepMask, ColorRangePreviewMode::BlackMatte);
  CHECK(blackMatte.pixelColor(15, 15) == QColor(0, 0, 0));
  CHECK(blackMatte.pixelColor(60, 60).red() >= 180);

  const QImage whiteMatte = prep.renderPreview(prepMask, ColorRangePreviewMode::WhiteMatte);
  CHECK(whiteMatte.pixelColor(15, 15) == QColor(255, 255, 255));

  const QImage quickMask = prep.renderPreview(prepMask, ColorRangePreviewMode::QuickMask);
  // Unselected cream paper receives rubylith red tint (red channel rises, green/blue halve)
  CHECK(quickMask.pixelColor(15, 15).red() > quickMask.pixelColor(15, 15).green() + 100);

  // 8. Stress benchmark: 1-pixel checkerboard noise mask (2,000,000 scattered speckles on 2000x2000!)
  // Must finalize SelectionMask in a few milliseconds and render smoothly without CPU polyline stall!
  QImage noisyMaskImg(2000, 2000, QImage::Format_Grayscale8);
  for (int y = 0; y < 2000; ++y) {
    std::uint8_t* row = noisyMaskImg.scanLine(y);
    for (int x = 0; x < 2000; ++x) {
      row[x] = (((x + y) & 1) == 0) ? 255 : 0;
    }
  }
  const auto t0 = std::chrono::steady_clock::now();
  auto noisySel = SelectionMask::fromGrayscaleMask(noisyMaskImg);
  const auto t1 = std::chrono::steady_clock::now();
  CHECK(noisySel != nullptr && noisySel->hasVisibleContour());
  const double finalizeMs = std::chrono::duration<double, std::milli>(t1 - t0).count();
  std::cout << "[BENCH] SelectionMask 2M-speckle finalize=" << finalizeMs << " ms" << std::endl;
}

void testViewportResamplerAndConsistency() {
  using namespace xuandu;

  // 1. Exact 2x2 box halving & partial vs full Lanczos-2 bit-for-bit identity
  const QImage hiRes = makeSyntheticScrollImage(2400, 1600, false);
  const QImage halved = halveImageBox2x2(hiRes);
  CHECK(halved.width() == 1200 && halved.height() == 800);

  const QRectF srcRect(0.0, 0.0, 1200.0, 800.0);
  const QImage fullResampled = resampleLanczos2(halved, srcRect, 640, 427);
  CHECK(fullResampled.width() == 640 && fullResampled.height() == 427);

  QImage partialTarget(640, 427, QImage::Format_ARGB32_Premultiplied);
  partialTarget.fill(Qt::transparent);
  const QRect tileClip(120, 80, 160, 110);
  resampleLanczos2Region(halved, srcRect, partialTarget, tileClip);

  int maxPartialDiff = 0;
  for (int y = tileClip.top(); y <= tileClip.bottom(); ++y) {
    const auto* fullRow = reinterpret_cast<const QRgb*>(fullResampled.constScanLine(y));
    const auto* partRow = reinterpret_cast<const QRgb*>(partialTarget.constScanLine(y));
    for (int x = tileClip.left(); x <= tileClip.right(); ++x) {
      maxPartialDiff = std::max(maxPartialDiff, std::abs(qRed(fullRow[x]) - qRed(partRow[x])));
      maxPartialDiff = std::max(maxPartialDiff, std::abs(qGreen(fullRow[x]) - qGreen(partRow[x])));
      maxPartialDiff = std::max(maxPartialDiff, std::abs(qBlue(fullRow[x]) - qBlue(partRow[x])));
      maxPartialDiff = std::max(maxPartialDiff, std::abs(qAlpha(fullRow[x]) - qAlpha(partRow[x])));
    }
  }
  CHECK(maxPartialDiff == 0);

  // 2. End-to-end Press vs Release consistency test on a 3200x2000 image in BOTH CPU & GPU modes!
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

    PaintingCanvas canvas;
    if (forceCpu) {
      CHECK(!canvas.isUsingGpuBackend());
    }
    canvas.resize(960, 620);
    canvas.setSurface(surface);
    canvas.setCloneStampActive(true);
    CloneStampUiOptions opts;
    opts.sizePx = 80;
    opts.hardness = 70;
    opts.opacity = 100;
    opts.flow = 100;
    canvas.setCloneStampOptions(opts);
    canvas.setCloneSources(surface->fullImage(), {});

    const ArtboardRect art =
        computeArtboardRect(canvas.camera(), canvas.width(), canvas.height(), 3200.0, 2000.0, 1.0);
    const QPointF sealVp(art.x + art.width * 0.79, art.y + art.height * 0.71);
    const QPointF stampVp(art.x + art.width * 0.14, art.y + art.height * 0.25);

    {
      QMouseEvent altSample(
          QEvent::MouseButtonPress,
          sealVp,
          canvas.mapToGlobal(sealVp),
          Qt::LeftButton,
          Qt::LeftButton,
          Qt::AltModifier);
      QApplication::sendEvent(&canvas, &altSample);
    }

    CloneStrokePatch committedPatch;
    QObject::connect(
        &canvas, &PaintingCanvas::cloneStrokePatchCommitted, [&](const CloneStrokePatch& patch) {
          committedPatch = patch;
          auto nextSurface = surface->withPatchedRegion(patch.dirtyRect, patch.patchedRegion);
          canvas.setSurface(nextSurface, true);
        });

    {
      QMouseEvent press(
          QEvent::MouseButtonPress,
          stampVp,
          canvas.mapToGlobal(stampVp),
          Qt::LeftButton,
          Qt::LeftButton,
          Qt::NoModifier);
      QApplication::sendEvent(&canvas, &press);
    }
    QCoreApplication::processEvents();
    const QImage duringStrokeFrame = canvas.grab().toImage();

    {
      QMouseEvent release(
          QEvent::MouseButtonRelease,
          stampVp,
          canvas.mapToGlobal(stampVp),
          Qt::LeftButton,
          Qt::NoButton,
          Qt::NoModifier);
      QApplication::sendEvent(&canvas, &release);
    }
    CHECK(committedPatch.isValid());
    QCoreApplication::processEvents();
    const QImage afterReleaseFrame = canvas.grab().toImage();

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
    if (maxPressReleaseDiff != 0) {
      std::cerr << "  [DIAG] forceCpu=" << forceCpu
                << " isGpu=" << canvas.isUsingGpuBackend()
                << " maxPressReleaseDiff=" << maxPressReleaseDiff << std::endl;
    }
    CHECK(maxPressReleaseDiff == 0);

    if (prevEnv.isEmpty()) {
      qunsetenv("XUANDU_FORCE_CPU_CANVAS");
    } else {
      qputenv("XUANDU_FORCE_CPU_CANVAS", prevEnv);
    }
  };

  runPressReleaseConsistency(true);   // Forced CPU fallback mode
  runPressReleaseConsistency(false);  // Default mode (Hardware GPU when available)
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
  CHECK(toolButtons.size() == 7);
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
    tiles[0]->click();
    CHECK(canvas->surface() != nullptr);
    if (canvas->surface()) {
      CHECK(canvas->surface()->originalWidth() == 1400);
      CHECK(canvas->surface()->originalHeight() == 900);
    }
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
  CHECK(canvas->surface()->fullImage().pixelColor(1106, 639).alpha() == 255);  // seal pixel copied
  CHECK(canvas->surface()->fullImage().pixelColor(40, 40).alpha() == 0);       // outside transparent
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
  CHECK(canvas->surface()->fullImage().pixelColor(1106, 639).alpha() == 255);
  CHECK(canvas->surface()->fullImage().pixelColor(40, 40).alpha() == 0);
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
  CHECK(canvas->surface() == nullptr);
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
  CHECK(window.windowTitle() == QStringLiteral("玄牍 - 书画修复"));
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
    auto* mountedBack =
        mountedWorkspace->findChild<QPushButton*>(QStringLiteral("paintingBackButton"));
    CHECK(mountedBack != nullptr);
    if (mountedBack) {
      mountedBack->click();
    }
  }
  CHECK(window.windowTitle() == QStringLiteral("玄牍"));
  CHECK(window.menuBar()->isHidden());
}

bool writeTestTiffRgb8(
    const QString& path,
    int width,
    int height,
    bool tiled,
    const QByteArray& iccProfile) {
#ifdef _WIN32
  const std::wstring wpath = path.toStdWString();
  TIFF* tif = TIFFOpenW(wpath.c_str(), "w");
#else
  const QByteArray utf8 = path.toUtf8();
  TIFF* tif = TIFFOpen(utf8.constData(), "w");
#endif
  if (!tif) {
    return false;
  }

  TIFFSetField(tif, TIFFTAG_IMAGEWIDTH, static_cast<std::uint32_t>(width));
  TIFFSetField(tif, TIFFTAG_IMAGELENGTH, static_cast<std::uint32_t>(height));
  TIFFSetField(tif, TIFFTAG_SAMPLESPERPIXEL, 3);
  TIFFSetField(tif, TIFFTAG_BITSPERSAMPLE, 8);
  TIFFSetField(tif, TIFFTAG_ORIENTATION, ORIENTATION_TOPLEFT);
  TIFFSetField(tif, TIFFTAG_PLANARCONFIG, PLANARCONFIG_CONTIG);
  TIFFSetField(tif, TIFFTAG_PHOTOMETRIC, PHOTOMETRIC_RGB);
  TIFFSetField(tif, TIFFTAG_COMPRESSION, COMPRESSION_NONE);
  if (!iccProfile.isEmpty()) {
    TIFFSetField(
        tif,
        TIFFTAG_ICCPROFILE,
        static_cast<std::uint32_t>(iccProfile.size()),
        iccProfile.constData());
  }

  auto pixelAt = [](int x, int y, std::uint8_t& r, std::uint8_t& g, std::uint8_t& b) {
    if (x >= 480 && x < 560 && y >= 480 && y < 560) {
      // Adobe RGB interior olive-green patch straddling the 512x512 4-tile boundary
      // (tests full Adobe RGB -> sRGB chromaticity matrix without clipping at R=0)
      r = 160;
      g = 200;
      b = 80;
    } else if (((x / 128) + (y / 128)) % 2 == 0) {
      // Antique cinnabar red pigment
      r = 184;
      g = 42;
      b = 32;
    } else {
      // Warm silk ochre
      r = 196;
      g = 158;
      b = 96;
    }
  };

  bool ok = true;
  if (tiled) {
    constexpr std::uint32_t kTw = 256;
    constexpr std::uint32_t kTh = 256;
    TIFFSetField(tif, TIFFTAG_TILEWIDTH, kTw);
    TIFFSetField(tif, TIFFTAG_TILELENGTH, kTh);
    std::vector<std::uint8_t> tileBuf(static_cast<std::size_t>(kTw) * kTh * 3, 0);
    for (int ty = 0; ty < height; ty += static_cast<int>(kTh)) {
      for (int tx = 0; tx < width; tx += static_cast<int>(kTw)) {
        std::fill(tileBuf.begin(), tileBuf.end(), 0);
        for (int row = 0; row < static_cast<int>(kTh); ++row) {
          const int y = ty + row;
          if (y >= height) {
            break;
          }
          for (int col = 0; col < static_cast<int>(kTw); ++col) {
            const int x = tx + col;
            if (x >= width) {
              break;
            }
            const std::size_t idx =
                (static_cast<std::size_t>(row) * kTw + static_cast<std::size_t>(col)) * 3;
            pixelAt(x, y, tileBuf[idx], tileBuf[idx + 1], tileBuf[idx + 2]);
          }
        }
        if (TIFFWriteTile(
                tif, tileBuf.data(), static_cast<std::uint32_t>(tx), static_cast<std::uint32_t>(ty), 0, 0) <
            0) {
          ok = false;
        }
      }
    }
  } else {
    TIFFSetField(tif, TIFFTAG_ROWSPERSTRIP, 64);
    std::vector<std::uint8_t> rowBuf(static_cast<std::size_t>(width) * 3, 0);
    for (int y = 0; y < height; ++y) {
      for (int x = 0; x < width; ++x) {
        const std::size_t idx = static_cast<std::size_t>(x) * 3;
        pixelAt(x, y, rowBuf[idx], rowBuf[idx + 1], rowBuf[idx + 2]);
      }
      if (TIFFWriteScanline(tif, rowBuf.data(), static_cast<std::uint32_t>(y), 0) < 0) {
        ok = false;
      }
    }
  }

  TIFFClose(tif);
  return ok;
}

void testIccColorManagementAndTiledPyramid() {
  using namespace xuandu;
  // 1. Verify LittleCMS 2 Adobe RGB (1998) -> Working sRGB conversion accuracy
  const QByteArray adobeIcc = makeAdobeRgb1998IccProfile();
  CHECK(!adobeIcc.isEmpty());

  QImage adobeImg(8, 8, QImage::Format_ARGB32_Premultiplied);
  adobeImg.fill(Qt::transparent);
  adobeImg.setPixelColor(0, 0, QColor(160, 200, 80, 255));  // Interior Adobe RGB olive-green
  adobeImg.setPixelColor(1, 0, QColor(184, 42, 32, 255));   // Antique cinnabar red
  adobeImg.setPixelColor(2, 0, QColor(100, 100, 100, 255)); // Neutral gray (should stay neutral!)

  const QImage srgbImg = convertImageToWorkingSrgb(adobeImg, adobeIcc);
  CHECK(!srgbImg.isNull());
  const QColor convertedGreen = srgbImg.pixelColor(0, 0);
  const QColor convertedRed = srgbImg.pixelColor(1, 0);
  const QColor convertedGray = srgbImg.pixelColor(2, 0);
  // Adobe RGB green primary is much wider than sRGB -> R drops markedly (~160 -> ~140) in sRGB,
  // while saturated Adobe RGB cinnabar red expands in sRGB (~184 -> ~203)!
  CHECK(convertedGreen.red() < 148 && convertedGreen.green() >= 198);
  CHECK(convertedRed.red() > 195);
  CHECK(std::abs(convertedGray.red() - convertedGray.green()) <= 2);
  CHECK(std::abs(convertedGray.green() - convertedGray.blue()) <= 2);

  // Empty ICC should be a zero-shift identity pass
  const QImage identityImg = convertImageToWorkingSrgb(adobeImg, {});
  CHECK(identityImg.pixelColor(0, 0) == QColor(160, 200, 80, 255));

  // 2. Verify Display 3D LUT (33x33x33 Working sRGB -> Wide-Gamut Adobe RGB Monitor)
  const DisplayColorLut emptyLut = buildDisplayColorLutFromIcc({});
  CHECK(!emptyLut.isValid());

  const DisplayColorLut wideMonitorLut = buildDisplayColorLutFromIcc(adobeIcc);
  CHECK(wideMonitorLut.isValid());
  CHECK(wideMonitorLut.rgbData.size() ==
        static_cast<std::size_t>(
            DisplayColorLut::kGridSize * DisplayColorLut::kGridSize *
            DisplayColorLut::kGridSize * 3));

  QImage srgbTest(4, 1, QImage::Format_ARGB32_Premultiplied);
  srgbTest.setPixel(0, 0, qRgba(255, 0, 0, 255));      // Pure sRGB red
  srgbTest.setPixel(1, 0, qRgba(0, 255, 0, 255));      // Pure sRGB green
  srgbTest.setPixel(2, 0, qRgba(128, 0, 0, 128));      // 50% premultiplied sRGB red
  srgbTest.setPixel(3, 0, qRgba(0, 0, 0, 0));          // Fully transparent
  wideMonitorLut.applyToPremulImage(srgbTest);

  // On a wider-gamut Adobe RGB monitor, pure sRGB red must be toned down so it doesn't oversaturate
  const QRgb monRed = srgbTest.pixel(0, 0);
  CHECK(qRed(monRed) < 235);
  CHECK(qRed(monRed) > 190);
  CHECK(qAlpha(monRed) == 255);
  // Premultiplied alpha invariants must remain strictly valid (R,G,B <= A)
  const QRgb monSemiRed = srgbTest.pixel(2, 0);
  CHECK(qAlpha(monSemiRed) == 128);
  CHECK(qRed(monSemiRed) <= qAlpha(monSemiRed));
  CHECK(qGreen(monSemiRed) <= qAlpha(monSemiRed));
  CHECK(qBlue(monSemiRed) <= qAlpha(monSemiRed));
  CHECK(srgbTest.pixel(3, 0) == 0u);

  // 3. Verify Out-of-Core libtiff Tiled & Striped Pyramids with Chinese Unicode paths + ICC
  QTemporaryDir tempDir;
  CHECK(tempDir.isValid());
  const QString tiledPath = tempDir.filePath(QStringLiteral("千手千眼_分块测试.tif"));
  const QString stripedPath = tempDir.filePath(QStringLiteral("千手千眼_条带测试.tif"));
  CHECK(writeTestTiffRgb8(tiledPath, 1200, 900, true, adobeIcc));
  CHECK(writeTestTiffRgb8(stripedPath, 1100, 800, false, adobeIcc));

  int probeW = 0;
  int probeH = 0;
  QByteArray probedIcc;
  CHECK(TiledImagePyramid::probeTiffDimensions(tiledPath, probeW, probeH, &probedIcc));
  CHECK(probeW == 1200 && probeH == 900);
  CHECK(probedIcc == adobeIcc);

  QString err;
  auto tiledPyramid = TiledImagePyramid::openTiff(tiledPath, {}, &err);
  CHECK(tiledPyramid != nullptr);
  CHECK(tiledPyramid->width() == 1200 && tiledPyramid->height() == 900);
  CHECK(!tiledPyramid->iccProfileDescription().isEmpty());
  CHECK(!tiledPyramid->overviewImage().isNull());

  // Verify 1:1 Level-0 tile decoding + ICC conversion across a 4-tile 512x512 boundary
  const QImage tile00 = tiledPyramid->getTileSync({0, 0, 0});
  const QImage tile11 = tiledPyramid->getTileSync({0, 1, 1});
  CHECK(tile00.width() == kPyramidTileSize && tile00.height() == kPyramidTileSize);
  CHECK(tile11.width() == kPyramidTileSize && tile11.height() == 900 - kPyramidTileSize);
  // Pixel (500, 500) is inside the Adobe RGB olive-green (160,200,80) patch -> matches convertImageToWorkingSrgb
  const QColor tile00Green = tile00.pixelColor(500, 500);
  CHECK(tile00Green.red() < 148 && tile00Green.green() >= 198);
  CHECK(std::abs(tile00Green.red() - convertedGreen.red()) <= 1);
  CHECK(std::abs(tile00Green.green() - convertedGreen.green()) <= 1);
  CHECK(std::abs(tile00Green.blue() - convertedGreen.blue()) <= 1);
  // Pixel (520, 520) -> local (8, 8) in tile (1, 1) must match tile00's green seamlessly!
  const QColor tile11Green = tile11.pixelColor(8, 8);
  CHECK(tile11Green == tile00Green);
  // Pixel (10, 10) is cinnabar red (184, 42, 32) in Adobe RGB -> converted sRGB red > 195
  CHECK(tile00.pixelColor(10, 10).red() > 195);

  // Verify striped TIFF decoding produces exact same ICC-converted pixels
  auto stripedPyramid = TiledImagePyramid::openTiff(stripedPath, {}, &err);
  CHECK(stripedPyramid != nullptr);
  CHECK(stripedPyramid->width() == 1100 && stripedPyramid->height() == 800);
  const QImage stripedRegion = stripedPyramid->readRegionSync(QRect(490, 490, 40, 40));
  CHECK(stripedRegion.size() == QSize(40, 40));
  CHECK(stripedRegion.pixelColor(25, 25) == tile00Green);

  // 4. Verify ImageSurface dual-mode Tiled COW Patch + O(1) Undo immutability
  auto tiledSurface = ImageSurface::fromTiledPyramid(tiledPyramid, QStringLiteral("tif"));
  CHECK(tiledSurface != nullptr && tiledSurface->isValid());
  CHECK(tiledSurface->isTiled());
  CHECK(!tiledSurface->isProxy());
  CHECK(tiledSurface->displayWidth() == 1200 && tiledSurface->displayHeight() == 900);
  CHECK(tiledSurface->originalWidth() == 1200 && tiledSurface->originalHeight() == 900);
  CHECK(tiledSurface->dirtyTileRevision() == 0);

  QImage cyanPatch(80, 80, QImage::Format_ARGB32_Premultiplied);
  cyanPatch.fill(QColor(0, 220, 240, 255));
  auto patchedSurface = tiledSurface->withPatchedRegion(QRect(480, 480, 80, 80), cyanPatch);
  CHECK(patchedSurface != nullptr && patchedSurface->isValid());
  CHECK(patchedSurface->isTiled());
  CHECK(patchedSurface->dirtyTileRevision() > 0);
  // Patched surface reads cyan across all 4 tiles around (512, 512)
  const QImage readPatched = patchedSurface->readRegion(QRect(490, 490, 60, 60));
  CHECK(readPatched.pixelColor(0, 0) == QColor(0, 220, 240, 255));
  CHECK(readPatched.pixelColor(59, 59) == QColor(0, 220, 240, 255));
  // Original base surface remains 100% immutable for instant Undo!
  const QImage readBase = tiledSurface->readRegion(QRect(490, 490, 60, 60));
  CHECK(readBase.pixelColor(0, 0) == tile00Green);
  CHECK(readBase.pixelColor(59, 59) == tile00Green);

  // 5. Verify PaintingDocumentModel & PaintingCanvas 158% zoom streaming with tiled surface
  PaintingDocumentModel doc;
  ImageLoadResult loadRes;
  loadRes.sourcePath = tiledPath;
  loadRes.displayName = QStringLiteral("千手千眼_分块测试");
  loadRes.surface = tiledSurface;
  CHECK(doc.appendImageLayers({loadRes}) == 1);
  CHECK(doc.activeContentBounds() == QRect(0, 0, 1200, 900));
  CHECK(doc.moveActiveContent(50, -30, false));
  CHECK(doc.activeContentBounds() == QRect(50, -30, 1200, 900));
  CHECK(doc.undo());
  CHECK(doc.activeContentBounds() == QRect(0, 0, 1200, 900));

  PaintingCanvas canvas;
  canvas.resize(800, 600);
  canvas.setSurface(tiledSurface, false);
  CHECK(canvas.canvasWidth() == 1200 && canvas.canvasHeight() == 900);
  canvas.zoomToActualPixels();
  canvas.zoomByFactor(1.58);  // 158% zoom matching PS side-by-side comparison!
  canvas.show();
  QApplication::processEvents();
  QThreadPool::globalInstance()->waitForDone(3000);
  QApplication::processEvents();

  // 6. Verify Out-of-Core Tiled Spot Healing Brush & Clone Stamp (engine + DocumentModel + Canvas)
  {
    // Put a stark magenta blemish right across the 512x512 4-tile boundary on the tiled surface
    QImage blemish(16, 16, QImage::Format_ARGB32_Premultiplied);
    blemish.fill(QColor(255, 0, 255, 255));
    auto blemishedSurface = tiledSurface->withPatchedRegion(QRect(504, 504, 16, 16), blemish);
    CHECK(blemishedSurface != nullptr && blemishedSurface->isTiled());
    CHECK(blemishedSurface->readRegion(QRect(510, 510, 1, 1)).pixelColor(0, 0) ==
          QColor(255, 0, 255, 255));

    // 6a. Tiled SpotHealingEngine::beginStrokeTiled with zero full-image allocation
    SpotHealingEngine tiledHeal;
    SpotHealingUiOptions healOpts;
    healOpts.sizePx = 30;
    healOpts.hardness = 80;
    healOpts.type = SpotHealingType::ContentAware;
    tiledHeal.setOptions(healOpts);
    auto readBlemished = [blemishedSurface](const QRect& r) {
      return blemishedSurface->readRegion(r);
    };
    tiledHeal.beginStrokeTiled(1200, 900, readBlemished, readBlemished, QPointF(512.0, 512.0));
    tiledHeal.continueStroke(QPointF(514.0, 512.0));
    const CloneStrokePatch healPatch = tiledHeal.endStrokeAndHeal();
    CHECK(healPatch.isValid());
    CHECK(healPatch.dirtyRect.contains(512, 512));
    auto healedSurface =
        blemishedSurface->withPatchedRegion(healPatch.dirtyRect, healPatch.patchedRegion);
    CHECK(healedSurface != nullptr && healedSurface->isTiled());
    const QColor healedCenter = healedSurface->readRegion(QRect(512, 512, 1, 1)).pixelColor(0, 0);
    // Magenta blemish (R=255, G=0, B=255) should be healed back toward surrounding olive-green!
    CHECK(healedCenter.green() > 140);
    CHECK(healedCenter.blue() < 160);

    // 6b. Tiled SpotHealingEngine with SelectionMask clipping (left half x < 512 stays untouched)
    auto rightHalfSel = SelectionMask::combineWithPolygon(
        nullptr,
        1200,
        900,
        {QPointF(512.0, 480.0), QPointF(560.0, 480.0), QPointF(560.0, 560.0), QPointF(512.0, 560.0)},
        LassoSelectionMode::Replace,
        false,
        0);
    CHECK(rightHalfSel != nullptr && !rightHalfSel->isEmpty());
    tiledHeal.beginStrokeTiled(
        1200, 900, readBlemished, readBlemished, QPointF(512.0, 512.0), rightHalfSel);
    const CloneStrokePatch maskedHealPatch = tiledHeal.endStrokeAndHeal();
    CHECK(maskedHealPatch.isValid());
    auto maskedHealed =
        blemishedSurface->withPatchedRegion(maskedHealPatch.dirtyRect, maskedHealPatch.patchedRegion);
    // Unselected left half stays exact untouched magenta; selected right half heals toward green
    CHECK(maskedHealed->readRegion(QRect(508, 512, 1, 1)).pixelColor(0, 0) ==
          QColor(255, 0, 255, 255));
    const QColor maskedRightPx = maskedHealed->readRegion(QRect(518, 512, 1, 1)).pixelColor(0, 0);
    CHECK(maskedRightPx.green() > 40);
    CHECK(maskedRightPx != QColor(255, 0, 255, 255));

    // 6c. Tiled CloneStampEngine::beginStrokeTiled across 512x512 boundary + DocumentModel Undo
    const QString tiledLayerId = doc.activeLayer()->id;
    const QColor srcCinnabar = tiledSurface->readRegion(QRect(40, 40, 1, 1)).pixelColor(0, 0);
    CHECK(srcCinnabar.red() > 195);
    CloneStampEngine tiledClone;
    CloneStampUiOptions cloneOpts;
    cloneOpts.sizePx = 30;
    cloneOpts.hardness = 100;
    cloneOpts.opacity = 100;
    cloneOpts.flow = 100;
    tiledClone.setOptions(cloneOpts);
    tiledClone.setSamplePoint(QPointF(40.0, 40.0));
    auto readDoc = [&doc](const QRect& r) {
      return doc.readCompositeRegion(r, CloneSampleMode::CurrentLayer);
    };
    const QRect d1 = tiledClone.beginStrokeTiled(1200, 900, readDoc, readDoc, QPointF(510.0, 510.0));
    CHECK(!d1.isEmpty());
    const QRect d2 = tiledClone.continueStroke(QPointF(526.0, 510.0));
    CHECK(!d2.isEmpty());
    const CloneStrokePatch clonePatch = tiledClone.endStrokePatch();
    CHECK(clonePatch.isValid());
    CHECK(doc.commitLayerPatch(tiledLayerId, clonePatch));
    const std::uint64_t revStrokeA = doc.activeLayer()->surface->dirtyTileRevision();
    const QColor clonedPx =
        doc.activeLayer()->surface->readRegion(QRect(514, 510, 1, 1)).pixelColor(0, 0);
    CHECK(std::abs(clonedPx.red() - srcCinnabar.red()) <= 2);
    CHECK(std::abs(clonedPx.green() - srcCinnabar.green()) <= 2);
    CHECK(doc.undo());
    const QColor undonePx =
        doc.activeLayer()->surface->readRegion(QRect(514, 510, 1, 1)).pixelColor(0, 0);
    CHECK(undonePx == tile00Green);

    // Regression check: Undo -> new stroke on another region MUST allocate a strictly new
    // dirtyTileRevision() so GPU tile cache never collides with the undone branch (no "phantom redo")!
    QImage branchPatchImg(24, 24, QImage::Format_ARGB32_Premultiplied);
    branchPatchImg.fill(QColor(20, 180, 240, 255));
    CloneStrokePatch branchPatch{QRect(200, 200, 24, 24), branchPatchImg};
    CHECK(doc.commitLayerPatch(tiledLayerId, branchPatch));
    const std::uint64_t revStrokeB = doc.activeLayer()->surface->dirtyTileRevision();
    CHECK(revStrokeB != revStrokeA);
    CHECK(revStrokeB > revStrokeA);
    // Undone Stroke A region remains original green; new Stroke B region has new cyan pixels!
    CHECK(doc.activeLayer()->surface->readRegion(QRect(514, 510, 1, 1)).pixelColor(0, 0) ==
          tile00Green);
    CHECK(doc.activeLayer()->surface->readRegion(QRect(210, 210, 1, 1)).pixelColor(0, 0) ==
          QColor(20, 180, 240, 255));
    CHECK(doc.undo());

    // 6d. End-to-end PaintingCanvas mouse interaction with tiled surface (Spot Healing + Clone Stamp)
    int committedPatches = 0;
    CloneStrokePatch lastCanvasPatch;
    QObject::connect(
        &canvas,
        &PaintingCanvas::cloneStrokePatchCommitted,
        [&](const CloneStrokePatch& p) {
          ++committedPatches;
          lastCanvasPatch = p;
        });

    canvas.setSurface(blemishedSurface, false);
    canvas.setSpotHealingActive(true);
    const QPointF centerVp(canvas.width() * 0.5, canvas.height() * 0.5);
    {
      QMouseEvent press(
          QEvent::MouseButtonPress,
          centerVp,
          canvas.mapToGlobal(centerVp),
          Qt::LeftButton,
          Qt::LeftButton,
          Qt::NoModifier);
      QMouseEvent move(
          QEvent::MouseMove,
          centerVp + QPointF(4.0, 0.0),
          canvas.mapToGlobal(centerVp + QPointF(4.0, 0.0)),
          Qt::NoButton,
          Qt::LeftButton,
          Qt::NoModifier);
      QMouseEvent rel(
          QEvent::MouseButtonRelease,
          centerVp + QPointF(4.0, 0.0),
          canvas.mapToGlobal(centerVp + QPointF(4.0, 0.0)),
          Qt::LeftButton,
          Qt::NoButton,
          Qt::NoModifier);
      QApplication::sendEvent(&canvas, &press);
      QApplication::sendEvent(&canvas, &move);
      QApplication::sendEvent(&canvas, &rel);
    }
    CHECK(committedPatches == 1);
    CHECK(lastCanvasPatch.isValid());
    canvas.setSpotHealingActive(false);

    canvas.setCloneStampActive(true);
    {
      QMouseEvent altPress(
          QEvent::MouseButtonPress,
          centerVp - QPointF(40.0, 0.0),
          canvas.mapToGlobal(centerVp - QPointF(40.0, 0.0)),
          Qt::LeftButton,
          Qt::LeftButton,
          Qt::AltModifier);
      QApplication::sendEvent(&canvas, &altPress);
    }
    CHECK(canvas.cloneSamplePoint().has_value());
    {
      QMouseEvent press(
          QEvent::MouseButtonPress,
          centerVp,
          canvas.mapToGlobal(centerVp),
          Qt::LeftButton,
          Qt::LeftButton,
          Qt::NoModifier);
      QMouseEvent move(
          QEvent::MouseMove,
          centerVp + QPointF(8.0, 4.0),
          canvas.mapToGlobal(centerVp + QPointF(8.0, 4.0)),
          Qt::NoButton,
          Qt::LeftButton,
          Qt::NoModifier);
      QMouseEvent rel(
          QEvent::MouseButtonRelease,
          centerVp + QPointF(8.0, 4.0),
          canvas.mapToGlobal(centerVp + QPointF(8.0, 4.0)),
          Qt::LeftButton,
          Qt::NoButton,
          Qt::NoModifier);
      QApplication::sendEvent(&canvas, &press);
      QApplication::sendEvent(&canvas, &move);
      QApplication::sendEvent(&canvas, &rel);
    }
    CHECK(committedPatches == 2);
    CHECK(lastCanvasPatch.isValid());
    canvas.setCloneStampActive(false);

    // 7. Verify TaskProgressRunner: fast anti-flicker, slow modal display, UI loop responsiveness,
    // and SpotHealingEngine multi-stage progress callback ordering!
    {
      // 7a. Fast task (< showDelayMs) runs off-thread without flickering a dialog
      const std::thread::id uiThreadId = std::this_thread::get_id();
      std::thread::id workerThreadId;
      TaskProgressConfig fastCfg;
      fastCfg.title = QStringLiteral("快速操作");
      fastCfg.item = QStringLiteral("测试防闪烁");
      fastCfg.showDelayMs = 200;
      const bool fastShown = runTaskWithProgress(
          &canvas, fastCfg, [&](const TaskProgressCallback& report) {
            workerThreadId = std::this_thread::get_id();
            report(QStringLiteral("处理完成"), 1.0);
          });
      CHECK(!fastShown);
      CHECK(workerThreadId != uiThreadId);

      // 7b. Slow task (> showDelayMs) shows progress dialog AND keeps UI timer responsive!
      int uiTimerTicks = 0;
      QTimer uiHeartbeat;
      QObject::connect(&uiHeartbeat, &QTimer::timeout, [&]() { ++uiTimerTicks; });
      uiHeartbeat.start(15);

      TaskProgressConfig slowCfg;
      slowCfg.title = QStringLiteral("耗时图像处理");
      slowCfg.item = QStringLiteral("正在测试后台进度弹窗");
      slowCfg.initialStage = QStringLiteral("初始化...");
      slowCfg.initialFraction = -1.0;
      slowCfg.showDelayMs = 25;
      const bool slowShown = runTaskWithProgress(
          &canvas, slowCfg, [&](const TaskProgressCallback& report) {
            std::this_thread::sleep_for(std::chrono::milliseconds(45));
            report(QStringLiteral("阶段 1：读取瓦片..."), 0.30);
            std::this_thread::sleep_for(std::chrono::milliseconds(45));
            report(QStringLiteral("阶段 2：融合结果..."), 0.85);
            std::this_thread::sleep_for(std::chrono::milliseconds(30));
            report(QStringLiteral("完成"), 1.0);
          });
      uiHeartbeat.stop();
      CHECK(slowShown);
      CHECK(uiTimerTicks >= 2);

      // 7c. SpotHealingEngine multi-stage progress callbacks fire in monotonic order
      std::vector<double> healFractions;
      std::vector<QString> healStages;
      tiledHeal.beginStrokeTiled(1200, 900, readBlemished, readBlemished, QPointF(512.0, 512.0));
      const CloneStrokePatch progPatch =
          tiledHeal.endStrokeAndHeal([&](const QString& stage, double frac) {
            healStages.push_back(stage);
            healFractions.push_back(frac);
          });
      CHECK(progPatch.isValid());
      CHECK(healFractions.size() >= 4);
      for (std::size_t i = 0; i < healFractions.size(); ++i) {
        CHECK(!healStages[i].isEmpty());
        CHECK(healFractions[i] >= 0.0 && healFractions[i] <= 1.0);
        if (i > 0) {
          CHECK(healFractions[i] >= healFractions[i - 1]);
        }
      }
    }
  }
  canvas.hide();
}

}  // namespace

int main(int argc, char* argv[]) {
  QApplication app(argc, argv);
  xuandu::applyDarkTheme(app);

  QString loadedScreenshot;
  QString alphaScreenshot;
  QString cloneScreenshot;
  for (int i = 1; i + 1 < argc; ++i) {
    const QString flag = QString::fromLocal8Bit(argv[i]);
    if (flag == QStringLiteral("--screenshot-loaded")) {
      loadedScreenshot = QString::fromLocal8Bit(argv[i + 1]);
    } else if (flag == QStringLiteral("--screenshot-alpha")) {
      alphaScreenshot = QString::fromLocal8Bit(argv[i + 1]);
    } else if (flag == QStringLiteral("--screenshot-clone")) {
      cloneScreenshot = QString::fromLocal8Bit(argv[i + 1]);
    }
  }

  testPaintingLayoutMetrics();
  testViewportCameraMath();
  testImageLoaderAndSurface();
  testPhotoshopDocumentModel();
  testCloneStampEngine();
  testGpuProbeAndIncrementalMipmap();
  testSelectionMaskAndLasso();
  testSpotHealingEngine();
  testColorRangeEngine();
  testViewportResamplerAndConsistency();
  testIccColorManagementAndTiledPyramid();
  testPaintingWorkspaceUiAndImport(loadedScreenshot, alphaScreenshot, cloneScreenshot);

  if (gFailures > 0) {
    std::cerr << gFailures << " check(s) failed.\n";
    return EXIT_FAILURE;
  }
  std::cout << "All painting workspace & image import checks passed.\n";
  return EXIT_SUCCESS;
}
