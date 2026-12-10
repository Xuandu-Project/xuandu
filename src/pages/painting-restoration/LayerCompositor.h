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

}  // namespace compositor

}  // namespace xuandu
