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
    std::size_t activeGroupIdx,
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

  QImage composite(canvasW, canvasH, QImage::Format_ARGB32_Premultiplied);
  composite.fill(Qt::transparent);
  QPainter painter(&composite);
  painter.setCompositionMode(QPainter::CompositionMode_SourceOver);
  painter.setRenderHint(QPainter::SmoothPixmapTransform, true);

  auto drawLayerRec = [&](const PaintingLayerRecord& layer) {
    if (layer.surface && layer.surface->isValid()) {
      painter.drawImage(layer.offsetX, layer.offsetY, layer.surface->fullImage());
    }
    if (state.floatingSelection.isActive() && state.floatingSelection.layerId == layer.id) {
      painter.drawImage(
          state.floatingSelection.currentRect().topLeft(), state.floatingSelection.pixels);
    }
  };

  bool drewAnyInGroup = false;
  if (activeGroupIdx < state.groups.size()) {
    for (const auto& layer : state.groups[activeGroupIdx].layers) {
      if ((layer.surface && layer.surface->isValid()) ||
          (state.floatingSelection.isActive() && state.floatingSelection.layerId == layer.id)) {
        drawLayerRec(layer);
        drewAnyInGroup = true;
      }
    }
  }

  if (!drewAnyInGroup) {
    for (const auto& group : state.groups) {
      for (const auto& layer : group.layers) {
        if ((layer.surface && layer.surface->isValid()) ||
            (state.floatingSelection.isActive() && state.floatingSelection.layerId == layer.id)) {
          drawLayerRec(layer);
        }
      }
    }
  }

  return composite;
}

QImage compositeUnderlayFull(
    const PaintingDocumentSnapshot& state,
    const PaintingLayerRecord& active,
    std::size_t activeGroupIdx) {
  if (activeGroupIdx >= state.groups.size()) {
    return {};
  }

  const auto& groupLayers = state.groups[activeGroupIdx].layers;
  std::vector<const PaintingLayerRecord*> belowLayers;
  for (const auto& layer : groupLayers) {
    if (layer.id == active.id) {
      break;
    }
    if (layer.surface && layer.surface->isValid()) {
      belowLayers.push_back(&layer);
    }
  }
  if (belowLayers.empty()) {
    return {};
  }

  const QSize canvasSize = resolveLayerCanvasDisplaySize(active);
  if (static_cast<std::int64_t>(canvasSize.width()) * canvasSize.height() >
      maxInMemoryCanvasPixels()) {
    return {};
  }
  QImage underlay(canvasSize.width(), canvasSize.height(), QImage::Format_ARGB32_Premultiplied);
  underlay.fill(Qt::transparent);
  QPainter painter(&underlay);
  painter.setCompositionMode(QPainter::CompositionMode_SourceOver);
  painter.setRenderHint(QPainter::SmoothPixmapTransform, true);
  for (const auto* layer : belowLayers) {
    painter.drawImage(layer->offsetX, layer->offsetY, layer->surface->fullImage());
  }
  return underlay;
}

QImage compositeRegion(
    const PaintingDocumentSnapshot& state,
    const PaintingLayerRecord& active,
    std::size_t activeGroupIdx,
    const QRect& canvasRect,
    CloneSampleMode sampleMode) {
  if (canvasRect.isEmpty()) {
    return {};
  }

  auto compositeLayerInto = [&](const PaintingLayerRecord& layer, QPainter& painter) {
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
    if (state.floatingSelection.isActive() && state.floatingSelection.layerId == layer.id) {
      const QRect flRect = state.floatingSelection.currentRect();
      const QRect overlap = canvasRect.intersected(flRect);
      if (!overlap.isEmpty()) {
        painter.drawImage(
            overlap.topLeft() - canvasRect.topLeft(),
            state.floatingSelection.pixels,
            overlap.translated(-flRect.topLeft()));
      }
    }
  };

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
    compositeLayerInto(active, p);
    return out;
  }

  QImage out(canvasRect.size(), QImage::Format_ARGB32_Premultiplied);
  out.fill(Qt::transparent);
  QPainter p(&out);
  p.setCompositionMode(QPainter::CompositionMode_SourceOver);

  bool drewAnyInGroup = false;
  if (activeGroupIdx < state.groups.size()) {
    for (const auto& layer : state.groups[activeGroupIdx].layers) {
      if ((layer.surface && layer.surface->isValid()) ||
          (state.floatingSelection.isActive() && state.floatingSelection.layerId == layer.id)) {
        compositeLayerInto(layer, p);
        drewAnyInGroup = true;
      }
    }
  }
  if (!drewAnyInGroup) {
    for (const auto& group : state.groups) {
      for (const auto& layer : group.layers) {
        if ((layer.surface && layer.surface->isValid()) ||
            (state.floatingSelection.isActive() && state.floatingSelection.layerId == layer.id)) {
          compositeLayerInto(layer, p);
        }
      }
    }
  }
  return out;
}

}  // namespace xuandu::compositor
