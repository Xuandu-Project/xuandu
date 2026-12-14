#include <QFile>
#include <QGuiApplication>
#include <QImage>
#include <QPainter>
#include <QString>
#include <QTemporaryDir>

#include <atomic>
#include <chrono>
#include <cmath>
#include <condition_variable>
#include <cstdlib>
#include <iostream>
#include <mutex>
#include <vector>

#include "common/TestHelpers.h"
#include "core/config/AiSettings.h"
#include "core/config/MemoryBudget.h"
#include "core/imaging/AiRestorationEngine.h"
#include "core/imaging/CloneStampEngine.h"
#include "core/imaging/ColorAdjustmentEngine.h"
#include "core/imaging/ColorManagement.h"
#include "core/imaging/ColorRangeEngine.h"
#include "core/imaging/GpuProbe.h"
#include "core/imaging/ImageLoader.h"
#include "core/imaging/ImageSurface.h"
#include "core/imaging/SelectionMask.h"
#include "core/imaging/SpotHealingEngine.h"
#include "core/imaging/TiledImagePyramid.h"
#include "core/imaging/ViewportResampler.h"
#include "core/logging/Logger.h"
#include "core/threading/ParallelFor.h"

namespace {
using xuandu_test::makeSyntheticScrollImage;
using xuandu_test::writeTestTiffRgb8;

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

  // 5. Out-of-Core Tiled Spot Healing Brush (unmasked + selection-clipped + progress stages)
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

    std::vector<double> healFractions;
    tiledHeal.beginStrokeTiled(1200, 900, readBlemished, readBlemished, QPointF(512.0, 512.0));
    const CloneStrokePatch progPatch =
        tiledHeal.endStrokeAndHeal([&](const QString& stage, double frac) {
          CHECK(!stage.isEmpty());
          healFractions.push_back(frac);
        });
    CHECK(progPatch.isValid());
    CHECK(healFractions.size() >= 4);
    for (std::size_t i = 1; i < healFractions.size(); ++i) {
      CHECK(healFractions[i] >= healFractions[i - 1]);
    }
  }
}

void testCoreInfraAndMemoryBudget() {
  using namespace xuandu;
  // Verify shared ParallelFor computes deterministic results across workers
  std::vector<int> values(10000, 0);
  parallelForRange(0, static_cast<int>(values.size()), 128, [&](int s, int e, int) {
    for (int i = s; i < e; ++i) {
      values[static_cast<std::size_t>(i)] = i * 3 + 7;
    }
  });
  CHECK(values[0] == 7 && values[9999] == 9999 * 3 + 7);
  CHECK(parallelWorkerCount() >= 1);

  // Verify MemoryBudget sanitization and round-trip
  const MemoryBudget orig = memoryBudget();
  MemoryBudget custom = orig;
  custom.maxGpuTileUploadsPerFrame = 32;
  setMemoryBudget(custom);
  CHECK(memoryBudget().maxGpuTileUploadsPerFrame == 32);
  setMemoryBudget(orig);
  CHECK(memoryBudget().maxGpuTileUploadsPerFrame == orig.maxGpuTileUploadsPerFrame);

  // Verify Logger level filtering without crashing
  Logger::setMinLevel(LogLevel::Warn);
  logDebug("test", QStringLiteral("suppressed debug"));
  Logger::setMinLevel(LogLevel::Info);
}

