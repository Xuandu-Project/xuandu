#include "pages/painting-restoration/components/PaintingCanvas.h"

#include <QAction>
#include <QContextMenuEvent>
#include <QDragEnterEvent>
#include <QDropEvent>
#include <QEnterEvent>
#include <QFocusEvent>
#include <QHBoxLayout>
#include <QKeyEvent>
#include <QLabel>
#include <QMenu>
#include <QMimeData>
#include <QMouseEvent>
#include <QPainter>
#include <QPixmap>
#include <QPointer>
#include <QPolygonF>
#include <QPushButton>
#include <QResizeEvent>
#include <QScrollBar>
#include <QSignalBlocker>
#include <QSizePolicy>
#include <QTimer>
#include <QUrl>
#include <QWheelEvent>

#include <algorithm>
#include <cmath>

#include "app/AppTheme.h"
#include "components/TaskProgressRunner.h"
#include "core/imaging/ColorManagement.h"
#include "core/imaging/GpuProbe.h"
#include "core/imaging/ImageLoader.h"
#include "core/imaging/TiledImagePyramid.h"
#include "core/imaging/ViewportResampler.h"
#include "pages/painting-restoration/components/PaintingGpuSurface.h"

namespace xuandu {

namespace {

constexpr int kCpuRefineDelayMs = 60;
constexpr int kMarchingAntsIntervalMs = 120;
constexpr double kLassoDragThresholdPx = 3.0;
constexpr int kCanvasScrollBarExtent = 12;
constexpr double kCanvasScrollOverscrollPx = 24.0;

QPointF snapMoveDelta45(const QPointF& delta) {
  const double ax = std::abs(delta.x());
  const double ay = std::abs(delta.y());
  constexpr double kTan675 = 2.41421356237;
  if (ax >= kTan675 * ay) {
    return {delta.x(), 0.0};
  }
  if (ay >= kTan675 * ax) {
    return {0.0, delta.y()};
  }
  const double diag = 0.5 * (ax + ay);
  return {std::copysign(diag, delta.x()), std::copysign(diag, delta.y())};
}

QBrush createCheckerBrush() {
  constexpr int kCell = 8;
  QPixmap tile(kCell * 2, kCell * 2);
  tile.fill(QColor(0x25, 0x25, 0x25));
  QPainter p(&tile);
  p.fillRect(0, 0, kCell, kCell, QColor(0x35, 0x35, 0x35));
  p.fillRect(kCell, kCell, kCell, kCell, QColor(0x35, 0x35, 0x35));
  return QBrush(tile);
}

QStringList extractLocalImagePaths(const QMimeData* mimeData) {
  if (!mimeData || !mimeData->hasUrls()) {
    return {};
  }
  QStringList paths;
  for (const QUrl& url : mimeData->urls()) {
    if (url.isLocalFile()) {
      paths.push_back(url.toLocalFile());
    }
  }
  return filterSupportedImagePaths(paths);
}

}  // namespace

// Lightweight transparent overlay stacked over PaintingGpuSurface to render Clone Stamp
// Show Overlay, brush outline ring, and source crosshair without forcing GPU re-renders on hover.
class PaintingCanvas::CursorOverlayWidget : public QWidget {
 public:
  explicit CursorOverlayWidget(QWidget* parent) : QWidget(parent) {
    setAttribute(Qt::WA_TransparentForMouseEvents, true);
    setAttribute(Qt::WA_NoSystemBackground, true);
    setFocusPolicy(Qt::NoFocus);
  }

  void setOverlayData(
      bool hasContent,
      const ArtboardRect& artboardLocal,
      double zoomScale,
      int imageWidth,
      int imageHeight,
      const CanvasOverlayState& overlay) {
    hasContent_ = hasContent;
    artboardLocal_ = artboardLocal;
    zoomScale_ = zoomScale;
    imageWidth_ = imageWidth;
    imageHeight_ = imageHeight;
    overlay_ = overlay;
    update();
  }

 protected:
  void paintEvent(QPaintEvent* /*event*/) override {
    if (!hasContent_) {
      return;
    }
    const bool needColorRange =
        overlay_.colorRangeSamplingActive || !overlay_.colorRangePreviewImage.isNull();
    const bool needSelTransform = !needColorRange && overlay_.selTransformActive;
    const bool needMove =
        !needColorRange && !needSelTransform &&
        (overlay_.moveActive || !overlay_.moveFloatingImage.isNull());
    const bool needLasso =
        !needColorRange && !needSelTransform && (overlay_.lassoActive || overlay_.lassoDrawing);
    const bool needClone =
        !needColorRange && !needSelTransform && overlay_.cloneStampActive && !overlay_.spaceOrPanning;
    const bool needSpot =
        !needColorRange && !needSelTransform && overlay_.spotHealingActive && !overlay_.spaceOrPanning;
    if (!needColorRange && !needSelTransform && !needMove && !needLasso && !needClone && !needSpot) {
      return;
    }
    QPainter painter(this);
    if (needColorRange) {
      PaintingGpuSurface::drawColorRangeOverlay(painter, artboardLocal_, overlay_);
      return;
    }
    if (needSelTransform) {
      PaintingGpuSurface::drawSelectionTransformOverlay(
          painter, artboardLocal_, imageWidth_, imageHeight_, overlay_);
      return;
    }
    if (needMove) {
      PaintingGpuSurface::drawMoveOverlay(
          painter, artboardLocal_, zoomScale_, imageWidth_, imageHeight_, overlay_);
    }
    if (needClone) {
      PaintingGpuSurface::drawCloneShowOverlay(
          painter, artboardLocal_, zoomScale_, imageWidth_, imageHeight_, overlay_);
    }
    if (needSpot) {
      PaintingGpuSurface::drawSpotHealingOverlay(
          painter, artboardLocal_, zoomScale_, imageWidth_, imageHeight_, overlay_);
    }
    if (needLasso) {
      PaintingGpuSurface::drawSelectionAndLassoOverlay(
          painter, artboardLocal_, imageWidth_, imageHeight_, overlay_);
    }
    if (needClone) {
      PaintingGpuSurface::drawCloneCursorAndCrosshair(
          painter, artboardLocal_, zoomScale_, imageWidth_, imageHeight_, overlay_);
    }
  }

