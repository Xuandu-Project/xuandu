#pragma once

#include <QImage>
#include <QMatrix3x3>
#include <QOpenGLFunctions_3_3_Core>
#include <QOpenGLWidget>
#include <QPointF>
#include <QRect>
#include <QRectF>
#include <QTransform>

#include <array>
#include <list>
#include <memory>
#include <optional>
#include <unordered_map>
#include <vector>

#include "core/imaging/ColorManagement.h"
#include "core/imaging/ImageSurface.h"
#include "core/imaging/SelectionMask.h"
#include "core/imaging/TiledImagePyramid.h"
#include "pages/painting-restoration/PaintingTypes.h"
#include "pages/painting-restoration/ViewportCamera.h"

class QOpenGLShaderProgram;
class QPainter;

namespace xuandu {

struct CanvasOverlayState {
  bool cloneStampActive = false;
  bool showUnderlay = false;
  bool altHeld = false;
  bool cursorInside = false;
  bool spaceOrPanning = false;
  bool strokeActive = false;
  double brushSizePx = 40.0;
  QPointF cursorPos;  // Local to the drawing surface
  std::optional<QPointF> samplePointImg;
  std::optional<QPointF> previewSourceImg;
  QImage cloneSourceImage;
  QPoint cloneSourceOriginImg;

  // Photoshop Lasso & Marching Ants overlay state
  std::shared_ptr<const SelectionMask> selectionMask;
  QPointF selectionDragOffsetImg;
  double marchingAntsPhase = 0.0;
  bool lassoActive = false;
  bool lassoDrawing = false;
  bool lassoMoving = false;
  bool lassoHoverInsideSelection = false;
  LassoSelectionMode effectiveLassoMode = LassoSelectionMode::Replace;
  std::vector<QPointF> lassoLivePoints;

  // Photoshop Spot Healing Brush overlay state
  bool spotHealingActive = false;
  bool spotHealingDrawing = false;
  double spotBrushSizePx = 40.0;
  std::vector<QPointF> spotStrokePoints;

  // Photoshop Color Range live preview & main-canvas eyedropper overlay
  bool colorRangeSamplingActive = false;
  ColorRangeEyedropperMode effectiveEyedropperMode = ColorRangeEyedropperMode::Sample;
  QImage colorRangePreviewImage;

  // Photoshop Move Tool overlay state (floating selection/copy, transform box, delta HUD)
  bool moveActive = false;
  bool moveDragging = false;
  bool moveDuplicateDrag = false;
  bool showTransformControls = true;
  QRect moveContentBoundsImg;
  QPointF moveDragOffsetImg;
  QRect moveFloatingRectImg;
  QImage moveFloatingImage;

  // Photoshop Transform Selection (Free Transform / Distort) overlay state
  bool selTransformActive = false;
  SelectionTransformMode selTransformMode = SelectionTransformMode::Distort;
  std::array<QPointF, 4> selTransformQuadImg = {};
  QPointF selTransformPivotImg;
  int selTransformHoverHandle = -1;
  int selTransformActiveHandle = -1;
  bool selTransformDragging = false;
  QString selTransformHudText;
};

class PaintingGpuSurface : public QOpenGLWidget, protected QOpenGLFunctions_3_3_Core {
  Q_OBJECT

 public:
  explicit PaintingGpuSurface(QWidget* parent = nullptr);
  ~PaintingGpuSurface() override;

  bool isGpuReady() const { return glInitialized_ && !glFailed_; }
  int maxTextureSize() const { return maxTextureSize_; }

  void setSurface(std::shared_ptr<const ImageSurface> surface);
  void adoptCommittedSurface(std::shared_ptr<const ImageSurface> surface);
  void setBlankCanvas(int width, int height);
  void clearCanvas();
  void setUnderlayImage(QImage underlayImage);
  void setSelectionMask(std::shared_ptr<const SelectionMask> selectionMask);
  void setMarchingAntsState(
      const QPointF& dragOffsetImg,
      double phase,
      bool hiddenByPreview);
  void setSelectionTransformInverse(
      bool active,
      const QTransform& invHomography,
      double wSign);
  void setActiveLayerOffset(const QPointF& offsetImg);

  // Queues an incremental Level-0 dirty patch for glTexSubImage2D upload on the next frame.
  void uploadDirtyRect(const QRect& dirtyRect, const QImage& regionPixels);