void testAiSettingsAndRestorationEngine() {
  using namespace xuandu;

  // 1. Model catalog & persistent settings isolation (Seedream 5.5 default + Qwen)
  const auto& models = availableAiRestorationModels();
  CHECK(models.size() == 2);
  CHECK(models[0].id == QStringLiteral("doubao-seedream-5-5-261028"));
  CHECK(models[0].provider == AiProvider::VolcengineArk);
  CHECK(models[1].id == QStringLiteral("qwen-image-3.0-pro"));
  CHECK(models[1].provider == AiProvider::QwenDashScope);
  CHECK(defaultAiRestorationModelId() == QStringLiteral("doubao-seedream-5-5-261028"));
  CHECK(findAiModelSpec(QStringLiteral("qwen-image-3.0-pro")) != nullptr);
  CHECK(findAiModelSpec(QStringLiteral("doubao-seedream-5-5-261028")) != nullptr);

  QTemporaryDir tempDir;
  CHECK(tempDir.isValid());
  const QString iniPath = tempDir.filePath(QStringLiteral("ai_settings_test.json"));
  struct StorageGuard {
    ~StorageGuard() { setAiSettingsStoragePathOverride({}); }
  } guard;
  setAiSettingsStoragePathOverride(iniPath);
  CHECK(!hasQwenImageEditApiKey());
  CHECK(!hasApiKeyForModel(QStringLiteral("doubao-seedream-5-5-261028")));
  AiSettings s;
  s.qwenImageEditApiKey = QStringLiteral("sk-test-qwen-key-123");
  s.endpointUrl = defaultQwenImageEditEndpoint();
  s.seedreamApiKey = QStringLiteral("ark-test-seedream-key-456");
  s.seedreamEndpointUrl = defaultSeedreamEndpoint();
  s.defaultModelId = defaultAiRestorationModelId();
  CHECK(saveAiSettings(s));
  CHECK(hasQwenImageEditApiKey());
  CHECK(hasApiKeyForModel(QStringLiteral("doubao-seedream-5-5-261028")));
  const AiSettings loaded = loadAiSettings();
  CHECK(loaded.qwenImageEditApiKey == QStringLiteral("sk-test-qwen-key-123"));
  CHECK(loaded.endpointUrl == defaultQwenImageEditEndpoint());
  CHECK(loaded.seedreamApiKey == QStringLiteral("ark-test-seedream-key-456"));
  CHECK(loaded.seedreamEndpointUrl == defaultSeedreamEndpoint());

  // 2. Context expansion & API size calculation
  const QRect giantLayer(0, 0, 12000, 9000);
  const QRect smallWormhole(5000, 4000, 80, 60);
  const QRect ctxSmall = computeAiContextRect(smallWormhole, giantLayer, 40);
  CHECK(ctxSmall.contains(smallWormhole));
  CHECK(ctxSmall.width() >= kAiMinApiEdge && ctxSmall.height() >= kAiMinApiEdge);
  CHECK(giantLayer.contains(ctxSmall));

  const QSize apiSmall = computeAiApiSize(ctxSmall.size());
  CHECK((apiSmall.width() % 16) == 0 && (apiSmall.height() % 16) == 0);
  CHECK(static_cast<std::int64_t>(apiSmall.width()) * apiSmall.height() >= kAiMinApiPixels);
  CHECK(static_cast<std::int64_t>(apiSmall.width()) * apiSmall.height() <= kAiMaxApiPixels);

  // Seedream 5.5 enforces >= 1024*1024 pixel floor and "WxH" size formatting
  const QSize apiSeedream =
      computeAiApiSize(ctxSmall.size(), QStringLiteral("doubao-seedream-5-5-261028"));
  CHECK((apiSeedream.width() % 16) == 0 && (apiSeedream.height() % 16) == 0);
  CHECK(static_cast<std::int64_t>(apiSeedream.width()) * apiSeedream.height() >= 1024LL * 1024);

  // 3. Selection eligibility: Ready / WarningOversized / BlockedTooLarge
  auto okMask = SelectionMask::fromPolygon(
      5000,
      5000,
      {QPointF(100, 100), QPointF(400, 100), QPointF(400, 350), QPointF(100, 350)},
      false,
      0);
  const auto evalReady = evaluateAiSelectionEligibility(true, QRect(0, 0, 5000, 5000), okMask.get());
  CHECK(evalReady.status == AiSelectionStatus::Ready && evalReady.canRun());

  auto warnMask = SelectionMask::fromPolygon(
      5000,
      5000,
      {QPointF(100, 100), QPointF(2600, 100), QPointF(2600, 600), QPointF(100, 600)},
      false,
      0);
  // 2500px > Qwen 2048px cap -> WarningOversized; <= Seedream 5.5 2880px cap -> Ready
  const auto evalWarnQwen = evaluateAiSelectionEligibility(
      true, QRect(0, 0, 5000, 5000), warnMask.get(), 40, QStringLiteral("qwen-image-3.0-pro"));
  CHECK(evalWarnQwen.status == AiSelectionStatus::WarningOversized && evalWarnQwen.canRun());
  const auto evalSeedreamOk = evaluateAiSelectionEligibility(
      true,
      QRect(0, 0, 5000, 5000),
      warnMask.get(),
      40,
      QStringLiteral("doubao-seedream-5-5-261028"));
  CHECK(evalSeedreamOk.status == AiSelectionStatus::Ready && evalSeedreamOk.canRun());

  auto warnSeedreamMask = SelectionMask::fromPolygon(
      5000,
      5000,
      {QPointF(100, 100), QPointF(3300, 100), QPointF(3300, 600), QPointF(100, 600)},
      false,
      0);
  const auto evalWarnSeedream = evaluateAiSelectionEligibility(
      true, QRect(0, 0, 5000, 5000), warnSeedreamMask.get(), 40);
  CHECK(evalWarnSeedream.status == AiSelectionStatus::WarningOversized &&
        evalWarnSeedream.canRun());

  auto hugeMask = SelectionMask::createAll(5000, 5000);
  const auto evalBlocked =
      evaluateAiSelectionEligibility(true, QRect(0, 0, 5000, 5000), hugeMask.get());
  CHECK(evalBlocked.status == AiSelectionStatus::BlockedTooLarge && !evalBlocked.canRun());

  // 4. Single-image prompt prep + built-in default prompt + boundary color alignment + strict mask clip
  QImage canvas(800, 600, QImage::Format_ARGB32_Premultiplied);
  canvas.fill(QColor(210, 190, 150, 255));  // Aged Xuan paper
  {
    QPainter p(&canvas);
    p.fillRect(300, 220, 140, 120, QColor(30, 25, 20, 255));  // Simulated dark wormhole damage
  }
  auto selMask = SelectionMask::fromPolygon(
      800,
      600,
      {QPointF(300, 220), QPointF(440, 220), QPointF(440, 340), QPointF(300, 340)},
      false,
      0);

  AiRestorationOptions opts;
  CHECK(opts.modelId == QStringLiteral("doubao-seedream-5-5-261028"));
  opts.colorMatchBoundary = true;
  opts.edgeFeatherPx = 4;
  opts.userPrompt.clear();  // Empty prompt must auto-use built-in default prompt

  QString err;
  const PreparedAiRestorationJob job = prepareAiRestorationJob(
      canvas.rect(),
      *selMask,
      [&](const QRect& r) { return canvas.copy(r); },
      opts,
      &err);
  CHECK(job.isValid());
  CHECK(err.isEmpty());
  CHECK(job.provider == AiProvider::VolcengineArk);
  CHECK(job.sizeParam.contains(QLatin1Char('x')));
  CHECK(job.primaryDataUri.startsWith(QStringLiteral("data:image/")));
  CHECK(job.effectivePrompt.contains(defaultAiRestorationPrompt()));

  // Simulate AI returning a clean paper patch WITH a +20 brightness drift + modified corner
  QImage fakeAiReturn(job.apiSize, QImage::Format_ARGB32_Premultiplied);
  fakeAiReturn.fill(QColor(230, 210, 170, 255));  // +20 brightness cast
  fakeAiReturn.setPixelColor(4, 4, QColor(10, 240, 10, 255));  // Unwanted change outside selection!

  const ComposedAiRestorationPatch composed = composeAiRestorationPatch(job, fakeAiReturn, &err);
  CHECK(composed.isValid());
  // Outside the selection (e.g. top-left of contextRect) must NOT be included in composed patch
  CHECK(!composed.canvasRect.contains(job.contextRect.topLeft()));
  // Inside selection center: color alignment pulled +20 drift back close to paper (210, 190, 150)
  const QPoint centerInPatch = QPoint(370, 280) - composed.canvasRect.topLeft();
  const QColor centerPx = composed.premulPatchImage.pixelColor(centerInPatch);
  CHECK(centerPx.alpha() == 255);
  CHECK(std::abs(centerPx.red() - 210) <= 4);
  CHECK(std::abs(centerPx.green() - 190) <= 4);
  CHECK(std::abs(centerPx.blue() - 150) <= 4);

  // Verify Qwen job preparation sets QwenDashScope provider & "W*H" size format
  AiRestorationOptions qwenOpts = opts;
  qwenOpts.modelId = QStringLiteral("qwen-image-3.0-pro");
  const PreparedAiRestorationJob qwenJob = prepareAiRestorationJob(
      canvas.rect(),
      *selMask,
      [&](const QRect& r) { return canvas.copy(r); },
      qwenOpts,
      &err);
  CHECK(qwenJob.isValid());
  CHECK(qwenJob.provider == AiProvider::QwenDashScope);
  CHECK(qwenJob.sizeParam.contains(QLatin1Char('*')));
  CHECK(!qwenJob.sizeParam.contains(QLatin1Char('x')));
}

