#pragma once

#include <QImage>
#include <QRect>
#include <QRgb>
#include <QSize>

#include <cstddef>

#include "pages/painting-restoration/PaintingDocumentModel.h"

namespace xuandu {

// Pure pixel & multi-layer compositing helpers decoupled from PaintingDocumentModel state transitions.
namespace compositor {

QRect computeOpaqueContentBounds(const QImage& img);

QRgb compositePremulOver(QRgb dst, QRgb src);

QSize resolveLayerCanvasDisplaySize(const PaintingLayerRecord& layer);

// Composites `floatingImg` at canvas-space `floatRect` onto `layer` without cropping off-canvas pixels.
void compositeRectOntoLayerNonDestructive(
    PaintingLayerRecord& layer,
    const QRect& floatRect,
    const QImage& floatingImg);

void flattenFloatingIntoSnapshot(PaintingDocumentSnapshot& state);

QImage buildCanvasAlignedLayerImage(
    const PaintingLayerRecord& layer,
    const FloatingSelectionState* floating);

QImage compositeCloneSourceFull(
    const PaintingDocumentSnapshot& state,
    const PaintingLayerRecord& active,
    std::size_t activeGroupIdx,
    CloneSampleMode sampleMode);

QImage compositeUnderlayFull(
    const PaintingDocumentSnapshot& state,
    const PaintingLayerRecord& active,
    std::size_t activeGroupIdx);

// On-demand O(canvasRect) region compositor supporting giant (10 GB+) tiled BigTIFFs.
QImage compositeRegion(
    const PaintingDocumentSnapshot& state,
    const PaintingLayerRecord& active,
    std::size_t activeGroupIdx,
    const QRect& canvasRect,
    CloneSampleMode sampleMode);

// Composites ALL visible groups & layers across the document (bottom -> top) within `canvasRect`,
// honoring Photoshop group PassThrough vs isolated opacity/blendMode and per-layer visibility/opacity/blendMode.
QImage compositeDocumentRegion(
    const PaintingDocumentSnapshot& state,
    const QRect& canvasRect);

// Composites an ordered list of layers (bottom -> top) within `canvasRect` (for Merge Down / Merge Selected / Merge Group).
QImage compositeOrderedLayersRegion(
    const std::vector<const PaintingLayerRecord*>& orderedLayers,
    const FloatingSelectionState* floating,
    const QRect& canvasRect,
    bool respectVisibility = true);

// Builds the viewport display surface for the entire visible layer stack (0-copy fast path for single layer,
// out-of-core derived TiledImagePyramid for multi-layer giant BigTIFFs, or standard in-memory composite).
std::shared_ptr<const ImageSurface> buildCompositeDisplaySurface(
    const PaintingDocumentSnapshot& state,
    const PaintingLayerRecord* activeRef,
    const QSize& canvasDisplaySize,
    QPoint& outSurfaceOffset);

// Renders a tight-bounded QImage covering all visible drawable layers in `state` within
// `canvasDisplaySize` (clamped to overview resolution for giant canvases > maxInMemoryCanvasPixels).
QImage compositeVisibleLayersTight(
    const PaintingDocumentSnapshot& state,
    const QSize& canvasDisplaySize,
    QRect& outRectImg);

}  // namespace compositor

}  // namespace xuandu