  // Live stroke overlay for out-of-core tiled BigTIFF Clone Stamp strokes (drawn above streamed tiles).
  void setLiveStrokeOverlay(const QRect& rectImg, const QImage& pixels);
  void clearLiveStrokeOverlay();

  void setViewState(
      const ArtboardRect& artboardLocal,
      double zoomScale,
      int imageWidth,
      int imageHeight,
      bool showUnderlay,
      bool strokeActive);

  // Shared Photoshop-style Clone Stamp Show Overlay, brush ring, crosshair & Alt target renderer.
  // Used by both GPU (PaintingGpuSurface) and CPU fallback (PaintingCanvas) for identical visuals.
  static void drawCloneShowOverlay(
      QPainter& painter,
      const ArtboardRect& artboard,
      double zoomScale,
      int imageWidth,
      int imageHeight,
      const CanvasOverlayState& overlay);
  static void drawCloneCursorAndCrosshair(
      QPainter& painter,
      const ArtboardRect& artboard,
      double zoomScale,
      int imageWidth,
      int imageHeight,
      const CanvasOverlayState& overlay);
  static void drawSelectionAndLassoOverlay(
      QPainter& painter,
      const ArtboardRect& artboard,
      int imageWidth,
      int imageHeight,
      const CanvasOverlayState& overlay);
  static void drawSpotHealingOverlay(
      QPainter& painter,
      const ArtboardRect& artboard,
      double zoomScale,
      int imageWidth,
      int imageHeight,
      const CanvasOverlayState& overlay);
  static void drawColorRangeOverlay(
      QPainter& painter,
      const ArtboardRect& artboard,
      const CanvasOverlayState& overlay);
  static void drawMoveOverlay(
      QPainter& painter,
      const ArtboardRect& artboard,
      double zoomScale,
      int imageWidth,
      int imageHeight,
      const CanvasOverlayState& overlay);
  static void drawSelectionTransformOverlay(
      QPainter& painter,
      const ArtboardRect& artboard,
      int imageWidth,
      int imageHeight,
      const CanvasOverlayState& overlay);

 signals:
  void gpuInitFailed();

 protected:
  void initializeGL() override;
  void resizeGL(int w, int h) override;
  void paintGL() override;

 private:
  struct GpuTile {
    GLuint textureId = 0;
    QRect contentRect;
    QRect texRect;
    bool mipmapsDirty = false;
  };

  struct TextureGrid {
    int imageWidth = 0;
    int imageHeight = 0;
    std::vector<GpuTile> tiles;
  };

  struct PendingPatch {
    QRect dirtyRect;
    QImage pixels;
  };

  struct StreamedGpuTileKey {
    const TiledImagePyramid* pyramid = nullptr;
    std::uint64_t dirtyRev = 0;
    int level = 0;
    int tx = 0;
    int ty = 0;

    bool operator==(const StreamedGpuTileKey& o) const noexcept {
      return pyramid == o.pyramid && dirtyRev == o.dirtyRev && level == o.level && tx == o.tx &&
             ty == o.ty;
    }
  };

  struct StreamedGpuTileKeyHash {
    std::size_t operator()(const StreamedGpuTileKey& k) const noexcept {
      const std::uint64_t a = reinterpret_cast<std::uintptr_t>(k.pyramid);
      const std::uint64_t b = k.dirtyRev;
      const std::uint64_t c = (static_cast<std::uint64_t>(k.level) << 40) ^
                              (static_cast<std::uint64_t>(k.tx) << 20) ^
                              static_cast<std::uint64_t>(k.ty);
      return static_cast<std::size_t>((a * 0x9e3779b97f4a7c15ULL) ^ (b * 0xbf58476d1ce4e5b9ULL) ^
                                      (c * 0x94d049bb133111ebULL));
    }
  };

  struct StreamedGpuTileEntry {
    GLuint textureId = 0;
    int width = 0;
    int height = 0;
  };

  void cleanupGlResources();
  void destroyGrid(TextureGrid& grid);
  void destroyStreamedTileCache();
  void destroyLiveStrokeTexture();
  void destroyDisplayLutTexture();
  void uploadDisplayLutTexture();
  void destroySelectionTexture();
  void uploadSelectionMaskTexture(const SelectionMask& mask);
  void uploadFullImageToGrid(const QImage& image, TextureGrid& grid);
  void allocateTransparentGrid(int width, int height, TextureGrid& grid);
  void applyPatchToGrid(const PendingPatch& patch, TextureGrid& grid);
  void ensureGridMipmaps(TextureGrid& grid);

