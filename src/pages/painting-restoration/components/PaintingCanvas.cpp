#include "pages/painting-restoration/components/PaintingCanvas.h"

#include <QAbstractSpinBox>
#include <QApplication>
#include <QComboBox>
#include <QContextMenuEvent>
#include <QCursor>
#include <QDragEnterEvent>
#include <QDropEvent>
#include <QEnterEvent>
#include <QFocusEvent>
#include <QHBoxLayout>
#include <QKeyEvent>
#include <QLabel>
#include <QLineEdit>
#include <QMimeData>
#include <QMouseEvent>
#include <QPainter>
#include <QPixmap>
#include <QPlainTextEdit>
#include <QPointer>
#include <QPushButton>
#include <QResizeEvent>
#include <QScrollBar>
#include <QSignalBlocker>
#include <QSizePolicy>
#include <QTextEdit>
#include <QTimer>
#include <QUrl>
#include <QWheelEvent>

#include <algorithm>
#include <cmath>

#include "app/AppTheme.h"
#include "core/config/MemoryBudget.h"
#include "core/imaging/ColorManagement.h"
#include "core/imaging/GpuProbe.h"
#include "core/imaging/ImageLoader.h"
#include "core/imaging/TiledImagePyramid.h"
#include "core/imaging/ViewportResampler.h"
#include "pages/painting-restoration/components/PaintingGpuSurface.h"
#include "pages/painting-restoration/tools/CloneStampTool.h"
#include "pages/painting-restoration/tools/ColorRangeTool.h"
#include "pages/painting-restoration/tools/EyedropperTool.h"
#include "pages/painting-restoration/tools/LassoTool.h"
#include "pages/painting-restoration/tools/MoveTool.h"
#include "pages/painting-restoration/tools/SelectionTransformTool.h"
#include "pages/painting-restoration/tools/SpotHealingTool.h"
#include "render/CanvasOverlayRenderer.h"

namespace xuandu {

namespace {

constexpr int kCpuRefineDelayMs = 60;
constexpr int kMarchingAntsIntervalMs = 120;
constexpr int kCanvasScrollBarExtent = 12;
constexpr double kCanvasScrollOverscrollPx = 24.0;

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

bool isTextEditingWidget(const QWidget* widget) {
  if (!widget) {
    return false;
  }
  if (qobject_cast<const QTextEdit*>(widget) || qobject_cast<const QPlainTextEdit*>(widget)) {
    return true;
  }
  if (const auto* lineEdit = qobject_cast<const QLineEdit*>(widget)) {
    // Numeric spinboxes never accept spaces as text, so hovering the canvas and holding Space
    // should still pan immediately after adjusting a spinbox in the inspector.
    if (qobject_cast<const QAbstractSpinBox*>(lineEdit->parentWidget()) != nullptr) {
      return false;
    }
    return !lineEdit->isReadOnly();
  }
  if (const auto* combo = qobject_cast<const QComboBox*>(widget)) {
    return combo->isEditable();
  }
  return false;
}

}  // namespace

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
        (overlay_.moveActive || !overlay_.moveFloatingImage.isNull() ||
         !overlay_.moveAboveImage.isNull());
    const bool needLasso =
        !needColorRange && !needSelTransform && (overlay_.lassoActive || overlay_.lassoDrawing);
    const bool needClone =
        !needColorRange && !needSelTransform && overlay_.cloneStampActive && !overlay_.spaceOrPanning;
    const bool needSpot =
        !needColorRange && !needSelTransform && overlay_.spotHealingActive && !overlay_.spaceOrPanning;
    const bool needCalib =
        !needColorRange && !needSelTransform &&
        (overlay_.eyedropperActive || !overlay_.colorSamplerPins.empty());
    if (!needColorRange && !needSelTransform && !needMove && !needLasso && !needClone && !needSpot &&
        !needCalib) {
      return;
    }
    QPainter painter(this);
    if (needColorRange) {
      CanvasOverlayRenderer::drawColorRangeOverlay(painter, artboardLocal_, overlay_);
      return;
    }
    if (needSelTransform) {
      CanvasOverlayRenderer::drawSelectionTransformOverlay(
          painter, artboardLocal_, imageWidth_, imageHeight_, overlay_);
      return;
    }
    if (needMove) {
      CanvasOverlayRenderer::drawMoveOverlay(
          painter, artboardLocal_, zoomScale_, imageWidth_, imageHeight_, overlay_);
    }
    if (needClone) {
      CanvasOverlayRenderer::drawCloneShowOverlay(
          painter, artboardLocal_, zoomScale_, imageWidth_, imageHeight_, overlay_);
    }
    if (needSpot) {
      CanvasOverlayRenderer::drawSpotHealingOverlay(
          painter, artboardLocal_, zoomScale_, imageWidth_, imageHeight_, overlay_);
    }
    if (needLasso) {
      CanvasOverlayRenderer::drawSelectionAndLassoOverlay(
          painter, artboardLocal_, imageWidth_, imageHeight_, overlay_);
    }
    if (needClone) {
      CanvasOverlayRenderer::drawCloneCursorAndCrosshair(
          painter, artboardLocal_, zoomScale_, imageWidth_, imageHeight_, overlay_);
    }
    if (needCalib) {
      CanvasOverlayRenderer::drawColorCalibrationOverlay(
          painter, artboardLocal_, imageWidth_, imageHeight_, overlay_);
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

  ICanvasToolHost& host = *this;
  colorRangeTool_ = std::make_unique<ColorRangeTool>(host);
  selTransformTool_ = std::make_unique<SelectionTransformTool>(host);
  moveTool_ = std::make_unique<MoveTool>(host);
  cloneStampTool_ = std::make_unique<CloneStampTool>(host);
  lassoTool_ = std::make_unique<LassoTool>(host);
  spotHealingTool_ = std::make_unique<SpotHealingTool>(host);
  eyedropperTool_ = std::make_unique<EyedropperTool>(host);
  toolDispatchOrder_ = {
      colorRangeTool_.get(),
      selTransformTool_.get(),
      moveTool_.get(),
      cloneStampTool_.get(),
      lassoTool_.get(),
      spotHealingTool_.get(),
      eyedropperTool_.get(),
  };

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
          selectionDragOffsetImg_, marchingAntsPhase_, colorRangeTool_->hasPreviewImage());
    } else {
      update();
    }
  });

  initRenderBackend();
  buildUi();
  applyStyleSheet();
  layoutChildSurfaces();
  updateStatusOverlay();

  if (qApp) {
    qApp->installEventFilter(this);
  }
}

