#include "pages/painting-restoration/PaintingDocumentModel.h"

#include <QPainter>
#include <QRegularExpression>
#include <QUuid>

#include <cstring>

#include <algorithm>
#include <limits>

namespace xuandu {

namespace {

constexpr std::size_t kMaxHistoryDepth = 100;
constexpr std::int64_t kMaxInMemoryCanvasPixels = 64LL * 1024 * 1024;
const QString kDefaultGroupId = QStringLiteral("group-1");

QString generateUuid() {
  return QUuid::createUuid().toString(QUuid::WithoutBraces);
}

bool containsId(const std::vector<QString>& ids, const QString& target) {
  return std::find(ids.begin(), ids.end(), target) != ids.end();
}

}  // namespace

QString makeSequentialName(
    const QString& prefix,
    const std::unordered_set<QString>& existingNames) {
  for (int index = 1; index < std::numeric_limits<int>::max(); ++index) {
    const QString candidate = QStringLiteral("%1 %2").arg(prefix).arg(index);
    if (!existingNames.contains(candidate)) {
      return candidate;
    }
  }
  return QStringLiteral("%1 1").arg(prefix);
}

QString makeDuplicateName(
    const QString& originalName,
    const std::unordered_set<QString>& existingNames) {
  static const QRegularExpression kCopySuffixRegex(QStringLiteral("\\s+拷贝(?:\\s+\\d+)?$"));
  QString baseName = originalName;
  baseName.remove(kCopySuffixRegex);
  if (baseName.isEmpty()) {
    baseName = originalName;
  }

  const QString firstCopy = QStringLiteral("%1 拷贝").arg(baseName);
  if (!existingNames.contains(firstCopy)) {
    return firstCopy;
  }

  for (int index = 2; index < std::numeric_limits<int>::max(); ++index) {
    const QString candidate = QStringLiteral("%1 拷贝 %2").arg(baseName).arg(index);
    if (!existingNames.contains(candidate)) {
      return candidate;
    }
  }
  return firstCopy;
}

PaintingDocumentModel::PaintingDocumentModel() {
  present_.groups.push_back({kDefaultGroupId, QStringLiteral("组 1"), {}});
}

int PaintingDocumentModel::layerCount() const {
  int total = 0;
  for (const auto& group : present_.groups) {
    total += static_cast<int>(group.layers.size());
  }
  return total;
}

bool PaintingDocumentModel::canDuplicateSelection() const {
  if (!present_.selection.selectedLayerIds.empty()) {
    return true;
  }
  return !present_.selection.selectedGroupId.isEmpty() &&
         findGroupById(present_.selection.selectedGroupId) != nullptr;
}

const PaintingLayerRecord* PaintingDocumentModel::activeLayer() const {
  if (!present_.selection.selectedLayerIds.empty()) {
    // Prefer anchor if still selected; otherwise last selected layer
    if (!present_.selection.anchorLayerId.isEmpty() &&
        containsId(present_.selection.selectedLayerIds, present_.selection.anchorLayerId)) {
      if (const auto* layer = findLayerById(present_.selection.anchorLayerId)) {
        return layer;
      }
    }
    for (auto it = present_.selection.selectedLayerIds.rbegin();
         it != present_.selection.selectedLayerIds.rend();
         ++it) {
      if (const auto* layer = findLayerById(*it)) {
        return layer;
      }
    }
  }

  // If a group is selected and non-empty, display its topmost layer on canvas
  if (!present_.selection.selectedGroupId.isEmpty()) {
    if (const auto* group = findGroupById(present_.selection.selectedGroupId)) {
      if (!group->layers.empty()) {
        return &group->layers.back();
      }
    }
  }

  return nullptr;
}

const PaintingLayerRecord* PaintingDocumentModel::findLayerById(const QString& layerId) const {
  if (layerId.isEmpty()) {
    return nullptr;
  }
  for (const auto& group : present_.groups) {
    for (const auto& layer : group.layers) {
      if (layer.id == layerId) {
        return &layer;
      }
    }
  }
  return nullptr;
}

const PaintingGroupRecord* PaintingDocumentModel::findGroupById(const QString& groupId) const {
  if (groupId.isEmpty()) {
    return nullptr;
  }
  for (const auto& group : present_.groups) {
    if (group.id == groupId) {
      return &group;
    }
  }
  return nullptr;
}

const PaintingLayerRecord* PaintingDocumentModel::createNewLayer() {
  PaintingDocumentSnapshot next = present_;
  if (next.groups.empty()) {
    next.groups.push_back({kDefaultGroupId, QStringLiteral("组 1"), {}});
  }

  const QSize dims = resolveNewLayerDimensions(next);
  const auto existingNames = collectLayerNames(next);

  std::size_t targetGroupIdx = 0;
  std::size_t insertIdx = next.groups[0].layers.size();

  if (!next.selection.selectedLayerIds.empty()) {
    // Photoshop rule: insert directly above the topmost selected layer in its group
    QString primaryId = next.selection.selectedLayerIds.back();
    if (!next.selection.anchorLayerId.isEmpty() &&
        containsId(next.selection.selectedLayerIds, next.selection.anchorLayerId)) {
      primaryId = next.selection.anchorLayerId;
    }
    const std::size_t foundGroup = findGroupIndexForLayer(next, primaryId);
    if (foundGroup < next.groups.size()) {
      targetGroupIdx = foundGroup;
      const auto& groupLayers = next.groups[targetGroupIdx].layers;
      std::size_t highestSelectedIdx = 0;
      bool anySelectedInGroup = false;
      for (std::size_t i = 0; i < groupLayers.size(); ++i) {
        if (containsId(next.selection.selectedLayerIds, groupLayers[i].id)) {
          highestSelectedIdx = i;
          anySelectedInGroup = true;
        }
      }
      insertIdx = anySelectedInGroup ? (highestSelectedIdx + 1) : groupLayers.size();
    }
  } else if (!next.selection.selectedGroupId.isEmpty()) {
    // Photoshop rule: when a group is selected, new layer is added inside that group at top
    const std::size_t foundGroup = findGroupIndex(next, next.selection.selectedGroupId);
    if (foundGroup < next.groups.size()) {
      targetGroupIdx = foundGroup;
      insertIdx = next.groups[targetGroupIdx].layers.size();
    }
  }

  PaintingLayerRecord created;
  created.id = generateUuid();
  created.groupId = next.groups[targetGroupIdx].id;
  created.kind = PaintingLayerKind::Blank;
  created.name = makeSequentialName(QStringLiteral("图层"), existingNames);
  created.width = dims.width();
  created.height = dims.height();
  if (const PaintingLayerRecord* ref = activeLayer()) {
    const QSize refDisp = layerCanvasDisplaySize(ref->id);
    if (!refDisp.isEmpty()) {
      created.canvasDisplayWidth = refDisp.width();
      created.canvasDisplayHeight = refDisp.height();
    }
  }

  const QString createdId = created.id;
  auto& targetLayers = next.groups[targetGroupIdx].layers;
  insertIdx = std::min(insertIdx, targetLayers.size());
  targetLayers.insert(targetLayers.begin() + static_cast<std::ptrdiff_t>(insertIdx), std::move(created));

  next.selection.selectedLayerIds = {createdId};
  next.selection.selectedGroupId.clear();
  next.selection.anchorLayerId = createdId;

  commitState(std::move(next));
  return findLayerById(createdId);
}

bool PaintingDocumentModel::duplicateSelection() {
  if (!canDuplicateSelection()) {
    return false;
  }

  PaintingDocumentSnapshot next = present_;

  // Case 1: Duplicate one or more selected layers (Ctrl+J)
  if (!next.selection.selectedLayerIds.empty()) {
    auto existingNames = collectLayerNames(next);
    std::vector<QString> createdLayerIds;

    for (auto& group : next.groups) {
      std::vector<PaintingLayerRecord> clones;
      std::size_t highestSelectedIdx = 0;
      bool hasSelection = false;

      for (std::size_t i = 0; i < group.layers.size(); ++i) {
        if (containsId(next.selection.selectedLayerIds, group.layers[i].id)) {
          hasSelection = true;
          highestSelectedIdx = i;

          PaintingLayerRecord copy = group.layers[i];
          copy.id = generateUuid();
          copy.name = makeDuplicateName(group.layers[i].name, existingNames);
          existingNames.insert(copy.name);
          createdLayerIds.push_back(copy.id);
          clones.push_back(std::move(copy));
        }
      }

      if (hasSelection && !clones.empty()) {
        const auto insertPos =
            group.layers.begin() + static_cast<std::ptrdiff_t>(highestSelectedIdx + 1);
        group.layers.insert(
            insertPos,
            std::make_move_iterator(clones.begin()),
            std::make_move_iterator(clones.end()));
      }
    }

    if (createdLayerIds.empty()) {
      return false;
    }

    next.selection.selectedLayerIds = createdLayerIds;
    next.selection.selectedGroupId.clear();
    next.selection.anchorLayerId = createdLayerIds.back();
    commitState(std::move(next));
    return true;
  }

  // Case 2: Duplicate selected group along with all its child layers (PS Ctrl+J on group)
  const std::size_t groupIdx = findGroupIndex(next, next.selection.selectedGroupId);
  if (groupIdx >= next.groups.size()) {
    return false;
  }

  const auto existingGroupNames = collectGroupNames(next);
  const PaintingGroupRecord& sourceGroup = next.groups[groupIdx];

  PaintingGroupRecord groupCopy;
  groupCopy.id = generateUuid();
  groupCopy.label = makeDuplicateName(sourceGroup.label, existingGroupNames);
  groupCopy.layers.reserve(sourceGroup.layers.size());

  for (const auto& layer : sourceGroup.layers) {
    PaintingLayerRecord layerCopy = layer;
    layerCopy.id = generateUuid();
    layerCopy.groupId = groupCopy.id;
    groupCopy.layers.push_back(std::move(layerCopy));
  }

  const QString createdGroupId = groupCopy.id;
  next.groups.insert(
      next.groups.begin() + static_cast<std::ptrdiff_t>(groupIdx + 1), std::move(groupCopy));

  next.selection.selectedLayerIds.clear();
  next.selection.selectedGroupId = createdGroupId;
  next.selection.anchorLayerId.clear();

  commitState(std::move(next));
  return true;
}

const PaintingGroupRecord* PaintingDocumentModel::createNewGroup(bool groupSelectedLayers) {
  PaintingDocumentSnapshot next = present_;
  const auto existingGroupNames = collectGroupNames(next);

  PaintingGroupRecord newGroup;
  newGroup.id = generateUuid();
  newGroup.label = makeSequentialName(QStringLiteral("组"), existingGroupNames);

  std::size_t insertGroupIdx = next.groups.size();

  if (groupSelectedLayers && !next.selection.selectedLayerIds.empty()) {
    // Photoshop Ctrl+G: wrap all selected layers into the newly created group
    std::size_t anchorGroupIdx = 0;
    bool foundAnchorGroup = false;

    for (std::size_t g = 0; g < next.groups.size(); ++g) {
      auto& layers = next.groups[g].layers;
      std::vector<PaintingLayerRecord> remaining;
      remaining.reserve(layers.size());

      for (auto& layer : layers) {
        if (containsId(next.selection.selectedLayerIds, layer.id)) {
          anchorGroupIdx = g;
          foundAnchorGroup = true;
          layer.groupId = newGroup.id;
          newGroup.layers.push_back(std::move(layer));
        } else {
          remaining.push_back(std::move(layer));
        }
      }
      layers = std::move(remaining);
    }

    insertGroupIdx = foundAnchorGroup ? (anchorGroupIdx + 1) : next.groups.size();
  } else {
    // Photoshop New Group button: create empty group directly above active group/layer's group
    if (!next.selection.selectedGroupId.isEmpty()) {
      const std::size_t found = findGroupIndex(next, next.selection.selectedGroupId);
      if (found < next.groups.size()) {
        insertGroupIdx = found + 1;
      }
    } else if (!next.selection.selectedLayerIds.empty()) {
      std::size_t highestGroupIdx = 0;
      bool found = false;
      for (std::size_t g = 0; g < next.groups.size(); ++g) {
        for (const auto& layer : next.groups[g].layers) {
          if (containsId(next.selection.selectedLayerIds, layer.id)) {
            highestGroupIdx = g;
            found = true;
          }
        }
      }
      if (found) {
        insertGroupIdx = highestGroupIdx + 1;
      }
    }
  }

  const QString createdGroupId = newGroup.id;
  insertGroupIdx = std::min(insertGroupIdx, next.groups.size());
  next.groups.insert(
      next.groups.begin() + static_cast<std::ptrdiff_t>(insertGroupIdx), std::move(newGroup));

  next.selection.selectedLayerIds.clear();
  next.selection.selectedGroupId = createdGroupId;
  next.selection.anchorLayerId.clear();

  commitState(std::move(next));
  return findGroupById(createdGroupId);
}

int PaintingDocumentModel::appendImageLayers(const std::vector<ImageLoadResult>& loadedResults) {
  if (loadedResults.empty()) {
    return 0;
  }

  PaintingDocumentSnapshot next = present_;
  if (next.groups.empty()) {
    next.groups.push_back({kDefaultGroupId, QStringLiteral("组 1"), {}});
  }

  std::size_t targetGroupIdx = 0;
  std::size_t insertIdx = next.groups[0].layers.size();

  if (!next.selection.selectedGroupId.isEmpty()) {
    const std::size_t found = findGroupIndex(next, next.selection.selectedGroupId);
    if (found < next.groups.size()) {
      targetGroupIdx = found;
      insertIdx = next.groups[targetGroupIdx].layers.size();
    }
  } else if (!next.selection.selectedLayerIds.empty()) {
    const QString& primaryId = next.selection.selectedLayerIds.back();
    const std::size_t found = findGroupIndexForLayer(next, primaryId);
    if (found < next.groups.size()) {
      targetGroupIdx = found;
      const auto& layers = next.groups[targetGroupIdx].layers;
      insertIdx = layers.size();
      for (std::size_t i = 0; i < layers.size(); ++i) {
        if (containsId(next.selection.selectedLayerIds, layers[i].id)) {
          insertIdx = i + 1;
        }
      }
    }
  }

  std::vector<PaintingLayerRecord> additions;
  additions.reserve(loadedResults.size());
  QString lastAddedId;

  for (const auto& item : loadedResults) {
    if (!item.ok()) {
      continue;
    }
    PaintingLayerRecord record;
    record.id = generateUuid();
    record.groupId = next.groups[targetGroupIdx].id;
    record.kind = PaintingLayerKind::Image;
    record.name = item.displayName;
    record.sourcePath = item.sourcePath;
    record.width = item.surface->originalWidth();
    record.height = item.surface->originalHeight();
    record.canvasDisplayWidth = item.surface->displayWidth();
    record.canvasDisplayHeight = item.surface->displayHeight();
    record.surface = item.surface;
    lastAddedId = record.id;
    additions.push_back(std::move(record));
  }

  if (additions.empty()) {
    return 0;
  }

  const int addedCount = static_cast<int>(additions.size());
  auto& targetLayers = next.groups[targetGroupIdx].layers;
  insertIdx = std::min(insertIdx, targetLayers.size());
  targetLayers.insert(
      targetLayers.begin() + static_cast<std::ptrdiff_t>(insertIdx),
      std::make_move_iterator(additions.begin()),
      std::make_move_iterator(additions.end()));

  next.selection.selectedLayerIds = {lastAddedId};
  next.selection.selectedGroupId.clear();
  next.selection.anchorLayerId = lastAddedId;

  commitState(std::move(next));
  return addedCount;
}

bool PaintingDocumentModel::commitLayerImage(const QString& layerId, QImage updatedImage) {
  if (layerId.isEmpty() || updatedImage.isNull()) {
    return false;
  }

  PaintingDocumentSnapshot next = present_;
  PaintingLayerRecord* target = nullptr;
  for (auto& group : next.groups) {
    for (auto& layer : group.layers) {
      if (layer.id == layerId) {
        target = &layer;
        break;
      }
    }
    if (target) {
      break;
    }
  }
  if (!target) {
    return false;
  }

  const int origW = target->surface ? target->surface->originalWidth() : updatedImage.width();
  const int origH = target->surface ? target->surface->originalHeight() : updatedImage.height();
  const bool isProxy = target->surface ? target->surface->isProxy() : false;
  const QString format = target->surface ? target->surface->format() : QStringLiteral("png");
  const std::int64_t fileSize = target->surface ? target->surface->fileSizeBytes() : 0;

  auto newSurface = ImageSurface::fromDecodedImage(
      std::move(updatedImage), origW, origH, isProxy, format, fileSize);
  if (!newSurface || !newSurface->isValid()) {
    return false;
  }

  target->kind = PaintingLayerKind::Image;
  target->width = origW;
  target->height = origH;
  target->surface = std::move(newSurface);

  commitState(std::move(next));
  return true;
}

namespace {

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

inline QRgb compositePremulOver(QRgb dst, QRgb src) {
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

// Composites `floatingImg` at canvas-space `floatRect` onto `layer` WITHOUT cropping off-canvas pixels!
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
      // Fast incremental COW path (works O(patch) for both in-memory and out-of-core BigTIFF!)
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

    // Expand layer buffer to hold both existing pixels and off-canvas floating pixels (zero crop!)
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
    if (static_cast<std::int64_t>(cw) * ch > kMaxInMemoryCanvasPixels) {
      return layer.surface->overviewImage();
    }
    const QImage fullTiled =
        layer.surface->readRegion(QRect(0, 0, layer.surface->displayWidth(), layer.surface->displayHeight()));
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

}  // namespace

bool PaintingDocumentModel::commitLayerPatch(
    const QString& layerId,
    const CloneStrokePatch& patch,
    const ProgressCallback& onProgress) {
  auto report = [&](const QString& stage, double fraction) {
    if (onProgress) {
      onProgress(stage, fraction);
    }
  };
  if (layerId.isEmpty() || patch.isEmpty()) {
    return false;
  }

  report(QStringLiteral("正在准备图层快照..."), 0.15);
  PaintingDocumentSnapshot next = present_;
  if (next.floatingSelection.isActive() && next.floatingSelection.layerId == layerId) {
    flattenFloatingIntoSnapshot(next);
  }

  PaintingLayerRecord* target = nullptr;
  for (auto& group : next.groups) {
    for (auto& layer : group.layers) {
      if (layer.id == layerId) {
        target = &layer;
        break;
      }
    }
    if (target) {
      break;
    }
  }
  if (!target) {
    return false;
  }

  std::shared_ptr<const ImageSurface> newSurface;
  if (target->surface && target->surface->isValid()) {
    const QRect layerRect(
        target->offsetX, target->offsetY, target->surface->displayWidth(), target->surface->displayHeight());
    if (layerRect.contains(patch.dirtyRect) || target->surface->isTiled()) {
      const QRect clipped = patch.dirtyRect.intersected(layerRect);
      if (!clipped.isEmpty()) {
        report(QStringLiteral("正在更新分块金字塔与缩略图..."), 0.45);
        const QRect localDirty = clipped.translated(-target->offsetX, -target->offsetY);
        const QImage subPatch =
            (clipped == patch.dirtyRect)
                ? patch.patchedRegion
                : patch.patchedRegion.copy(clipped.translated(-patch.dirtyRect.topLeft()));
        newSurface = target->surface->withPatchedRegion(localDirty, subPatch);
      }
    } else {
      report(QStringLiteral("正在扩展图层画布..."), 0.45);
      const QImage& baseImg = target->surface->fullImage();
      // Shifted layer painted outside its current rect: expand non-destructively!
      const QRect unionRect = layerRect.united(patch.dirtyRect);
      QImage expanded(unionRect.size(), QImage::Format_ARGB32_Premultiplied);
      expanded.fill(Qt::transparent);
      const int baseOffX = layerRect.left() - unionRect.left();
      const int baseOffY = layerRect.top() - unionRect.top();
      for (int row = 0; row < baseImg.height(); ++row) {
        const auto* sRow = reinterpret_cast<const QRgb*>(baseImg.constScanLine(row));
        auto* dRow = reinterpret_cast<QRgb*>(expanded.scanLine(baseOffY + row)) + baseOffX;
        std::memcpy(dRow, sRow, static_cast<std::size_t>(baseImg.width()) * sizeof(QRgb));
      }
      const int pOffX = patch.dirtyRect.left() - unionRect.left();
      const int pOffY = patch.dirtyRect.top() - unionRect.top();
      for (int row = 0; row < patch.dirtyRect.height(); ++row) {
        const auto* sRow = reinterpret_cast<const QRgb*>(patch.patchedRegion.constScanLine(row));
        auto* dRow = reinterpret_cast<QRgb*>(expanded.scanLine(pOffY + row)) + pOffX;
        std::memcpy(dRow, sRow, static_cast<std::size_t>(patch.dirtyRect.width()) * sizeof(QRgb));
      }
      newSurface = ImageSurface::fromDecodedImage(
          std::move(expanded), unionRect.width(), unionRect.height(), false, QStringLiteral("png"), 0);
      target->offsetX = unionRect.left();
      target->offsetY = unionRect.top();
    }
  } else {
    // First stroke onto a previously blank transparent layer
    const QSize canvasDisp = resolveLayerCanvasDisplaySize(*target);
    const int cw = std::max(1, canvasDisp.width());
    const int ch = std::max(1, canvasDisp.height());
    if (static_cast<std::int64_t>(cw) * ch > kMaxInMemoryCanvasPixels) {
      // Giant canvas (>64 MP): store only the painted patch at its canvas offset (zero 1.4 GB alloc!)
      const QRect clipped = patch.dirtyRect.intersected(QRect(0, 0, cw, ch));
      if (!clipped.isEmpty()) {
        QImage tight = (clipped == patch.dirtyRect)
                           ? patch.patchedRegion.copy()
                           : patch.patchedRegion.copy(clipped.translated(-patch.dirtyRect.topLeft()));
        newSurface = ImageSurface::fromDecodedImage(
            std::move(tight), clipped.width(), clipped.height(), false, QStringLiteral("png"), 0);
        target->offsetX = clipped.left();
        target->offsetY = clipped.top();
        target->canvasDisplayWidth = cw;
        target->canvasDisplayHeight = ch;
      }
    } else {
      QImage blank(cw, ch, QImage::Format_ARGB32_Premultiplied);
      blank.fill(Qt::transparent);

      const QRect clipped = patch.dirtyRect.intersected(blank.rect());
      if (!clipped.isEmpty()) {
        const int srcOffX = clipped.left() - patch.dirtyRect.left();
        const int srcOffY = clipped.top() - patch.dirtyRect.top();
        const int copyW = std::min(clipped.width(), patch.patchedRegion.width() - srcOffX);
        const int copyH = std::min(clipped.height(), patch.patchedRegion.height() - srcOffY);
        for (int row = 0; row < copyH; ++row) {
          const auto* src = reinterpret_cast<const std::uint32_t*>(
                                patch.patchedRegion.constScanLine(srcOffY + row)) +
                            srcOffX;
          auto* dst =
              reinterpret_cast<std::uint32_t*>(blank.scanLine(clipped.top() + row)) + clipped.left();
          std::memcpy(dst, src, static_cast<std::size_t>(copyW) * sizeof(std::uint32_t));
        }
      }
      newSurface = ImageSurface::fromDecodedImage(
          std::move(blank), cw, ch, false, QStringLiteral("png"), 0);
      target->offsetX = 0;
      target->offsetY = 0;
    }
  }

  if (!newSurface || !newSurface->isValid()) {
    return false;
  }

  report(QStringLiteral("正在提交修改记录..."), 0.92);
  target->kind = PaintingLayerKind::Image;
  target->surface = std::move(newSurface);

  commitState(std::move(next));
  return true;
}

bool PaintingDocumentModel::applyLassoPolygon(
    const std::vector<QPointF>& points,
    LassoSelectionMode mode,
    bool antiAlias,
    int featherPx,
    const ProgressCallback& onProgress) {
  auto report = [&](const QString& stage, double fraction) {
    if (onProgress) {
      onProgress(stage, fraction);
    }
  };
  const PaintingLayerRecord* active = activeLayer();
  if (!active) {
    return false;
  }
  const QSize canvasSize = resolveLayerCanvasDisplaySize(*active);
  const int w = canvasSize.width();
  const int h = canvasSize.height();
  if (w <= 0 || h <= 0) {
    return false;
  }

  report(QStringLiteral("正在光栅化并合并选区..."), 0.35);
  auto nextMask = SelectionMask::combineWithPolygon(
      present_.selectionMask, w, h, points, mode, antiAlias, featherPx);
  const bool hadMask = hasPixelSelection();
  const bool hasNext = (nextMask != nullptr && !nextMask->isEmpty());
  if (!hadMask && !hasNext) {
    return false;
  }

  report(QStringLiteral("正在提交选区..."), 0.90);
  PaintingDocumentSnapshot next = present_;
  flattenFloatingIntoSnapshot(next);
  next.selectionMask = std::move(nextMask);
  commitState(std::move(next));
  return true;
}

bool PaintingDocumentModel::applyColorRangeSelection(
    const ColorRangeParams& params,
    const ProgressCallback& onProgress) {
  auto report = [&](const QString& stage, double fraction) {
    if (onProgress) {
      onProgress(stage, fraction);
    }
  };
  const PaintingLayerRecord* active = activeLayer();
  if (!active || !active->surface || !active->surface->isValid()) {
    return false;
  }

  report(QStringLiteral("正在准备图像色彩数据..."), 0.12);
  const QSize canvasSize = resolveLayerCanvasDisplaySize(*active);
  const QImage canvasImg = buildCanvasAlignedLayerImage(*active, &present_.floatingSelection);
  report(QStringLiteral("正在计算色彩容差范围..."), 0.42);
  QImage maskImg = computeColorRangeMaskFullRes(canvasImg, params);
  if (maskImg.size() != canvasSize && !maskImg.isNull()) {
    report(QStringLiteral("正在映射至原图分辨率选区..."), 0.72);
    maskImg = maskImg.scaled(canvasSize, Qt::IgnoreAspectRatio, Qt::SmoothTransformation)
                  .convertToFormat(QImage::Format_Grayscale8);
  }
  report(QStringLiteral("正在生成选区轮廓..."), 0.88);
  auto nextMask = SelectionMask::fromGrayscaleMask(
      std::move(maskImg), QPoint(0, 0), canvasSize.width(), canvasSize.height());
  const bool hadMask = hasPixelSelection();
  const bool hasNext = (nextMask != nullptr && !nextMask->isEmpty());
  if (!hadMask && !hasNext) {
    return false;
  }

  PaintingDocumentSnapshot next = present_;
  flattenFloatingIntoSnapshot(next);
  next.selectionMask = std::move(nextMask);
  commitState(std::move(next));
  return true;
}

bool PaintingDocumentModel::selectAllSelection() {
  const PaintingLayerRecord* active = activeLayer();
  if (!active) {
    return false;
  }
  const QSize canvasSize = resolveLayerCanvasDisplaySize(*active);
  auto allMask = SelectionMask::createAll(canvasSize.width(), canvasSize.height());
  if (!allMask) {
    return false;
  }

  PaintingDocumentSnapshot next = present_;
  flattenFloatingIntoSnapshot(next);
  next.selectionMask = std::move(allMask);
  commitState(std::move(next));
  return true;
}

bool PaintingDocumentModel::clearPixelSelection() {
  if (!hasPixelSelection() && !present_.floatingSelection.isActive()) {
    return false;
  }
  PaintingDocumentSnapshot next = present_;
  flattenFloatingIntoSnapshot(next);
  next.selectionMask.reset();
  commitState(std::move(next));
  return true;
}

bool PaintingDocumentModel::invertPixelSelection() {
  if (!hasPixelSelection()) {
    return false;
  }
  PaintingDocumentSnapshot next = present_;
  flattenFloatingIntoSnapshot(next);
  next.selectionMask = present_.selectionMask->inverted();
  commitState(std::move(next));
  return true;
}

bool PaintingDocumentModel::translatePixelSelection(int dx, int dy) {
  if (!hasPixelSelection() || (dx == 0 && dy == 0)) {
    return false;
  }
  PaintingDocumentSnapshot next = present_;
  flattenFloatingIntoSnapshot(next);
  next.selectionMask = present_.selectionMask->translated(dx, dy);
  commitState(std::move(next));
  return true;
}

bool PaintingDocumentModel::transformPixelSelection(const std::array<QPointF, 4>& destQuad) {
  if (!hasPixelSelection()) {
    return false;
  }
  auto warped = present_.selectionMask->transformedByQuad(destQuad);
  if (!warped || warped->isEmpty()) {
    return false;
  }
  PaintingDocumentSnapshot next = present_;
  flattenFloatingIntoSnapshot(next);
  next.selectionMask = std::move(warped);
  commitState(std::move(next));
  return true;
}

bool PaintingDocumentModel::clearSelectedPixels() {
  if (!hasPixelSelection()) {
    return false;
  }
  const PaintingLayerRecord* active = activeLayer();
  if (!active) {
    return false;
  }

  // If pixels were already cut into an active floating selection, clearing simply discards them!
  if (present_.floatingSelection.isActive() && present_.floatingSelection.layerId == active->id) {
    PaintingDocumentSnapshot next = present_;
    next.floatingSelection = {};
    commitState(std::move(next));
    return true;
  }

  if (!active->surface || !active->surface->isValid()) {
    return false;
  }

  const QRect layerRect(
      active->offsetX, active->offsetY, active->surface->displayWidth(), active->surface->displayHeight());
  const SelectionMask& mask = *present_.selectionMask;
  const QRect clipped = mask.bounds().intersected(layerRect);
  if (clipped.isEmpty() ||
      static_cast<std::int64_t>(clipped.width()) * clipped.height() > kMaxInMemoryCanvasPixels) {
    return false;
  }

  const QImage srcRegion = active->surface->readRegion(clipped.translated(-active->offsetX, -active->offsetY));
  QImage patched(clipped.size(), QImage::Format_ARGB32_Premultiplied);
  bool modified = false;
  for (int row = 0; row < clipped.height(); ++row) {
    const int cy = clipped.top() + row;
    const auto* srcRow = reinterpret_cast<const QRgb*>(srcRegion.constScanLine(row));
    auto* dstRow = reinterpret_cast<QRgb*>(patched.scanLine(row));

    for (int col = 0; col < clipped.width(); ++col) {
      const QRgb px = srcRow[col];
      const std::uint8_t m = mask.alphaAt(clipped.left() + col, cy);
      if (m == 0) {
        dstRow[col] = px;
      } else if (m == 255) {
        dstRow[col] = 0;
        if (px != 0) {
          modified = true;
        }
      } else {
        const int keep = 255 - m;
        dstRow[col] = qRgba(
            (qRed(px) * keep + 127) / 255,
            (qGreen(px) * keep + 127) / 255,
            (qBlue(px) * keep + 127) / 255,
            (qAlpha(px) * keep + 127) / 255);
        if (dstRow[col] != px) {
          modified = true;
        }
      }
    }
  }

  if (!modified) {
    return false;
  }

  CloneStrokePatch patch;
  patch.dirtyRect = clipped;
  patch.patchedRegion = std::move(patched);
  return commitLayerPatch(active->id, patch);
}

const PaintingLayerRecord* PaintingDocumentModel::layerViaSelection(bool cutFromSource) {
  if (!hasPixelSelection()) {
    return nullptr;
  }
  const PaintingLayerRecord* active = activeLayer();
  if (!active) {
    return nullptr;
  }

  // Case A: Extracting directly from an active floating selection (preserves even off-canvas pixels!)
  if (present_.floatingSelection.isActive() && present_.floatingSelection.layerId == active->id) {
    const QRect flRect = present_.floatingSelection.currentRect();
    auto extractedSurface = ImageSurface::fromDecodedImage(
        present_.floatingSelection.pixels.copy(),
        flRect.width(),
        flRect.height(),
        false,
        QStringLiteral("png"),
        0);
    if (!extractedSurface || !extractedSurface->isValid()) {
      return nullptr;
    }

    PaintingDocumentSnapshot next = present_;
    if (cutFromSource) {
      next.floatingSelection = {};
    } else {
      flattenFloatingIntoSnapshot(next);
    }

    const std::size_t groupIdx = findGroupIndexForLayer(next, active->id);
    if (groupIdx >= next.groups.size()) {
      return nullptr;
    }
    auto& targetGroup = next.groups[groupIdx];
    std::size_t layerIdx = targetGroup.layers.size();
    for (std::size_t i = 0; i < targetGroup.layers.size(); ++i) {
      if (targetGroup.layers[i].id == active->id) {
        layerIdx = i;
        break;
      }
    }
    if (layerIdx >= targetGroup.layers.size()) {
      return nullptr;
    }

    const auto existingNames = collectLayerNames(next);
    PaintingLayerRecord newLayer;
    newLayer.id = generateUuid();
    newLayer.groupId = targetGroup.id;
    newLayer.kind = PaintingLayerKind::Image;
    newLayer.name = makeSequentialName(QStringLiteral("图层"), existingNames);
    newLayer.width = active->width;
    newLayer.height = active->height;
    newLayer.offsetX = flRect.left();
    newLayer.offsetY = flRect.top();
    newLayer.surface = std::move(extractedSurface);

    const QString createdId = newLayer.id;
    targetGroup.layers.insert(
        targetGroup.layers.begin() + static_cast<std::ptrdiff_t>(layerIdx + 1),
        std::move(newLayer));
    next.selection.selectedLayerIds = {createdId};
    next.selection.selectedGroupId = targetGroup.id;
    next.selection.anchorLayerId = createdId;
    next.selectionMask.reset();

    commitState(std::move(next));
    return findLayerById(createdId);
  }

  if (!active->surface || !active->surface->isValid()) {
    return nullptr;
  }

  const QRect layerRect(
      active->offsetX, active->offsetY, active->surface->displayWidth(), active->surface->displayHeight());
  const SelectionMask& mask = *present_.selectionMask;
  const QRect clipped = mask.bounds().intersected(layerRect);
  if (clipped.isEmpty() ||
      static_cast<std::int64_t>(clipped.width()) * clipped.height() > kMaxInMemoryCanvasPixels) {
    return nullptr;
  }

  const QSize canvasSize = resolveLayerCanvasDisplaySize(*active);
  const bool keepFullCanvasBounds =
      !active->surface->isTiled() && active->offsetX == 0 && active->offsetY == 0 &&
      QSize(active->surface->displayWidth(), active->surface->displayHeight()) == canvasSize &&
      static_cast<std::int64_t>(canvasSize.width()) * canvasSize.height() <= kMaxInMemoryCanvasPixels;
  const QRect newLayerRect =
      keepFullCanvasBounds ? QRect(0, 0, canvasSize.width(), canvasSize.height()) : clipped;

  const QImage srcRegion = active->surface->readRegion(clipped.translated(-active->offsetX, -active->offsetY));
  QImage extracted(newLayerRect.size(), QImage::Format_ARGB32_Premultiplied);
  extracted.fill(Qt::transparent);

  QImage erasedPatch;
  if (cutFromSource) {
    erasedPatch = QImage(clipped.size(), QImage::Format_ARGB32_Premultiplied);
  }

  bool anyVisiblePixel = false;
  for (int row = 0; row < clipped.height(); ++row) {
    const int cy = clipped.top() + row;
    const auto* srcRow = reinterpret_cast<const QRgb*>(srcRegion.constScanLine(row));
    auto* extRow =
        reinterpret_cast<QRgb*>(extracted.scanLine(cy - newLayerRect.top())) +
        (clipped.left() - newLayerRect.left());
    QRgb* eraseRow = cutFromSource ? reinterpret_cast<QRgb*>(erasedPatch.scanLine(row)) : nullptr;

    for (int col = 0; col < clipped.width(); ++col) {
      const QRgb px = srcRow[col];
      const std::uint8_t m = mask.alphaAt(clipped.left() + col, cy);
      if (m == 0) {
        extRow[col] = 0;
        if (eraseRow) {
          eraseRow[col] = px;
        }
      } else if (m == 255) {
        extRow[col] = px;
        if (qAlpha(px) > 0) {
          anyVisiblePixel = true;
        }
        if (eraseRow) {
          eraseRow[col] = 0;
        }
      } else {
        const QRgb selPx = qRgba(
            (qRed(px) * m + 127) / 255,
            (qGreen(px) * m + 127) / 255,
            (qBlue(px) * m + 127) / 255,
            (qAlpha(px) * m + 127) / 255);
        extRow[col] = selPx;
        if (qAlpha(selPx) > 0) {
          anyVisiblePixel = true;
        }
        if (eraseRow) {
          const int keep = 255 - m;
          eraseRow[col] = qRgba(
              (qRed(px) * keep + 127) / 255,
              (qGreen(px) * keep + 127) / 255,
              (qBlue(px) * keep + 127) / 255,
              (qAlpha(px) * keep + 127) / 255);
        }
      }
    }
  }

  if (!anyVisiblePixel) {
    return nullptr;
  }

  auto extractedSurface = ImageSurface::fromDecodedImage(
      std::move(extracted),
      newLayerRect.width(),
      newLayerRect.height(),
      false,
      QStringLiteral("png"),
      0);
  if (!extractedSurface || !extractedSurface->isValid()) {
    return nullptr;
  }

  PaintingDocumentSnapshot next = present_;
  const std::size_t groupIdx = findGroupIndexForLayer(next, active->id);
  if (groupIdx >= next.groups.size()) {
    return nullptr;
  }

  auto& targetGroup = next.groups[groupIdx];
  std::size_t layerIdx = targetGroup.layers.size();
  for (std::size_t i = 0; i < targetGroup.layers.size(); ++i) {
    if (targetGroup.layers[i].id == active->id) {
      layerIdx = i;
      break;
    }
  }
  if (layerIdx >= targetGroup.layers.size()) {
    return nullptr;
  }

  if (cutFromSource) {
    const QRect localClipped = clipped.translated(-active->offsetX, -active->offsetY);
    auto updatedSource =
        targetGroup.layers[layerIdx].surface->withPatchedRegion(localClipped, erasedPatch);
    if (updatedSource && updatedSource->isValid()) {
      targetGroup.layers[layerIdx].surface = std::move(updatedSource);
    }
  }

  const auto existingNames = collectLayerNames(next);
  PaintingLayerRecord newLayer;
  newLayer.id = generateUuid();
  newLayer.groupId = targetGroup.id;
  newLayer.kind = PaintingLayerKind::Image;
  newLayer.name = makeSequentialName(QStringLiteral("图层"), existingNames);
  newLayer.width = active->width;
  newLayer.height = active->height;
  newLayer.canvasDisplayWidth = canvasSize.width();
  newLayer.canvasDisplayHeight = canvasSize.height();
  newLayer.offsetX = newLayerRect.left();
  newLayer.offsetY = newLayerRect.top();
  newLayer.surface = std::move(extractedSurface);

  const QString createdId = newLayer.id;
  targetGroup.layers.insert(
      targetGroup.layers.begin() + static_cast<std::ptrdiff_t>(layerIdx + 1), std::move(newLayer));

  next.selection.selectedLayerIds = {createdId};
  next.selection.selectedGroupId = targetGroup.id;
  next.selection.anchorLayerId = createdId;
  next.selectionMask.reset();

  commitState(std::move(next));
  return findLayerById(createdId);
}

QRect PaintingDocumentModel::activeContentBounds() const {
  const PaintingLayerRecord* active = activeLayer();
  if (!active) {
    return {};
  }
  if (hasPixelSelection()) {
    // Uncropped canvas-space selection bounds (works even when dragged partially off-canvas!)
    return present_.selectionMask->bounds();
  }
  if (active->surface && active->surface->isValid()) {
    if (active->surface->isTiled()) {
      return QRect(
          active->offsetX,
          active->offsetY,
          active->surface->displayWidth(),
          active->surface->displayHeight());
    }
    return computeOpaqueContentBounds(active->surface->fullImage())
        .translated(active->offsetX, active->offsetY);
  }
  return {};
}

bool PaintingDocumentModel::moveActiveContent(int dx, int dy, bool duplicate) {
  if (dx == 0 && dy == 0) {
    return false;
  }
  const PaintingLayerRecord* active = activeLayer();
  if (!active) {
    return false;
  }
  if (!active->surface || !active->surface->isValid()) {
    if (hasPixelSelection()) {
      return translatePixelSelection(dx, dy);
    }
    return false;
  }

  // Case 1: Active pixel selection -> Non-destructive Floating Selection Move!
  // Dragging off-canvas and back NEVER crops pixels or selection shape!
  if (hasPixelSelection()) {
    const SelectionMask& mask = *present_.selectionMask;
    PaintingDocumentSnapshot next = present_;

    if (next.floatingSelection.isActive() && next.floatingSelection.layerId == active->id) {
      if (duplicate) {
        // Alt+Drag while already floating: stamp current position onto layer, keep floating copy!
        for (auto& group : next.groups) {
          for (auto& layer : group.layers) {
            if (layer.id == active->id) {
              compositeRectOntoLayerNonDestructive(
                  layer, next.floatingSelection.currentRect(), next.floatingSelection.pixels);
              break;
            }
          }
        }
      }
      next.floatingSelection.offsetX += dx;
      next.floatingSelection.offsetY += dy;
      next.selectionMask = mask.translated(dx, dy);
      commitState(std::move(next));
      return true;
    }

    // First move of a selection: lift selected pixels into uncropped FloatingSelectionState
    const QRect layerRect(
        active->offsetX,
        active->offsetY,
        active->surface->displayWidth(),
        active->surface->displayHeight());
    const QRect srcSelRect = mask.bounds().intersected(layerRect);
    if (srcSelRect.isEmpty() ||
        static_cast<std::int64_t>(srcSelRect.width()) * srcSelRect.height() >
            kMaxInMemoryCanvasPixels) {
      next.selectionMask = mask.translated(dx, dy);
      commitState(std::move(next));
      return true;
    }

    const QImage srcRegion =
        active->surface->readRegion(srcSelRect.translated(-active->offsetX, -active->offsetY));
    QImage floating(srcSelRect.size(), QImage::Format_ARGB32_Premultiplied);
    QImage erasedPatch;
    if (!duplicate) {
      erasedPatch = QImage(srcSelRect.size(), QImage::Format_ARGB32_Premultiplied);
    }

    for (int row = 0; row < srcSelRect.height(); ++row) {
      const int cy = srcSelRect.top() + row;
      const auto* sRow = reinterpret_cast<const QRgb*>(srcRegion.constScanLine(row));
      auto* fRow = reinterpret_cast<QRgb*>(floating.scanLine(row));
      QRgb* eRow = !duplicate ? reinterpret_cast<QRgb*>(erasedPatch.scanLine(row)) : nullptr;

      for (int col = 0; col < srcSelRect.width(); ++col) {
        const std::uint8_t m = mask.alphaAt(srcSelRect.left() + col, cy);
        const QRgb px = sRow[col];
        if (m == 0) {
          fRow[col] = 0;
          if (eRow) eRow[col] = px;
        } else if (m == 255) {
          fRow[col] = px;
          if (eRow) eRow[col] = 0;
        } else {
          fRow[col] = qRgba(
              (qRed(px) * m + 127) / 255,
              (qGreen(px) * m + 127) / 255,
              (qBlue(px) * m + 127) / 255,
              (qAlpha(px) * m + 127) / 255);
          if (eRow) {
            const int keep = 255 - m;
            eRow[col] = qRgba(
                (qRed(px) * keep + 127) / 255,
                (qGreen(px) * keep + 127) / 255,
                (qBlue(px) * keep + 127) / 255,
                (qAlpha(px) * keep + 127) / 255);
          }
        }
      }
    }

    if (!duplicate) {
      const QRect localSelRect = srcSelRect.translated(-active->offsetX, -active->offsetY);
      auto updatedSurf = active->surface->withPatchedRegion(localSelRect, erasedPatch);
      if (updatedSurf && updatedSurf->isValid()) {
        for (auto& group : next.groups) {
          for (auto& layer : group.layers) {
            if (layer.id == active->id) {
              layer.surface = std::move(updatedSurf);
              break;
            }
          }
        }
      }
    }

    next.floatingSelection.layerId = active->id;
    next.floatingSelection.baseRect = srcSelRect;
    next.floatingSelection.offsetX = dx;
    next.floatingSelection.offsetY = dy;
    next.floatingSelection.pixels = std::move(floating);
    next.selectionMask = mask.translated(dx, dy);

    commitState(std::move(next));
    return true;
  }

  // Case 2: No pixel selection -> O(1) Non-Destructive Layer Offset Move (zero crop, zero copy!)
  PaintingDocumentSnapshot next = present_;
  flattenFloatingIntoSnapshot(next);

  const std::size_t groupIdx = findGroupIndexForLayer(next, active->id);
  if (groupIdx >= next.groups.size()) {
    return false;
  }
  auto& group = next.groups[groupIdx];
  std::size_t layerIdx = group.layers.size();
  for (std::size_t i = 0; i < group.layers.size(); ++i) {
    if (group.layers[i].id == active->id) {
      layerIdx = i;
      break;
    }
  }
  if (layerIdx >= group.layers.size()) {
    return false;
  }

  if (duplicate) {
    const auto existingNames = collectLayerNames(next);
    PaintingLayerRecord copy = group.layers[layerIdx];
    copy.id = generateUuid();
    copy.name = makeDuplicateName(copy.name, existingNames);
    copy.offsetX += dx;
    copy.offsetY += dy;
    const QString createdId = copy.id;
    group.layers.insert(
        group.layers.begin() + static_cast<std::ptrdiff_t>(layerIdx + 1), std::move(copy));
    next.selection.selectedLayerIds = {createdId};
    next.selection.selectedGroupId = group.id;
    next.selection.anchorLayerId = createdId;
  } else {
    group.layers[layerIdx].offsetX += dx;
    group.layers[layerIdx].offsetY += dy;
  }

  commitState(std::move(next));
  return true;
}

bool PaintingDocumentModel::alignActiveContent(MoveAlignMode mode) {
  const PaintingLayerRecord* active = activeLayer();
  if (!active) {
    return false;
  }
  const QSize canvasSize = resolveLayerCanvasDisplaySize(*active);
  const int canvasW = canvasSize.width();
  const int canvasH = canvasSize.height();
  const QRect content = activeContentBounds();
  if (content.isEmpty() || canvasW <= 0 || canvasH <= 0) {
    return false;
  }

  int dx = 0;
  int dy = 0;
  switch (mode) {
    case MoveAlignMode::Left:
      dx = -content.left();
      break;
    case MoveAlignMode::HorizontalCenter:
      dx = (canvasW - content.width()) / 2 - content.left();
      break;
    case MoveAlignMode::Right:
      dx = (canvasW - content.width()) - content.left();
      break;
    case MoveAlignMode::Top:
      dy = -content.top();
      break;
    case MoveAlignMode::VerticalCenter:
      dy = (canvasH - content.height()) / 2 - content.top();
      break;
    case MoveAlignMode::Bottom:
      dy = (canvasH - content.height()) - content.top();
      break;
  }

  return moveActiveContent(dx, dy, false);
}

QImage PaintingDocumentModel::buildLayerTargetImage(const QString& layerId) const {
  const PaintingLayerRecord* layer = findLayerById(layerId);
  if (!layer) {
    return {};
  }
  return buildCanvasAlignedLayerImage(*layer, &present_.floatingSelection);
}

QSize PaintingDocumentModel::layerCanvasDisplaySize(const QString& layerId) const {
  const PaintingLayerRecord* layer = findLayerById(layerId);
  if (!layer) {
    return {};
  }
  return resolveLayerCanvasDisplaySize(*layer);
}

QImage PaintingDocumentModel::buildCloneSourceImage(CloneSampleMode sampleMode) const {
  const PaintingLayerRecord* active = activeLayer();
  if (!active) {
    return {};
  }

  if (sampleMode == CloneSampleMode::CurrentLayer) {
    return buildLayerTargetImage(active->id);
  }

  // CloneSampleMode::AllLayers: composite all layers bottom-to-top honoring layer offsets & floating pixels
  const QSize canvasSize = resolveLayerCanvasDisplaySize(*active);
  const int canvasW = canvasSize.width();
  const int canvasH = canvasSize.height();
  if (static_cast<std::int64_t>(canvasW) * canvasH > kMaxInMemoryCanvasPixels) {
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
    if (present_.floatingSelection.isActive() && present_.floatingSelection.layerId == layer.id) {
      painter.drawImage(
          present_.floatingSelection.currentRect().topLeft(), present_.floatingSelection.pixels);
    }
  };

  const std::size_t activeGroupIdx = findGroupIndexForLayer(present_, active->id);
  bool drewAnyInGroup = false;
  if (activeGroupIdx < present_.groups.size()) {
    for (const auto& layer : present_.groups[activeGroupIdx].layers) {
      if ((layer.surface && layer.surface->isValid()) ||
          (present_.floatingSelection.isActive() &&
           present_.floatingSelection.layerId == layer.id)) {
        drawLayerRec(layer);
        drewAnyInGroup = true;
      }
    }
  }

  if (!drewAnyInGroup) {
    for (const auto& group : present_.groups) {
      for (const auto& layer : group.layers) {
        if ((layer.surface && layer.surface->isValid()) ||
            (present_.floatingSelection.isActive() &&
             present_.floatingSelection.layerId == layer.id)) {
          drawLayerRec(layer);
        }
      }
    }
  }

  return composite;
}

QImage PaintingDocumentModel::buildUnderlayImage() const {
  const PaintingLayerRecord* active = activeLayer();
  if (!active) {
    return {};
  }

  const std::size_t activeGroupIdx = findGroupIndexForLayer(present_, active->id);
  if (activeGroupIdx >= present_.groups.size()) {
    return {};
  }

  const auto& groupLayers = present_.groups[activeGroupIdx].layers;
  std::vector<const PaintingLayerRecord*> belowLayers;
  for (const auto& layer : groupLayers) {
    if (layer.id == active->id) {
      break;
    }
    if (layer.surface && layer.surface->isValid()) {
      belowLayers.push_back(&layer);
    }
  }

  if (belowLayers.empty()) {
    return {};
  }

  const QSize canvasSize = resolveLayerCanvasDisplaySize(*active);
  if (static_cast<std::int64_t>(canvasSize.width()) * canvasSize.height() >
      kMaxInMemoryCanvasPixels) {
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

QImage PaintingDocumentModel::readCompositeRegion(
    const QRect& canvasRect,
    CloneSampleMode sampleMode) const {
  if (canvasRect.isEmpty()) {
    return {};
  }
  const PaintingLayerRecord* active = activeLayer();
  if (!active) {
    return {};
  }

  auto compositeLayerInto = [&](const PaintingLayerRecord& layer, QPainter& painter) {
    if (layer.surface && layer.surface->isValid()) {
      const QRect layerRect(
          layer.offsetX, layer.offsetY, layer.surface->displayWidth(), layer.surface->displayHeight());
      const QRect overlap = canvasRect.intersected(layerRect);
      if (!overlap.isEmpty()) {
        const QImage slice = layer.surface->readRegion(overlap.translated(-layer.offsetX, -layer.offsetY));
        if (!slice.isNull()) {
          painter.drawImage(overlap.topLeft() - canvasRect.topLeft(), slice);
        }
      }
    }
    if (present_.floatingSelection.isActive() && present_.floatingSelection.layerId == layer.id) {
      const QRect flRect = present_.floatingSelection.currentRect();
      const QRect overlap = canvasRect.intersected(flRect);
      if (!overlap.isEmpty()) {
        painter.drawImage(
            overlap.topLeft() - canvasRect.topLeft(),
            present_.floatingSelection.pixels,
            overlap.translated(-flRect.topLeft()));
      }
    }
  };

  if (sampleMode == CloneSampleMode::CurrentLayer) {
    const bool hasFloat =
        present_.floatingSelection.isActive() && present_.floatingSelection.layerId == active->id;
    if (active->surface && active->surface->isValid() && !hasFloat) {
      const QRect layerRect(
          active->offsetX,
          active->offsetY,
          active->surface->displayWidth(),
          active->surface->displayHeight());
      if (layerRect.contains(canvasRect)) {
        return active->surface->readRegion(canvasRect.translated(-active->offsetX, -active->offsetY));
      }
    }
    QImage out(canvasRect.size(), QImage::Format_ARGB32_Premultiplied);
    out.fill(Qt::transparent);
    QPainter p(&out);
    p.setCompositionMode(QPainter::CompositionMode_SourceOver);
    compositeLayerInto(*active, p);
    return out;
  }

  // CloneSampleMode::AllLayers: composite only `canvasRect` across layers (O(canvasRect) RAM!)
  QImage out(canvasRect.size(), QImage::Format_ARGB32_Premultiplied);
  out.fill(Qt::transparent);
  QPainter p(&out);
  p.setCompositionMode(QPainter::CompositionMode_SourceOver);

  const std::size_t activeGroupIdx = findGroupIndexForLayer(present_, active->id);
  bool drewAnyInGroup = false;
  if (activeGroupIdx < present_.groups.size()) {
    for (const auto& layer : present_.groups[activeGroupIdx].layers) {
      if ((layer.surface && layer.surface->isValid()) ||
          (present_.floatingSelection.isActive() &&
           present_.floatingSelection.layerId == layer.id)) {
        compositeLayerInto(layer, p);
        drewAnyInGroup = true;
      }
    }
  }
  if (!drewAnyInGroup) {
    for (const auto& group : present_.groups) {
      for (const auto& layer : group.layers) {
        if ((layer.surface && layer.surface->isValid()) ||
            (present_.floatingSelection.isActive() &&
             present_.floatingSelection.layerId == layer.id)) {
          compositeLayerInto(layer, p);
        }
      }
    }
  }
  return out;
}

void PaintingDocumentModel::selectLayer(const QString& layerId, LayerSelectionModifiers modifiers) {
  if (findLayerById(layerId) == nullptr) {
    return;
  }
  if (present_.floatingSelection.isActive() && present_.floatingSelection.layerId != layerId) {
    flattenFloatingIntoSnapshot(present_);
  }

  auto& sel = present_.selection;
  sel.selectedGroupId.clear();

  if (modifiers.range && !sel.anchorLayerId.isEmpty()) {
    const auto ordered = orderedLayerIds(present_);
    const auto anchorIt = std::find(ordered.begin(), ordered.end(), sel.anchorLayerId);
    const auto targetIt = std::find(ordered.begin(), ordered.end(), layerId);
    if (anchorIt != ordered.end() && targetIt != ordered.end()) {
      const auto first = std::min(anchorIt, targetIt);
      const auto last = std::max(anchorIt, targetIt);
      std::vector<QString> rangeIds(first, last + 1);
      if (modifiers.additive) {
        for (const QString& id : rangeIds) {
          if (!containsId(sel.selectedLayerIds, id)) {
            sel.selectedLayerIds.push_back(id);
          }
        }
      } else {
        sel.selectedLayerIds = std::move(rangeIds);
      }
      return;
    }
  }

  if (modifiers.additive) {
    const auto it = std::find(sel.selectedLayerIds.begin(), sel.selectedLayerIds.end(), layerId);
    if (it != sel.selectedLayerIds.end()) {
      sel.selectedLayerIds.erase(it);
      if (sel.anchorLayerId == layerId) {
        sel.anchorLayerId = sel.selectedLayerIds.empty() ? QString{} : sel.selectedLayerIds.back();
      }
    } else {
      sel.selectedLayerIds.push_back(layerId);
      sel.anchorLayerId = layerId;
    }
    return;
  }

  sel.selectedLayerIds = {layerId};
  sel.anchorLayerId = layerId;
}

void PaintingDocumentModel::selectGroup(const QString& groupId) {
  if (findGroupById(groupId) == nullptr) {
    return;
  }
  if (present_.floatingSelection.isActive()) {
    flattenFloatingIntoSnapshot(present_);
  }
  present_.selection.selectedLayerIds.clear();
  present_.selection.selectedGroupId = groupId;
  present_.selection.anchorLayerId.clear();
}

bool PaintingDocumentModel::moveLayers(
    const std::vector<QString>& layerIds,
    const QString& targetGroupId,
    int targetIndex) {
  if (layerIds.empty() || targetGroupId.isEmpty()) {
    return false;
  }

  const std::size_t targetGroupIdx = findGroupIndex(present_, targetGroupId);
  if (targetGroupIdx >= present_.groups.size()) {
    return false;
  }

  std::unordered_set<QString> moveSet;
  moveSet.reserve(layerIds.size());
  for (const QString& id : layerIds) {
    if (!id.isEmpty()) {
      moveSet.insert(id);
    }
  }
  if (moveSet.empty()) {
    return false;
  }

  PaintingDocumentSnapshot next = present_;
  flattenFloatingIntoSnapshot(next);

  const int rawTargetSize = static_cast<int>(next.groups[targetGroupIdx].layers.size());
  int adjustedIndex = std::clamp(targetIndex, 0, rawTargetSize);

  std::vector<PaintingLayerRecord> extracted;
  extracted.reserve(moveSet.size());

  for (std::size_t g = 0; g < next.groups.size(); ++g) {
    auto& layers = next.groups[g].layers;
    std::vector<PaintingLayerRecord> kept;
    kept.reserve(layers.size());

    for (std::size_t i = 0; i < layers.size(); ++i) {
      if (moveSet.contains(layers[i].id)) {
        if (g == targetGroupIdx && static_cast<int>(i) < std::clamp(targetIndex, 0, rawTargetSize)) {
          --adjustedIndex;
        }
        layers[i].groupId = targetGroupId;
        extracted.push_back(std::move(layers[i]));
      } else {
        kept.push_back(std::move(layers[i]));
      }
    }
    layers = std::move(kept);
  }

  if (extracted.empty()) {
    return false;
  }

  auto& targetLayers = next.groups[targetGroupIdx].layers;
  adjustedIndex = std::clamp(adjustedIndex, 0, static_cast<int>(targetLayers.size()));

  std::vector<QString> movedIds;
  movedIds.reserve(extracted.size());
  for (const auto& layer : extracted) {
    movedIds.push_back(layer.id);
  }

  targetLayers.insert(
      targetLayers.begin() + adjustedIndex,
      std::make_move_iterator(extracted.begin()),
      std::make_move_iterator(extracted.end()));

  // Detect no-op drop (identical group membership & ordering) to avoid redundant undo entries
  bool changed = false;
  for (std::size_t g = 0; g < present_.groups.size(); ++g) {
    const auto& oldLayers = present_.groups[g].layers;
    const auto& newLayers = next.groups[g].layers;
    if (oldLayers.size() != newLayers.size()) {
      changed = true;
      break;
    }
    for (std::size_t i = 0; i < oldLayers.size(); ++i) {
      if (oldLayers[i].id != newLayers[i].id) {
        changed = true;
        break;
      }
    }
    if (changed) {
      break;
    }
  }
  if (!changed) {
    return false;
  }

  next.selection.selectedLayerIds = std::move(movedIds);
  next.selection.selectedGroupId.clear();
  next.selection.anchorLayerId = next.selection.selectedLayerIds.back();

  commitState(std::move(next));
  return true;
}

bool PaintingDocumentModel::deleteLayers(const std::vector<QString>& layerIds) {
  if (layerIds.empty()) {
    return false;
  }

  std::unordered_set<QString> deleteSet;
  deleteSet.reserve(layerIds.size());
  for (const QString& id : layerIds) {
    if (!id.isEmpty()) {
      deleteSet.insert(id);
    }
  }
  if (deleteSet.empty()) {
    return false;
  }

  PaintingDocumentSnapshot next = present_;
  if (next.floatingSelection.isActive() && deleteSet.contains(next.floatingSelection.layerId)) {
    next.floatingSelection = {};
  }

  bool anyRemoved = false;
  std::size_t firstRemovedGroupIdx = next.groups.size();
  std::size_t firstRemovedLayerIdx = 0;

  for (std::size_t g = 0; g < next.groups.size(); ++g) {
    auto& layers = next.groups[g].layers;
    std::vector<PaintingLayerRecord> kept;
    kept.reserve(layers.size());
    for (std::size_t i = 0; i < layers.size(); ++i) {
      if (deleteSet.contains(layers[i].id)) {
        if (!anyRemoved) {
          firstRemovedGroupIdx = g;
          firstRemovedLayerIdx = kept.size();
        }
        anyRemoved = true;
      } else {
        kept.push_back(std::move(layers[i]));
      }
    }
    layers = std::move(kept);
  }

  if (!anyRemoved) {
    return false;
  }

  // Prune deleted IDs from selection
  std::vector<QString> remainingSelected;
  for (const QString& id : next.selection.selectedLayerIds) {
    if (!deleteSet.contains(id)) {
      remainingSelected.push_back(id);
    }
  }
  next.selection.selectedLayerIds = std::move(remainingSelected);

  if (next.selection.selectedLayerIds.empty()) {
    QString fallbackLayerId;
    if (firstRemovedGroupIdx < next.groups.size() &&
        !next.groups[firstRemovedGroupIdx].layers.empty()) {
      const auto& sameGroupLayers = next.groups[firstRemovedGroupIdx].layers;
      const std::size_t pickIdx =
          std::min(firstRemovedLayerIdx, sameGroupLayers.size() - 1);
      fallbackLayerId = sameGroupLayers[pickIdx].id;
    } else {
      for (const auto& group : next.groups) {
        if (!group.layers.empty()) {
          fallbackLayerId = group.layers.back().id;
          break;
        }
      }
    }

    if (!fallbackLayerId.isEmpty()) {
      next.selection.selectedLayerIds = {fallbackLayerId};
      next.selection.selectedGroupId.clear();
      next.selection.anchorLayerId = fallbackLayerId;
    } else {
      next.selection.selectedLayerIds.clear();
      next.selection.anchorLayerId.clear();
      if (firstRemovedGroupIdx < next.groups.size()) {
        next.selection.selectedGroupId = next.groups[firstRemovedGroupIdx].id;
      }
      next.selectionMask.reset();
      next.floatingSelection = {};
    }
  } else {
    if (deleteSet.contains(next.selection.anchorLayerId)) {
      next.selection.anchorLayerId = next.selection.selectedLayerIds.back();
    }
  }

  commitState(std::move(next));
  return true;
}

bool PaintingDocumentModel::undo() {
  if (undoStack_.empty()) {
    return false;
  }
  redoStack_.push_back(std::move(present_));
  present_ = std::move(undoStack_.back());
  undoStack_.pop_back();
  return true;
}

bool PaintingDocumentModel::redo() {
  if (redoStack_.empty()) {
    return false;
  }
  undoStack_.push_back(std::move(present_));
  present_ = std::move(redoStack_.back());
  redoStack_.pop_back();
  return true;
}

std::vector<TrackGroupUiItem> PaintingDocumentModel::toTrackGroupUiItems() const {
  std::vector<TrackGroupUiItem> uiGroups;
  uiGroups.reserve(present_.groups.size());

  for (const auto& group : present_.groups) {
    TrackGroupUiItem uiGroup;
    uiGroup.id = group.id;
    uiGroup.label = group.label;
    uiGroup.layers.reserve(group.layers.size());

    for (const auto& layer : group.layers) {
      TrackLayerUiItem uiLayer;
      uiLayer.id = layer.id;
      uiLayer.name = layer.name;
      uiLayer.kind = layer.kind;
      uiLayer.width = layer.width;
      uiLayer.height = layer.height;
      if (layer.surface) {
        uiLayer.thumbnail = layer.surface->thumbnail();
        uiLayer.fileSizeBytes = layer.surface->fileSizeBytes();
        uiLayer.isProxy = layer.surface->isProxy();
      }
      uiGroup.layers.push_back(std::move(uiLayer));
    }
    uiGroups.push_back(std::move(uiGroup));
  }

  return uiGroups;
}

void PaintingDocumentModel::commitState(PaintingDocumentSnapshot nextState) {
  undoStack_.push_back(std::move(present_));
  if (undoStack_.size() > kMaxHistoryDepth) {
    undoStack_.erase(undoStack_.begin());
  }
  present_ = std::move(nextState);
  redoStack_.clear();
}

std::unordered_set<QString> PaintingDocumentModel::collectLayerNames(
    const PaintingDocumentSnapshot& state) const {
  std::unordered_set<QString> names;
  for (const auto& group : state.groups) {
    for (const auto& layer : group.layers) {
      names.insert(layer.name);
    }
  }
  return names;
}

std::unordered_set<QString> PaintingDocumentModel::collectGroupNames(
    const PaintingDocumentSnapshot& state) const {
  std::unordered_set<QString> names;
  for (const auto& group : state.groups) {
    names.insert(group.label);
  }
  return names;
}

std::vector<QString> PaintingDocumentModel::orderedLayerIds(
    const PaintingDocumentSnapshot& state) const {
  std::vector<QString> ids;
  for (const auto& group : state.groups) {
    for (const auto& layer : group.layers) {
      ids.push_back(layer.id);
    }
  }
  return ids;
}

QSize PaintingDocumentModel::resolveNewLayerDimensions(
    const PaintingDocumentSnapshot& state) const {
  // Match active layer dimensions if selected
  if (!state.selection.selectedLayerIds.empty()) {
    const QString& refId = state.selection.selectedLayerIds.back();
    for (const auto& group : state.groups) {
      for (const auto& layer : group.layers) {
        if (layer.id == refId && layer.width > 0 && layer.height > 0) {
          return {layer.width, layer.height};
        }
      }
    }
  }
  // Otherwise adopt the document's existing canvas dimensions if any layer exists
  for (const auto& group : state.groups) {
    for (const auto& layer : group.layers) {
      if (layer.width > 0 && layer.height > 0) {
        return {layer.width, layer.height};
      }
    }
  }
  return {kDefaultBlankCanvasWidth, kDefaultBlankCanvasHeight};
}

std::size_t PaintingDocumentModel::findGroupIndexForLayer(
    const PaintingDocumentSnapshot& state,
    const QString& layerId) const {
  for (std::size_t g = 0; g < state.groups.size(); ++g) {
    for (const auto& layer : state.groups[g].layers) {
      if (layer.id == layerId) {
        return g;
      }
    }
  }
  return state.groups.size();
}

std::size_t PaintingDocumentModel::findGroupIndex(
    const PaintingDocumentSnapshot& state,
    const QString& groupId) const {
  for (std::size_t g = 0; g < state.groups.size(); ++g) {
    if (state.groups[g].id == groupId) {
      return g;
    }
  }
  return state.groups.size();
}

}  // namespace xuandu
