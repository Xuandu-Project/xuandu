#pragma once

#include <QImage>
#include <QRect>
#include <QRectF>

namespace xuandu {

// Fast, mathematically exact 2x2 unweighted box-average halving on Format_ARGB32_Premultiplied.
// Eliminates cascaded filter blur across mipmap levels and runs ~4x faster than generic scaling.
QImage halveImageBox2x2(const QImage& source);

// Updates ONLY the destination sub-rect affected by `sourceDirtyRect` from `source` into `dest`
// (where dest is the 1/2-size mip level of source). O(dirtyArea) instead of O(fullImage).
QRect halveImageBox2x2DirtyRegion(
    const QImage& source,
    const QRect& sourceDirtyRect,
    QImage& dest);

// Photoshop-grade separable Lanczos-2 resampler (Format_ARGB32_Premultiplied).
// Maps `sourceRect` (in source image coordinates) to `destImage` at exact 1:1 physical pixels,
// optionally restricted to `destClipRect` (in destImage pixel coordinates) for ultra-fast
// partial dirty-rect updates during live brush strokes.
// Preserves premultiplied alpha invariants (0 <= r,g,b <= a <= 255).
void resampleLanczos2Region(
    const QImage& source,
    const QRectF& sourceRect,
    QImage& destImage,
    const QRect& destClipRect = {});

// Convenience helper allocating a fresh Format_ARGB32_Premultiplied target image.
QImage resampleLanczos2(
    const QImage& source,
    const QRectF& sourceRect,
    int destWidth,
    int destHeight);

}  // namespace xuandu