PaintingCanvas::~PaintingCanvas() {
  if (qApp) {
    qApp->removeEventFilter(this);
  }
}

void PaintingCanvas::initRenderBackend() {
  const GpuCapabilities caps = probeHardwareGpu();
  if (!caps.hardwareAccelerated) {
    return;
  }

  gpuSurface_ = new PaintingGpuSurface(this);
  gpuSurface_->setObjectName(QStringLiteral("paintingGpuSurface"));
  connect(
      gpuSurface_, &PaintingGpuSurface::gpuInitFailed, this, &PaintingCanvas::fallbackToCpuBackend);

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
  state.showUnderlay =
      ((cloneStampTool_->isActive() &&
        cloneStampTool_->options().sampleMode == CloneSampleMode::AllLayers) ||
       (spotHealingTool_->isActive() && spotHealingTool_->options().sampleAllLayers)) &&
      !underlayImage_.isNull();
  state.altHeld = altHeld_;
  state.cursorInside = cursorInside_;
  state.spaceOrPanning = spaceHeld_ || panning_;
  state.cursorPos = cursorPos_ - origin;
  state.selectionMask = selectionMask_;
  state.selectionDragOffsetImg = selectionDragOffsetImg_;
  state.marchingAntsPhase = marchingAntsPhase_;

  for (ICanvasTool* tool : toolDispatchOrder_) {
    tool->fillOverlayState(state, artboard, origin);
  }
  return state;
}

QImage PaintingCanvas::buildCurrentTargetBaseImage() const {
  const int w = displayWidth();
  const int h = displayHeight();
  if (w <= 0 || h <= 0) {
    return {};
  }
  const auto& tgtSurf = targetSurface_ ? targetSurface_ : surface_;
  const QPoint tgtOff = targetSurface_ ? targetLayerOffset_ : layerOffset_;
  if (tgtSurf && tgtSurf->isTiled()) {
    if (static_cast<std::int64_t>(w) * h > memoryBudget().maxInMemoryCanvasPixels) {
      return {};
    }
    QImage base =
        tgtSurf->readRegion(QRect(0, 0, tgtSurf->displayWidth(), tgtSurf->displayHeight()));
    if (tgtOff.isNull() && base.width() == w && base.height() == h &&
        committedFloatingImage_.isNull()) {
      return base;
    }
    QImage aligned(w, h, QImage::Format_ARGB32_Premultiplied);
    aligned.fill(Qt::transparent);
    QPainter p(&aligned);
    p.setCompositionMode(QPainter::CompositionMode_SourceOver);
    p.drawImage(tgtOff, base);
    if (!committedFloatingImage_.isNull() && !committedFloatingRectImg_.isEmpty()) {
      p.drawImage(committedFloatingRectImg_.topLeft(), committedFloatingImage_);
    }
    return aligned;
  }
  if (tgtSurf && tgtSurf->isValid() && tgtOff.isNull() &&
      tgtSurf->displayWidth() == w && tgtSurf->displayHeight() == h &&
      committedFloatingImage_.isNull()) {
    return tgtSurf->fullImage();
  }
  QImage aligned(w, h, QImage::Format_ARGB32_Premultiplied);
  aligned.fill(Qt::transparent);
  QPainter p(&aligned);
  p.setCompositionMode(QPainter::CompositionMode_SourceOver);
  if (tgtSurf && tgtSurf->isValid()) {
    p.drawImage(tgtOff, tgtSurf->fullImage());
  }
  if (!committedFloatingImage_.isNull() && !committedFloatingRectImg_.isEmpty()) {
    p.drawImage(committedFloatingRectImg_.topLeft(), committedFloatingImage_);
  }
  return aligned;
}

