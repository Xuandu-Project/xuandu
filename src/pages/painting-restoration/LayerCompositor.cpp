#include "pages/painting-restoration/LayerCompositor.h"

#include <QPainter>

#include <algorithm>
#include <cstring>
#include <vector>

#include "core/config/MemoryBudget.h"

namespace xuandu::compositor {

namespace {

inline std::int64_t maxInMemoryCanvasPixels() {
  return std::max<std::int64_t>(1, memoryBudget().maxInMemoryCanvasPixels);
}

QPainter::CompositionMode toPainterMode(LayerBlendMode mode) {
  switch (mode) {
    case LayerBlendMode::PassThrough:
    case LayerBlendMode::Normal:
      return QPainter::CompositionMode_SourceOver;
    case LayerBlendMode::Multiply:
      return QPainter::CompositionMode_Multiply;
    case LayerBlendMode::Screen:
      return QPainter::CompositionMode_Screen;
    case LayerBlendMode::Overlay:
      return QPainter::CompositionMode_Overlay;
    case LayerBlendMode::SoftLight:
      return QPainter::CompositionMode_SoftLight;
    case LayerBlendMode::Darken:
      return QPainter::CompositionMode_Darken;
    case LayerBlendMode::Lighten:
      return QPainter::CompositionMode_Lighten;
    case LayerBlendMode::Difference:
      return QPainter::CompositionMode_Difference;
  }
  return QPainter::CompositionMode_SourceOver;
}

bool layerHasDrawablePixels(
    const PaintingLayerRecord& layer,
    const FloatingSelectionState* floating) {
  if (layer.surface && layer.surface->isValid()) {
    return true;
  }
  return floating != nullptr && floating->isActive() && floating->layerId == layer.id;
}

void drawLayerRegionWithStyle(
    QPainter& painter,
    const PaintingLayerRecord& layer,
    const FloatingSelectionState* floating,
    const QRect& canvasRect,
    double extraOpacity = 1.0) {
  const double op =
      std::clamp(static_cast<double>(layer.opacity) / 100.0, 0.0, 1.0) * std::clamp(extraOpacity, 0.0, 1.0);
  if (op <= 1e-4) {
    return;
  }

  painter.save();
  painter.setCompositionMode(toPainterMode(layer.blendMode));
  painter.setOpacity(op);

  if (layer.surface && layer.surface->isValid()) {
    const QRect layerRect(
        layer.offsetX,
        layer.offsetY,
        layer.surface->displayWidth(),
        layer.surface->displayHeight());
    const QRect overlap = canvasRect.intersected(layerRect);
    if (!overlap.isEmpty()) {
      const QImage slice =
          layer.surface->readRegion(overlap.translated(-layer.offsetX, -layer.offsetY));
      if (!slice.isNull()) {
        painter.drawImage(overlap.topLeft() - canvasRect.topLeft(), slice);
      }
    }
  }

  if (floating != nullptr && floating->isActive() && floating->layerId == layer.id) {
    const QRect flRect = floating->currentRect();
    const QRect overlap = canvasRect.intersected(flRect);
    if (!overlap.isEmpty()) {
      painter.drawImage(
          overlap.topLeft() - canvasRect.topLeft(),
          floating->pixels,
          overlap.translated(-flRect.topLeft()));
    }
  }
  painter.restore();
}

void drawGroupRegion(
    QPainter& painter,
    const PaintingGroupRecord& group,
    const FloatingSelectionState* floating,
    const QRect& canvasRect) {
  if (!group.visible || group.opacity <= 0) {
    return;
  }
  bool anyVisibleChild = false;
  for (const auto& layer : group.layers) {
    if (layer.visible && layer.opacity > 0 && layerHasDrawablePixels(layer, floating)) {
      anyVisibleChild = true;
      break;
    }
  }
  if (!anyVisibleChild) {
    return;
  }

  const bool isolatedGroup =
      (group.blendMode != LayerBlendMode::PassThrough) || (group.opacity < 100);
  if (!isolatedGroup) {
    for (const auto& layer : group.layers) {
      if (layer.visible && layer.opacity > 0 && layerHasDrawablePixels(layer, floating)) {
        drawLayerRegionWithStyle(painter, layer, floating, canvasRect);
      }
    }
    return;
  }

  // Photoshop isolated group compositing: render children into offscreen group buffer,
  // then composite group buffer onto document using group opacity & group blend mode.
  QImage groupBuf(canvasRect.size(), QImage::Format_ARGB32_Premultiplied);
  groupBuf.fill(Qt::transparent);
  {
    QPainter gp(&groupBuf);
    gp.setRenderHint(QPainter::SmoothPixmapTransform, true);
    for (const auto& layer : group.layers) {
      if (layer.visible && layer.opacity > 0 && layerHasDrawablePixels(layer, floating)) {
        drawLayerRegionWithStyle(gp, layer, floating, canvasRect);
      }
    }
  }
  painter.save();
  painter.setCompositionMode(toPainterMode(group.blendMode));
  painter.setOpacity(std::clamp(static_cast<double>(group.opacity) / 100.0, 0.0, 1.0));
  painter.drawImage(0, 0, groupBuf);
  painter.restore();
}

}  // namespace

QRect computeOpaqueContentBounds(const QImage& img) {
  if (img.isNull()) {
    return {};
  }
  const int w = img.width();
  const int h = img.height();
  int minX = w;
  int minY = h;
  int maxX = -1;
  int maxY = -1;
  for (int y = 0; y < h; ++y) {
    const auto* row = reinterpret_cast<const QRgb*>(img.constScanLine(y));
    int first = -1;
    int last = -1;
    for (int x = 0; x < w; ++x) {
      if (qAlpha(row[x]) > 0) {
        if (first < 0) {
          first = x;
        }
        last = x;
      }
    }
    if (first >= 0) {
      minX = std::min(minX, first);
      maxX = std::max(maxX, last);
      minY = std::min(minY, y);
      maxY = std::max(maxY, y);
    }
  }
  if (maxX < minX || maxY < minY) {
    return {};
  }
  return QRect(minX, minY, maxX - minX + 1, maxY - minY + 1);
}

QRgb compositePremulOver(QRgb dst, QRgb src) {
  const int sa = qAlpha(src);
  if (sa == 0) {
    return dst;
  }
  if (sa == 255) {
    return src;
  }
  const int invSa = 255 - sa;
  const int outA = std::min(255, sa + (qAlpha(dst) * invSa + 127) / 255);
  const int outR = std::min(outA, qRed(src) + (qRed(dst) * invSa + 127) / 255);
  const int outG = std::min(outA, qGreen(src) + (qGreen(dst) * invSa + 127) / 255);
  const int outB = std::min(outA, qBlue(src) + (qBlue(dst) * invSa + 127) / 255);
  return qRgba(outR, outG, outB, outA);
}

QSize resolveLayerCanvasDisplaySize(const PaintingLayerRecord& layer) {
  if (layer.canvasDisplayWidth > 0 && layer.canvasDisplayHeight > 0) {
    return {layer.canvasDisplayWidth, layer.canvasDisplayHeight};
  }
  if (layer.surface && layer.surface->isValid()) {
    return {layer.surface->displayWidth(), layer.surface->displayHeight()};
  }
  return {std::max(1, layer.width), std::max(1, layer.height)};
}

void compositeRectOntoLayerNonDestructive(
    PaintingLayerRecord& layer,
    const QRect& floatRect,
    const QImage& floatingImg) {
  if (floatRect.isEmpty() || floatingImg.isNull()) {
    return;
  }

  if (layer.surface && layer.surface->isValid()) {
    const QRect layerRect(
        layer.offsetX, layer.offsetY, layer.surface->displayWidth(), layer.surface->displayHeight());
    const QRect unionRect = layerRect.united(floatRect);

    if (unionRect == layerRect || layer.surface->isTiled()) {
      // Fast incremental COW path (works O(patch) for both in-memory and out-of-core BigTIFF)
      const QRect clipped = floatRect.intersected(layerRect);
      if (clipped.isEmpty()) {
        return;
      }
      const QRect localRect = clipped.translated(-layer.offsetX, -layer.offsetY);
      QImage patched = layer.surface->readRegion(localRect);
      const int fOffX = clipped.left() - floatRect.left();
      const int fOffY = clipped.top() - floatRect.top();
      for (int row = 0; row < localRect.height(); ++row) {
        const auto* fRow =
            reinterpret_cast<const QRgb*>(floatingImg.constScanLine(fOffY + row)) + fOffX;
        auto* pRow = reinterpret_cast<QRgb*>(patched.scanLine(row));
        for (int col = 0; col < localRect.width(); ++col) {
          pRow[col] = compositePremulOver(pRow[col], fRow[col]);
        }
      }
      auto updated = layer.surface->withPatchedRegion(localRect, patched);
      if (updated && updated->isValid()) {
        layer.surface = std::move(updated);
      }
      return;
    }

    const QImage& baseImg = layer.surface->fullImage();

    // Expand layer buffer to hold both existing pixels and off-canvas floating pixels (zero crop)
    QImage expanded(unionRect.size(), QImage::Format_ARGB32_Premultiplied);
    expanded.fill(Qt::transparent);
    const int baseOffX = layerRect.left() - unionRect.left();
    const int baseOffY = layerRect.top() - unionRect.top();
    for (int row = 0; row < baseImg.height(); ++row) {
      const auto* sRow = reinterpret_cast<const QRgb*>(baseImg.constScanLine(row));
      auto* dRow = reinterpret_cast<QRgb*>(expanded.scanLine(baseOffY + row)) + baseOffX;
      std::memcpy(dRow, sRow, static_cast<std::size_t>(baseImg.width()) * sizeof(QRgb));
    }
    const int flOffX = floatRect.left() - unionRect.left();
    const int flOffY = floatRect.top() - unionRect.top();
    for (int row = 0; row < floatRect.height(); ++row) {
      const auto* fRow = reinterpret_cast<const QRgb*>(floatingImg.constScanLine(row));
      auto* dRow = reinterpret_cast<QRgb*>(expanded.scanLine(flOffY + row)) + flOffX;
      for (int col = 0; col < floatRect.width(); ++col) {
        dRow[col] = compositePremulOver(dRow[col], fRow[col]);
      }
    }
    const int origW = layer.surface ? layer.surface->originalWidth() : std::max(1, layer.width);
    const int origH = layer.surface ? layer.surface->originalHeight() : std::max(1, layer.height);
    const bool wasProxy = layer.surface ? layer.surface->isProxy() : false;
    const QString fmt = layer.surface ? layer.surface->format() : QStringLiteral("png");
    const std::int64_t fbytes = layer.surface ? layer.surface->fileSizeBytes() : 0;
    auto expandedSurf = ImageSurface::fromDecodedImage(
        std::move(expanded), origW, origH, wasProxy, fmt, fbytes);
    if (expandedSurf && expandedSurf->isValid()) {
      layer.surface = std::move(expandedSurf);
      layer.offsetX = unionRect.left();
      layer.offsetY = unionRect.top();
    }
    return;
  }

  // Previously blank layer receives floating pixels at floatRect
  auto newSurf = ImageSurface::fromDecodedImage(
      floatingImg.copy(), floatRect.width(), floatRect.height(), false, QStringLiteral("png"), 0);
  if (newSurf && newSurf->isValid()) {
    layer.kind = PaintingLayerKind::Image;
    layer.surface = std::move(newSurf);
    layer.offsetX = floatRect.left();
    layer.offsetY = floatRect.top();
  }
}

void flattenFloatingIntoSnapshot(PaintingDocumentSnapshot& state) {
  if (!state.floatingSelection.isActive()) {
    return;
  }
  const FloatingSelectionState fl = std::move(state.floatingSelection);
  state.floatingSelection = {};
  for (auto& group : state.groups) {
    for (auto& layer : group.layers) {
      if (layer.id == fl.layerId) {
        compositeRectOntoLayerNonDestructive(layer, fl.currentRect(), fl.pixels);
        return;
      }
    }
  }
}

QImage buildCanvasAlignedLayerImage(
    const PaintingLayerRecord& layer,
    const FloatingSelectionState* floating) {
  const QSize canvasSize = resolveLayerCanvasDisplaySize(layer);
  const int cw = canvasSize.width();
  const int ch = canvasSize.height();
  const bool hasFloatForLayer =
      floating != nullptr && floating->isActive() && floating->layerId == layer.id;

  if (layer.surface && layer.surface->isValid() && layer.surface->isTiled()) {
    if (static_cast<std::int64_t>(cw) * ch > maxInMemoryCanvasPixels()) {
      return layer.surface->overviewImage();
    }
    const QImage fullTiled = layer.surface->readRegion(
        QRect(0, 0, layer.surface->displayWidth(), layer.surface->displayHeight()));
    if (layer.offsetX == 0 && layer.offsetY == 0 && fullTiled.width() == cw &&
        fullTiled.height() == ch && !hasFloatForLayer) {
      return fullTiled;
    }
    QImage out(cw, ch, QImage::Format_ARGB32_Premultiplied);
    out.fill(Qt::transparent);
    QPainter p(&out);
    p.setCompositionMode(QPainter::CompositionMode_SourceOver);
    p.drawImage(layer.offsetX, layer.offsetY, fullTiled);
    if (hasFloatForLayer) {
      p.drawImage(floating->currentRect().topLeft(), floating->pixels);
    }
    return out;
  }

  if (layer.surface && layer.surface->isValid() && layer.offsetX == 0 && layer.offsetY == 0 &&
      layer.surface->displayWidth() == cw && layer.surface->displayHeight() == ch &&
      !hasFloatForLayer) {
    return layer.surface->fullImage();
  }

  QImage out(cw, ch, QImage::Format_ARGB32_Premultiplied);
  out.fill(Qt::transparent);
  QPainter p(&out);
  p.setCompositionMode(QPainter::CompositionMode_SourceOver);
  if (layer.surface && layer.surface->isValid()) {
    p.drawImage(layer.offsetX, layer.offsetY, layer.surface->fullImage());
  }
  if (hasFloatForLayer) {
    const QRect fr = floating->currentRect();
    p.drawImage(fr.topLeft(), floating->pixels);
  }
  return out;
}

QImage compositeCloneSourceFull(
    const PaintingDocumentSnapshot& state,
    const PaintingLayerRecord& active,
    std::size_t /*activeGroupIdx*/,
    CloneSampleMode sampleMode) {
  if (sampleMode == CloneSampleMode::CurrentLayer) {
    return buildCanvasAlignedLayerImage(active, &state.floatingSelection);
  }

  const QSize canvasSize = resolveLayerCanvasDisplaySize(active);
  const int canvasW = canvasSize.width();
  const int canvasH = canvasSize.height();
  if (static_cast<std::int64_t>(canvasW) * canvasH > maxInMemoryCanvasPixels()) {
    return {};
  }
  return compositeDocumentRegion(state, QRect(0, 0, canvasW, canvasH));
}

QImage compositeUnderlayFull(
    const PaintingDocumentSnapshot& state,
    const PaintingLayerRecord& active,
    std::size_t /*activeGroupIdx*/) {
  const QSize canvasSize = resolveLayerCanvasDisplaySize(active);
  if (static_cast<std::int64_t>(canvasSize.width()) * canvasSize.height() >
      maxInMemoryCanvasPixels()) {
    return {};
  }

  // Collect all visible layers strictly below `active` across the entire document stack
  PaintingDocumentSnapshot belowState;
  belowState.floatingSelection = state.floatingSelection;
  bool reachedActive = false;
  bool anyBelow = false;
  for (const auto& group : state.groups) {
    if (reachedActive) {
      break;
    }
    if (!group.visible || group.opacity <= 0) {
      for (const auto& layer : group.layers) {
        if (layer.id == active.id) {
          reachedActive = true;
          break;
        }
      }
      continue;
    }
    PaintingGroupRecord copyGroup = group;
    copyGroup.layers.clear();
    for (const auto& layer : group.layers) {
      if (layer.id == active.id) {
        reachedActive = true;
        break;
      }
      if (layer.visible && layer.opacity > 0 && layer.surface && layer.surface->isValid()) {
        copyGroup.layers.push_back(layer);
        anyBelow = true;
      }
    }
    if (!copyGroup.layers.empty()) {
      belowState.groups.push_back(std::move(copyGroup));
    }
  }
  if (!anyBelow) {
    return {};
  }
  return compositeDocumentRegion(belowState, QRect(0, 0, canvasSize.width(), canvasSize.height()));
}

QImage compositeRegion(
    const PaintingDocumentSnapshot& state,
    const PaintingLayerRecord& active,
    std::size_t /*activeGroupIdx*/,
    const QRect& canvasRect,
    CloneSampleMode sampleMode) {
  if (canvasRect.isEmpty()) {
    return {};
  }

  if (sampleMode == CloneSampleMode::CurrentLayer) {
    const bool hasFloat =
        state.floatingSelection.isActive() && state.floatingSelection.layerId == active.id;
    if (active.surface && active.surface->isValid() && !hasFloat) {
      const QRect layerRect(
          active.offsetX,
          active.offsetY,
          active.surface->displayWidth(),
          active.surface->displayHeight());
      if (layerRect.contains(canvasRect)) {
        return active.surface->readRegion(canvasRect.translated(-active.offsetX, -active.offsetY));
      }
    }
    QImage out(canvasRect.size(), QImage::Format_ARGB32_Premultiplied);
    out.fill(Qt::transparent);
    QPainter p(&out);
    p.setCompositionMode(QPainter::CompositionMode_SourceOver);
    if (active.surface && active.surface->isValid()) {
      const QRect layerRect(
          active.offsetX,
          active.offsetY,
          active.surface->displayWidth(),
          active.surface->displayHeight());
      const QRect overlap = canvasRect.intersected(layerRect);
      if (!overlap.isEmpty()) {
        const QImage slice =
            active.surface->readRegion(overlap.translated(-active.offsetX, -active.offsetY));
        if (!slice.isNull()) {
          p.drawImage(overlap.topLeft() - canvasRect.topLeft(), slice);
        }
      }
    }
    if (hasFloat) {
      const QRect flRect = state.floatingSelection.currentRect();
      const QRect overlap = canvasRect.intersected(flRect);
      if (!overlap.isEmpty()) {
        p.drawImage(
            overlap.topLeft() - canvasRect.topLeft(),
            state.floatingSelection.pixels,
            overlap.translated(-flRect.topLeft()));
      }
    }
    return out;
  }

  return compositeDocumentRegion(state, canvasRect);
}

QImage compositeDocumentRegion(
    const PaintingDocumentSnapshot& state,
    const QRect& canvasRect) {
  if (canvasRect.isEmpty()) {
    return {};
  }
  QImage out(canvasRect.size(), QImage::Format_ARGB32_Premultiplied);
  out.fill(Qt::transparent);
  QPainter p(&out);
  p.setRenderHint(QPainter::SmoothPixmapTransform, true);
  for (const auto& group : state.groups) {
    drawGroupRegion(p, group, &state.floatingSelection, canvasRect);
  }
  return out;
}

QImage compositeOrderedLayersRegion(
    const std::vector<const PaintingLayerRecord*>& orderedLayers,
    const FloatingSelectionState* floating,
    const QRect& canvasRect,
    bool respectVisibility) {
  if (canvasRect.isEmpty()) {
    return {};
  }
  QImage out(canvasRect.size(), QImage::Format_ARGB32_Premultiplied);
  out.fill(Qt::transparent);
  QPainter p(&out);
  p.setRenderHint(QPainter::SmoothPixmapTransform, true);
  for (const PaintingLayerRecord* layer : orderedLayers) {
    if (!layer) {
      continue;
    }
    if (respectVisibility && (!layer->visible || layer->opacity <= 0)) {
      continue;
    }
    if (layerHasDrawablePixels(*layer, floating)) {
      drawLayerRegionWithStyle(p, *layer, floating, canvasRect);
    }
  }
  return out;
}

std::shared_ptr<const ImageSurface> buildCompositeDisplaySurface(
    const PaintingDocumentSnapshot& state,
    const PaintingLayerRecord* activeRef,
    const QSize& canvasDisplaySize,
    QPoint& outSurfaceOffset) {
  outSurfaceOffset = QPoint(0, 0);
  if (canvasDisplaySize.width() <= 0 || canvasDisplaySize.height() <= 0) {
    return nullptr;
  }

  // Count visible drawable layers and detect whether we can take the O(1) zero-copy fast path
  const PaintingLayerRecord* soleLayer = nullptr;
  const PaintingGroupRecord* soleGroup = nullptr;
  int visibleDrawableCount = 0;
  std::shared_ptr<TiledImagePyramid> baseTiledPyramid;

  for (const auto& group : state.groups) {
    if (!group.visible || group.opacity <= 0) {
      continue;
    }
    for (const auto& layer : group.layers) {
      if (!layer.visible || layer.opacity <= 0) {
        continue;
      }
      if (!layerHasDrawablePixels(layer, &state.floatingSelection)) {
        continue;
      }
      ++visibleDrawableCount;
      soleLayer = &layer;
      soleGroup = &group;
      if (!baseTiledPyramid && layer.surface && layer.surface->isTiled()) {
        baseTiledPyramid = layer.surface->tiledPyramid();
      }
    }
  }

  if (visibleDrawableCount == 0) {
    return nullptr;
  }

  // Fast Path 1: Single visible image layer at 100% opacity, Normal/PassThrough blend, no floating override
  if (visibleDrawableCount == 1 && soleLayer && soleGroup && soleLayer->surface &&
      soleLayer->surface->isValid() && soleLayer->opacity == 100 && soleGroup->opacity == 100 &&
      soleLayer->blendMode == LayerBlendMode::Normal &&
      (soleGroup->blendMode == LayerBlendMode::PassThrough ||
       soleGroup->blendMode == LayerBlendMode::Normal)) {
    const bool hasFloat = state.floatingSelection.isActive() &&
                          state.floatingSelection.layerId == soleLayer->id;
    if (!hasFloat || (activeRef && activeRef->id == soleLayer->id)) {
      outSurfaceOffset = QPoint(soleLayer->offsetX, soleLayer->offsetY);
      return soleLayer->surface;
    }
  }

  const int cw = canvasDisplaySize.width();
  const int ch = canvasDisplaySize.height();
  const int origW = (activeRef && activeRef->width > 0) ? activeRef->width : cw;
  const int origH = (activeRef && activeRef->height > 0) ? activeRef->height : ch;
  const bool isProxy = (activeRef && activeRef->surface) ? activeRef->surface->isProxy() : false;
  const QString fmt =
      (activeRef && activeRef->surface) ? activeRef->surface->format() : QStringLiteral("png");
  const std::int64_t fbytes =
      (activeRef && activeRef->surface) ? activeRef->surface->fileSizeBytes() : 0;

  // Fast Path 2: Out-of-core Giant Tiled BigTIFF multi-layer composite (> 64 MP or tiled pyramid base)
  if (baseTiledPyramid != nullptr ||
      static_cast<std::int64_t>(cw) * ch > maxInMemoryCanvasPixels()) {
    const int ovLevel = baseTiledPyramid ? baseTiledPyramid->overviewLevel() : 0;
    const int step = 1 << ovLevel;
    const int ovW = std::max(1, (cw + step - 1) / step);
    const int ovH = std::max(1, (ch + step - 1) / step);

    QImage overview(ovW, ovH, QImage::Format_ARGB32_Premultiplied);
    overview.fill(Qt::transparent);
    {
      QPainter op(&overview);
      op.setRenderHint(QPainter::SmoothPixmapTransform, true);
      const double scaleX = static_cast<double>(ovW) / static_cast<double>(cw);
      const double scaleY = static_cast<double>(ovH) / static_cast<double>(ch);
      for (const auto& group : state.groups) {
        if (!group.visible || group.opacity <= 0) {
          continue;
        }
        const double grpOp = std::clamp(static_cast<double>(group.opacity) / 100.0, 0.0, 1.0);
        for (const auto& layer : group.layers) {
          if (!layer.visible || layer.opacity <= 0) {
            continue;
          }
          const double opVal =
              std::clamp(static_cast<double>(layer.opacity) / 100.0, 0.0, 1.0) * grpOp;
          op.save();
          op.setCompositionMode(toPainterMode(
              group.blendMode != LayerBlendMode::PassThrough ? group.blendMode : layer.blendMode));
          op.setOpacity(opVal);
          if (layer.surface && layer.surface->isValid()) {
            const QImage& srcOv =
                layer.surface->isTiled() ? layer.surface->overviewImage() : layer.surface->fullImage();
            const QRectF dstRect(
                layer.offsetX * scaleX,
                layer.offsetY * scaleY,
                layer.surface->displayWidth() * scaleX,
                layer.surface->displayHeight() * scaleY);
            op.drawImage(dstRect, srcOv);
          }
          if (state.floatingSelection.isActive() && state.floatingSelection.layerId == layer.id) {
            const QRect fr = state.floatingSelection.currentRect();
            const QRectF dstRect(
                fr.x() * scaleX, fr.y() * scaleY, fr.width() * scaleX, fr.height() * scaleY);
            op.drawImage(dstRect, state.floatingSelection.pixels);
          }
          op.restore();
        }
      }
    }

    // Capture an immutable snapshot of visible groups/layers for thread-safe lazy tile compositing
    auto snap = std::make_shared<PaintingDocumentSnapshot>(state);
    auto level0Producer = [snap, cw, ch](int tx, int ty) -> QImage {
      const int x0 = tx * kPyramidTileSize;
      const int y0 = ty * kPyramidTileSize;
      const int tw = std::min(kPyramidTileSize, cw - x0);
      const int th = std::min(kPyramidTileSize, ch - y0);
      if (tw <= 0 || th <= 0) {
        return {};
      }
      return compositeDocumentRegion(*snap, QRect(x0, y0, tw, th));
    };

    auto derived = TiledImagePyramid::createDerived(
        cw,
        ch,
        ovLevel,
        std::move(overview),
        std::move(level0Producer),
        baseTiledPyramid ? baseTiledPyramid->filePath() : QString{},
        fbytes);
    if (!derived) {
      return nullptr;
    }
    return ImageSurface::fromTiledPyramid(std::move(derived), fmt);
  }

  // Standard in-memory PS multi-layer composite (<= 64 MP)
  QImage composite = compositeDocumentRegion(state, QRect(0, 0, cw, ch));
  return ImageSurface::fromDecodedImage(std::move(composite), origW, origH, isProxy, fmt, fbytes);
}

QImage compositeVisibleLayersTight(
    const PaintingDocumentSnapshot& state,
    const QSize& canvasDisplaySize,
    QRect& outRectImg) {
  outRectImg = QRect();
  const int cw = canvasDisplaySize.width();
  const int ch = canvasDisplaySize.height();
  if (cw <= 0 || ch <= 0) {
    return {};
  }

  const QRect canvasBounds(0, 0, cw, ch);
  QRect tightRect;
  bool anyTiled = false;
  for (const auto& group : state.groups) {
    if (!group.visible || group.opacity <= 0) {
      continue;
    }
    for (const auto& layer : group.layers) {
      if (!layer.visible || layer.opacity <= 0) {
        continue;
      }
      if (layer.surface && layer.surface->isValid()) {
        const QRect layerRect(
            layer.offsetX,
            layer.offsetY,
            layer.surface->displayWidth(),
            layer.surface->displayHeight());
        const QRect clipped = layerRect.intersected(canvasBounds);
        if (!clipped.isEmpty()) {
          tightRect = tightRect.isEmpty() ? clipped : tightRect.united(clipped);
        }
        if (layer.surface->isTiled()) {
          anyTiled = true;
        }
      }
      if (state.floatingSelection.isActive() && state.floatingSelection.layerId == layer.id) {
        const QRect clipped = state.floatingSelection.currentRect().intersected(canvasBounds);
        if (!clipped.isEmpty()) {
          tightRect = tightRect.isEmpty() ? clipped : tightRect.united(clipped);
        }
      }
    }
  }

  if (tightRect.isEmpty()) {
    return {};
  }

  const std::int64_t area =
      static_cast<std::int64_t>(tightRect.width()) * static_cast<std::int64_t>(tightRect.height());
  if (!anyTiled && area <= maxInMemoryCanvasPixels()) {
    outRectImg = tightRect;
    return compositeDocumentRegion(state, tightRect);
  }

  // Bounded-RAM preview fallback when upper layers include giant tiled BigTIFFs
  const int maxDim = std::max(1, std::max(tightRect.width(), tightRect.height()));
  constexpr int kMaxOverlayDim = 4096;
  const double scale =
      (maxDim > kMaxOverlayDim) ? (static_cast<double>(kMaxOverlayDim) / maxDim) : 1.0;
  const int outW = std::max(1, static_cast<int>(std::lround(tightRect.width() * scale)));
  const int outH = std::max(1, static_cast<int>(std::lround(tightRect.height() * scale)));
  const double sx = static_cast<double>(outW) / tightRect.width();
  const double sy = static_cast<double>(outH) / tightRect.height();

  QImage preview(outW, outH, QImage::Format_ARGB32_Premultiplied);
  preview.fill(Qt::transparent);
  QPainter p(&preview);
  p.setRenderHint(QPainter::SmoothPixmapTransform, true);
  for (const auto& group : state.groups) {
    if (!group.visible || group.opacity <= 0) {
      continue;
    }
    const double grpOp = std::clamp(static_cast<double>(group.opacity) / 100.0, 0.0, 1.0);
    for (const auto& layer : group.layers) {
      if (!layer.visible || layer.opacity <= 0) {
        continue;
      }
      const double opVal =
          std::clamp(static_cast<double>(layer.opacity) / 100.0, 0.0, 1.0) * grpOp;
      p.save();
      p.setCompositionMode(toPainterMode(
          group.blendMode != LayerBlendMode::PassThrough ? group.blendMode : layer.blendMode));
      p.setOpacity(opVal);
      if (layer.surface && layer.surface->isValid()) {
        const QImage& srcImg =
            layer.surface->isTiled() ? layer.surface->overviewImage() : layer.surface->fullImage();
        const QRectF dstRect(
            (layer.offsetX - tightRect.x()) * sx,
            (layer.offsetY - tightRect.y()) * sy,
            layer.surface->displayWidth() * sx,
            layer.surface->displayHeight() * sy);
        p.drawImage(dstRect, srcImg);
      }
      if (state.floatingSelection.isActive() && state.floatingSelection.layerId == layer.id) {
        const QRect fr = state.floatingSelection.currentRect();
        const QRectF dstRect(
            (fr.x() - tightRect.x()) * sx,
            (fr.y() - tightRect.y()) * sy,
            fr.width() * sx,
            fr.height() * sy);
        p.drawImage(dstRect, state.floatingSelection.pixels);
      }
      p.restore();
    }
  }
  outRectImg = tightRect;
  return preview;
}

}  // namespace xuandu::compositor