void testColorAdjustmentEngineAndCalibration() {
  using namespace xuandu;

  // 1. HSB & CMYK conversion sanity
  const HsbColor hsbBlue = rgbToHsb(23, 55, 135);
  CHECK(hsbBlue.h > 215.0 && hsbBlue.h < 230.0);
  CHECK(hsbBlue.s > 80.0 && hsbBlue.s < 86.0);
  CHECK(hsbBlue.b > 50.0 && hsbBlue.b < 56.0);
  const QColor rtBlue = hsbToRgb(hsbBlue);
  CHECK(std::abs(rtBlue.red() - 23) <= 1 && std::abs(rtBlue.green() - 55) <= 1 &&
        std::abs(rtBlue.blue() - 135) <= 1);

  const CmykColor cmykBlue = rgbToCmyk(23, 55, 135);
  CHECK(cmykBlue.c > 70.0 && cmykBlue.m > 55.0 && cmykBlue.y < 35.0);
  CHECK(!activeCmykProfileDescription().isEmpty());

  // 2. Curves monotone cubic spline (black point output = 10, matching PS workflow!)
  const auto blackLiftLut = evaluateCurveLut({{0, 10}, {255, 255}});
  CHECK(std::abs(blackLiftLut[0] - (10.0f / 255.0f)) < 1e-4f);
  CHECK(std::abs(blackLiftLut[255] - 1.0f) < 1e-4f);
  CHECK(blackLiftLut[128] > 0.5f);

  // 3. Brightness/Contrast + Hue/Saturation channel isolation + Selective Color
  ColorAdjustmentStack stack = createStandardCalibrationStack();
  CHECK(stack.layers.size() == 4);
  CHECK(!stack.hasActiveEffect());  // All identity initially

  // Lift black point to 10 in Curves
  stack.layers[0].curves.points(CurveChannel::Rgb) = {{0, 10}, {255, 255}};
  // Brightness +10
  stack.layers[1].brightnessContrast.brightness = 10;
  // Shift Blues Hue by +12° and Saturation -15% (must affect blue swatch, NOT red swatch)
  stack.layers[2].hueSaturation.channel(HueSatChannel::Blues).hue = 12;
  stack.layers[2].hueSaturation.channel(HueSatChannel::Blues).saturation = -15;
  // Selective Color: in Blues reduce Cyan by -20%, in Blacks add Black +15%
  stack.layers[3].selectiveColor.channel(SelectiveColorChannel::Blues).cyan = -20;
  stack.layers[3].selectiveColor.channel(SelectiveColorChannel::Blacks).black = 15;
  CHECK(stack.hasActiveEffect());

  const QColor adjBlue = applyColorAdjustmentStackToColor(QColor(23, 55, 135), stack);
  const HsbColor adjBlueHsb = rgbToHsb(
      static_cast<std::uint8_t>(adjBlue.red()),
      static_cast<std::uint8_t>(adjBlue.green()),
      static_cast<std::uint8_t>(adjBlue.blue()));
  CHECK(adjBlueHsb.h > hsbBlue.h + 5.0);  // Hue shifted toward purple-blue (237°)
  CHECK(adjBlueHsb.s < hsbBlue.s);        // Saturation lowered

  // Pure red should NOT shift hue because Blues Hue/Sat and Blues Selective Color target Blues
  ColorAdjustmentStack blueOnly;
  blueOnly.layers.push_back(stack.layers[2]);
  const QColor pureRedOut = applyColorAdjustmentStackToColor(QColor(210, 30, 30), blueOnly);
  CHECK(std::abs(pureRedOut.red() - 210) <= 1 && std::abs(pureRedOut.green() - 30) <= 1 &&
        std::abs(pureRedOut.blue() - 30) <= 1);

  // 4. 33x33x33 3D LUT matches exact pixel evaluation closely
  const DisplayColorLut adjLut = buildColorAdjustmentLut(stack);
  CHECK(adjLut.isValid());
  QImage probe(2, 1, QImage::Format_ARGB32_Premultiplied);
  probe.setPixelColor(0, 0, QColor(23, 55, 135, 255));
  probe.setPixelColor(1, 0, QColor(210, 175, 45, 255));
  const QColor exact1 = applyColorAdjustmentStackToColor(QColor(210, 175, 45), stack);
  adjLut.applyToPremulImage(probe);
  CHECK(std::abs(probe.pixelColor(0, 0).red() - adjBlue.red()) <= 3);
  CHECK(std::abs(probe.pixelColor(0, 0).green() - adjBlue.green()) <= 3);
  CHECK(std::abs(probe.pixelColor(0, 0).blue() - adjBlue.blue()) <= 3);
  CHECK(std::abs(probe.pixelColor(1, 0).red() - exact1.red()) <= 3);

  // 5. Color card tolerance evaluation (0%..2%)
  ColorSamplerPoint targetPin;
  targetPin.index = 1;
  targetPin.label = QStringLiteral("色卡 a");
  targetPin.hasTarget = true;
  targetPin.targetCmyk = rgbToCmyk(
      static_cast<std::uint8_t>(adjBlue.red()),
      static_cast<std::uint8_t>(adjBlue.green()),
      static_cast<std::uint8_t>(adjBlue.blue()));
  targetPin.targetHsb = adjBlueHsb;
  const SampledColorReading passRead =
      evaluateSampledColorReading(QColor(23, 55, 135), QPointF(10, 10), stack, &targetPin, 2.0);
  CHECK(passRead.valid && passRead.hasTarget && passRead.withinTolerance);
  CHECK(passRead.maxCmykDeltaPct <= 0.1);

  // Preview disabled -> original color fails tolerance against adjusted target
  stack.previewEnabled = false;
  const SampledColorReading origRead =
      evaluateSampledColorReading(QColor(23, 55, 135), QPointF(10, 10), stack, &targetPin, 2.0);
  CHECK(origRead.valid && !origRead.withinTolerance);
  stack.previewEnabled = true;

  // 6. Preset JSON serialization round-trip
  const QJsonObject json = serializeColorAdjustmentStack(stack);
  ColorAdjustmentStack roundTrip;
  QString deserErr;
  CHECK(deserializeColorAdjustmentStack(json, roundTrip, &deserErr));
  CHECK(roundTrip == stack);
}