PixelRegionReader PaintingCanvas::makeTargetRegionReader() const {
  const auto surface = targetSurface_ ? targetSurface_ : surface_;
  const QPoint offset = targetSurface_ ? targetLayerOffset_ : layerOffset_;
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

void PaintingCanvas::setCpuPendingCommitOverlay(const QRect& rect, const QImage& image) {
  cpuPendingCommitRect_ = rect;
  cpuPendingCommitImage_ = image;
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
        ((cloneStampTool_->isActive() &&
          cloneStampTool_->options().sampleMode == CloneSampleMode::AllLayers) ||
         (spotHealingTool_->isActive() && spotHealingTool_->options().sampleAllLayers)) &&
        !underlayImage_.isNull();
    gpuSurface_->setViewState(
        localArt,
        camera_.scale,
        displayWidth(),
        displayHeight(),
        showUnderlay,
        cloneStampTool_->isStrokeActive());
    const QPointF gpuLayerOffset =
        QPointF(activeRenderLayerOffset()) +
        (moveTool_->isLiveWholeLayerDrag() ? moveTool_->dragOffsetImg() : QPointF{});
    gpuSurface_->setActiveLayerOffset(gpuLayerOffset);
    gpuSurface_->setMarchingAntsState(
        selectionDragOffsetImg_, marchingAntsPhase_, colorRangeTool_->hasPreviewImage());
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

  if (interactiveMotion && camera_.scale < kPixelatedZoomThreshold &&
      !cloneStampTool_->isStrokeActive()) {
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
        selectionDragOffsetImg_, marchingAntsPhase_, colorRangeTool_->hasPreviewImage());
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
  const bool tfActive = selTransformTool_->isActive();
  const std::uint64_t tfRev = tfActive ? selTransformTool_->revision() : 0;

  if (!cpuAntsCacheValid_ || cpuAntsMaskPtr_ != selectionMask_.get() ||
      cpuAntsArtboardRect_ != artRect || cpuAntsVisibleArt_ != visibleArt ||
      cpuAntsDragOffset_ != selectionDragOffsetImg_ || cpuAntsOverlay_.width() != visW ||
      cpuAntsOverlay_.height() != visH || cpuAntsTransformRev_ != tfRev) {
    cpuAntsMaskPtr_ = selectionMask_.get();
    cpuAntsArtboardRect_ = artRect;
    cpuAntsVisibleArt_ = visibleArt;
    cpuAntsDragOffset_ = selectionDragOffsetImg_;
    cpuAntsTransformRev_ = tfRev;
    cpuAntsEdgeCoords_.clear();

    const QImage& maskImg = selectionMask_->alphaImage();
    const int maskW = maskImg.width();
    const int maskH = maskImg.height();
    const int canvasW = std::max(1, displayWidth());
    const int canvasH = std::max(1, displayHeight());
    const double imgPerPxX = static_cast<double>(canvasW) / artboard.width;
    const double imgPerPxY = static_cast<double>(canvasH) / artboard.height;
    const int paddedW = visW + 2;

    if (tfActive) {
      const QTransform& invH = selTransformTool_->inverseHomography();
      const double visImgOrigX = (visibleArt.left() - artboard.x) * imgPerPxX;
      const double visImgOrigY = (visibleArt.top() - artboard.y) * imgPerPxY;
      const double m11 = invH.m11();
      const double m12 = invH.m12();
      const double m13 = invH.m13();
      const double m21 = invH.m21();
      const double m22 = invH.m22();
      const double m23 = invH.m23();
      const double m31 = invH.m31();
      const double m32 = invH.m32();
      const double m33 = invH.m33();
      const double wSign = selTransformTool_->wSign();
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
          if (rowCur[ux] && (!rowCur[ux - 1] || !rowCur[ux + 1] || !rowPrev[ux] || !rowNext[ux])) {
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
          if (rowCur[ux] && (!rowCur[ux - 1] || !rowCur[ux + 1] || !rowPrev[ux] || !rowNext[ux])) {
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
  const auto& renderSurface = activeRenderSurface();
  const int physW = std::max(1, static_cast<int>(std::lround(visibleArt.width() * dpr)));
  const int physH = std::max(1, static_cast<int>(std::lround(visibleArt.height() * dpr)));
  const QRectF artRect(artboard.x, artboard.y, artboard.width, artboard.height);

  if (viewportCacheValid_ && cachedSurfacePtr_ == renderSurface.get() &&
      cachedArtboardRect_ == artRect && cachedVisibleArt_ == visibleArt &&
      std::abs(cachedDpr_ - dpr) < 1e-6 && viewportCache_.width() == physW &&
      viewportCache_.height() == physH) {
    return;
  }

  cachedSurfacePtr_ = renderSurface.get();
  cachedArtboardRect_ = artRect;
  cachedVisibleArt_ = visibleArt;
  cachedDpr_ = dpr;
  cachedMipIndex_ = 0;

  if (renderSurface && renderSurface->isValid()) {
    cachedMipIndex_ = renderSurface->selectMipLevelIndex(artboard.width * dpr, artboard.height * dpr);
    const QImage& mip = renderSurface->mipLevel(cachedMipIndex_);

    const double srcX = (visibleArt.left() - artboard.x) / artboard.width * mip.width();
    const double srcY = (visibleArt.top() - artboard.y) / artboard.height * mip.height();
    const double srcW = visibleArt.width() / artboard.width * mip.width();
    const double srcH = visibleArt.height() / artboard.height * mip.height();

    viewportCache_ = resampleLanczos2(mip, QRectF(srcX, srcY, srcW, srcH), physW, physH);
    if (colorAdjustmentLut_.isValid()) {
      colorAdjustmentLut_.applyToPremulImage(viewportCache_);
    }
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
  if (gpuSurface_ || dirtyImgRect.isEmpty() || !cloneStampTool_->isStrokeActive() ||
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

  QImage miniMip = cloneStampTool_->extractRegion(QRect(tileL0X, tileL0Y, tileL0W, tileL0H));
  if (miniMip.isNull()) {
    return;
  }
  for (std::size_t step = 0; step < cachedMipIndex_; ++step) {
    miniMip = halveImageBox2x2(miniMip);
  }

  const QRectF shiftedSrc(mipSrcX - mipX0, mipSrcY - mipY0, mipSrcW, mipSrcH);
  resampleLanczos2Region(miniMip, shiftedSrc, viewportCache_, destClip);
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

bool PaintingCanvas::anyOverlayToolActive() const {
  return cloneStampTool_->isActive() || lassoTool_->isActive() || spotHealingTool_->isActive() ||
         colorRangeTool_->isActive() || eyedropperTool_->isActive();
}

void PaintingCanvas::setSurface(std::shared_ptr<const ImageSurface> surface, bool preserveCamera) {
  if (!movePreviewBaseActive_ && surface_ == surface && blankWidth_ == 0 && blankHeight_ == 0 &&
      preserveCamera) {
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
  movePreviewBaseActive_ = false;
  movePreviewBaseSurface_.reset();
  movePreviewBaseOffset_ = {};
  blankWidth_ = 0;
  blankHeight_ = 0;
  cpuLastStreamLevel_ = -1;
  cpuLastStreamTileRange_ = QRect();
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

void PaintingCanvas::setTargetLayerSurface(
    std::shared_ptr<const ImageSurface> targetSurface,
    const QPoint& targetOffset) {
  targetSurface_ = std::move(targetSurface);
  targetLayerOffset_ = targetOffset;
}

void PaintingCanvas::setLayerGeometry(int canvasW, int canvasH, const QPoint& layerOffset) {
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
  if (!movePreviewBaseActive_ && !surface_ && blankWidth_ == clampedW &&
      blankHeight_ == clampedH && preserveCamera) {
    return;
  }
  const int prevW = displayWidth();
  const int prevH = displayHeight();
  surface_.reset();
  movePreviewBaseActive_ = false;
  movePreviewBaseSurface_.reset();
  movePreviewBaseOffset_ = {};
  targetSurface_.reset();
  targetLayerOffset_ = QPoint(0, 0);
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
  movePreviewBaseActive_ = false;
  movePreviewBaseSurface_.reset();
  movePreviewBaseOffset_ = {};
  selectionMask_.reset();
  lassoTool_->cancel();
  moveTool_->cancel();
  spotHealingTool_->cancel();
  selTransformTool_->cancel();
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

// Public tool façade forwarding to decoupled ICanvasTool controllers
void PaintingCanvas::setCloneStampActive(bool active) {
  altHeld_ = false;
  cloneStampTool_->setActive(active);
}
void PaintingCanvas::setCloneStampOptions(const CloneStampUiOptions& options) {
  cloneStampTool_->setOptions(options);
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
  cloneStampTool_->clearSample();
}
std::optional<QPointF> PaintingCanvas::cloneSamplePoint() const {
  return cloneStampTool_->samplePoint();
}

void PaintingCanvas::setLassoActive(bool active) {
  altHeld_ = false;
  shiftHeld_ = false;
  lassoTool_->setActive(active);
}
void PaintingCanvas::setLassoOptions(const LassoUiOptions& options) {
  lassoTool_->setOptions(options);
}
void PaintingCanvas::setSelectionMask(std::shared_ptr<const SelectionMask> selectionMask) {
  selectionMask_ = std::move(selectionMask);
  if (selTransformTool_->isActive()) {
    selTransformTool_->cancel();
  }
  lassoTool_->cancel();
  invalidateCpuAntsCache();
  if (gpuSurface_) {
    gpuSurface_->setSelectionMask(selectionMask_);
    gpuSurface_->setMarchingAntsState(
        selectionDragOffsetImg_, marchingAntsPhase_, colorRangeTool_->hasPreviewImage());
  }
  updateMarchingAntsTimer();
  syncCursorOverlayOnly();
}

void PaintingCanvas::beginSelectionTransform(SelectionTransformMode mode) {
  lassoTool_->cancel();
  moveTool_->cancel();
  spotHealingTool_->cancel();
  selTransformTool_->begin(mode);
}
void PaintingCanvas::setSelectionTransformMode(SelectionTransformMode mode) {
  selTransformTool_->setMode(mode);
}
bool PaintingCanvas::isSelectionTransformActive() const {
  return selTransformTool_->isActive();
}
SelectionTransformMode PaintingCanvas::selectionTransformMode() const {
  return selTransformTool_->mode();
}
std::array<QPointF, 4> PaintingCanvas::selectionTransformQuad() const {
  return selTransformTool_->quadImg();
}
void PaintingCanvas::flipSelectionTransformHorizontal() {
  selTransformTool_->flipHorizontal();
}
void PaintingCanvas::flipSelectionTransformVertical() {
  selTransformTool_->flipVertical();
}
void PaintingCanvas::rotateSelectionTransform90(bool clockwise) {
  selTransformTool_->rotate90(clockwise);
}
void PaintingCanvas::resetSelectionTransform() {
  selTransformTool_->reset();
}
void PaintingCanvas::commitSelectionTransform() {
  selTransformTool_->commit();
}
void PaintingCanvas::cancelSelectionTransform() {
  selTransformTool_->cancel();
}

void PaintingCanvas::setSpotHealingActive(bool active) {
  spotHealingTool_->setActive(active);
}
void PaintingCanvas::setSpotHealingOptions(const SpotHealingUiOptions& options) {
  spotHealingTool_->setOptions(options);
}

void PaintingCanvas::setMoveActive(bool active) {
  moveTool_->setActive(active);
}
void PaintingCanvas::setMoveOptions(const MoveToolUiOptions& options) {
  moveTool_->setOptions(options);
}
void PaintingCanvas::setMoveContentBounds(const QRect& bounds) {
  moveTool_->setContentBounds(bounds);
}
void PaintingCanvas::setMoveDragLayersProvider(MoveDragLayersProvider provider) {
  moveDragLayersProvider_ = std::move(provider);
}

MoveDragVisualLayers PaintingCanvas::prepareMoveDragLayers() const {
  if (moveDragLayersProvider_) {
    return moveDragLayersProvider_();
  }
  MoveDragVisualLayers fallback;
  fallback.activeSurface = targetSurface_ ? targetSurface_ : surface_;
  fallback.activeOffset = targetSurface_ ? targetLayerOffset_ : layerOffset_;
  fallback.committedFloatingImage = committedFloatingImage_;
  fallback.committedFloatingRectImg = committedFloatingRectImg_;
  return fallback;
}

void PaintingCanvas::setMovePreviewBaseSurface(
    std::shared_ptr<const ImageSurface> baseSurface,
    const QPoint& baseOffset) {
  movePreviewBaseActive_ = true;
  movePreviewBaseSurface_ = std::move(baseSurface);
  movePreviewBaseOffset_ = baseOffset;
  cpuLastStreamLevel_ = -1;
  cpuLastStreamTileRange_ = QRect();

  if (gpuSurface_) {
    if (movePreviewBaseSurface_ && movePreviewBaseSurface_->isValid()) {
      gpuSurface_->setSurface(movePreviewBaseSurface_);
      gpuSurface_->setActiveLayerOffset(QPointF(movePreviewBaseOffset_));
    } else {
      gpuSurface_->setBlankCanvas(displayWidth(), displayHeight());
      gpuSurface_->setActiveLayerOffset({});
    }
  } else {
    invalidateViewportCache();
    update();
  }
}

void PaintingCanvas::clearMovePreviewBaseSurface(bool restoreNow) {
  if (!movePreviewBaseActive_) {
    return;
  }
  movePreviewBaseActive_ = false;
  movePreviewBaseSurface_.reset();
  movePreviewBaseOffset_ = {};
  cpuLastStreamLevel_ = -1;
  cpuLastStreamTileRange_ = QRect();

  if (!restoreNow) {
    return;
  }
  if (gpuSurface_) {
    if (surface_ && surface_->isValid()) {
      gpuSurface_->setSurface(surface_);
      gpuSurface_->setActiveLayerOffset(QPointF(layerOffset_));
    } else if (blankWidth_ > 0 && blankHeight_ > 0) {
      gpuSurface_->setBlankCanvas(blankWidth_, blankHeight_);
      gpuSurface_->setActiveLayerOffset({});
    } else {
      gpuSurface_->clearCanvas();
    }
  } else {
    invalidateViewportCache();
    update();
  }
}

QImage PaintingCanvas::applyDisplayColorLuts(const QImage& image) const {
  const DisplayColorLut& displayLut = systemDisplayColorLut();
  if ((!colorAdjustmentLut_.isValid() && !displayLut.isValid()) || image.isNull()) {
    return image;
  }
  QImage copy = image.copy();
  if (colorAdjustmentLut_.isValid()) {
    colorAdjustmentLut_.applyToPremulImage(copy);
  }
  if (displayLut.isValid()) {
    displayLut.applyToPremulImage(copy);
  }
  return copy;
}

void PaintingCanvas::setColorRangeSampling(bool active, ColorRangeEyedropperMode mode) {
  colorRangeTool_->setSampling(active, mode);
}
void PaintingCanvas::setColorRangePreviewImage(QImage previewImage) {
  colorRangeTool_->setPreviewImage(std::move(previewImage));
}

void PaintingCanvas::setColorAdjustmentLut(const DisplayColorLut& lut) {
  colorAdjustmentLut_ = lut;
  if (gpuSurface_) {
    gpuSurface_->setAdjustmentLut(lut);
  }
  invalidateViewportCache();
  update();
}

void PaintingCanvas::setEyedropperActive(bool active) {
  eyedropperTool_->setActive(active);
}

void PaintingCanvas::setEyedropperPinMode(bool pinMode) {
  eyedropperTool_->setPinMode(pinMode);
}

void PaintingCanvas::setColorSamplerPins(
    std::vector<CanvasOverlayState::ColorSamplerPinVisual> pins) {
  eyedropperTool_->setSamplerPins(std::move(pins));
}

void PaintingCanvas::setEyedropperHoverColors(
    bool valid,
    const QColor& beforeColor,
    const QColor& afterColor) {
  eyedropperTool_->setHoverColors(valid, beforeColor, afterColor);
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

      if (overlay.showUnderlay && !underlayImage_.isNull()) {
        drawLayerSlice(underlayImage_);
      }

      const auto& renderSurf = activeRenderSurface();
      const QPoint renderOff = activeRenderLayerOffset();
      const QPointF liveMoveOff =
          moveTool_->isLiveWholeLayerDrag() ? moveTool_->dragOffsetImg() : QPointF{};
      const QPointF totalLayerOff = QPointF(renderOff) + liveMoveOff;
      const bool nonStandardLayerRect =
          renderSurf && renderSurf->isValid() &&
          (std::abs(totalLayerOff.x()) > 1e-4 || std::abs(totalLayerOff.y()) > 1e-4 ||
           renderSurf->displayWidth() != imageW || renderSurf->displayHeight() != imageH);

      auto applyLutCopy = [&](const QImage& img) -> QImage {
        return applyDisplayColorLuts(img);
      };

      if (renderSurf && renderSurf->isValid() && renderSurf->isTiled()) {
        auto pyramid = renderSurf->tiledPyramid();
        const double sx = artboard.width / imageW;
        const double sy = artboard.height / imageH;
        const double layerVpX = artboard.x + totalLayerOff.x() * sx;
        const double layerVpY = artboard.y + totalLayerOff.y() * sy;
        const QRectF layerVp(
            layerVpX, layerVpY, renderSurf->displayWidth() * sx, renderSurf->displayHeight() * sy);

        const QImage& ovMip =
            renderSurf->selectMipLevel(layerVp.width() * dpr, layerVp.height() * dpr);
        painter.setRenderHint(QPainter::SmoothPixmapTransform, true);
        painter.drawImage(layerVp, applyLutCopy(ovMip));

        if (pyramid) {
          const int ovLevel = pyramid->overviewLevel();
          const double effZoomPhys = std::max(1e-4, camera_.scale * dpr);
          const int desiredLevel =
              std::clamp(static_cast<int>(std::floor(-std::log2(effZoomPhys))), 0, ovLevel);
          if (desiredLevel < ovLevel) {
            const double lw = static_cast<double>(renderSurf->displayWidth());
            const double lh = static_cast<double>(renderSurf->displayHeight());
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
              if (desiredLevel != cpuLastStreamLevel_ || tileRange != cpuLastStreamTileRange_ ||
                  pyramid->activeRequestGeneration() != cpuStreamGen_) {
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
                  const QImage tileImg = renderSurf->getTileCached(tKey);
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

        QRect liveRect;
        QImage liveImg;
        if (cloneStampTool_->isStrokeActive() && !cloneStampTool_->strokeDirtyBounds().isEmpty()) {
          liveRect = cloneStampTool_->strokeDirtyBounds();
          liveImg = cloneStampTool_->extractRegion(liveRect);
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
      } else if (nonStandardLayerRect && !cloneStampTool_->isStrokeActive()) {
        const double sx = artboard.width / imageW;
        const double sy = artboard.height / imageH;
        const QRectF layerVp(
            artboard.x + totalLayerOff.x() * sx,
            artboard.y + totalLayerOff.y() * sy,
            renderSurf->displayWidth() * sx,
            renderSurf->displayHeight() * sy);
        const QImage& img =
            usePixelated ? renderSurf->fullImage()
                         : renderSurf->selectMipLevel(layerVp.width() * dpr, layerVp.height() * dpr);
        painter.drawImage(layerVp, applyLutCopy(img));
      } else if (usePixelated) {
        if (cloneStampTool_->isStrokeActive()) {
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
            const QImage slice = applyLutCopy(cloneStampTool_->extractRegion(extractRect));
            painter.drawImage(visibleArt, slice, QRectF(srcX - rx0, srcY - ry0, srcW, srcH));
          }
        } else if (renderSurf && renderSurf->isValid()) {
          drawLayerSlice(applyLutCopy(renderSurf->fullImage()));
        }
      } else if (cpuInteractivePreview_ && !cloneStampTool_->isStrokeActive()) {
        if (renderSurf && renderSurf->isValid()) {
          drawLayerSlice(
              applyLutCopy(renderSurf->selectMipLevel(artboard.width * dpr, artboard.height * dpr)));
        }
      } else if ((renderSurf && renderSurf->isValid()) || cloneStampTool_->isStrokeActive()) {
        ensureViewportCache(artboard, visibleArt, dpr);
        painter.setRenderHint(QPainter::SmoothPixmapTransform, false);
        painter.drawImage(visibleArt.topLeft(), viewportCache_);
      }

      if (moveTool_->isInteracting() && !moveTool_->cutBasePatch().isNull() &&
          !moveTool_->cutBaseRectImg().isEmpty()) {
        const QRect& cutRect = moveTool_->cutBaseRectImg();
        const QRectF holeVp(
            artboard.x + (cutRect.x() / static_cast<double>(imageW)) * artboard.width,
            artboard.y + (cutRect.y() / static_cast<double>(imageH)) * artboard.height,
            (cutRect.width() / static_cast<double>(imageW)) * artboard.width,
            (cutRect.height() / static_cast<double>(imageH)) * artboard.height);
        painter.fillRect(holeVp, checkerBrush_);
        painter.setRenderHint(QPainter::SmoothPixmapTransform, !usePixelated);
        painter.drawImage(holeVp, moveTool_->cutBasePatch());
      }

      CanvasOverlayRenderer::drawCloneShowOverlay(
          painter, artboard, camera_.scale, imageW, imageH, overlay);

      if (camera_.scale >= kPixelGridZoomThreshold) {
        const double step = camera_.scale;
        QPen gridPen(QColor(255, 255, 255, 36));
        gridPen.setCosmetic(true);
        gridPen.setWidth(1);
        painter.setPen(gridPen);

        const int startCol =
            std::max(1, static_cast<int>(std::floor((visibleArt.left() - artboard.x) / step)));
        const int endCol = std::min(
            imageW - 1, static_cast<int>(std::ceil((visibleArt.right() - artboard.x) / step)));
        for (int col = startCol; col <= endCol; ++col) {
          const double x = artboard.x + col * step;
          painter.drawLine(QPointF(x, visibleArt.top()), QPointF(x, visibleArt.bottom()));
        }

        const int startRow =
            std::max(1, static_cast<int>(std::floor((visibleArt.top() - artboard.y) / step)));
        const int endRow = std::min(
            imageH - 1, static_cast<int>(std::ceil((visibleArt.bottom() - artboard.y) / step)));
        for (int row = startRow; row <= endRow; ++row) {
          const double y = artboard.y + row * step;
          painter.drawLine(QPointF(visibleArt.left(), y), QPointF(visibleArt.right(), y));
        }
      }

      painter.restore();
    }

    painter.save();
    painter.setClipRect(innerViewport);
    QPen outlinePen(QColor(0x4a, 0x4a, 0x4a));
    outlinePen.setCosmetic(true);
    painter.setPen(outlinePen);
    painter.setBrush(Qt::NoBrush);
    painter.drawRect(artRect);

    if (overlay.colorRangeSamplingActive || !overlay.colorRangePreviewImage.isNull()) {
      CanvasOverlayRenderer::drawColorRangeOverlay(painter, artboard, overlay);
    } else {
      if (!overlay.selTransformActive &&
          (overlay.moveActive || !overlay.moveFloatingImage.isNull() ||
           !overlay.moveAboveImage.isNull())) {
        CanvasOverlayRenderer::drawMoveOverlay(
            painter, artboard, camera_.scale, imageW, imageH, overlay);
      }
      if (!visibleArt.isEmpty() && selectionMask_ && !selectionMask_->isEmpty() &&
          selectionMask_->hasVisibleContour()) {
        ensureCpuAntsOverlay(artboard, visibleArt);
        if (!cpuAntsOverlay_.isNull()) {
          painter.setRenderHint(QPainter::SmoothPixmapTransform, false);
          painter.drawImage(visibleArt.topLeft(), cpuAntsOverlay_);
        }
      }
      if (overlay.selTransformActive) {
        CanvasOverlayRenderer::drawSelectionTransformOverlay(
            painter, artboard, imageW, imageH, overlay);
      } else {
        CanvasOverlayRenderer::drawSpotHealingOverlay(
            painter, artboard, camera_.scale, imageW, imageH, overlay);
        CanvasOverlayRenderer::drawSelectionAndLassoOverlay(
            painter, artboard, imageW, imageH, overlay);
        CanvasOverlayRenderer::drawCloneCursorAndCrosshair(
            painter, artboard, camera_.scale, imageW, imageH, overlay);
        if (overlay.eyedropperActive || !overlay.colorSamplerPins.empty()) {
          CanvasOverlayRenderer::drawColorCalibrationOverlay(
              painter, artboard, imageW, imageH, overlay);
        }
      }
    }
    painter.restore();
  }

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
  ctrlHeld_ = event->modifiers().testFlag(Qt::ControlModifier);

  const bool isMiddle = event->button() == Qt::MiddleButton;
  const bool isSpaceLeft = spaceHeld_ && event->button() == Qt::LeftButton;
  if (isMiddle || isSpaceLeft) {
    if (isSpaceLeft && (ctrlHeld_ || altHeld_)) {
      const double factor = altHeld_ ? (1.0 / 1.25) : 1.25;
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

  const ArtboardRect artboard = currentArtboardRect();
  for (ICanvasTool* tool : toolDispatchOrder_) {
    if (tool->onMousePress(event, artboard)) {
      return;
    }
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

  if (hasContent()) {
    const ArtboardRect artboard = currentArtboardRect();
    for (ICanvasTool* tool : toolDispatchOrder_) {
      if (tool->onMouseMove(event, artboard)) {
        return;
      }
    }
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

  const ArtboardRect artboard = currentArtboardRect();
  for (ICanvasTool* tool : toolDispatchOrder_) {
    if (tool->onMouseRelease(event, artboard)) {
      return;
    }
  }
  QFrame::mouseReleaseEvent(event);
}

void PaintingCanvas::mouseDoubleClickEvent(QMouseEvent* event) {
  if (hasContent()) {
    const ArtboardRect artboard = currentArtboardRect();
    for (ICanvasTool* tool : toolDispatchOrder_) {
      if (tool->onMouseDoubleClick(event, artboard)) {
        return;
      }
    }
  }
  QFrame::mouseDoubleClickEvent(event);
}

void PaintingCanvas::contextMenuEvent(QContextMenuEvent* event) {
  if (hasContent()) {
    for (ICanvasTool* tool : toolDispatchOrder_) {
      if (tool->onContextMenu(event)) {
        return;
      }
    }
  }
  QFrame::contextMenuEvent(event);
}

void PaintingCanvas::enterEvent(QEnterEvent* event) {
  cursorInside_ = true;
  cursorPos_ = event->position();
  updateCursorShape();
  if (anyOverlayToolActive()) {
    syncCursorOverlayOnly();
  }
  QFrame::enterEvent(event);
}

void PaintingCanvas::leaveEvent(QEvent* event) {
  cursorInside_ = false;
  if (anyOverlayToolActive()) {
    syncCursorOverlayOnly();
  }
  QFrame::leaveEvent(event);
}

void PaintingCanvas::keyPressEvent(QKeyEvent* event) {
  if (!hasContent()) {
    QFrame::keyPressEvent(event);
    return;
  }

  for (ICanvasTool* tool : toolDispatchOrder_) {
    if (tool->onKeyPress(event)) {
      return;
    }
  }

  if (event->key() == Qt::Key_Escape && selectionMask_ && !selectionMask_->isEmpty()) {
    emit selectionDeselectRequested();
    event->accept();
    return;
  }

  if (event->key() == Qt::Key_Alt && !event->isAutoRepeat()) {
    altHeld_ = true;
    updateCursorShape();
    if (cloneStampTool_->isActive() || lassoTool_->isActive() || colorRangeTool_->isActive()) {
      syncCursorOverlayOnly();
    }
  }

  if (event->key() == Qt::Key_Control && !event->isAutoRepeat()) {
    ctrlHeld_ = true;
    if (selTransformTool_->isActive()) {
      updateCursorShape();
    }
  }

  if (event->key() == Qt::Key_Shift && !event->isAutoRepeat()) {
    shiftHeld_ = true;
    if (lassoTool_->isActive() || colorRangeTool_->isActive()) {
      syncCursorOverlayOnly();
    }
  }

  if (event->key() == Qt::Key_Space) {
    if (!event->isAutoRepeat()) {
      setSpacePanHeld(true, event->modifiers());
    }
    event->accept();
    return;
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
    if (cloneStampTool_->isActive() || lassoTool_->isActive() || colorRangeTool_->isActive()) {
      syncCursorOverlayOnly();
    }
  }

  if (event->key() == Qt::Key_Control && !event->isAutoRepeat()) {
    ctrlHeld_ = false;
    if (selTransformTool_->isActive()) {
      updateCursorShape();
    }
  }

  if (event->key() == Qt::Key_Shift && !event->isAutoRepeat()) {
    shiftHeld_ = false;
    if (lassoTool_->isActive() || colorRangeTool_->isActive()) {
      syncCursorOverlayOnly();
    }
  }

  if (event->key() == Qt::Key_Space) {
    if (!event->isAutoRepeat()) {
      setSpacePanHeld(false, event->modifiers());
    }
    event->accept();
    return;
  }
  QFrame::keyReleaseEvent(event);
}

void PaintingCanvas::focusOutEvent(QFocusEvent* event) {
  setSpacePanHeld(false, Qt::NoModifier);
  QFrame::focusOutEvent(event);
}

bool PaintingCanvas::isCursorOverViewport() const {
  if (!isVisible() || !cursorInside_) {
    return false;
  }
  if (statusOverlay_ && statusOverlay_->isVisible() && statusOverlay_->underMouse()) {
    return false;
  }
  if ((hScrollBar_ && hScrollBar_->isVisible() && hScrollBar_->underMouse()) ||
      (vScrollBar_ && vScrollBar_->isVisible() && vScrollBar_->underMouse())) {
    return false;
  }
  const QRect viewportRect(0, 0, viewportWidth(), viewportHeight());
  const QPoint pt = cursorPos_.toPoint();
  if (statusOverlay_ && statusOverlay_->isVisible() &&
      statusOverlay_->geometry().contains(pt)) {
    return false;
  }
  return viewportRect.contains(pt);
}

void PaintingCanvas::setSpacePanHeld(bool held, Qt::KeyboardModifiers modifiers) {
  const bool hadModifiers = altHeld_ || shiftHeld_ || ctrlHeld_;
  altHeld_ = modifiers.testFlag(Qt::AltModifier);
  shiftHeld_ = modifiers.testFlag(Qt::ShiftModifier);
  ctrlHeld_ = modifiers.testFlag(Qt::ControlModifier);

  if (held) {
    if (!spaceHeld_) {
      spaceHeld_ = true;
      updateCursorShape();
      if (cloneStampTool_->isActive() || lassoTool_->isActive() ||
          spotHealingTool_->isActive()) {
        syncCursorOverlayOnly();
      }
    }
    return;
  }

  const bool wasPanning = panning_;
  const bool wasSpaceHeld = spaceHeld_;
  spaceHeld_ = false;
  panning_ = false;
  if (wasPanning) {
    updateCursorShape();
    syncRenderView(false);
  } else {
    updateCursorShape();
    if ((wasSpaceHeld || hadModifiers) &&
        (cloneStampTool_->isActive() || lassoTool_->isActive() ||
         spotHealingTool_->isActive())) {
      syncCursorOverlayOnly();
    }
  }
}

bool PaintingCanvas::eventFilter(QObject* watched, QEvent* event) {
  const QEvent::Type type = event->type();
  if (type == QEvent::ApplicationDeactivate ||
      (type == QEvent::WindowDeactivate && watched == window())) {
    if (spaceHeld_ || panning_ || altHeld_ || shiftHeld_ || ctrlHeld_) {
      setSpacePanHeld(false, Qt::NoModifier);
    }
    return QFrame::eventFilter(watched, event);
  }

  if (type != QEvent::KeyPress && type != QEvent::KeyRelease) {
    return QFrame::eventFilter(watched, event);
  }

  auto* watchedWidget = qobject_cast<QWidget*>(watched);
  if (!watchedWidget || watchedWidget == this) {
    return QFrame::eventFilter(watched, event);
  }

  auto* keyEvent = static_cast<QKeyEvent*>(event);
  if (keyEvent->key() != Qt::Key_Space) {
    return QFrame::eventFilter(watched, event);
  }

  if (type == QEvent::KeyRelease) {
    if (!spaceHeld_) {
      return QFrame::eventFilter(watched, event);
    }
    if (!keyEvent->isAutoRepeat()) {
      setSpacePanHeld(false, keyEvent->modifiers());
    }
    keyEvent->accept();
    return true;
  }

  // QEvent::KeyPress for Qt::Key_Space while another widget has keyboard focus
  if (spaceHeld_) {
    // Consume auto-repeat Space presses so the focused control does not trigger while panning
    keyEvent->accept();
    return true;
  }

  if (!hasContent() || !isVisible() || !isEnabled()) {
    return QFrame::eventFilter(watched, event);
  }
  if (QApplication::activePopupWidget() != nullptr) {
    return QFrame::eventFilter(watched, event);
  }
  QWidget* topWin = window();
  if (!topWin) {
    return QFrame::eventFilter(watched, event);
  }
  if (QWidget* activeModal = QApplication::activeModalWidget();
      activeModal != nullptr && activeModal != topWin) {
    return QFrame::eventFilter(watched, event);
  }
  QWidget* watchedWin = watchedWidget->window();
  const bool sameWindowHierarchy =
      (watchedWin == topWin) ||
      (watchedWin && watchedWin->parentWidget() && watchedWin->parentWidget()->window() == topWin);
  if (!sameWindowHierarchy) {
    return QFrame::eventFilter(watched, event);
  }
  if (isTextEditingWidget(watchedWidget) || isTextEditingWidget(QApplication::focusWidget())) {
    return QFrame::eventFilter(watched, event);
  }
  if (!isCursorOverViewport()) {
    return QFrame::eventFilter(watched, event);
  }

  if (!keyEvent->isAutoRepeat()) {
    setSpacePanHeld(true, keyEvent->modifiers());
  }
  keyEvent->accept();
  return true;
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
    return;
  }
  if (spaceHeld_ && hasContent()) {
    setCursor(Qt::OpenHandCursor);
    return;
  }
  if (hasContent()) {
    const ArtboardRect artboard = currentArtboardRect();
    for (ICanvasTool* tool : toolDispatchOrder_) {
      if (const auto shape = tool->cursorShape(artboard); shape.has_value()) {
        setCursor(*shape);
        return;
      }
    }
  }
  unsetCursor();
}

}  // namespace xuandu