 private:
  bool hasContent_ = false;
  ArtboardRect artboardLocal_;
  double zoomScale_ = 1.0;
  int imageWidth_ = 0;
  int imageHeight_ = 0;
  CanvasOverlayState overlay_;
};

PaintingCanvas::PaintingCanvas(QWidget* parent)
    : QFrame(parent), checkerBrush_(createCheckerBrush()) {
  setObjectName(QStringLiteral("paintingViewport"));
  setAccessibleName(QStringLiteral("书画画布"));
  setAttribute(Qt::WA_OpaquePaintEvent, true);
  setFocusPolicy(Qt::ClickFocus);
  setMouseTracking(true);
  setAcceptDrops(true);
  setSizePolicy(QSizePolicy::Expanding, QSizePolicy::Expanding);

  cpuRefineTimer_ = new QTimer(this);
  cpuRefineTimer_->setSingleShot(true);
  cpuRefineTimer_->setInterval(kCpuRefineDelayMs);
  connect(cpuRefineTimer_, &QTimer::timeout, this, [this]() {
    if (cpuInteractivePreview_) {
      cpuInteractivePreview_ = false;
      update();
    }
  });

  marchingAntsTimer_ = new QTimer(this);
  marchingAntsTimer_->setInterval(kMarchingAntsIntervalMs);
  connect(marchingAntsTimer_, &QTimer::timeout, this, [this]() {
    if (!isVisible() || !selectionMask_ || selectionMask_->isEmpty() ||
        !selectionMask_->hasVisibleContour()) {
      return;
    }
    marchingAntsPhase_ = std::fmod(marchingAntsPhase_ + 1.0, 8.0);
    if (gpuSurface_) {
      gpuSurface_->setMarchingAntsState(
          selectionDragOffsetImg_,
          marchingAntsPhase_,
          !colorRangePreviewImage_.isNull());
    } else {
      update();
    }
  });

  initRenderBackend();
  buildUi();
  applyStyleSheet();
  layoutChildSurfaces();
  updateStatusOverlay();
}

void PaintingCanvas::initRenderBackend() {
  const GpuCapabilities caps = probeHardwareGpu();
  if (!caps.hardwareAccelerated) {
    return;
  }

  gpuSurface_ = new PaintingGpuSurface(this);
  gpuSurface_->setObjectName(QStringLiteral("paintingGpuSurface"));
  connect(gpuSurface_, &PaintingGpuSurface::gpuInitFailed, this, &PaintingCanvas::fallbackToCpuBackend);

  cursorOverlay_ = new CursorOverlayWidget(this);
  cursorOverlay_->setObjectName(QStringLiteral("paintingCursorOverlay"));
}

void PaintingCanvas::fallbackToCpuBackend() {
  if (cursorOverlay_) {
    cursorOverlay_->hide();
    cursorOverlay_->deleteLater();
    cursorOverlay_ = nullptr;
  }
  if (gpuSurface_) {
    gpuSurface_->hide();
    gpuSurface_->deleteLater();
    gpuSurface_ = nullptr;
  }
  invalidateViewportCache();
  cpuInteractivePreview_ = false;
  update();
}

void PaintingCanvas::buildUi() {
  statusOverlay_ = new QFrame(this);
  statusOverlay_->setObjectName(QStringLiteral("paintingViewportStatus"));
  statusOverlay_->setAccessibleName(QStringLiteral("画布状态"));

  auto* layout = new QHBoxLayout(statusOverlay_);
  layout->setContentsMargins(8, 3, 8, 3);
  layout->setSpacing(6);
  layout->setSizeConstraint(QLayout::SetFixedSize);

  zoomReadout_ = new QLabel(QStringLiteral("100%"), statusOverlay_);
  zoomReadout_->setObjectName(QStringLiteral("viewportZoomReadout"));
  zoomReadout_->setAlignment(Qt::AlignLeft | Qt::AlignVCenter);

  auto* fitBtn = new QPushButton(QStringLiteral("适配"), statusOverlay_);
  fitBtn->setObjectName(QStringLiteral("viewportStatusButton"));
  fitBtn->setToolTip(QStringLiteral("适配画布 (Ctrl+0)"));
  fitBtn->setCursor(Qt::PointingHandCursor);
  fitBtn->setFocusPolicy(Qt::TabFocus);
  fitBtn->setSizePolicy(QSizePolicy::Fixed, QSizePolicy::Fixed);
  connect(fitBtn, &QPushButton::clicked, this, &PaintingCanvas::fitToScreen);

  auto* actualBtn = new QPushButton(QStringLiteral("100%"), statusOverlay_);
  actualBtn->setObjectName(QStringLiteral("viewportStatusButton"));
  actualBtn->setToolTip(QStringLiteral("实际像素 100% (Ctrl+1)"));
  actualBtn->setCursor(Qt::PointingHandCursor);
  actualBtn->setFocusPolicy(Qt::TabFocus);
  actualBtn->setSizePolicy(QSizePolicy::Fixed, QSizePolicy::Fixed);
  connect(actualBtn, &QPushButton::clicked, this, &PaintingCanvas::zoomToActualPixels);

  dimsReadout_ = new QLabel(statusOverlay_);
  dimsReadout_->setObjectName(QStringLiteral("viewportDimsReadout"));
  dimsReadout_->hide();

  layout->addWidget(zoomReadout_);
  layout->addWidget(fitBtn);
  layout->addWidget(actualBtn);
  layout->addWidget(dimsReadout_);

  hScrollBar_ = new QScrollBar(Qt::Horizontal, this);
  hScrollBar_->setObjectName(QStringLiteral("canvasHorizontalScrollBar"));
  hScrollBar_->setFocusPolicy(Qt::NoFocus);
  hScrollBar_->setCursor(Qt::ArrowCursor);
  hScrollBar_->hide();
  connect(hScrollBar_, &QScrollBar::valueChanged, this, &PaintingCanvas::handleHorizontalScroll);
  connect(hScrollBar_, &QScrollBar::sliderReleased, this, [this]() { syncRenderView(false); });

  vScrollBar_ = new QScrollBar(Qt::Vertical, this);
  vScrollBar_->setObjectName(QStringLiteral("canvasVerticalScrollBar"));
  vScrollBar_->setFocusPolicy(Qt::NoFocus);
  vScrollBar_->setCursor(Qt::ArrowCursor);
  vScrollBar_->hide();
  connect(vScrollBar_, &QScrollBar::valueChanged, this, &PaintingCanvas::handleVerticalScroll);
  connect(vScrollBar_, &QScrollBar::sliderReleased, this, [this]() { syncRenderView(false); });

  scrollCorner_ = new QWidget(this);
  scrollCorner_->setObjectName(QStringLiteral("canvasScrollCorner"));
  scrollCorner_->setCursor(Qt::ArrowCursor);
  scrollCorner_->hide();
}

void PaintingCanvas::applyStyleSheet() {
  const QString qss = QStringLiteral(
      "QFrame#paintingViewportStatus {"
      "  border: 1px solid #484848;"
      "  border-radius: 3px;"
      "  background-color: rgba(29, 29, 29, 224);"
      "}"
      "QLabel#viewportZoomReadout {"
      "  min-width: 40px;"
      "  color: #f0f0f0;"
      "  font-size: 12px;"
      "  font-weight: 600;"
      "}"
      "QPushButton#viewportStatusButton {"
      "  padding: 2px 7px;"
      "  border: 1px solid #525252;"
      "  border-radius: 2px;"
      "  background-color: #333333;"
      "  color: #dcdcdc;"
      "  font-size: 11px;"
      "  outline: none;"
      "}"
      "QPushButton#viewportStatusButton:hover {"
      "  background-color: #454545;"
      "  color: #ffffff;"
      "}"
      "QLabel#viewportDimsReadout {"
      "  padding-left: 6px;"
      "  border-left: 1px solid #444444;"
      "  color: #a6a6a6;"
      "  font-size: 12px;"
      "}"
      "QScrollBar#canvasHorizontalScrollBar {"
      "  background: #242424;"
      "  border-top: 1px solid #353535;"
      "  margin: 0px;"
      "}"
      "QScrollBar#canvasVerticalScrollBar {"
      "  background: #242424;"
      "  border-left: 1px solid #353535;"
      "  margin: 0px;"
      "}"
      "QScrollBar#canvasHorizontalScrollBar::handle:horizontal,"
      "QScrollBar#canvasVerticalScrollBar::handle:vertical {"
      "  background: #4e4e4e;"
      "  border: 2px solid #242424;"
      "  border-radius: 5px;"
      "  min-width: 28px;"
      "  min-height: 28px;"
      "}"
      "QScrollBar#canvasHorizontalScrollBar::handle:horizontal:hover,"
      "QScrollBar#canvasVerticalScrollBar::handle:vertical:hover {"
      "  background: #686868;"
      "}"
      "QScrollBar#canvasHorizontalScrollBar::handle:horizontal:pressed,"
      "QScrollBar#canvasVerticalScrollBar::handle:vertical:pressed {"
      "  background: #808080;"
      "}"
      "QScrollBar#canvasHorizontalScrollBar::add-line,"
      "QScrollBar#canvasHorizontalScrollBar::sub-line,"
      "QScrollBar#canvasVerticalScrollBar::add-line,"
      "QScrollBar#canvasVerticalScrollBar::sub-line {"
      "  width: 0px;"
      "  height: 0px;"
      "  background: none;"
      "}"
      "QScrollBar#canvasHorizontalScrollBar::add-page,"
      "QScrollBar#canvasHorizontalScrollBar::sub-page,"
      "QScrollBar#canvasVerticalScrollBar::add-page,"
      "QScrollBar#canvasVerticalScrollBar::sub-page {"
      "  background: none;"
      "}"
      "QWidget#canvasScrollCorner {"
      "  background: #242424;"
      "  border-top: 1px solid #353535;"
      "  border-left: 1px solid #353535;"
      "}");
  setStyleSheet(qss);
}

void PaintingCanvas::layoutChildSurfaces() {
  const int vpW = viewportWidth();
  const int vpH = viewportHeight();
  const QRect inner(1, 1, std::max(0, vpW - 2), std::max(0, vpH - 2));
  if (gpuSurface_) {
    gpuSurface_->setGeometry(inner);
    gpuSurface_->lower();
  }
  if (cursorOverlay_) {
    cursorOverlay_->setGeometry(inner);
    cursorOverlay_->raise();
  }
  if (hScrollBar_) {
    hScrollBar_->setGeometry(
        1, std::max(1, vpH - 1), std::max(0, vpW - 2), kCanvasScrollBarExtent);
    hScrollBar_->setVisible(hScrollBarVisible_);
    if (hScrollBarVisible_) {
      hScrollBar_->raise();
    }
  }
  if (vScrollBar_) {
    vScrollBar_->setGeometry(
        std::max(1, vpW - 1), 1, kCanvasScrollBarExtent, std::max(0, vpH - 2));
    vScrollBar_->setVisible(vScrollBarVisible_);
    if (vScrollBarVisible_) {
      vScrollBar_->raise();
    }
  }
  if (scrollCorner_) {
    const bool showCorner = hScrollBarVisible_ && vScrollBarVisible_;
    scrollCorner_->setGeometry(
        std::max(1, vpW - 1),
        std::max(1, vpH - 1),
        kCanvasScrollBarExtent,
        kCanvasScrollBarExtent);
    scrollCorner_->setVisible(showCorner);
    if (showCorner) {
      scrollCorner_->raise();
    }
  }
  if (statusOverlay_) {
    statusOverlay_->raise();
  }
}

int PaintingCanvas::viewportWidth() const {
  return std::max(1, width() - (vScrollBarVisible_ ? kCanvasScrollBarExtent : 0));
}

int PaintingCanvas::viewportHeight() const {
  return std::max(1, height() - (hScrollBarVisible_ ? kCanvasScrollBarExtent : 0));
}

void PaintingCanvas::syncScrollBarsFromCamera() {
  if (updatingScrollBars_ || !hScrollBar_ || !vScrollBar_) {
    return;
  }

  bool showH = false;
  bool showV = false;
  const int imageW = displayWidth();
  const int imageH = displayHeight();
  if (hasContent() && !camera_.isFitted && imageW > 0 && imageH > 0 && width() > 4 &&
      height() > 4) {
    for (int pass = 0; pass < 2; ++pass) {
      const double vpW =
          std::max(1.0, static_cast<double>(width() - (showV ? kCanvasScrollBarExtent : 0)));
      const double vpH =
          std::max(1.0, static_cast<double>(height() - (showH ? kCanvasScrollBarExtent : 0)));
      const double innerW = std::max(1.0, vpW - 2.0);
      const double innerH = std::max(1.0, vpH - 2.0);
      const ArtboardRect ab = computeArtboardRect(camera_, vpW, vpH, imageW, imageH, 1.0);
      showH = (ab.width > innerW + 0.5) || (ab.x < 0.5) || (ab.x + ab.width > vpW - 0.5);
      showV = (ab.height > innerH + 0.5) || (ab.y < 0.5) || (ab.y + ab.height > vpH - 0.5);
    }
  }

  const bool visChanged = (showH != hScrollBarVisible_ || showV != vScrollBarVisible_);
  hScrollBarVisible_ = showH;
  vScrollBarVisible_ = showV;
  if (visChanged) {
    layoutChildSurfaces();
    repositionStatusOverlay();
    if (!gpuSurface_) {
      invalidateViewportCache();
      invalidateCpuAntsCache();
    }
  }

  updatingScrollBars_ = true;
  const QSignalBlocker blockH(hScrollBar_);
  const QSignalBlocker blockV(vScrollBar_);

  const double vpW = static_cast<double>(viewportWidth());
  const double vpH = static_cast<double>(viewportHeight());
  const double rawW = imageW * camera_.scale;
  const double rawH = imageH * camera_.scale;

  if (showH) {
    const double viewLeft = rawW * 0.5 - vpW * 0.5 - camera_.panX;
    const double baseMin = -kCanvasScrollOverscrollPx;
    const double baseMax = std::max(baseMin, rawW + kCanvasScrollOverscrollPx - vpW);
    const int minVal = static_cast<int>(std::floor(std::min(baseMin, viewLeft)));
    const int maxVal = static_cast<int>(std::ceil(std::max(baseMax, viewLeft)));
    const int curVal = std::clamp(static_cast<int>(std::lround(viewLeft)), minVal, maxVal);
    hScrollBar_->setRange(minVal, std::max(minVal, maxVal));
    hScrollBar_->setPageStep(std::max(1, static_cast<int>(std::lround(vpW))));
    hScrollBar_->setSingleStep(std::max(16, static_cast<int>(std::lround(vpW * 0.08))));
    hScrollBar_->setValue(curVal);
  }
  if (showV) {
    const double viewTop = rawH * 0.5 - vpH * 0.5 - camera_.panY;
    const double baseMin = -kCanvasScrollOverscrollPx;
    const double baseMax = std::max(baseMin, rawH + kCanvasScrollOverscrollPx - vpH);
    const int minVal = static_cast<int>(std::floor(std::min(baseMin, viewTop)));
    const int maxVal = static_cast<int>(std::ceil(std::max(baseMax, viewTop)));
    const int curVal = std::clamp(static_cast<int>(std::lround(viewTop)), minVal, maxVal);
    vScrollBar_->setRange(minVal, std::max(minVal, maxVal));
    vScrollBar_->setPageStep(std::max(1, static_cast<int>(std::lround(vpH))));
    vScrollBar_->setSingleStep(std::max(16, static_cast<int>(std::lround(vpH * 0.08))));
    vScrollBar_->setValue(curVal);
  }

  updatingScrollBars_ = false;
}

void PaintingCanvas::handleHorizontalScroll(int value) {
  if (updatingScrollBars_ || !hasContent()) {
    return;
  }
  const double vpW = static_cast<double>(viewportWidth());
  const double rawW = displayWidth() * camera_.scale;
  camera_.panX = rawW * 0.5 - vpW * 0.5 - static_cast<double>(value);
  camera_.isFitted = false;
  updatingScrollBars_ = true;
  syncRenderView(hScrollBar_ && hScrollBar_->isSliderDown());
  updatingScrollBars_ = false;
}

void PaintingCanvas::handleVerticalScroll(int value) {
  if (updatingScrollBars_ || !hasContent()) {
    return;
  }
  const double vpH = static_cast<double>(viewportHeight());
  const double rawH = displayHeight() * camera_.scale;
  camera_.panY = rawH * 0.5 - vpH * 0.5 - static_cast<double>(value);
  camera_.isFitted = false;
  updatingScrollBars_ = true;
  syncRenderView(vScrollBar_ && vScrollBar_->isSliderDown());
  updatingScrollBars_ = false;
}

bool PaintingCanvas::hasContent() const {
  return (surface_ != nullptr && surface_->isValid()) || (blankWidth_ > 0 && blankHeight_ > 0);
}

int PaintingCanvas::displayWidth() const {
  if (canvasOverrideWidth_ > 0) {
    return canvasOverrideWidth_;
  }
  if (surface_ && surface_->isValid()) {
    return surface_->displayWidth();
  }
  return blankWidth_;
}

int PaintingCanvas::displayHeight() const {
  if (canvasOverrideHeight_ > 0) {
    return canvasOverrideHeight_;
  }
  if (surface_ && surface_->isValid()) {
    return surface_->displayHeight();
  }
  return blankHeight_;
}

int PaintingCanvas::canvasWidth() const {
  if (surface_ && surface_->isValid()) {
    return surface_->originalWidth();
  }
  if (canvasOverrideWidth_ > 0) {
    return canvasOverrideWidth_;
  }
  return blankWidth_;
}

int PaintingCanvas::canvasHeight() const {
  if (surface_ && surface_->isValid()) {
    return surface_->originalHeight();
  }
  if (canvasOverrideHeight_ > 0) {
    return canvasOverrideHeight_;
  }
  return blankHeight_;
}

ArtboardRect PaintingCanvas::currentArtboardRect() const {
  const double dpr = std::max(1.0, devicePixelRatioF());
  return computeArtboardRect(
      camera_, viewportWidth(), viewportHeight(), displayWidth(), displayHeight(), dpr);
}

QPointF PaintingCanvas::viewportToImage(const QPointF& vpPos, const ArtboardRect& artboard) const {
  if (artboard.width <= 0.0 || artboard.height <= 0.0) {
    return {};
  }
  return {
      (vpPos.x() - artboard.x) / artboard.width * displayWidth(),
      (vpPos.y() - artboard.y) / artboard.height * displayHeight(),
  };
}

CanvasOverlayState PaintingCanvas::buildOverlayState(
    const ArtboardRect& artboard,
    const QPointF& origin) const {
  CanvasOverlayState state;
  state.cloneStampActive = cloneStampActive_;
  state.showUnderlay =
      ((cloneStampActive_ && cloneEngine_.options().sampleMode == CloneSampleMode::AllLayers) ||
       (spotHealingActive_ && spotEngine_.options().sampleAllLayers)) &&
      !underlayImage_.isNull();
  state.altHeld = altHeld_;
  state.cursorInside = cursorInside_;
  state.spaceOrPanning = spaceHeld_ || panning_;
  state.strokeActive = cloneEngine_.isStrokeActive();
  state.brushSizePx = cloneEngine_.options().sizePx;
  state.cursorPos = cursorPos_ - origin;
  state.samplePointImg = cloneEngine_.samplePoint();
  if (cloneStampActive_ && cursorInside_ && cloneEngine_.hasSamplePoint()) {
    state.previewSourceImg = cloneEngine_.previewSourcePoint(viewportToImage(cursorPos_, artboard));
  }
  state.cloneSourceImage = cloneSourceImage_;
  state.cloneSourceOriginImg = QPoint(0, 0);
  if (state.cloneStampActive && state.cursorInside && !state.spaceOrPanning && !state.altHeld &&
      !state.strokeActive && state.previewSourceImg.has_value() && state.cloneSourceImage.isNull() &&
      displayWidth() > 0 && displayHeight() > 0) {
    // Out-of-core BigTIFF Show Overlay: read only the tiny brush circle patch (< 304x304 px)!
    const int pad = static_cast<int>(std::ceil(state.brushSizePx * 0.5)) + 2;
    const int cx = static_cast<int>(std::floor(state.previewSourceImg->x()));
    const int cy = static_cast<int>(std::floor(state.previewSourceImg->y()));
    const QRect patchRect =
        QRect(cx - pad, cy - pad, pad * 2 + 2, pad * 2 + 2)
            .intersected(QRect(0, 0, displayWidth(), displayHeight()));
    if (!patchRect.isEmpty()) {
      const auto srcReader = makeEffectiveSourceRegionReader();
      if (srcReader) {
        QImage patch = srcReader(patchRect);
        const DisplayColorLut& lut = systemDisplayColorLut();
        if (lut.isValid() && !patch.isNull()) {
          lut.applyToPremulImage(patch);
        }
        state.cloneSourceImage = std::move(patch);
        state.cloneSourceOriginImg = patchRect.topLeft();
      }
    }
  }

  state.selectionMask = selectionMask_;
  state.selectionDragOffsetImg = selectionDragOffsetImg_;
  state.marchingAntsPhase = marchingAntsPhase_;
  state.lassoActive = lassoActive_;
  state.lassoDrawing = lassoDrawing_;
  state.lassoMoving = lassoMoving_;
  state.effectiveLassoMode = lassoDrawing_ ? lassoPressMode_ : effectiveLassoMode();
  if (lassoActive_ && cursorInside_ && selectionMask_ && !selectionMask_->isEmpty()) {
    state.lassoHoverInsideSelection =
        selectionMask_->containsPoint(viewportToImage(cursorPos_, artboard));
  }
  state.lassoLivePoints = lassoLivePoints_;

  state.spotHealingActive = spotHealingActive_;
  state.spotHealingDrawing = spotEngine_.isStrokeActive();
  state.spotBrushSizePx = spotEngine_.options().sizePx;
  state.spotStrokePoints = spotEngine_.strokePoints();

  state.colorRangeSamplingActive = colorRangeSamplingActive_;
  state.effectiveEyedropperMode = effectiveEyedropperMode();
  state.colorRangePreviewImage = colorRangePreviewImage_;

  state.moveActive = moveActive_;
  state.moveDragging = moveDragging_;
  state.moveDuplicateDrag = moveDuplicateDrag_;
  state.showTransformControls = moveOptions_.showTransformControls;
  state.moveContentBoundsImg = moveContentBoundsImg_;
  state.moveDragOffsetImg = moveDragOffsetImg_;
  if (!moveFloatingImage_.isNull() && !moveFloatingRectImg_.isEmpty()) {
    state.moveFloatingRectImg = moveFloatingRectImg_;
    state.moveFloatingImage = moveFloatingImage_;
  } else if (!committedFloatingImage_.isNull() && !committedFloatingRectImg_.isEmpty()) {
    state.moveFloatingRectImg = committedFloatingRectImg_;
    state.moveFloatingImage = committedFloatingImage_;
    state.moveDragOffsetImg = moveDragging_ ? moveDragOffsetImg_ : QPointF{};
  }

  state.selTransformActive = selTransformActive_;
  state.selTransformMode = selTransformMode_;
  state.selTransformQuadImg = selTransformQuadImg_;
  state.selTransformPivotImg = selTransformPivotImg_;
  state.selTransformHoverHandle = selTransformHoverHandle_;
  state.selTransformActiveHandle = selTransformActiveHandle_;
  state.selTransformDragging = selTransformDragging_;
  state.selTransformHudText = selTransformHudText_;
  return state;
}

QImage PaintingCanvas::buildCurrentTargetBaseImage() const {
  const int w = displayWidth();
  const int h = displayHeight();
  if (w <= 0 || h <= 0) {
    return {};
  }
  constexpr std::int64_t kMaxInMemoryEditPixels = 64LL * 1024 * 1024;
  if (surface_ && surface_->isTiled()) {
    if (static_cast<std::int64_t>(w) * h > kMaxInMemoryEditPixels) {
      return {};
    }
    QImage base = surface_->readRegion(QRect(0, 0, surface_->displayWidth(), surface_->displayHeight()));
    if (layerOffset_.isNull() && base.width() == w && base.height() == h &&
        committedFloatingImage_.isNull()) {
      return base;
    }
    QImage aligned(w, h, QImage::Format_ARGB32_Premultiplied);
    aligned.fill(Qt::transparent);
    QPainter p(&aligned);
    p.setCompositionMode(QPainter::CompositionMode_SourceOver);
    p.drawImage(layerOffset_, base);
    if (!committedFloatingImage_.isNull() && !committedFloatingRectImg_.isEmpty()) {
      p.drawImage(committedFloatingRectImg_.topLeft(), committedFloatingImage_);
    }
    return aligned;
  }
  if (surface_ && surface_->isValid() && layerOffset_.isNull() &&
      surface_->displayWidth() == w && surface_->displayHeight() == h &&
      committedFloatingImage_.isNull()) {
    return surface_->fullImage();
  }
  QImage aligned(w, h, QImage::Format_ARGB32_Premultiplied);
  aligned.fill(Qt::transparent);
  QPainter p(&aligned);
  p.setCompositionMode(QPainter::CompositionMode_SourceOver);
  if (surface_ && surface_->isValid()) {
    p.drawImage(layerOffset_, surface_->fullImage());
  }
  if (!committedFloatingImage_.isNull() && !committedFloatingRectImg_.isEmpty()) {
    p.drawImage(committedFloatingRectImg_.topLeft(), committedFloatingImage_);
  }
  return aligned;
}

PixelRegionReader PaintingCanvas::makeTargetRegionReader() const {
  const auto surface = surface_;
  const QPoint offset = layerOffset_;
  const QImage floatingImg = committedFloatingImage_;
  const QRect floatingRect = committedFloatingRectImg_;
  return [surface, offset, floatingImg, floatingRect](const QRect& canvasRect) -> QImage {
    if (canvasRect.isEmpty()) {
      return {};
    }
    if (surface && surface->isValid() && floatingImg.isNull()) {
      const QRect layerRect(
          offset.x(), offset.y(), surface->displayWidth(), surface->displayHeight());
      if (layerRect.contains(canvasRect)) {
        return surface->readRegion(canvasRect.translated(-offset));
      }
    }
    QImage out(canvasRect.size(), QImage::Format_ARGB32_Premultiplied);
    out.fill(Qt::transparent);
    QPainter p(&out);
    p.setCompositionMode(QPainter::CompositionMode_SourceOver);
    if (surface && surface->isValid()) {
      const QRect layerRect(
          offset.x(), offset.y(), surface->displayWidth(), surface->displayHeight());
      const QRect overlap = canvasRect.intersected(layerRect);
      if (!overlap.isEmpty()) {
        const QImage slice = surface->readRegion(overlap.translated(-offset));
        if (!slice.isNull()) {
          p.drawImage(overlap.topLeft() - canvasRect.topLeft(), slice);
        }
      }
    }
    if (!floatingImg.isNull() && !floatingRect.isEmpty()) {
      const QRect overlap = canvasRect.intersected(floatingRect);
      if (!overlap.isEmpty()) {
        p.drawImage(
            overlap.topLeft() - canvasRect.topLeft(),
            floatingImg,
            overlap.translated(-floatingRect.topLeft()));
      }
    }
    return out;
  };
}

PixelRegionReader PaintingCanvas::makeEffectiveSourceRegionReader() const {
  if (cloneSourceReader_) {
    return cloneSourceReader_;
  }
  if (!cloneSourceImage_.isNull()) {
    const QImage src = cloneSourceImage_;
    return [src](const QRect& canvasRect) -> QImage {
      if (canvasRect.isEmpty()) {
        return {};
      }
      const QRect overlap = canvasRect.intersected(src.rect());
      if (overlap == canvasRect) {
        return src.copy(overlap);
      }
      QImage out(canvasRect.size(), QImage::Format_ARGB32_Premultiplied);
      out.fill(Qt::transparent);
      if (!overlap.isEmpty()) {
        QPainter p(&out);
        p.drawImage(overlap.topLeft() - canvasRect.topLeft(), src, overlap);
      }
      return out;
    };
  }
  return makeTargetRegionReader();
}

void PaintingCanvas::syncRenderView(bool interactiveMotion) {
  syncScrollBarsFromCamera();

  if (gpuSurface_) {
    const ArtboardRect artboard = currentArtboardRect();
    const QPointF origin(gpuSurface_->x(), gpuSurface_->y());
    ArtboardRect localArt = artboard;
    localArt.x -= origin.x();
    localArt.y -= origin.y();

    const bool showUnderlay =
        ((cloneStampActive_ && cloneEngine_.options().sampleMode == CloneSampleMode::AllLayers) ||
         (spotHealingActive_ && spotEngine_.options().sampleAllLayers)) &&
        !underlayImage_.isNull();
    gpuSurface_->setViewState(
        localArt,
        camera_.scale,
        displayWidth(),
        displayHeight(),
        showUnderlay,
        cloneEngine_.isStrokeActive());
    const bool liveLayerDrag =
        moveDragging_ && !moveDuplicateDrag_ && moveFloatingImage_.isNull() &&
        committedFloatingImage_.isNull();
    const QPointF gpuLayerOffset =
        QPointF(layerOffset_) + (liveLayerDrag ? moveDragOffsetImg_ : QPointF{});
    gpuSurface_->setActiveLayerOffset(gpuLayerOffset);
    gpuSurface_->setMarchingAntsState(
        selectionDragOffsetImg_, marchingAntsPhase_, !colorRangePreviewImage_.isNull());
    if (cursorOverlay_) {
      cursorOverlay_->setOverlayData(
          hasContent(),
          localArt,
          camera_.scale,
          displayWidth(),
          displayHeight(),
          buildOverlayState(artboard, origin));
    }
    return;
  }

  // CPU fallback backend: progressive 2-stage zoom/pan for 60 FPS responsiveness
  if (interactiveMotion && camera_.scale < kPixelatedZoomThreshold &&
      !cloneEngine_.isStrokeActive()) {
    cpuInteractivePreview_ = true;
    cpuRefineTimer_->start();
  } else {
    cpuInteractivePreview_ = false;
    cpuRefineTimer_->stop();
  }
  update();
}

void PaintingCanvas::syncCursorOverlayOnly() {
  if (gpuSurface_ && cursorOverlay_) {
    gpuSurface_->setMarchingAntsState(
        selectionDragOffsetImg_, marchingAntsPhase_, !colorRangePreviewImage_.isNull());
    const ArtboardRect artboard = currentArtboardRect();
    const QPointF origin(gpuSurface_->x(), gpuSurface_->y());
    ArtboardRect localArt = artboard;
    localArt.x -= origin.x();
    localArt.y -= origin.y();
    cursorOverlay_->setOverlayData(
        hasContent(),
        localArt,
        camera_.scale,
        displayWidth(),
        displayHeight(),
        buildOverlayState(artboard, origin));
    return;
  }
  update();
}

void PaintingCanvas::invalidateViewportCache() {
  viewportCacheValid_ = false;
  cachedSurfacePtr_ = nullptr;
}

void PaintingCanvas::invalidateCpuAntsCache() {
  cpuAntsCacheValid_ = false;
  cpuAntsMaskPtr_ = nullptr;
  cpuAntsEdgeCoords_.clear();
  cpuAntsRenderedPhase_ = -1;
}

void PaintingCanvas::ensureCpuAntsOverlay(
    const ArtboardRect& artboard,
    const QRectF& visibleArt) {
  if (!selectionMask_ || selectionMask_->isEmpty() || !selectionMask_->hasVisibleContour() ||
      artboard.width <= 0.0 || artboard.height <= 0.0 || visibleArt.isEmpty()) {
    return;
  }

  const QRectF artRect(artboard.x, artboard.y, artboard.width, artboard.height);
  const int visW = std::max(1, static_cast<int>(std::ceil(visibleArt.width())));
  const int visH = std::max(1, static_cast<int>(std::ceil(visibleArt.height())));

  if (!cpuAntsCacheValid_ || cpuAntsMaskPtr_ != selectionMask_.get() ||
      cpuAntsArtboardRect_ != artRect || cpuAntsVisibleArt_ != visibleArt ||
      cpuAntsDragOffset_ != selectionDragOffsetImg_ || cpuAntsOverlay_.width() != visW ||
      cpuAntsOverlay_.height() != visH ||
      (selTransformActive_ && cpuAntsTransformRev_ != selTransformRevision_) ||
      (!selTransformActive_ && cpuAntsTransformRev_ != 0)) {
    cpuAntsMaskPtr_ = selectionMask_.get();
    cpuAntsArtboardRect_ = artRect;
    cpuAntsVisibleArt_ = visibleArt;
    cpuAntsDragOffset_ = selectionDragOffsetImg_;
    cpuAntsTransformRev_ = selTransformActive_ ? selTransformRevision_ : 0;
    cpuAntsEdgeCoords_.clear();

    const QImage& maskImg = selectionMask_->alphaImage();
    const int maskW = maskImg.width();
    const int maskH = maskImg.height();
    const int canvasW = std::max(1, displayWidth());
    const int canvasH = std::max(1, displayHeight());
    const double imgPerPxX = static_cast<double>(canvasW) / artboard.width;
    const double imgPerPxY = static_cast<double>(canvasH) / artboard.height;
    const int paddedW = visW + 2;

    if (selTransformActive_) {
      const double visImgOrigX = (visibleArt.left() - artboard.x) * imgPerPxX;
      const double visImgOrigY = (visibleArt.top() - artboard.y) * imgPerPxY;
      const double m11 = selTransformInvH_.m11();
      const double m12 = selTransformInvH_.m12();
      const double m13 = selTransformInvH_.m13();
      const double m21 = selTransformInvH_.m21();
      const double m22 = selTransformInvH_.m22();
      const double m23 = selTransformInvH_.m23();
      const double m31 = selTransformInvH_.m31();
      const double m32 = selTransformInvH_.m32();
      const double m33 = selTransformInvH_.m33();
      const double wSign = selTransformWSign_;
      const QRect b = selectionMask_->bounds();
      const double bMinX = static_cast<double>(b.left());
      const double bMaxX = static_cast<double>(b.left() + b.width());
      const double bMinY = static_cast<double>(b.top());
      const double bMaxY = static_cast<double>(b.top() + b.height());
      const double origX = static_cast<double>(selectionMask_->origin().x());
      const double origY = static_cast<double>(selectionMask_->origin().y());

      auto fillTransformRow = [&](int y, std::vector<std::uint8_t>& outRow) {
        const double cy = visImgOrigY + (y + 0.5) * imgPerPxY;
        const double startCx = visImgOrigX - 0.5 * imgPerPxX;
        const double dx11 = m11 * imgPerPxX;
        const double dx12 = m12 * imgPerPxX;
        const double dx13 = m13 * imgPerPxX;
        double hx = m11 * startCx + m21 * cy + m31;
        double hy = m12 * startCx + m22 * cy + m32;
        double hw = m13 * startCx + m23 * cy + m33;
        for (int px = 0; px < paddedW; ++px) {
          std::uint8_t inside = 0;
          if (hw * wSign > 1e-5) {
            const double invW = 1.0 / hw;
            const double u = hx * invW;
            const double v = hy * invW;
            if (u >= bMinX && u <= bMaxX && v >= bMinY && v <= bMaxY) {
              const int ix = static_cast<int>(std::floor(u - origX));
              const int iy = static_cast<int>(std::floor(v - origY));
              if (ix >= 0 && ix < maskW && iy >= 0 && iy < maskH &&
                  maskImg.constScanLine(iy)[ix] >= 128) {
                inside = 1;
              }
            }
          }
          outRow[static_cast<std::size_t>(px)] = inside;
          hx += dx11;
          hy += dx12;
          hw += dx13;
        }
      };

      std::vector<std::uint8_t> rowPrev(static_cast<std::size_t>(paddedW), 0);
      std::vector<std::uint8_t> rowCur(static_cast<std::size_t>(paddedW), 0);
      std::vector<std::uint8_t> rowNext(static_cast<std::size_t>(paddedW), 0);
      fillTransformRow(-1, rowPrev);
      fillTransformRow(0, rowCur);
      for (int y = 0; y < visH; ++y) {
        fillTransformRow(y + 1, rowNext);
        for (int x = 0; x < visW; ++x) {
          const std::size_t ux = static_cast<std::size_t>(x + 1);
          if (!rowCur[ux]) {
            continue;
          }
          if (!rowCur[ux - 1] || !rowCur[ux + 1] || !rowPrev[ux] || !rowNext[ux]) {
            cpuAntsEdgeCoords_.push_back(
                (static_cast<std::uint32_t>(y) << 16) | static_cast<std::uint32_t>(x));
          }
        }
        rowPrev.swap(rowCur);
        rowCur.swap(rowNext);
      }
    } else {
      const double totalOffX = selectionMask_->origin().x() + selectionDragOffsetImg_.x();
      const double totalOffY = selectionMask_->origin().y() + selectionDragOffsetImg_.y();
      const double originX = (visibleArt.left() - artboard.x) * imgPerPxX - totalOffX;
      const double originY = (visibleArt.top() - artboard.y) * imgPerPxY - totalOffY;

      std::vector<int> xMap(static_cast<std::size_t>(paddedW));
      for (int px = 0; px < paddedW; ++px) {
        xMap[static_cast<std::size_t>(px)] =
            static_cast<int>(std::floor(originX + (px - 0.5) * imgPerPxX));
      }

      auto fillRowBits = [&](int y, std::vector<std::uint8_t>& outRow) {
        const int iy = static_cast<int>(std::floor(originY + (y + 0.5) * imgPerPxY));
        if (iy < 0 || iy >= maskH) {
          std::fill(outRow.begin(), outRow.end(), 0);
          return;
        }
        const std::uint8_t* srcRow = maskImg.constScanLine(iy);
        for (int px = 0; px < paddedW; ++px) {
          const int ix = xMap[static_cast<std::size_t>(px)];
          outRow[static_cast<std::size_t>(px)] =
              (ix >= 0 && ix < maskW && srcRow[ix] >= 128) ? 1 : 0;
        }
      };

      std::vector<std::uint8_t> rowPrev(static_cast<std::size_t>(paddedW), 0);
      std::vector<std::uint8_t> rowCur(static_cast<std::size_t>(paddedW), 0);
      std::vector<std::uint8_t> rowNext(static_cast<std::size_t>(paddedW), 0);

      fillRowBits(-1, rowPrev);
      fillRowBits(0, rowCur);
      for (int y = 0; y < visH; ++y) {
        fillRowBits(y + 1, rowNext);
        for (int x = 0; x < visW; ++x) {
          const std::size_t ux = static_cast<std::size_t>(x + 1);
          if (!rowCur[ux]) {
            continue;
          }
          if (!rowCur[ux - 1] || !rowCur[ux + 1] || !rowPrev[ux] || !rowNext[ux]) {
            cpuAntsEdgeCoords_.push_back(
                (static_cast<std::uint32_t>(y) << 16) | static_cast<std::uint32_t>(x));
          }
        }
        rowPrev.swap(rowCur);
        rowCur.swap(rowNext);
      }
    }

    cpuAntsOverlay_ = QImage(visW, visH, QImage::Format_ARGB32_Premultiplied);
    cpuAntsOverlay_.fill(0);
    cpuAntsRenderedPhase_ = -1;
    cpuAntsCacheValid_ = true;
  }

  const int phaseInt = static_cast<int>(std::floor(marchingAntsPhase_)) & 7;
  if (cpuAntsRenderedPhase_ != phaseInt) {
    for (std::uint32_t packed : cpuAntsEdgeCoords_) {
      const int x = static_cast<int>(packed & 0xffffu);
      const int y = static_cast<int>(packed >> 16);
      const QRgb col = (((x + y + phaseInt) & 7) < 4) ? 0xffffffffu : 0xff000000u;
      reinterpret_cast<QRgb*>(cpuAntsOverlay_.scanLine(y))[x] = col;
    }
    cpuAntsRenderedPhase_ = phaseInt;
  }
}

void PaintingCanvas::ensureViewportCache(
    const ArtboardRect& artboard,
    const QRectF& visibleArt,
    double dpr) {
  const int physW = std::max(1, static_cast<int>(std::lround(visibleArt.width() * dpr)));
  const int physH = std::max(1, static_cast<int>(std::lround(visibleArt.height() * dpr)));
  const QRectF artRect(artboard.x, artboard.y, artboard.width, artboard.height);

  if (viewportCacheValid_ && cachedSurfacePtr_ == surface_.get() &&
      cachedArtboardRect_ == artRect && cachedVisibleArt_ == visibleArt &&
      std::abs(cachedDpr_ - dpr) < 1e-6 && viewportCache_.width() == physW &&
      viewportCache_.height() == physH) {
    return;
  }

  cachedSurfacePtr_ = surface_.get();
  cachedArtboardRect_ = artRect;
  cachedVisibleArt_ = visibleArt;
  cachedDpr_ = dpr;
  cachedMipIndex_ = 0;

  if (surface_ && surface_->isValid()) {
    cachedMipIndex_ = surface_->selectMipLevelIndex(artboard.width * dpr, artboard.height * dpr);
    const QImage& mip = surface_->mipLevel(cachedMipIndex_);

    const double srcX = (visibleArt.left() - artboard.x) / artboard.width * mip.width();
    const double srcY = (visibleArt.top() - artboard.y) / artboard.height * mip.height();
    const double srcW = visibleArt.width() / artboard.width * mip.width();
    const double srcH = visibleArt.height() / artboard.height * mip.height();

    viewportCache_ = resampleLanczos2(mip, QRectF(srcX, srcY, srcW, srcH), physW, physH);
    const DisplayColorLut& displayLut = systemDisplayColorLut();
    if (displayLut.isValid()) {
      displayLut.applyToPremulImage(viewportCache_);
    }
  } else {
    viewportCache_ = QImage(physW, physH, QImage::Format_ARGB32_Premultiplied);
    viewportCache_.fill(Qt::transparent);
  }

  viewportCache_.setDevicePixelRatio(dpr);
  viewportCacheValid_ = true;
}

void PaintingCanvas::updateViewportCacheForDirtyImageRect(const QRect& dirtyImgRect) {
  if (gpuSurface_ || dirtyImgRect.isEmpty() || !cloneEngine_.isStrokeActive() ||
      camera_.scale >= kPixelatedZoomThreshold) {
    return;
  }

  cpuInteractivePreview_ = false;
  cpuRefineTimer_->stop();

  const QRectF innerViewport(
      1.0, 1.0, std::max(0.0, viewportWidth() - 2.0), std::max(0.0, viewportHeight() - 2.0));
  const ArtboardRect artboard = currentArtboardRect();
  const QRectF artRect(artboard.x, artboard.y, artboard.width, artboard.height);
  const QRectF visibleArt = artRect.intersected(innerViewport);
  if (visibleArt.isEmpty()) {
    return;
  }

  const double dpr = std::max(1.0, devicePixelRatioF());
  ensureViewportCache(artboard, visibleArt, dpr);

  const int imgW = displayWidth();
  const int imgH = displayHeight();
  const int physW = viewportCache_.width();
  const int physH = viewportCache_.height();
  if (imgW <= 0 || imgH <= 0) {
    return;
  }

  // Map dirtyImgRect (Level-0 coordinates) into viewportCache_ physical pixel coordinates
  const double l0SrcX = (visibleArt.left() - artboard.x) / artboard.width * imgW;
  const double l0SrcY = (visibleArt.top() - artboard.y) / artboard.height * imgH;
  const double l0SrcW = visibleArt.width() / artboard.width * imgW;
  const double l0SrcH = visibleArt.height() / artboard.height * imgH;
  if (l0SrcW <= 0.0 || l0SrcH <= 0.0) {
    return;
  }

  const double pxPerImgX = physW / l0SrcW;
  const double pxPerImgY = physH / l0SrcH;

  constexpr int kDestPad = 3;
  const int dstX0 = static_cast<int>(std::floor((dirtyImgRect.left() - l0SrcX) * pxPerImgX)) - kDestPad;
  const int dstY0 = static_cast<int>(std::floor((dirtyImgRect.top() - l0SrcY) * pxPerImgY)) - kDestPad;
  const int dstX1 =
      static_cast<int>(std::ceil((dirtyImgRect.right() + 1 - l0SrcX) * pxPerImgX)) + kDestPad;
  const int dstY1 =
      static_cast<int>(std::ceil((dirtyImgRect.bottom() + 1 - l0SrcY) * pxPerImgY)) + kDestPad;

  const QRect destClip =
      QRect(dstX0, dstY0, dstX1 - dstX0 + 1, dstY1 - dstY0 + 1).intersected(viewportCache_.rect());
  if (destClip.isEmpty()) {
    return;
  }

  // Extract ONLY the padded L0 tile needed by the Lanczos-2 kernel (zero full-image copy!)
  const int factor = 1 << static_cast<int>(cachedMipIndex_);
  const int mipW = std::max(1, imgW / factor);
  const int mipH = std::max(1, imgH / factor);

  const double mipSrcX = (visibleArt.left() - artboard.x) / artboard.width * mipW;
  const double mipSrcY = (visibleArt.top() - artboard.y) / artboard.height * mipH;
  const double mipSrcW = visibleArt.width() / artboard.width * mipW;
  const double mipSrcH = visibleArt.height() / artboard.height * mipH;

  const double mipScaleX = physW / mipSrcW;
  const double mipScaleY = physH / mipSrcH;
  const int mipSupportX = static_cast<int>(std::ceil(2.0 / std::min(1.0, mipScaleX))) + 2;
  const int mipSupportY = static_cast<int>(std::ceil(2.0 / std::min(1.0, mipScaleY))) + 2;

  const int mipX0 = std::max(
      0, static_cast<int>(std::floor(mipSrcX + destClip.left() / mipScaleX)) - mipSupportX);
  const int mipY0 = std::max(
      0, static_cast<int>(std::floor(mipSrcY + destClip.top() / mipScaleY)) - mipSupportY);
  const int mipX1 = std::min(
      mipW - 1,
      static_cast<int>(std::ceil(mipSrcX + (destClip.right() + 1) / mipScaleX)) + mipSupportX);
  const int mipY1 = std::min(
      mipH - 1,
      static_cast<int>(std::ceil(mipSrcY + (destClip.bottom() + 1) / mipScaleY)) + mipSupportY);

  const int tileL0X = mipX0 * factor;
  const int tileL0Y = mipY0 * factor;
  const int tileL0W = std::min(imgW - tileL0X, (mipX1 - mipX0 + 1) * factor);
  const int tileL0H = std::min(imgH - tileL0Y, (mipY1 - mipY0 + 1) * factor);
  if (tileL0W <= 0 || tileL0H <= 0) {
    return;
  }

  QImage miniMip = cloneEngine_.extractRegion(QRect(tileL0X, tileL0Y, tileL0W, tileL0H));
  if (miniMip.isNull()) {
    return;
  }
  for (std::size_t step = 0; step < cachedMipIndex_; ++step) {
    miniMip = halveImageBox2x2(miniMip);
  }

  const QRectF shiftedSrc(mipSrcX - mipX0, mipSrcY - mipY0, mipSrcW, mipSrcH);
  resampleLanczos2Region(miniMip, shiftedSrc, viewportCache_, destClip);
}

void PaintingCanvas::finishActiveStrokeAndCommit() {
  if (!cloneEngine_.isStrokeActive()) {
    return;
  }
  const bool isTiled = (surface_ && surface_->isTiled());
  const QRect bounds = cloneEngine_.strokeDirtyBounds();
  CloneStrokePatch patch;
  if (static_cast<std::int64_t>(bounds.width()) * bounds.height() > 1024LL * 1024) {
    TaskProgressConfig cfg;
    cfg.title = QStringLiteral("仿制图章");
    cfg.item = QStringLiteral("正在合成笔触修改区域");
    cfg.initialStage = QStringLiteral("正在提取修改像素...");
    cfg.initialFraction = -1.0;
    cfg.showDelayMs = 120;
    runTaskWithProgress(this, cfg, [&](const TaskProgressCallback&) {
      patch = cloneEngine_.endStrokePatch();
    });
  } else {
    patch = cloneEngine_.endStrokePatch();
  }

  // Keep the live stroke overlay visible WHILE commitLayerPatch runs on the worker thread
  // so nested progress-loop repaints never flash back to the pre-stroke surface!
  if (patch.isValid()) {
    if (isTiled) {
      if (gpuSurface_) {
        gpuSurface_->setLiveStrokeOverlay(patch.dirtyRect, patch.patchedRegion);
      } else {
        cpuPendingCommitRect_ = patch.dirtyRect;
        cpuPendingCommitImage_ = patch.patchedRegion;
      }
    }
    committingStrokePatch_ = !isTiled;
    emit cloneStrokePatchCommitted(patch);
    committingStrokePatch_ = false;
  }

  cpuPendingCommitRect_ = QRect();
  cpuPendingCommitImage_ = {};
  if (gpuSurface_) {
    gpuSurface_->clearLiveStrokeOverlay();
  }
  syncRenderView(false);
}

void PaintingCanvas::cancelActiveLassoInteraction() {
  const bool hadActivity = lassoDrawing_ || lassoMoving_ || lassoPendingMove_;
  lassoDrawing_ = false;
  lassoDragMoved_ = false;
  lassoPendingMove_ = false;
  lassoMoving_ = false;
  selectionDragOffsetImg_ = {};
  lassoLivePoints_.clear();
  if (hadActivity) {
    syncCursorOverlayOnly();
  }
}

void PaintingCanvas::cancelActiveMoveInteraction() {
  const bool hadActivity = moveDragging_ || !moveFloatingImage_.isNull() || moveUsedGpuCutPatch_;
  const bool needRestoreGpu = moveUsedGpuCutPatch_;
  moveDragging_ = false;
  moveDuplicateDrag_ = false;
  moveUsedGpuCutPatch_ = false;
  moveDragOffsetImg_ = {};
  selectionDragOffsetImg_ = {};
  moveFloatingRectImg_ = QRect();
  moveFloatingImage_ = {};
  moveCutBaseRectImg_ = QRect();
  moveCutBasePatch_ = {};
  if (gpuSurface_) {
    gpuSurface_->setActiveLayerOffset(QPointF(layerOffset_));
    if (needRestoreGpu && surface_ && surface_->isValid()) {
      gpuSurface_->setSurface(surface_);
    }
  }
  if (hadActivity) {
    invalidateCpuAntsCache();
    syncRenderView(false);
  }
}

void PaintingCanvas::updateMarchingAntsTimer() {
  if (!marchingAntsTimer_) {
    return;
  }
  const bool shouldRun = hasContent() && selectionMask_ != nullptr && !selectionMask_->isEmpty() &&
                         selectionMask_->hasVisibleContour();
  if (shouldRun) {
    if (!marchingAntsTimer_->isActive()) {
      marchingAntsTimer_->start();
    }
  } else if (marchingAntsTimer_->isActive()) {
    marchingAntsTimer_->stop();
  }
}

LassoSelectionMode PaintingCanvas::effectiveLassoMode() const {
  if (shiftHeld_ && altHeld_) {
    return LassoSelectionMode::Intersect;
  }
  if (shiftHeld_) {
    return LassoSelectionMode::Add;
  }
  if (altHeld_) {
    return LassoSelectionMode::Subtract;
  }
  return lassoOptions_.mode;
}

ColorRangeEyedropperMode PaintingCanvas::effectiveEyedropperMode() const {
  if (shiftHeld_) {
    return ColorRangeEyedropperMode::Add;
  }
  if (altHeld_) {
    return ColorRangeEyedropperMode::Subtract;
  }
  return colorRangeEyedropperMode_;
}

void PaintingCanvas::setSurface(std::shared_ptr<const ImageSurface> surface, bool preserveCamera) {
  if (surface_ == surface && blankWidth_ == 0 && blankHeight_ == 0 && preserveCamera) {
    return;
  }
  const int prevW = displayWidth();
  const int prevH = displayHeight();
  const int nextCanvasW = (preserveCamera && canvasOverrideWidth_ > 0)
                              ? canvasOverrideWidth_
                              : (surface && surface->isValid() ? surface->displayWidth() : 0);
  const int nextCanvasH = (preserveCamera && canvasOverrideHeight_ > 0)
                              ? canvasOverrideHeight_
                              : (surface && surface->isValid() ? surface->displayHeight() : 0);
  const bool sameDims =
      prevW > 0 && prevH > 0 && prevW == nextCanvasW && prevH == nextCanvasH;
  const bool canKeepIncrementalCache =
      committingStrokePatch_ && sameDims && layerOffset_.isNull() &&
      committedFloatingImage_.isNull() && surface && surface->isValid() &&
      surface->displayWidth() == nextCanvasW && surface->displayHeight() == nextCanvasH;

  surface_ = std::move(surface);
  blankWidth_ = 0;
  blankHeight_ = 0;
  if (!preserveCamera) {
    canvasOverrideWidth_ = 0;
    canvasOverrideHeight_ = 0;
    layerOffset_ = QPoint(0, 0);
    committedFloatingImage_ = {};
    committedFloatingRectImg_ = QRect();
  }
  panning_ = false;

  if (hasContent()) {
    if (!preserveCamera || !sameDims || camera_.isFitted) {
      camera_ = computeFitCamera(width(), height(), displayWidth(), displayHeight());
    }
  } else {
    camera_ = ViewportCamera{};
  }

  if (gpuSurface_) {
    if (canKeepIncrementalCache) {
      gpuSurface_->adoptCommittedSurface(surface_);
    } else {
      gpuSurface_->setSurface(surface_);
    }
  } else {
    // On CPU fallback, keep the already-patched Lanczos-2 viewportCache_ when committing a stroke!
    if (canKeepIncrementalCache && viewportCacheValid_) {
      cachedSurfacePtr_ = surface_.get();
    } else {
      invalidateViewportCache();
    }
  }

  updateStatusOverlay();
  updateCursorShape();
  syncRenderView(false);
}

void PaintingCanvas::setLayerGeometry(
    int canvasW,
    int canvasH,
    const QPoint& layerOffset) {
  const bool dimsChanged =
      (canvasOverrideWidth_ != canvasW || canvasOverrideHeight_ != canvasH);
  const bool offsetChanged = (layerOffset_ != layerOffset);
  if (!dimsChanged && !offsetChanged) {
    return;
  }
  canvasOverrideWidth_ = std::max(0, canvasW);
  canvasOverrideHeight_ = std::max(0, canvasH);
  layerOffset_ = layerOffset;
  if (dimsChanged && hasContent() && camera_.isFitted) {
    camera_ = computeFitCamera(width(), height(), displayWidth(), displayHeight());
  }
  if (!gpuSurface_) {
    invalidateViewportCache();
    invalidateCpuAntsCache();
  }
  updateStatusOverlay();
  syncRenderView(false);
}

void PaintingCanvas::setCommittedFloatingSelection(
    QImage floatingPixels,
    const QRect& floatingRectImg) {
  committedFloatingImage_ = std::move(floatingPixels);
  committedFloatingRectImg_ = floatingRectImg;
  syncCursorOverlayOnly();
}

void PaintingCanvas::setBlankCanvas(int blankW, int blankH, bool preserveCamera) {
  const int clampedW = std::max(0, blankW);
  const int clampedH = std::max(0, blankH);
  if (!surface_ && blankWidth_ == clampedW && blankHeight_ == clampedH && preserveCamera) {
    return;
  }
  const int prevW = displayWidth();
  const int prevH = displayHeight();
  surface_.reset();
  canvasOverrideWidth_ = 0;
  canvasOverrideHeight_ = 0;
  layerOffset_ = QPoint(0, 0);
  committedFloatingImage_ = {};
  committedFloatingRectImg_ = QRect();
  blankWidth_ = clampedW;
  blankHeight_ = clampedH;
  panning_ = false;
  invalidateViewportCache();
  if (hasContent()) {
    if (!preserveCamera || prevW != displayWidth() || prevH != displayHeight() || camera_.isFitted) {
      camera_ = computeFitCamera(width(), height(), displayWidth(), displayHeight());
    }
  } else {
    camera_ = ViewportCamera{};
  }

  if (gpuSurface_) {
    gpuSurface_->setBlankCanvas(blankWidth_, blankHeight_);
  }

  updateStatusOverlay();
  updateCursorShape();
  syncRenderView(false);
}

void PaintingCanvas::clearCanvas() {
  surface_.reset();
  selectionMask_.reset();
  cancelActiveLassoInteraction();
  cancelActiveMoveInteraction();
  spotEngine_.cancelStroke();
  canvasOverrideWidth_ = 0;
  canvasOverrideHeight_ = 0;
  layerOffset_ = QPoint(0, 0);
  committedFloatingImage_ = {};
  committedFloatingRectImg_ = QRect();
  blankWidth_ = 0;
  blankHeight_ = 0;
  underlayImage_ = {};
  cloneSourceImage_ = {};
  panning_ = false;
  invalidateViewportCache();
  invalidateCpuAntsCache();
  camera_ = ViewportCamera{};
  if (gpuSurface_) {
    gpuSurface_->clearCanvas();
  }
  updateMarchingAntsTimer();
  updateStatusOverlay();
  updateCursorShape();
  syncRenderView(false);
}

void PaintingCanvas::setCloneStampActive(bool active) {
  if (cloneStampActive_ == active) {
    return;
  }
  if (!active && cloneEngine_.isStrokeActive()) {
    finishActiveStrokeAndCommit();
  }
  cloneStampActive_ = active;
  altHeld_ = false;
  updateCursorShape();
  syncRenderView(false);
}

void PaintingCanvas::setCloneStampOptions(const CloneStampUiOptions& options) {
  cloneEngine_.setOptions(options);
  syncRenderView(false);
}

void PaintingCanvas::setCloneSources(QImage sampleSource, QImage underlayImage) {
  const bool underlayChanged =
      (underlayImage_.isNull() != underlayImage.isNull()) ||
      (!underlayImage.isNull() && underlayImage_.cacheKey() != underlayImage.cacheKey());
  cloneSourceImage_ = std::move(sampleSource);
  underlayImage_ = std::move(underlayImage);
  if (gpuSurface_ && underlayChanged) {
    gpuSurface_->setUnderlayImage(underlayImage_);
  }
  syncRenderView(false);
}

void PaintingCanvas::setCloneSourceReader(PixelRegionReader reader) {
  cloneSourceReader_ = std::move(reader);
}

void PaintingCanvas::clearCloneSample() {
  cloneEngine_.clearSample();
  emit cloneSamplePointChanged(std::nullopt);
  syncCursorOverlayOnly();
}

void PaintingCanvas::setLassoActive(bool active) {
  if (lassoActive_ == active) {
    return;
  }
  if (!active) {
    cancelActiveLassoInteraction();
  }
  lassoActive_ = active;
  altHeld_ = false;
  shiftHeld_ = false;
  updateCursorShape();
  syncCursorOverlayOnly();
}

void PaintingCanvas::setLassoOptions(const LassoUiOptions& options) {
  lassoOptions_ = options;
  lassoOptions_.featherPx = clampLassoFeatherPx(lassoOptions_.featherPx);
  syncCursorOverlayOnly();
}

void PaintingCanvas::setSelectionMask(std::shared_ptr<const SelectionMask> selectionMask) {
  selectionMask_ = std::move(selectionMask);
  if (selTransformActive_) {
    cancelSelectionTransform();
  }
  cancelActiveLassoInteraction();
  invalidateCpuAntsCache();
  if (gpuSurface_) {
    gpuSurface_->setSelectionMask(selectionMask_);
    gpuSurface_->setMarchingAntsState(
        selectionDragOffsetImg_, marchingAntsPhase_, !colorRangePreviewImage_.isNull());
  }
  updateMarchingAntsTimer();
  syncCursorOverlayOnly();
}

void PaintingCanvas::beginSelectionTransform(SelectionTransformMode mode) {
  if (!hasContent() || !selectionMask_ || selectionMask_->isEmpty()) {
    return;
  }
  cancelActiveLassoInteraction();
  cancelActiveMoveInteraction();
  spotEngine_.cancelStroke();

  if (!selTransformActive_) {
    const QRect b = selectionMask_->bounds();
    if (b.isEmpty()) {
      return;
    }
    selTransformSrcQuadImg_ = {
        QPointF(b.left(), b.top()),
        QPointF(b.left() + b.width(), b.top()),
        QPointF(b.left() + b.width(), b.top() + b.height()),
        QPointF(b.left(), b.top() + b.height()),
    };
    selTransformQuadImg_ = selTransformSrcQuadImg_;
    selTransformActive_ = true;
  }

  selTransformMode_ = mode;
  selTransformDragging_ = false;
  selTransformActiveHandle_ = -1;
  selTransformHoverHandle_ = -1;
  selTransformHudText_.clear();
  recomputeSelectionTransformHomography();
  setFocus(Qt::OtherFocusReason);
  updateCursorShape();
  syncCursorOverlayOnly();
}

void PaintingCanvas::setSelectionTransformMode(SelectionTransformMode mode) {
  if (selTransformMode_ == mode) {
    return;
  }
  selTransformMode_ = mode;
  if (selTransformActive_) {
    updateCursorShape();
    syncCursorOverlayOnly();
  }
}

void PaintingCanvas::flipSelectionTransformHorizontal() {
  if (!selTransformActive_) {
    return;
  }
  std::swap(selTransformQuadImg_[0], selTransformQuadImg_[1]);
  std::swap(selTransformQuadImg_[3], selTransformQuadImg_[2]);
  recomputeSelectionTransformHomography();
  syncCursorOverlayOnly();
}

void PaintingCanvas::flipSelectionTransformVertical() {
  if (!selTransformActive_) {
    return;
  }
  std::swap(selTransformQuadImg_[0], selTransformQuadImg_[3]);
  std::swap(selTransformQuadImg_[1], selTransformQuadImg_[2]);
  recomputeSelectionTransformHomography();
  syncCursorOverlayOnly();
}

void PaintingCanvas::rotateSelectionTransform90(bool clockwise) {
  if (!selTransformActive_) {
    return;
  }
  const QPointF pivot = selTransformPivotImg_;
  for (QPointF& pt : selTransformQuadImg_) {
    const QPointF rel = pt - pivot;
    pt = clockwise ? QPointF(pivot.x() - rel.y(), pivot.y() + rel.x())
                   : QPointF(pivot.x() + rel.y(), pivot.y() - rel.x());
  }
  recomputeSelectionTransformHomography();
  syncCursorOverlayOnly();
}

void PaintingCanvas::resetSelectionTransform() {
  if (!selTransformActive_) {
    return;
  }
  selTransformQuadImg_ = selTransformSrcQuadImg_;
  selTransformDragging_ = false;
  selTransformActiveHandle_ = -1;
  selTransformHudText_.clear();
  recomputeSelectionTransformHomography();
  updateCursorShape();
  syncCursorOverlayOnly();
}

void PaintingCanvas::commitSelectionTransform() {
  if (!selTransformActive_) {
    return;
  }
  const std::array<QPointF, 4> finalQuad = selTransformQuadImg_;
  selTransformActive_ = false;
  selTransformDragging_ = false;
  selTransformActiveHandle_ = -1;
  selTransformHoverHandle_ = -1;
  selTransformHudText_.clear();
  if (gpuSurface_) {
    gpuSurface_->setSelectionTransformInverse(false, QTransform{}, 1.0);
  }
  invalidateCpuAntsCache();
  updateCursorShape();
  emit selectionTransformCommitted(finalQuad);
  syncCursorOverlayOnly();
}

void PaintingCanvas::cancelSelectionTransform() {
  if (!selTransformActive_) {
    return;
  }
  selTransformActive_ = false;
  selTransformDragging_ = false;
  selTransformActiveHandle_ = -1;
  selTransformHoverHandle_ = -1;
  selTransformHudText_.clear();
  if (gpuSurface_) {
    gpuSurface_->setSelectionTransformInverse(false, QTransform{}, 1.0);
  }
  invalidateCpuAntsCache();
  updateCursorShape();
  emit selectionTransformCancelled();
  syncCursorOverlayOnly();
}

void PaintingCanvas::recomputeSelectionTransformHomography() {
  QPolygonF srcPoly;
  QPolygonF dstPoly;
  srcPoly.reserve(4);
  dstPoly.reserve(4);
  for (std::size_t i = 0; i < 4; ++i) {
    srcPoly.push_back(selTransformSrcQuadImg_[i]);
    dstPoly.push_back(selTransformQuadImg_[i]);
  }

  QTransform invH;
  if (QTransform::quadToQuad(dstPoly, srcPoly, invH)) {
    selTransformInvH_ = invH;
  } else {
    selTransformInvH_ = QTransform();
  }

  const QPointF dstAvg =
      (selTransformQuadImg_[0] + selTransformQuadImg_[1] + selTransformQuadImg_[2] +
       selTransformQuadImg_[3]) *
      0.25;
  const double wCenter =
      selTransformInvH_.m13() * dstAvg.x() + selTransformInvH_.m23() * dstAvg.y() +
      selTransformInvH_.m33();
  selTransformWSign_ = (wCenter >= 0.0) ? 1.0 : -1.0;

  // Projective center of the original bounding box (authentic Photoshop perspective pivot)
  const QPointF srcCenter =
      (selTransformSrcQuadImg_[0] + selTransformSrcQuadImg_[2]) * 0.5;
  QTransform fwdH;
  if (QTransform::quadToQuad(srcPoly, dstPoly, fwdH)) {
    const double fw =
        fwdH.m13() * srcCenter.x() + fwdH.m23() * srcCenter.y() + fwdH.m33();
    if (std::abs(fw) > 1e-5) {
      selTransformPivotImg_ = fwdH.map(srcCenter);
    } else {
      selTransformPivotImg_ = dstAvg;
    }
  } else {
    selTransformPivotImg_ = dstAvg;
  }

  ++selTransformRevision_;
  if (gpuSurface_) {
    gpuSurface_->setSelectionTransformInverse(true, selTransformInvH_, selTransformWSign_);
  } else {
    invalidateCpuAntsCache();
  }
}

int PaintingCanvas::hitTestSelectionTransform(
    const QPointF& vpPos,
    const ArtboardRect& artboard) const {
  if (!selTransformActive_ || displayWidth() <= 0 || displayHeight() <= 0 ||
      artboard.width <= 0.0 || artboard.height <= 0.0) {
    return -1;
  }
  auto imgToVp = [&](const QPointF& pt) -> QPointF {
    return {
        artboard.x + (pt.x() / displayWidth()) * artboard.width,
        artboard.y + (pt.y() / displayHeight()) * artboard.height,
    };
  };

  std::array<QPointF, 4> c;
  for (std::size_t i = 0; i < 4; ++i) {
    c[i] = imgToVp(selTransformQuadImg_[i]);
  }
  const std::array<QPointF, 8> handles = {
      c[0],
      c[1],
      c[2],
      c[3],
      (c[0] + c[1]) * 0.5,
      (c[1] + c[2]) * 0.5,
      (c[2] + c[3]) * 0.5,
      (c[3] + c[0]) * 0.5,
  };

  constexpr double kHandleHitRadius = 9.5;
  double bestDist = kHandleHitRadius;
  int bestHandle = -1;
  for (int i = 0; i < 8; ++i) {
    const double d = std::hypot(
        vpPos.x() - handles[static_cast<std::size_t>(i)].x(),
        vpPos.y() - handles[static_cast<std::size_t>(i)].y());
    if (d <= bestDist) {
      bestDist = d;
      bestHandle = i;
    }
  }
  if (bestHandle >= 0) {
    return bestHandle;
  }

  QPolygonF quadPoly;
  quadPoly.reserve(4);
  for (const QPointF& pt : c) {
    quadPoly.push_back(pt);
  }
  if (quadPoly.containsPoint(vpPos, Qt::OddEvenFill)) {
    return 8;  // Inside quad -> translate
  }
  return 9;  // Outside quad -> rotate
}

void PaintingCanvas::applySelectionTransformDrag(const QPointF& curImg) {
  const int h = selTransformActiveHandle_;
  if (h < 0) {
    return;
  }

  std::array<QPointF, 4> candidate = selTransformDragStartQuad_;
  QPointF delta = curImg - selTransformPressImg_;
  const bool useDistort =
      (selTransformMode_ == SelectionTransformMode::Distort) || ctrlHeld_;

  if (h >= 0 && h <= 3) {
    if (useDistort) {
      if (shiftHeld_) {
        delta = snapMoveDelta45(delta);
      }
      candidate[static_cast<std::size_t>(h)] += delta;
      if (altHeld_) {
        candidate[static_cast<std::size_t>((h + 2) % 4)] -= delta;
      }
      selTransformHudText_ = QStringLiteral("扭曲  ΔX %1  ΔY %2")
                                 .arg(static_cast<int>(std::lround(delta.x())))
                                 .arg(static_cast<int>(std::lround(delta.y())));
    } else {
      const QPointF anchor = altHeld_
                                 ? selTransformDragStartPivot_
                                 : selTransformDragStartQuad_[static_cast<std::size_t>((h + 2) % 4)];
      const QPointF startVec = selTransformDragStartQuad_[static_cast<std::size_t>(h)] - anchor;
      const QPointF curVec = curImg - anchor;
      double sx = (std::abs(startVec.x()) > 1e-4) ? (curVec.x() / startVec.x()) : 1.0;
      double sy = (std::abs(startVec.y()) > 1e-4) ? (curVec.y() / startVec.y()) : 1.0;
      if (!shiftHeld_) {
        const double uniform = (std::abs(sx - 1.0) >= std::abs(sy - 1.0)) ? sx : sy;
        sx = uniform;
        sy = uniform;
      }
      if (std::abs(sx) < 0.02) sx = (sx < 0.0) ? -0.02 : 0.02;
      if (std::abs(sy) < 0.02) sy = (sy < 0.0) ? -0.02 : 0.02;
      for (std::size_t i = 0; i < 4; ++i) {
        const QPointF rel = selTransformDragStartQuad_[i] - anchor;
        candidate[i] = QPointF(anchor.x() + rel.x() * sx, anchor.y() + rel.y() * sy);
      }
      selTransformHudText_ = QStringLiteral("缩放  %1% × %2%")
                                 .arg(static_cast<int>(std::lround(std::abs(sx) * 100.0)))
                                 .arg(static_cast<int>(std::lround(std::abs(sy) * 100.0)));
    }
  } else if (h >= 4 && h <= 7) {
    static constexpr std::array<std::pair<int, int>, 4> kEdgeCorners = {
        {{0, 1}, {1, 2}, {2, 3}, {3, 0}},
    };
    const auto [cA, cB] = kEdgeCorners[static_cast<std::size_t>(h - 4)];
    const int oppA = (cA + 2) % 4;
    const int oppB = (cB + 2) % 4;
    if (useDistort) {
      if (shiftHeld_) {
        delta = snapMoveDelta45(delta);
      }
      candidate[static_cast<std::size_t>(cA)] += delta;
      candidate[static_cast<std::size_t>(cB)] += delta;
      if (altHeld_) {
        candidate[static_cast<std::size_t>(oppA)] -= delta;
        candidate[static_cast<std::size_t>(oppB)] -= delta;
      }
      selTransformHudText_ = QStringLiteral("扭曲  ΔX %1  ΔY %2")
                                 .arg(static_cast<int>(std::lround(delta.x())))
                                 .arg(static_cast<int>(std::lround(delta.y())));
    } else {
      const QPointF midCur =
          (selTransformDragStartQuad_[static_cast<std::size_t>(cA)] +
           selTransformDragStartQuad_[static_cast<std::size_t>(cB)]) *
          0.5;
      const QPointF midOpp =
          (selTransformDragStartQuad_[static_cast<std::size_t>(oppA)] +
           selTransformDragStartQuad_[static_cast<std::size_t>(oppB)]) *
          0.5;
      const QPointF anchor = altHeld_ ? selTransformDragStartPivot_ : midOpp;
      const QPointF axis = midCur - anchor;
      const double axisLenSq = axis.x() * axis.x() + axis.y() * axis.y();
      if (axisLenSq > 1e-4) {
        const double proj =
            ((curImg.x() - anchor.x()) * axis.x() + (curImg.y() - anchor.y()) * axis.y()) /
            axisLenSq;
        const double factor = (std::abs(proj) < 0.02) ? ((proj < 0.0) ? -0.02 : 0.02) : proj;
        const double invLen = 1.0 / std::sqrt(axisLenSq);
        const QPointF unitAxis(axis.x() * invLen, axis.y() * invLen);
        for (std::size_t i = 0; i < 4; ++i) {
          const QPointF rel = selTransformDragStartQuad_[i] - anchor;
          const double comp = rel.x() * unitAxis.x() + rel.y() * unitAxis.y();
          candidate[i] = selTransformDragStartQuad_[i] + unitAxis * (comp * (factor - 1.0));
        }
        selTransformHudText_ = QStringLiteral("缩放  %1%")
                                   .arg(static_cast<int>(std::lround(std::abs(factor) * 100.0)));
      }
    }
  } else if (h == 8) {
    if (shiftHeld_) {
      delta = snapMoveDelta45(delta);
    }
    for (QPointF& pt : candidate) {
      pt += delta;
    }
    selTransformHudText_ = QStringLiteral("移动  ΔX %1  ΔY %2")
                               .arg(static_cast<int>(std::lround(delta.x())))
                               .arg(static_cast<int>(std::lround(delta.y())));
  } else if (h == 9) {
    const QPointF pivot = selTransformDragStartPivot_;
    const QPointF v0 = selTransformPressImg_ - pivot;
    const QPointF v1 = curImg - pivot;
    double angle = std::atan2(v1.y(), v1.x()) - std::atan2(v0.y(), v0.x());
    if (shiftHeld_) {
      constexpr double kStep = 3.14159265358979323846 / 12.0;  // 15 deg
      angle = std::round(angle / kStep) * kStep;
    }
    const double cosA = std::cos(angle);
    const double sinA = std::sin(angle);
    for (std::size_t i = 0; i < 4; ++i) {
      const QPointF rel = selTransformDragStartQuad_[i] - pivot;
      candidate[i] = QPointF(
          pivot.x() + rel.x() * cosA - rel.y() * sinA,
          pivot.y() + rel.x() * sinA + rel.y() * cosA);
    }
    double deg = angle * (180.0 / 3.14159265358979323846);
    while (deg > 180.0) deg -= 360.0;
    while (deg < -180.0) deg += 360.0;
    selTransformHudText_ = QStringLiteral("旋转  %1°").arg(deg, 0, 'f', 1);
  }

  // Reject singular / collinear degenerate quad
  QPolygonF srcPoly;
  QPolygonF dstPoly;
  srcPoly.reserve(4);
  dstPoly.reserve(4);
  for (std::size_t i = 0; i < 4; ++i) {
    srcPoly.push_back(selTransformSrcQuadImg_[i]);
    dstPoly.push_back(candidate[i]);
  }
  QTransform testInv;
  if (!QTransform::quadToQuad(dstPoly, srcPoly, testInv)) {
    return;
  }

  selTransformQuadImg_ = candidate;
  recomputeSelectionTransformHomography();
}

void PaintingCanvas::setSpotHealingActive(bool active) {
  if (spotHealingActive_ == active) {
    return;
  }
  if (!active && spotEngine_.isStrokeActive()) {
    spotEngine_.cancelStroke();
  }
  spotHealingActive_ = active;
  updateCursorShape();
  syncRenderView(false);
}

void PaintingCanvas::setSpotHealingOptions(const SpotHealingUiOptions& options) {
  spotEngine_.setOptions(options);
  syncRenderView(false);
}

void PaintingCanvas::setMoveActive(bool active) {
  if (moveActive_ == active) {
    return;
  }
  if (!active) {
    cancelActiveMoveInteraction();
  }
  moveActive_ = active;
  updateCursorShape();
  syncCursorOverlayOnly();
}

void PaintingCanvas::setMoveOptions(const MoveToolUiOptions& options) {
  moveOptions_ = options;
  syncCursorOverlayOnly();
}

void PaintingCanvas::setMoveContentBounds(const QRect& bounds) {
  if (moveContentBoundsImg_ == bounds) {
    return;
  }
  moveContentBoundsImg_ = bounds;
  syncCursorOverlayOnly();
}

void PaintingCanvas::setColorRangeSampling(bool active, ColorRangeEyedropperMode mode) {
  colorRangeSamplingActive_ = active;
  colorRangeEyedropperMode_ = mode;
  if (!active) {
    colorRangeDragging_ = false;
    colorRangePreviewImage_ = {};
  }
  updateCursorShape();
  syncCursorOverlayOnly();
}

void PaintingCanvas::setColorRangePreviewImage(QImage previewImage) {
  colorRangePreviewImage_ = std::move(previewImage);
  syncCursorOverlayOnly();
}

void PaintingCanvas::fitToScreen() {
  if (!hasContent()) {
    return;
  }
  camera_ = computeFitCamera(width(), height(), displayWidth(), displayHeight());
  updateStatusOverlay();
  syncRenderView(false);
}

void PaintingCanvas::zoomToActualPixels() {
  if (!hasContent()) {
    return;
  }
  const double vpW = static_cast<double>(viewportWidth());
  const double vpH = static_cast<double>(viewportHeight());
  camera_ = zoomCameraAtPoint(camera_, 1.0, vpW * 0.5, vpH * 0.5, vpW, vpH);
  updateStatusOverlay();
  syncRenderView(false);
}

void PaintingCanvas::zoomByFactor(double factor) {
  if (!hasContent()) {
    return;
  }
  const double vpW = static_cast<double>(viewportWidth());
  const double vpH = static_cast<double>(viewportHeight());
  camera_ = zoomCameraAtPoint(camera_, camera_.scale * factor, vpW * 0.5, vpH * 0.5, vpW, vpH);
  updateStatusOverlay();
  syncRenderView(false);
}

void PaintingCanvas::paintEvent(QPaintEvent* /*event*/) {
  QPainter painter(this);

  // When hardware GPU backend is active, PaintingGpuSurface renders the interior;
  // PaintingCanvas only draws its 1px panel frame border.
  if (gpuSurface_) {
    QPen borderPen{QColor(theme::kColorLine)};
    borderPen.setCosmetic(true);
    painter.setPen(borderPen);
    painter.setBrush(Qt::NoBrush);
    painter.drawRect(QRectF(0.5, 0.5, width() - 1.0, height() - 1.0));
    return;
  }

  painter.fillRect(rect(), QColor(theme::kColorBgCanvas));

  const int vpW = viewportWidth();
  const int vpH = viewportHeight();
  const QRectF innerViewport(
      1.0, 1.0, std::max(0.0, vpW - 2.0), std::max(0.0, vpH - 2.0));

  if (hasContent()) {
    const double dpr = std::max(1.0, devicePixelRatioF());
    const int imageW = displayWidth();
    const int imageH = displayHeight();
    const ArtboardRect artboard = computeArtboardRect(camera_, vpW, vpH, imageW, imageH, dpr);
    const QRectF artRect(artboard.x, artboard.y, artboard.width, artboard.height);

    // Subtle elevation shadow behind the artboard
    painter.save();
    painter.setPen(Qt::NoPen);
    for (int i = 3; i >= 1; --i) {
      const double spread = i * 2.5;
      painter.setBrush(QColor(0, 0, 0, 22));
      painter.drawRect(artRect.adjusted(-spread, -spread + 2.0, spread, spread + 2.0));
    }
    painter.restore();

    const QRectF visibleArt = artRect.intersected(innerViewport);
    const CanvasOverlayState overlay = buildOverlayState(artboard, QPointF(0.0, 0.0));

    if (!visibleArt.isEmpty()) {
      painter.save();
      painter.setClipRect(visibleArt);

      // Crisp screen-space dark checkerboard behind transparent pixels
      painter.fillRect(visibleArt, checkerBrush_);

      const bool usePixelated = camera_.scale >= kPixelatedZoomThreshold;
      painter.setRenderHint(QPainter::SmoothPixmapTransform, !usePixelated);

      auto drawLayerSlice = [&](const QImage& img) {
        if (img.isNull()) {
          return;
        }
        const double srcX = (visibleArt.left() - artboard.x) / artboard.width * img.width();
        const double srcY = (visibleArt.top() - artboard.y) / artboard.height * img.height();
        const double srcW = visibleArt.width() / artboard.width * img.width();
        const double srcH = visibleArt.height() / artboard.height * img.height();
        painter.drawImage(visibleArt, img, QRectF(srcX, srcY, srcW, srcH));
      };

      // Non-destructive underlay reference when Clone Stamp samples All Layers on an upper layer
      if (overlay.showUnderlay && !underlayImage_.isNull()) {
        drawLayerSlice(underlayImage_);
      }

      // Progressive CPU-fallback pipeline:
      // - During whole-layer Move Tool drag: draw shifted full/mip layer clipped cleanly to artboard
      // - >= 200% zoom: exact nearest-neighbor pixels (extracted per visible window when stroking)
      // - < 200% zoom during active pan/zoom: fast 2x2 mipmap preview for 60 FPS motion
      // - < 200% zoom static / stroking: multi-threaded 1:1 physical-pixel Lanczos-2 viewport cache
      const bool liveWholeLayerMove =
          moveDragging_ && !moveDuplicateDrag_ && moveFloatingImage_.isNull() &&
          committedFloatingImage_.isNull() &&
          (std::abs(moveDragOffsetImg_.x()) > 1e-4 || std::abs(moveDragOffsetImg_.y()) > 1e-4);
      const QPointF totalLayerOff =
          QPointF(layerOffset_) + (liveWholeLayerMove ? moveDragOffsetImg_ : QPointF{});
      const bool nonStandardLayerRect =
          surface_ && surface_->isValid() &&
          (std::abs(totalLayerOff.x()) > 1e-4 || std::abs(totalLayerOff.y()) > 1e-4 ||
           surface_->displayWidth() != imageW || surface_->displayHeight() != imageH);

      const DisplayColorLut& displayLut = systemDisplayColorLut();
      auto applyLutCopy = [&](const QImage& img) -> QImage {
        if (!displayLut.isValid() || img.isNull()) {
          return img;
        }
        QImage copy = img.copy();
        displayLut.applyToPremulImage(copy);
        return copy;
      };

      if (surface_ && surface_->isValid() && surface_->isTiled()) {
        // Out-of-Core BigTIFF CPU fallback: draw resident overview base + stream 1:1 tiles for visible viewport!
        auto pyramid = surface_->tiledPyramid();
        const double sx = artboard.width / imageW;
        const double sy = artboard.height / imageH;
        const double layerVpX = artboard.x + totalLayerOff.x() * sx;
        const double layerVpY = artboard.y + totalLayerOff.y() * sy;
        const QRectF layerVp(
            layerVpX, layerVpY, surface_->displayWidth() * sx, surface_->displayHeight() * sy);

        const QImage& ovMip =
            surface_->selectMipLevel(layerVp.width() * dpr, layerVp.height() * dpr);
        painter.setRenderHint(QPainter::SmoothPixmapTransform, true);
        painter.drawImage(layerVp, applyLutCopy(ovMip));

        if (pyramid) {
          const int ovLevel = pyramid->overviewLevel();
          const double effZoomPhys = std::max(1e-4, camera_.scale * dpr);
          const int desiredLevel =
              std::clamp(static_cast<int>(std::floor(-std::log2(effZoomPhys))), 0, ovLevel);
          if (desiredLevel < ovLevel) {
            const double lw = static_cast<double>(surface_->displayWidth());
            const double lh = static_cast<double>(surface_->displayHeight());
            const double visX0 = std::clamp((visibleArt.left() - layerVpX) / sx, 0.0, lw);
            const double visX1 = std::clamp((visibleArt.right() - layerVpX) / sx, 0.0, lw);
            const double visY0 = std::clamp((visibleArt.top() - layerVpY) / sy, 0.0, lh);
            const double visY1 = std::clamp((visibleArt.bottom() - layerVpY) / sy, 0.0, lh);
            if (visX1 > visX0 && visY1 > visY0) {
              const int scaleFactor = 1 << desiredLevel;
              const int maxCols = pyramid->tileCols(desiredLevel);
              const int maxRows = pyramid->tileRows(desiredLevel);
              const int tx0 = std::clamp(
                  static_cast<int>(std::floor(visX0 / (scaleFactor * kPyramidTileSize))),
                  0,
                  maxCols - 1);
              const int tx1 = std::clamp(
                  static_cast<int>(std::floor((visX1 - 0.001) / (scaleFactor * kPyramidTileSize))),
                  0,
                  maxCols - 1);
              const int ty0 = std::clamp(
                  static_cast<int>(std::floor(visY0 / (scaleFactor * kPyramidTileSize))),
                  0,
                  maxRows - 1);
              const int ty1 = std::clamp(
                  static_cast<int>(std::floor((visY1 - 0.001) / (scaleFactor * kPyramidTileSize))),
                  0,
                  maxRows - 1);

              const QRect tileRange(tx0, ty0, tx1 - tx0 + 1, ty1 - ty0 + 1);
              if (desiredLevel != cpuLastStreamLevel_ || tileRange != cpuLastStreamTileRange_) {
                cpuLastStreamLevel_ = desiredLevel;
                cpuLastStreamTileRange_ = tileRange;
                ++cpuStreamGen_;
                pyramid->setActiveRequestGeneration(cpuStreamGen_);
              }

              painter.setRenderHint(
                  QPainter::SmoothPixmapTransform, !(desiredLevel == 0 && usePixelated));
              QPointer<PaintingCanvas> safeThis(this);
              for (int ty = ty0; ty <= ty1; ++ty) {
                for (int tx = tx0; tx <= tx1; ++tx) {
                  const TileKey tKey{desiredLevel, tx, ty};
                  const QImage tileImg = surface_->getTileCached(tKey);
                  if (!tileImg.isNull()) {
                    const QRect r0 = pyramid->tileRectInLevel0(desiredLevel, tx, ty);
                    const QRectF tileVp(
                        layerVpX + r0.x() * sx,
                        layerVpY + r0.y() * sy,
                        r0.width() * sx,
                        r0.height() * sy);
                    painter.drawImage(tileVp, applyLutCopy(tileImg));
                  } else {
                    pyramid->requestTileAsync(
                        tKey, cpuStreamGen_, [safeThis](const TileKey&) {
                          if (safeThis) {
                            QMetaObject::invokeMethod(
                                safeThis.data(), "update", Qt::QueuedConnection);
                          }
                        });
                  }
                }
              }
            }
          }
        }

        // Overlay active Clone Stamp stroke pixels (or in-flight commit patch) directly in Level-0
        // coordinates on tiled CPU fallback so mouse release never flickers!
        QRect liveRect;
        QImage liveImg;
        if (cloneEngine_.isStrokeActive() && !cloneEngine_.strokeDirtyBounds().isEmpty()) {
          liveRect = cloneEngine_.strokeDirtyBounds();
          liveImg = cloneEngine_.extractRegion(liveRect);
        } else if (!cpuPendingCommitRect_.isEmpty() && !cpuPendingCommitImage_.isNull()) {
          liveRect = cpuPendingCommitRect_;
          liveImg = cpuPendingCommitImage_;
        }
        if (!liveRect.isEmpty() && !liveImg.isNull()) {
          const QRectF liveVp(
              artboard.x + liveRect.x() * sx,
              artboard.y + liveRect.y() * sy,
              liveRect.width() * sx,
              liveRect.height() * sy);
          painter.setRenderHint(QPainter::SmoothPixmapTransform, !usePixelated);
          painter.drawImage(liveVp, applyLutCopy(liveImg));
        }
      } else if (nonStandardLayerRect && !cloneEngine_.isStrokeActive()) {
        const double sx = artboard.width / imageW;
        const double sy = artboard.height / imageH;
        const QRectF layerVp(
            artboard.x + totalLayerOff.x() * sx,
            artboard.y + totalLayerOff.y() * sy,
            surface_->displayWidth() * sx,
            surface_->displayHeight() * sy);
        const QImage& img = usePixelated
                                ? surface_->fullImage()
                                : surface_->selectMipLevel(layerVp.width() * dpr, layerVp.height() * dpr);
        painter.drawImage(layerVp, applyLutCopy(img));
      } else if (usePixelated) {
        if (cloneEngine_.isStrokeActive()) {
          const double srcX = (visibleArt.left() - artboard.x) / artboard.width * imageW;
          const double srcY = (visibleArt.top() - artboard.y) / artboard.height * imageH;
          const double srcW = visibleArt.width() / artboard.width * imageW;
          const double srcH = visibleArt.height() / artboard.height * imageH;

          const int rx0 = std::max(0, static_cast<int>(std::floor(srcX)) - 1);
          const int ry0 = std::max(0, static_cast<int>(std::floor(srcY)) - 1);
          const int rx1 = std::min(imageW - 1, static_cast<int>(std::ceil(srcX + srcW)) + 1);
          const int ry1 = std::min(imageH - 1, static_cast<int>(std::ceil(srcY + srcH)) + 1);
          if (rx1 >= rx0 && ry1 >= ry0) {
            const QRect extractRect(rx0, ry0, rx1 - rx0 + 1, ry1 - ry0 + 1);
            const QImage slice = applyLutCopy(cloneEngine_.extractRegion(extractRect));
            painter.drawImage(
                visibleArt, slice, QRectF(srcX - rx0, srcY - ry0, srcW, srcH));
          }
        } else if (surface_ && surface_->isValid()) {
          drawLayerSlice(applyLutCopy(surface_->fullImage()));
        }
      } else if (cpuInteractivePreview_ && !cloneEngine_.isStrokeActive()) {
        if (surface_ && surface_->isValid()) {
          drawLayerSlice(
              applyLutCopy(surface_->selectMipLevel(artboard.width * dpr, artboard.height * dpr)));
        }
      } else if ((surface_ && surface_->isValid()) || cloneEngine_.isStrokeActive()) {
        ensureViewportCache(artboard, visibleArt, dpr);
        painter.setRenderHint(QPainter::SmoothPixmapTransform, false);
        painter.drawImage(visibleArt.topLeft(), viewportCache_);
      }

      // If Move Tool cut a selection out on CPU fallback, paint the cut-out checkerboard hole patch
      if (moveDragging_ && !moveCutBasePatch_.isNull() && !moveCutBaseRectImg_.isEmpty()) {
        const QRectF holeVp(
            artboard.x + (moveCutBaseRectImg_.x() / static_cast<double>(imageW)) * artboard.width,
            artboard.y + (moveCutBaseRectImg_.y() / static_cast<double>(imageH)) * artboard.height,
            (moveCutBaseRectImg_.width() / static_cast<double>(imageW)) * artboard.width,
            (moveCutBaseRectImg_.height() / static_cast<double>(imageH)) * artboard.height);
        painter.fillRect(holeVp, checkerBrush_);
        painter.setRenderHint(QPainter::SmoothPixmapTransform, !usePixelated);
        painter.drawImage(holeVp, moveCutBasePatch_);
      }

      // Photoshop "Show Overlay": translucent cloned source preview inside the brush circle
      PaintingGpuSurface::drawCloneShowOverlay(
          painter, artboard, camera_.scale, imageW, imageH, overlay);

      // Photoshop-style 1px pixel grid when zoomed >= 600%
      if (camera_.scale >= kPixelGridZoomThreshold) {
        const double step = camera_.scale;
        QPen gridPen(QColor(255, 255, 255, 36));
        gridPen.setCosmetic(true);
        gridPen.setWidth(1);
        painter.setPen(gridPen);

        const int startCol =
            std::max(1, static_cast<int>(std::floor((visibleArt.left() - artboard.x) / step)));
        const int endCol =
            std::min(imageW - 1, static_cast<int>(std::ceil((visibleArt.right() - artboard.x) / step)));
        for (int col = startCol; col <= endCol; ++col) {
          const double x = artboard.x + col * step;
          painter.drawLine(QPointF(x, visibleArt.top()), QPointF(x, visibleArt.bottom()));
        }

        const int startRow =
            std::max(1, static_cast<int>(std::floor((visibleArt.top() - artboard.y) / step)));
        const int endRow =
            std::min(imageH - 1, static_cast<int>(std::ceil((visibleArt.bottom() - artboard.y) / step)));
        for (int row = startRow; row <= endRow; ++row) {
          const double y = artboard.y + row * step;
          painter.drawLine(QPointF(visibleArt.left(), y), QPointF(visibleArt.right(), y));
        }
      }

      painter.restore();
    }

    // Crisp 1px artboard boundary outline clipped inside viewport border
    painter.save();
    painter.setClipRect(innerViewport);
    QPen outlinePen(QColor(0x4a, 0x4a, 0x4a));
    outlinePen.setCosmetic(true);
    painter.setPen(outlinePen);
    painter.setBrush(Qt::NoBrush);
    painter.drawRect(artRect);

    // Clone Stamp cursor circle & source crosshair overlay + Lasso + Spot Healing + Color Range
    if (overlay.colorRangeSamplingActive || !overlay.colorRangePreviewImage.isNull()) {
      PaintingGpuSurface::drawColorRangeOverlay(painter, artboard, overlay);
    } else {
      if (!overlay.selTransformActive &&
          (overlay.moveActive || !overlay.moveFloatingImage.isNull())) {
        PaintingGpuSurface::drawMoveOverlay(
            painter, artboard, camera_.scale, imageW, imageH, overlay);
      }
      // CPU fallback O(viewport) screen-space marching ants (< 0.2 ms per animation tick!)
      if (!visibleArt.isEmpty() && selectionMask_ && !selectionMask_->isEmpty() &&
          selectionMask_->hasVisibleContour()) {
        ensureCpuAntsOverlay(artboard, visibleArt);
        if (!cpuAntsOverlay_.isNull()) {
          painter.setRenderHint(QPainter::SmoothPixmapTransform, false);
          painter.drawImage(visibleArt.topLeft(), cpuAntsOverlay_);
        }
      }
      if (overlay.selTransformActive) {
        PaintingGpuSurface::drawSelectionTransformOverlay(
            painter, artboard, imageW, imageH, overlay);
      } else {
        PaintingGpuSurface::drawSpotHealingOverlay(
            painter, artboard, camera_.scale, imageW, imageH, overlay);
        PaintingGpuSurface::drawSelectionAndLassoOverlay(
            painter, artboard, imageW, imageH, overlay);
        PaintingGpuSurface::drawCloneCursorAndCrosshair(
            painter, artboard, camera_.scale, imageW, imageH, overlay);
      }
    }
    painter.restore();
  }

  // Outer 1px viewport panel border matching theme::kColorLine
  QPen borderPen{QColor(theme::kColorLine)};
  borderPen.setCosmetic(true);
  painter.setPen(borderPen);
  painter.setBrush(Qt::NoBrush);
  painter.drawRect(QRectF(0.5, 0.5, width() - 1.0, height() - 1.0));
}

void PaintingCanvas::resizeEvent(QResizeEvent* event) {
  QFrame::resizeEvent(event);
  layoutChildSurfaces();
  if (hasContent() && camera_.isFitted) {
    camera_ = computeFitCamera(width(), height(), displayWidth(), displayHeight());
    updateStatusOverlay();
  } else {
    repositionStatusOverlay();
  }
  const bool interactiveResize = isVisible() && event->oldSize().isValid();
  syncRenderView(interactiveResize);
}

void PaintingCanvas::wheelEvent(QWheelEvent* event) {
  if (!hasContent()) {
    QFrame::wheelEvent(event);
    return;
  }

  const QPoint angleDelta = event->angleDelta();
  const Qt::KeyboardModifiers mods = event->modifiers();

  if (mods.testFlag(Qt::ControlModifier) || mods.testFlag(Qt::AltModifier)) {
    if (angleDelta.y() == 0) {
      return;
    }
    const double factor = std::exp(angleDelta.y() * 0.002);
    const QPointF anchor = event->position();
    camera_ = zoomCameraAtPoint(
        camera_, camera_.scale * factor, anchor.x(), anchor.y(), viewportWidth(), viewportHeight());
    updateStatusOverlay();
    syncRenderView(true);
    event->accept();
    return;
  }

  const QPoint pixelDelta = event->pixelDelta();
  double dx = !pixelDelta.isNull() ? pixelDelta.x() : angleDelta.x() * 0.5;
  double dy = !pixelDelta.isNull() ? pixelDelta.y() : angleDelta.y() * 0.5;
  if (mods.testFlag(Qt::ShiftModifier) && std::abs(dx) < 1e-6) {
    dx = dy;
    dy = 0.0;
  }

  camera_.panX += dx;
  camera_.panY += dy;
  camera_.isFitted = false;
  syncRenderView(true);
  event->accept();
}

void PaintingCanvas::mousePressEvent(QMouseEvent* event) {
  if (!hasContent()) {
    QFrame::mousePressEvent(event);
    return;
  }

  cursorInside_ = true;
  cursorPos_ = event->position();
  altHeld_ = event->modifiers().testFlag(Qt::AltModifier);
  shiftHeld_ = event->modifiers().testFlag(Qt::ShiftModifier);

  const bool isMiddle = event->button() == Qt::MiddleButton;
  const bool isSpaceLeft = spaceHeld_ && event->button() == Qt::LeftButton;
  if (isMiddle || isSpaceLeft) {
    if (isSpaceLeft &&
        (event->modifiers().testFlag(Qt::ControlModifier) ||
         event->modifiers().testFlag(Qt::AltModifier))) {
      const double factor = event->modifiers().testFlag(Qt::AltModifier) ? (1.0 / 1.25) : 1.25;
      const QPointF anchor = event->position();
      camera_ = zoomCameraAtPoint(
          camera_,
          camera_.scale * factor,
          anchor.x(),
          anchor.y(),
          viewportWidth(),
          viewportHeight());
      updateStatusOverlay();
      syncRenderView(true);
      event->accept();
      return;
    }

    panning_ = true;
    panStartPos_ = event->position();
    panStartX_ = camera_.panX;
    panStartY_ = camera_.panY;
    updateCursorShape();
    syncCursorOverlayOnly();
    event->accept();
    return;
  }

  // Color Range live eyedropper sampling takes precedence while dialog is open
  if (colorRangeSamplingActive_ && event->button() == Qt::LeftButton) {
    const ArtboardRect artboard = currentArtboardRect();
    const QPointF imgPt = viewportToImage(event->position(), artboard);
    if (imgPt.x() >= 0.0 && imgPt.x() < displayWidth() && imgPt.y() >= 0.0 &&
        imgPt.y() < displayHeight()) {
      colorRangeDragging_ = true;
      emit colorRangeSampled(imgPt, effectiveEyedropperMode());
    }
    syncCursorOverlayOnly();
    event->accept();
    return;
  }

  // Photoshop Transform Selection (Free Transform / Distort) modal interaction
  if (selTransformActive_ && event->button() == Qt::LeftButton) {
    setFocus(Qt::MouseFocusReason);
    ctrlHeld_ = event->modifiers().testFlag(Qt::ControlModifier);
    const ArtboardRect artboard = currentArtboardRect();
    const int hit = hitTestSelectionTransform(event->position(), artboard);
    if (hit >= 0) {
      selTransformActiveHandle_ = hit;
      selTransformHoverHandle_ = hit;
      selTransformDragging_ = true;
      selTransformPressImg_ = viewportToImage(event->position(), artboard);
      selTransformDragStartQuad_ = selTransformQuadImg_;
      selTransformDragStartPivot_ = selTransformPivotImg_;
      selTransformHudText_.clear();
      updateCursorShape();
      syncCursorOverlayOnly();
    }
    event->accept();
    return;
  }

  // Photoshop Move Tool (V): move whole active layer or cut/copy & float active selection pixels!
  if (moveActive_ && event->button() == Qt::LeftButton) {
    setFocus(Qt::MouseFocusReason);
    const ArtboardRect artboard = currentArtboardRect();
    movePressImg_ = viewportToImage(event->position(), artboard);
    moveDragOffsetImg_ = {};
    moveDuplicateDrag_ = altHeld_;
    moveUsedGpuCutPatch_ = false;
    moveFloatingRectImg_ = QRect();
    moveFloatingImage_ = {};
    moveCutBaseRectImg_ = QRect();
    moveCutBasePatch_ = {};
    moveDragging_ = true;

    const bool hasImg = (surface_ != nullptr && surface_->isValid());
    const bool hasSel = (selectionMask_ != nullptr && !selectionMask_->isEmpty());

    if (hasSel && !committedFloatingImage_.isNull() && !committedFloatingRectImg_.isEmpty()) {
      // Already floating from a prior non-destructive Move: reuse directly with zero re-cut!
      moveFloatingRectImg_ = committedFloatingRectImg_;
      moveFloatingImage_ = committedFloatingImage_;
    } else if (hasSel && hasImg) {
      const QRect layerRect(
          layerOffset_.x(), layerOffset_.y(), surface_->displayWidth(), surface_->displayHeight());
      const QRect selRect = selectionMask_->bounds().intersected(layerRect);
      constexpr std::int64_t kMaxMoveLiftPixels = 64LL * 1024 * 1024;
      if (!selRect.isEmpty() &&
          static_cast<std::int64_t>(selRect.width()) * selRect.height() <= kMaxMoveLiftPixels) {
        const auto liftPixels = [&](const TaskProgressCallback& report,
                                    QImage& outFloating,
                                    QImage& outCutPatch) {
          if (report) {
            report(QStringLiteral("正在读取选区图像区域..."), 0.25);
          }
          const QImage srcRegion = surface_->readRegion(selRect.translated(-layerOffset_));
          if (report) {
            report(QStringLiteral("正在提取选区像素..."), 0.60);
          }
          outFloating = QImage(selRect.size(), QImage::Format_ARGB32_Premultiplied);
          if (!moveDuplicateDrag_) {
            outCutPatch = QImage(selRect.size(), QImage::Format_ARGB32_Premultiplied);
          }
          for (int row = 0; row < selRect.height(); ++row) {
            const int cy = selRect.top() + row;
            const auto* sRow = reinterpret_cast<const QRgb*>(srcRegion.constScanLine(row));
            auto* fRow = reinterpret_cast<QRgb*>(outFloating.scanLine(row));
            QRgb* cRow =
                !moveDuplicateDrag_ ? reinterpret_cast<QRgb*>(outCutPatch.scanLine(row)) : nullptr;
            for (int col = 0; col < selRect.width(); ++col) {
              const std::uint8_t m = selectionMask_->alphaAt(selRect.left() + col, cy);
              const QRgb px = sRow[col];
              if (m == 0) {
                fRow[col] = 0;
                if (cRow) cRow[col] = px;
              } else if (m == 255) {
                fRow[col] = px;
                if (cRow) cRow[col] = 0;
              } else {
                fRow[col] = qRgba(
                    (qRed(px) * m + 127) / 255,
                    (qGreen(px) * m + 127) / 255,
                    (qBlue(px) * m + 127) / 255,
                    (qAlpha(px) * m + 127) / 255);
                if (cRow) {
                  const int keep = 255 - m;
                  cRow[col] = qRgba(
                      (qRed(px) * keep + 127) / 255,
                      (qGreen(px) * keep + 127) / 255,
                      (qBlue(px) * keep + 127) / 255,
                      (qAlpha(px) * keep + 127) / 255);
                }
              }
            }
          }
        };

        QImage floating;
        QImage cutPatch;
        if (surface_->isTiled() ||
            static_cast<std::int64_t>(selRect.width()) * selRect.height() > 512LL * 512) {
          TaskProgressConfig cfg;
          cfg.title = QStringLiteral("移动工具");
          cfg.item = QStringLiteral("正在准备选区像素");
          cfg.initialStage = QStringLiteral("正在读取选区图像区域...");
          cfg.initialFraction = 0.20;
          cfg.showDelayMs = 120;
          runTaskWithProgress(this, cfg, [&](const TaskProgressCallback& report) {
            liftPixels(report, floating, cutPatch);
          });
        } else {
          liftPixels({}, floating, cutPatch);
        }
        moveFloatingRectImg_ = selRect;
        moveFloatingImage_ = std::move(floating);
        if (!moveDuplicateDrag_) {
          if (gpuSurface_ && !surface_->isTiled()) {
            gpuSurface_->uploadDirtyRect(selRect.translated(-layerOffset_), cutPatch);
            moveUsedGpuCutPatch_ = true;
          } else {
            moveCutBaseRectImg_ = selRect;
            moveCutBasePatch_ = std::move(cutPatch);
          }
        }
      }
    } else if (!hasSel && hasImg && moveDuplicateDrag_) {
      moveFloatingRectImg_ =
          QRect(layerOffset_.x(), layerOffset_.y(), surface_->displayWidth(), surface_->displayHeight());
      moveFloatingImage_ = surface_->isTiled() ? surface_->overviewImage() : surface_->fullImage();
    }

    updateCursorShape();
    syncCursorOverlayOnly();
    event->accept();
    return;
  }

  // Clone Stamp tool: Alt+LeftClick defines sample point; LeftDrag stamps pixels
  if (cloneStampActive_ && event->button() == Qt::LeftButton) {
    setFocus(Qt::MouseFocusReason);
    const ArtboardRect artboard = currentArtboardRect();
    const QPointF imgPt = viewportToImage(event->position(), artboard);
    const bool insideArtboard = imgPt.x() >= 0.0 && imgPt.x() < displayWidth() &&
                                imgPt.y() >= 0.0 && imgPt.y() < displayHeight();

    if (altHeld_) {
      if (insideArtboard) {
        const QPointF clamped(
            std::clamp(imgPt.x(), 0.0, static_cast<double>(displayWidth() - 1)),
            std::clamp(imgPt.y(), 0.0, static_cast<double>(displayHeight() - 1)));
        cloneEngine_.setSamplePoint(clamped);
        emit cloneSamplePointChanged(QPoint(
            static_cast<int>(std::lround(clamped.x())),
            static_cast<int>(std::lround(clamped.y()))));
        emit cloneNoticeChanged({});
        syncCursorOverlayOnly();
      }
      event->accept();
      return;
    }

    if (!cloneEngine_.hasSamplePoint()) {
      emit cloneNoticeChanged(
          QStringLiteral("无法使用仿制图章工具，因为未定义要仿制的区域（按住 Alt 键点击画布定义源点）。"));
      event->accept();
      return;
    }

    constexpr std::int64_t kMaxInMemoryStrokePixels = 64LL * 1024 * 1024;
    const bool useTiledStroke =
        (surface_ && surface_->isTiled()) ||
        (static_cast<std::int64_t>(displayWidth()) * displayHeight() > kMaxInMemoryStrokePixels);
    if (useTiledStroke) {
      emit cloneNoticeChanged({});
      const QRect dirty = cloneEngine_.beginStrokeTiled(
          displayWidth(),
          displayHeight(),
          makeTargetRegionReader(),
          makeEffectiveSourceRegionReader(),
          imgPt,
          selectionMask_);
      if (gpuSurface_) {
        if (!dirty.isEmpty()) {
          const QRect bounds = cloneEngine_.strokeDirtyBounds();
          gpuSurface_->setLiveStrokeOverlay(bounds, cloneEngine_.extractRegion(bounds));
        }
        syncRenderView(false);
      } else {
        update();
      }
    } else {
      const QImage targetBase = buildCurrentTargetBaseImage();
      const QImage& sourceImg = !cloneSourceImage_.isNull() ? cloneSourceImage_ : targetBase;
      if (!targetBase.isNull() && !sourceImg.isNull()) {
        emit cloneNoticeChanged({});
        const QImage selMaskImg =
            (selectionMask_ && !selectionMask_->isEmpty())
                ? selectionMask_->toCanvasAlignedImage(displayWidth(), displayHeight())
                : QImage{};
        const QRect dirty = cloneEngine_.beginStroke(targetBase, sourceImg, imgPt, selMaskImg);
        const bool canLivePatchGpu =
            layerOffset_.isNull() && committedFloatingImage_.isNull() && surface_ &&
            !surface_->isTiled() &&
            surface_->displayWidth() == displayWidth() &&
            surface_->displayHeight() == displayHeight();
        if (gpuSurface_) {
          if (!dirty.isEmpty() && canLivePatchGpu) {
            gpuSurface_->uploadDirtyRect(dirty, cloneEngine_.extractRegion(dirty));
          }
          syncRenderView(false);
        } else {
          updateViewportCacheForDirtyImageRect(dirty);
          update();
        }
      }
    }
    event->accept();
    return;
  }

  // Photoshop Lasso tool: freehand selection, Shift/Alt/Shift+Alt boolean ops, or drag inside to move marquee
  if (lassoActive_ && event->button() == Qt::LeftButton) {
    setFocus(Qt::MouseFocusReason);
    const ArtboardRect artboard = currentArtboardRect();
    const QPointF imgPt = viewportToImage(event->position(), artboard);
    lassoPressVp_ = event->position();
    lassoPressImg_ = imgPt;
    lassoPressMode_ = effectiveLassoMode();
    selectionDragOffsetImg_ = {};

    if (lassoPressMode_ == LassoSelectionMode::Replace && selectionMask_ &&
        !selectionMask_->isEmpty() && selectionMask_->containsPoint(imgPt)) {
      lassoPendingMove_ = true;
      lassoMoving_ = false;
      lassoDrawing_ = false;
    } else {
      lassoPendingMove_ = false;
      lassoMoving_ = false;
      lassoDrawing_ = true;
      lassoDragMoved_ = false;
      lassoLivePoints_.clear();
      lassoLivePoints_.push_back(imgPt);
    }
    syncCursorOverlayOnly();
    event->accept();
    return;
  }

  // Photoshop Spot Healing Brush: direct paint over blemish, auto-heals on mouse release
  if (spotHealingActive_ && event->button() == Qt::LeftButton) {
    setFocus(Qt::MouseFocusReason);
    const ArtboardRect artboard = currentArtboardRect();
    const QPointF imgPt = viewportToImage(event->position(), artboard);
    constexpr std::int64_t kMaxInMemoryStrokePixels = 64LL * 1024 * 1024;
    const bool useTiledStroke =
        (surface_ && surface_->isTiled()) ||
        (static_cast<std::int64_t>(displayWidth()) * displayHeight() > kMaxInMemoryStrokePixels);
    if (useTiledStroke) {
      spotEngine_.beginStrokeTiled(
          displayWidth(),
          displayHeight(),
          makeTargetRegionReader(),
          makeEffectiveSourceRegionReader(),
          imgPt,
          selectionMask_);
      syncCursorOverlayOnly();
    } else {
      const QImage targetBase = buildCurrentTargetBaseImage();
      const QImage& sourceImg = !cloneSourceImage_.isNull() ? cloneSourceImage_ : targetBase;
      if (!targetBase.isNull() && !sourceImg.isNull()) {
        const QImage selMaskImg =
            (selectionMask_ && !selectionMask_->isEmpty())
                ? selectionMask_->toCanvasAlignedImage(displayWidth(), displayHeight())
                : QImage{};
        spotEngine_.beginStroke(targetBase, sourceImg, imgPt, selMaskImg);
        syncCursorOverlayOnly();
      }
    }
    event->accept();
    return;
  }

  QFrame::mousePressEvent(event);
}

void PaintingCanvas::mouseMoveEvent(QMouseEvent* event) {
  cursorInside_ = true;
  cursorPos_ = event->position();
  const bool nextAlt = event->modifiers().testFlag(Qt::AltModifier);
  const bool nextShift = event->modifiers().testFlag(Qt::ShiftModifier);
  const bool nextCtrl = event->modifiers().testFlag(Qt::ControlModifier);
  if (nextAlt != altHeld_ || nextShift != shiftHeld_ || nextCtrl != ctrlHeld_) {
    altHeld_ = nextAlt;
    shiftHeld_ = nextShift;
    ctrlHeld_ = nextCtrl;
    updateCursorShape();
  }

  if (panning_) {
    const QPointF delta = event->position() - panStartPos_;
    camera_.panX = panStartX_ + delta.x();
    camera_.panY = panStartY_ + delta.y();
    camera_.isFitted = false;
    syncRenderView(true);
    event->accept();
    return;
  }

  if (colorRangeSamplingActive_ && hasContent()) {
    if (colorRangeDragging_ && (event->buttons() & Qt::LeftButton)) {
      const ArtboardRect artboard = currentArtboardRect();
      const QPointF imgPt = viewportToImage(event->position(), artboard);
      if (imgPt.x() >= 0.0 && imgPt.x() < displayWidth() && imgPt.y() >= 0.0 &&
          imgPt.y() < displayHeight()) {
        emit colorRangeSampled(imgPt, effectiveEyedropperMode());
      }
    }
    syncCursorOverlayOnly();
    event->accept();
    return;
  }

  if (selTransformActive_ && hasContent()) {
    const ArtboardRect artboard = currentArtboardRect();
    if (selTransformDragging_) {
      const QPointF imgPt = viewportToImage(event->position(), artboard);
      applySelectionTransformDrag(imgPt);
      if (gpuSurface_) {
        syncCursorOverlayOnly();
      } else {
        update();
      }
    } else {
      const int hit = hitTestSelectionTransform(event->position(), artboard);
      if (hit != selTransformHoverHandle_) {
        selTransformHoverHandle_ = hit;
        updateCursorShape();
        syncCursorOverlayOnly();
      }
    }
    event->accept();
    return;
  }

  if (moveActive_ && hasContent()) {
    if (moveDragging_) {
      const ArtboardRect artboard = currentArtboardRect();
      QPointF delta = viewportToImage(event->position(), artboard) - movePressImg_;
      if (shiftHeld_) {
        delta = snapMoveDelta45(delta);
      }
      moveDragOffsetImg_ = QPointF(std::round(delta.x()), std::round(delta.y()));
      if (selectionMask_ && !selectionMask_->isEmpty()) {
        selectionDragOffsetImg_ = moveDragOffsetImg_;
      } else if (!moveDuplicateDrag_ && gpuSurface_) {
        gpuSurface_->setActiveLayerOffset(QPointF(layerOffset_) + moveDragOffsetImg_);
      }
      syncCursorOverlayOnly();
    }
    event->accept();
    return;
  }

  if (lassoActive_ && hasContent()) {
    const ArtboardRect artboard = currentArtboardRect();
    const QPointF imgPt = viewportToImage(event->position(), artboard);

    if (lassoPendingMove_ || lassoMoving_) {
      if (!lassoMoving_ &&
          std::hypot(
              event->position().x() - lassoPressVp_.x(),
              event->position().y() - lassoPressVp_.y()) >= kLassoDragThresholdPx) {
        lassoMoving_ = true;
      }
      if (lassoMoving_) {
        selectionDragOffsetImg_ = imgPt - lassoPressImg_;
      }
      syncCursorOverlayOnly();
      event->accept();
      return;
    }

    if (lassoDrawing_) {
      if (!lassoDragMoved_ &&
          std::hypot(
              event->position().x() - lassoPressVp_.x(),
              event->position().y() - lassoPressVp_.y()) >= kLassoDragThresholdPx) {
        lassoDragMoved_ = true;
      }
      const double minImgDist = 0.5 / std::max(0.25, camera_.scale);
      if (lassoLivePoints_.empty() ||
          std::hypot(
              imgPt.x() - lassoLivePoints_.back().x(), imgPt.y() - lassoLivePoints_.back().y()) >=
              minImgDist) {
        lassoLivePoints_.push_back(imgPt);
      }
      syncCursorOverlayOnly();
      event->accept();
      return;
    }

    syncCursorOverlayOnly();
    event->accept();
    return;
  }

  if (spotHealingActive_ && hasContent()) {
    if (spotEngine_.isStrokeActive()) {
      const ArtboardRect artboard = currentArtboardRect();
      const QPointF imgPt = viewportToImage(event->position(), artboard);
      spotEngine_.continueStroke(imgPt);
    }
    syncCursorOverlayOnly();
    event->accept();
    return;
  }

  if (cloneStampActive_ && hasContent()) {
    if (cloneEngine_.isStrokeActive()) {
      const ArtboardRect artboard = currentArtboardRect();
      const QPointF imgPt = viewportToImage(event->position(), artboard);
      const QRect dirty = cloneEngine_.continueStroke(imgPt);
      const bool isTiled = (surface_ && surface_->isTiled());
      const bool canLivePatchGpu =
          layerOffset_.isNull() && committedFloatingImage_.isNull() && surface_ && !isTiled &&
          surface_->displayWidth() == displayWidth() &&
          surface_->displayHeight() == displayHeight();
      if (gpuSurface_) {
        if (!dirty.isEmpty()) {
          if (isTiled) {
            const QRect bounds = cloneEngine_.strokeDirtyBounds();
            gpuSurface_->setLiveStrokeOverlay(bounds, cloneEngine_.extractRegion(bounds));
          } else if (canLivePatchGpu) {
            gpuSurface_->uploadDirtyRect(dirty, cloneEngine_.extractRegion(dirty));
          }
        }
        syncCursorOverlayOnly();
      } else {
        if (!isTiled) {
          updateViewportCacheForDirtyImageRect(dirty);
        }
        update();
      }
    } else {
      // Hovering only updates the lightweight cursor overlay (zero GPU/CPU canvas re-render!)
      syncCursorOverlayOnly();
    }
    event->accept();
    return;
  }

  QFrame::mouseMoveEvent(event);
}

void PaintingCanvas::mouseReleaseEvent(QMouseEvent* event) {
  if (panning_) {
    panning_ = false;
    updateCursorShape();
    syncRenderView(false);
    event->accept();
    return;
  }

  if (colorRangeDragging_ && event->button() == Qt::LeftButton) {
    colorRangeDragging_ = false;
    event->accept();
    return;
  }

  if (selTransformActive_ && event->button() == Qt::LeftButton) {
    if (selTransformDragging_) {
      selTransformDragging_ = false;
      selTransformActiveHandle_ = -1;
      selTransformHudText_.clear();
      const ArtboardRect artboard = currentArtboardRect();
      selTransformHoverHandle_ = hitTestSelectionTransform(event->position(), artboard);
      updateCursorShape();
      syncCursorOverlayOnly();
    }
    event->accept();
    return;
  }

  if (moveDragging_ && event->button() == Qt::LeftButton) {
    const int dx = static_cast<int>(std::lround(moveDragOffsetImg_.x()));
    const int dy = static_cast<int>(std::lround(moveDragOffsetImg_.y()));
    const bool duplicate = moveDuplicateDrag_;
    const bool usedGpuCut = moveUsedGpuCutPatch_;

    moveDragging_ = false;
    moveDuplicateDrag_ = false;
    moveUsedGpuCutPatch_ = false;
    moveDragOffsetImg_ = {};
    selectionDragOffsetImg_ = {};
    moveFloatingRectImg_ = QRect();
    moveFloatingImage_ = {};
    moveCutBaseRectImg_ = QRect();
    moveCutBasePatch_ = {};

    if (gpuSurface_) {
      gpuSurface_->setActiveLayerOffset(QPointF(layerOffset_));
    }
    updateCursorShape();

    if (dx != 0 || dy != 0) {
      emit moveContentCommitted(dx, dy, duplicate);
    } else if (usedGpuCut && gpuSurface_ && surface_ && surface_->isValid()) {
      gpuSurface_->setSurface(surface_);
    }
    syncRenderView(false);
    event->accept();
    return;
  }

  if (cloneEngine_.isStrokeActive() && event->button() == Qt::LeftButton) {
    finishActiveStrokeAndCommit();
    event->accept();
    return;
  }

  if (spotHealingActive_ && spotEngine_.isStrokeActive() && event->button() == Qt::LeftButton) {
    const bool isTiled = (surface_ && surface_->isTiled());
    CloneStrokePatch patch;
    TaskProgressConfig cfg;
    cfg.title = QStringLiteral("污点修复画笔");
    cfg.item = QStringLiteral("正在修复所涂抹的污点区域");
    cfg.initialStage = QStringLiteral("正在准备修复区域...");
    cfg.initialFraction = 0.05;
    cfg.showDelayMs = 120;
    runTaskWithProgress(this, cfg, [&](const TaskProgressCallback& report) {
      patch = spotEngine_.endStrokeAndHeal(report);
    });
    if (patch.isValid()) {
      if (gpuSurface_ && !isTiled) {
        gpuSurface_->uploadDirtyRect(patch.dirtyRect, patch.patchedRegion);
        committingStrokePatch_ = true;
        emit cloneStrokePatchCommitted(patch);
        committingStrokePatch_ = false;
      } else {
        if (isTiled) {
          if (gpuSurface_) {
            gpuSurface_->setLiveStrokeOverlay(patch.dirtyRect, patch.patchedRegion);
          } else {
            cpuPendingCommitRect_ = patch.dirtyRect;
            cpuPendingCommitImage_ = patch.patchedRegion;
          }
        }
        emit cloneStrokePatchCommitted(patch);
        cpuPendingCommitRect_ = QRect();
        cpuPendingCommitImage_ = {};
        if (gpuSurface_) {
          gpuSurface_->clearLiveStrokeOverlay();
        }
      }
    }
    syncRenderView(false);
    event->accept();
    return;
  }

  if (lassoActive_ && event->button() == Qt::LeftButton) {
    if (lassoMoving_) {
      const int dx = static_cast<int>(std::lround(selectionDragOffsetImg_.x()));
      const int dy = static_cast<int>(std::lround(selectionDragOffsetImg_.y()));
      lassoMoving_ = false;
      lassoPendingMove_ = false;
      selectionDragOffsetImg_ = {};
      if (dx != 0 || dy != 0) {
        emit selectionTranslateRequested(dx, dy);
      }
      syncCursorOverlayOnly();
      event->accept();
      return;
    }
    if (lassoPendingMove_) {
      lassoPendingMove_ = false;
      emit selectionDeselectRequested();
      syncCursorOverlayOnly();
      event->accept();
      return;
    }
    if (lassoDrawing_) {
      std::vector<QPointF> finishedPoints = std::move(lassoLivePoints_);
      const bool moved = lassoDragMoved_;
      const LassoSelectionMode mode = lassoPressMode_;
      lassoDrawing_ = false;
      lassoDragMoved_ = false;
      lassoLivePoints_.clear();

      if (!moved || finishedPoints.size() < 3) {
        if (mode == LassoSelectionMode::Replace && selectionMask_ && !selectionMask_->isEmpty()) {
          emit selectionDeselectRequested();
        }
      } else {
        emit lassoPolygonCompleted(finishedPoints, mode);
      }
      syncCursorOverlayOnly();
      event->accept();
      return;
    }
  }

  QFrame::mouseReleaseEvent(event);
}

void PaintingCanvas::mouseDoubleClickEvent(QMouseEvent* event) {
  if (selTransformActive_ && event->button() == Qt::LeftButton && hasContent()) {
    const ArtboardRect artboard = currentArtboardRect();
    const int hit = hitTestSelectionTransform(event->position(), artboard);
    if (hit == 8 || (hit >= 0 && hit <= 7)) {
      commitSelectionTransform();
      event->accept();
      return;
    }
  }
  QFrame::mouseDoubleClickEvent(event);
}

void PaintingCanvas::contextMenuEvent(QContextMenuEvent* event) {
  if (!selTransformActive_ || !hasContent()) {
    QFrame::contextMenuEvent(event);
    return;
  }

  QMenu menu(this);
  menu.setObjectName(QStringLiteral("selectionTransformContextMenu"));
  menu.setStyleSheet(QStringLiteral(
      "QMenu {"
      "  background-color: #2b2b2b;"
      "  border: 1px solid #4d4d4d;"
      "  border-radius: 4px;"
      "  padding: 4px 0px;"
      "  color: #e8e8e8;"
      "  font-size: 12px;"
      "}"
      "QMenu::item {"
      "  padding: 6px 20px 6px 14px;"
      "}"
      "QMenu::item:selected {"
      "  background-color: #356296;"
      "  color: #ffffff;"
      "}"
      "QMenu::separator {"
      "  height: 1px;"
      "  background: #424242;"
      "  margin: 4px 8px;"
      "}"));

  QAction* freeAct = menu.addAction(QStringLiteral("自由变换"));
  freeAct->setCheckable(true);
  freeAct->setChecked(selTransformMode_ == SelectionTransformMode::FreeTransform);

  QAction* distortAct = menu.addAction(QStringLiteral("扭曲"));
  distortAct->setCheckable(true);
  distortAct->setChecked(selTransformMode_ == SelectionTransformMode::Distort);

  menu.addSeparator();
  QAction* flipHAct = menu.addAction(QStringLiteral("水平翻转"));
  QAction* flipVAct = menu.addAction(QStringLiteral("垂直翻转"));
  QAction* rotCwAct = menu.addAction(QStringLiteral("顺时针旋转 90°"));
  QAction* rotCcwAct = menu.addAction(QStringLiteral("逆时针旋转 90°"));

  menu.addSeparator();
  QAction* resetAct = menu.addAction(QStringLiteral("重置变换"));
  QAction* commitAct = menu.addAction(QStringLiteral("应用变换 (Enter)"));
  QAction* cancelAct = menu.addAction(QStringLiteral("取消变换 (Esc)"));

  QAction* chosen = menu.exec(event->globalPos());
  if (chosen == freeAct) {
    setSelectionTransformMode(SelectionTransformMode::FreeTransform);
    emit selectionTransformModeChanged(SelectionTransformMode::FreeTransform);
  } else if (chosen == distortAct) {
    setSelectionTransformMode(SelectionTransformMode::Distort);
    emit selectionTransformModeChanged(SelectionTransformMode::Distort);
  } else if (chosen == flipHAct) {
    flipSelectionTransformHorizontal();
  } else if (chosen == flipVAct) {
    flipSelectionTransformVertical();
  } else if (chosen == rotCwAct) {
    rotateSelectionTransform90(true);
  } else if (chosen == rotCcwAct) {
    rotateSelectionTransform90(false);
  } else if (chosen == resetAct) {
    resetSelectionTransform();
  } else if (chosen == commitAct) {
    commitSelectionTransform();
  } else if (chosen == cancelAct) {
    cancelSelectionTransform();
  }
  event->accept();
}

void PaintingCanvas::enterEvent(QEnterEvent* event) {
  cursorInside_ = true;
  cursorPos_ = event->position();
  updateCursorShape();
  if (cloneStampActive_ || lassoActive_ || spotHealingActive_ || colorRangeSamplingActive_) {
    syncCursorOverlayOnly();
  }
  QFrame::enterEvent(event);
}

void PaintingCanvas::leaveEvent(QEvent* event) {
  cursorInside_ = false;
  if (cloneStampActive_ || lassoActive_ || spotHealingActive_ || colorRangeSamplingActive_) {
    syncCursorOverlayOnly();
  }
  QFrame::leaveEvent(event);
}

void PaintingCanvas::keyPressEvent(QKeyEvent* event) {
  if (!hasContent()) {
    QFrame::keyPressEvent(event);
    return;
  }

  if (selTransformActive_) {
    if (event->key() == Qt::Key_Return || event->key() == Qt::Key_Enter) {
      commitSelectionTransform();
      event->accept();
      return;
    }
    if (event->key() == Qt::Key_Escape) {
      cancelSelectionTransform();
      event->accept();
      return;
    }
    if (!selTransformDragging_) {
      const double step = event->modifiers().testFlag(Qt::ShiftModifier) ? 10.0 : 1.0;
      QPointF nudge;
      switch (event->key()) {
        case Qt::Key_Left:
          nudge = QPointF(-step, 0.0);
          break;
        case Qt::Key_Right:
          nudge = QPointF(step, 0.0);
          break;
        case Qt::Key_Up:
          nudge = QPointF(0.0, -step);
          break;
        case Qt::Key_Down:
          nudge = QPointF(0.0, step);
          break;
        default:
          break;
      }
      if (!nudge.isNull()) {
        for (QPointF& pt : selTransformQuadImg_) {
          pt += nudge;
        }
        recomputeSelectionTransformHomography();
        if (gpuSurface_) {
          syncCursorOverlayOnly();
        } else {
          update();
        }
        event->accept();
        return;
      }
    }
  }

  if (event->key() == Qt::Key_Escape) {
    if (moveDragging_) {
      cancelActiveMoveInteraction();
      event->accept();
      return;
    }
    if (spotEngine_.isStrokeActive()) {
      spotEngine_.cancelStroke();
      syncCursorOverlayOnly();
      event->accept();
      return;
    }
    if (lassoDrawing_ || lassoMoving_ || lassoPendingMove_) {
      cancelActiveLassoInteraction();
      event->accept();
      return;
    }
    if (selectionMask_ && !selectionMask_->isEmpty()) {
      emit selectionDeselectRequested();
      event->accept();
      return;
    }
  }

  if (event->key() == Qt::Key_Alt && !event->isAutoRepeat()) {
    altHeld_ = true;
    updateCursorShape();
    if (cloneStampActive_ || lassoActive_ || colorRangeSamplingActive_) {
      syncCursorOverlayOnly();
    }
  }

  if (event->key() == Qt::Key_Control && !event->isAutoRepeat()) {
    ctrlHeld_ = true;
    if (selTransformActive_) {
      updateCursorShape();
    }
  }

  if (event->key() == Qt::Key_Shift && !event->isAutoRepeat()) {
    shiftHeld_ = true;
    if (lassoActive_ || colorRangeSamplingActive_) {
      syncCursorOverlayOnly();
    }
  }

  if (event->key() == Qt::Key_Space && !event->isAutoRepeat()) {
    spaceHeld_ = true;
    updateCursorShape();
    if (cloneStampActive_ || lassoActive_ || spotHealingActive_) {
      syncCursorOverlayOnly();
    }
    event->accept();
    return;
  }

  if (moveActive_ && !moveDragging_) {
    const int step = event->modifiers().testFlag(Qt::ShiftModifier) ? 10 : 1;
    const bool dup = event->modifiers().testFlag(Qt::AltModifier);
    int dx = 0;
    int dy = 0;
    switch (event->key()) {
      case Qt::Key_Left:
        dx = -step;
        break;
      case Qt::Key_Right:
        dx = step;
        break;
      case Qt::Key_Up:
        dy = -step;
        break;
      case Qt::Key_Down:
        dy = step;
        break;
      default:
        break;
    }
    if (dx != 0 || dy != 0) {
      emit moveContentCommitted(dx, dy, dup);
      event->accept();
      return;
    }
  }

  if (event->modifiers().testFlag(Qt::ControlModifier)) {
    switch (event->key()) {
      case Qt::Key_0:
        fitToScreen();
        event->accept();
        return;
      case Qt::Key_1:
        zoomToActualPixels();
        event->accept();
        return;
      case Qt::Key_Plus:
      case Qt::Key_Equal:
        zoomByFactor(1.25);
        event->accept();
        return;
      case Qt::Key_Minus:
        zoomByFactor(1.0 / 1.25);
        event->accept();
        return;
      default:
        break;
    }
  }

  QFrame::keyPressEvent(event);
}

void PaintingCanvas::keyReleaseEvent(QKeyEvent* event) {
  if (event->key() == Qt::Key_Alt && !event->isAutoRepeat()) {
    altHeld_ = false;
    updateCursorShape();
    if (cloneStampActive_ || lassoActive_ || colorRangeSamplingActive_) {
      syncCursorOverlayOnly();
    }
  }

  if (event->key() == Qt::Key_Control && !event->isAutoRepeat()) {
    ctrlHeld_ = false;
    if (selTransformActive_) {
      updateCursorShape();
    }
  }

  if (event->key() == Qt::Key_Shift && !event->isAutoRepeat()) {
    shiftHeld_ = false;
    if (lassoActive_ || colorRangeSamplingActive_) {
      syncCursorOverlayOnly();
    }
  }

  if (event->key() == Qt::Key_Space && !event->isAutoRepeat()) {
    spaceHeld_ = false;
    panning_ = false;
    updateCursorShape();
    if (cloneStampActive_ || lassoActive_ || spotHealingActive_) {
      syncCursorOverlayOnly();
    }
    event->accept();
    return;
  }
  QFrame::keyReleaseEvent(event);
}

void PaintingCanvas::focusOutEvent(QFocusEvent* event) {
  spaceHeld_ = false;
  altHeld_ = false;
  shiftHeld_ = false;
  ctrlHeld_ = false;
  panning_ = false;
  updateCursorShape();
  if (cloneStampActive_ || lassoActive_ || spotHealingActive_) {
    syncCursorOverlayOnly();
  }
  QFrame::focusOutEvent(event);
}

void PaintingCanvas::dragEnterEvent(QDragEnterEvent* event) {
  if (!extractLocalImagePaths(event->mimeData()).isEmpty()) {
    event->acceptProposedAction();
    return;
  }
  event->ignore();
}

void PaintingCanvas::dropEvent(QDropEvent* event) {
  const QStringList paths = extractLocalImagePaths(event->mimeData());
  if (!paths.isEmpty()) {
    event->acceptProposedAction();
    emit filesDropped(paths);
    return;
  }
  event->ignore();
}

void PaintingCanvas::updateStatusOverlay() {
  if (!statusOverlay_) {
    return;
  }
  const bool show = hasContent();
  statusOverlay_->setVisible(show);
  if (!show) {
    return;
  }
  if (zoomReadout_) {
    const int zoomPct = static_cast<int>(std::lround(camera_.scale * 100.0));
    zoomReadout_->setText(QStringLiteral("%1%").arg(zoomPct));
  }
  if (dimsReadout_) {
    dimsReadout_->setText(QStringLiteral("%1 × %2").arg(canvasWidth()).arg(canvasHeight()));
    dimsReadout_->show();
  }
  repositionStatusOverlay();
}

void PaintingCanvas::repositionStatusOverlay() {
  if (!statusOverlay_ || statusOverlay_->isHidden()) {
    return;
  }
  statusOverlay_->layout()->activate();
  statusOverlay_->adjustSize();
  constexpr int kMargin = 8;
  statusOverlay_->move(
      kMargin, std::max(kMargin, viewportHeight() - statusOverlay_->height() - kMargin));
  statusOverlay_->raise();
}

void PaintingCanvas::updateCursorShape() {
  if (panning_) {
    setCursor(Qt::ClosedHandCursor);
  } else if (spaceHeld_ && hasContent()) {
    setCursor(Qt::OpenHandCursor);
  } else if (selTransformActive_ && hasContent()) {
    const int h = selTransformDragging_ ? selTransformActiveHandle_ : selTransformHoverHandle_;
    if (h >= 0 && h <= 3) {
      if (selTransformMode_ == SelectionTransformMode::Distort || ctrlHeld_) {
        setCursor(Qt::CrossCursor);
      } else {
        setCursor((h == 0 || h == 2) ? Qt::SizeFDiagCursor : Qt::SizeBDiagCursor);
      }
    } else if (h >= 4 && h <= 7) {
      if (selTransformMode_ == SelectionTransformMode::Distort || ctrlHeld_) {
        setCursor(Qt::CrossCursor);
      } else {
        setCursor((h == 4 || h == 6) ? Qt::SizeVerCursor : Qt::SizeHorCursor);
      }
    } else if (h == 8) {
      setCursor(Qt::SizeAllCursor);
    } else if (h == 9) {
      setCursor(Qt::PointingHandCursor);
    } else {
      unsetCursor();
    }
  } else if ((cloneStampActive_ || lassoActive_ || spotHealingActive_ ||
              colorRangeSamplingActive_) &&
             hasContent() && cursorInside_) {
    setCursor(Qt::BlankCursor);
  } else if (moveActive_ && hasContent()) {
    setCursor(Qt::SizeAllCursor);
  } else {
    unsetCursor();
  }
}

}  // namespace xuandu