void testTiledPyramidRapidZoomGenerationPromotion() {
  using namespace xuandu;

  // Reproduces rapid mouse-wheel zooming: tile (0,1,1) is already in-flight for generation 1
  // when generation bumps to 2 and requests the same still-visible tile again.
  // The generation-2 callback MUST still fire so the canvas repaints without needing a pan.
  std::mutex gateMutex;
  std::condition_variable gateCv;
  bool tileEntered = false;
  bool releaseGate = false;

  QImage overview(512, 512, QImage::Format_ARGB32_Premultiplied);
  overview.fill(QColor(40, 60, 80));

  auto pyramid = TiledImagePyramid::createDerived(
      2048,
      2048,
      2,
      overview,
      [&](int tx, int ty) -> QImage {
        if (tx == 1 && ty == 1) {
          std::unique_lock<std::mutex> lock(gateMutex);
          tileEntered = true;
          gateCv.notify_all();
          gateCv.wait_for(lock, std::chrono::seconds(5), [&]() { return releaseGate; });
        }
        QImage tile(kPyramidTileSize, kPyramidTileSize, QImage::Format_ARGB32_Premultiplied);
        tile.fill(QColor(20 + tx * 40, 30 + ty * 40, 200));
        return tile;
      });
  CHECK(pyramid != nullptr);
  if (!pyramid) {
    return;
  }

  std::mutex cbMutex;
  std::condition_variable cbCv;
  std::atomic<int> gen1Callbacks{0};
  std::atomic<int> gen2Callbacks{0};

  const TileKey centerTile{0, 1, 1};
  pyramid->setActiveRequestGeneration(1);
  pyramid->requestTileAsync(centerTile, 1, [&](const TileKey&) {
    ++gen1Callbacks;
    cbCv.notify_all();
  });

  {
    std::unique_lock<std::mutex> lock(gateMutex);
    CHECK(gateCv.wait_for(lock, std::chrono::seconds(5), [&]() { return tileEntered; }));
  }

  // User zooms another notch while tile (0,1,1) is mid-decode: generation bumps 1 -> 2.
  pyramid->setActiveRequestGeneration(2);
  pyramid->requestTileAsync(centerTile, 2, [&](const TileKey&) {
    ++gen2Callbacks;
    std::lock_guard<std::mutex> lock(cbMutex);
    cbCv.notify_all();
  });

  {
    std::lock_guard<std::mutex> lock(gateMutex);
    releaseGate = true;
  }
  gateCv.notify_all();

  {
    std::unique_lock<std::mutex> lock(cbMutex);
    CHECK(cbCv.wait_for(lock, std::chrono::seconds(5), [&]() { return gen2Callbacks.load() > 0; }));
  }

  CHECK(gen1Callbacks.load() == 0);
  CHECK(gen2Callbacks.load() == 1);
  CHECK(!pyramid->tryGetCachedTile(centerTile).isNull());

  // Requesting an already-cached tile for the active generation must still trigger its callback
  // immediately so no repaint can be missed between cache lookup and async submission.
  int gen3Callbacks = 0;
  pyramid->setActiveRequestGeneration(3);
  pyramid->requestTileAsync(centerTile, 3, [&](const TileKey&) { ++gen3Callbacks; });
  CHECK(gen3Callbacks == 1);
}

}  // namespace

int main(int argc, char* argv[]) {
  QGuiApplication app(argc, argv);
  testCoreInfraAndMemoryBudget();
  testImageLoaderAndSurface();
  testCloneStampEngine();
  testGpuProbeAndIncrementalMipmap();
  testSelectionMaskAndLasso();
  testSpotHealingEngine();
  testColorRangeEngine();
  testViewportResamplerAndConsistency();
  testIccColorManagementAndTiledPyramid();
  testAiSettingsAndRestorationEngine();
  testColorAdjustmentEngineAndCalibration();
  testTiledPyramidRapidZoomGenerationPromotion();
  if (xuandu_test::gFailures > 0) {
    std::cerr << xuandu_test::gFailures << " imaging check(s) failed.\n";
    return EXIT_FAILURE;
  }
  std::cout << "All imaging core checks passed.\n";
  return EXIT_SUCCESS;
}