  void drawSolidQuad(const QRectF& rectLocal, float r, float g, float b, float a);
  void drawCheckerQuad(const QRectF& rectLocal, double dpr);
  void drawBlankPixelGridQuad(const QRectF& rectLocal, double dpr);
  void drawMarchingAntsQuad(const QRectF& rectLocal, double dpr);
  void drawTextureGrid(
      const TextureGrid& grid,
      bool allowPixelGrid,
      double dpr,
      const QPointF& offsetImg = {},
      bool stretchToCanvas = false);
  bool drawTiledSurfaceStreamed(double dpr, const QPointF& offsetImg);
  void drawLiveStrokeOverlay(double dpr);

  bool glInitialized_ = false;
  bool glFailed_ = false;
  int maxTextureSize_ = 4096;

  std::unique_ptr<QOpenGLShaderProgram> shader_;
  GLuint vao_ = 0;
  GLuint vbo_ = 0;

  int locViewportSize_ = -1;
  int locQuadRect_ = -1;
  int locTexCoordRect_ = -1;
  int locTileOrigin_ = -1;
  int locTileSize_ = -1;
  int locImageSize_ = -1;
  int locTexSize_ = -1;
  int locColor_ = -1;
  int locScale_ = -1;
  int locDpr_ = -1;
  int locMode_ = -1;
  int locUsePixelated_ = -1;
  int locShowPixelGrid_ = -1;
  int locMaxLod_ = -1;
  int locSelOffsetUv_ = -1;
  int locSelStepUv_ = -1;
  int locAntsPhase_ = -1;
  int locSelUseMatrix_ = -1;
  int locSelInvMatrix_ = -1;
  int locSelMaskOrigin_ = -1;
  int locSelMaskSize_ = -1;
  int locSelStepImg_ = -1;
  int locSelWSign_ = -1;
  int locSelSrcBounds_ = -1;
  int locDisplayLut_ = -1;
  int locUseDisplayLut_ = -1;
  int locTex_ = -1;

  GLuint displayLutTex_ = 0;
  bool displayLutActive_ = false;

  TextureGrid activeGrid_;
  TextureGrid underlayGrid_;

  // GPU LRU tile texture cache for Out-of-Core multi-GB BigTIFF streaming (~256 MB VRAM cap)
  static constexpr std::size_t kMaxStreamedGpuTiles = 256;
  std::list<std::pair<StreamedGpuTileKey, StreamedGpuTileEntry>> streamedTileLru_;
  std::unordered_map<
      StreamedGpuTileKey,
      std::list<std::pair<StreamedGpuTileKey, StreamedGpuTileEntry>>::iterator,
      StreamedGpuTileKeyHash>
      streamedTileMap_;
  std::uint64_t tileRequestGeneration_ = 0;
  int lastStreamLevel_ = -1;
  QRect lastStreamTileRange_;

  GLuint selectionTex_ = 0;
  std::shared_ptr<const SelectionMask> pendingSelectionMask_;
  const SelectionMask* uploadedSelectionPtr_ = nullptr;
  bool selectionNeedsUpload_ = false;
  QPointF selDragOffsetImg_;
  bool selTransformActive_ = false;
  QMatrix3x3 selTransformInvMat_;
  float selTransformWSign_ = 1.0f;
  QPointF activeLayerOffsetImg_;
  double antsPhase_ = 0.0;
  bool antsHiddenByPreview_ = false;

  std::shared_ptr<const ImageSurface> pendingSurface_;
  const ImageSurface* uploadedSurfacePtr_ = nullptr;
  bool hasContent_ = false;
  bool blankCanvas_ = false;
  int blankWidth_ = 0;
  int blankHeight_ = 0;
  bool activeNeedsFullUpload_ = false;

  QImage pendingUnderlay_;
  bool underlayNeedsUpload_ = false;
  std::vector<PendingPatch> pendingPatches_;

  // Live Clone Stamp stroke overlay for tiled BigTIFF surfaces
  GLuint liveStrokeTex_ = 0;
  QRect liveStrokeRectImg_;
  QImage pendingLiveStrokeImage_;
  QRect pendingLiveStrokeRectImg_;
  bool liveStrokeNeedsUpload_ = false;

  ArtboardRect artboardLocal_;
  double zoomScale_ = 1.0;
  int imageWidth_ = 0;
  int imageHeight_ = 0;
  bool showUnderlay_ = false;
  bool strokeActive_ = false;
};

}  // namespace xuandu
