#include "pages/painting-restoration/PaintingDocumentModel.h"

#include <QRegularExpression>
#include <QUuid>

#include <algorithm>
#include <cmath>
#include <cstring>
#include <limits>

#include "core/config/MemoryBudget.h"
#include "core/threading/ParallelFor.h"
#include "pages/painting-restoration/LayerCompositor.h"

namespace xuandu {

using namespace compositor;

namespace {

inline std::size_t maxHistoryDepth() {
  return std::max<std::size_t>(1, memoryBudget().maxHistorySteps);
}

inline std::int64_t maxInMemoryCanvasPixels() {
  return std::max<std::int64_t>(1, memoryBudget().maxInMemoryCanvasPixels);
}

const QString kDefaultGroupId = QStringLiteral("group-1");

QString generateUuid() {
  return QUuid::createUuid().toString(QUuid::WithoutBraces);
}

bool containsId(const std::vector<QString>& ids, const QString& target) {
  return std::find(ids.begin(), ids.end(), target) != ids.end();
}

QImage scaleGrayscale8Bilinear(const QImage& src, const QSize& targetSize) {
  if (src.isNull() || targetSize.width() <= 0 || targetSize.height() <= 0) {
    return {};
  }
  const QImage srcGray = (src.format() == QImage::Format_Grayscale8)
                             ? src
                             : src.convertToFormat(QImage::Format_Grayscale8);
  const int sw = srcGray.width();
  const int sh = srcGray.height();
  const int dw = targetSize.width();
  const int dh = targetSize.height();
  if (sw == dw && sh == dh) {
    return srcGray;
  }

  QImage dst(dw, dh, QImage::Format_Grayscale8);
  if (dst.isNull()) {
    return {};
  }
  (void)dst.scanLine(0);

  std::vector<int> x0Lut(static_cast<std::size_t>(dw));
  std::vector<int> x1Lut(static_cast<std::size_t>(dw));
  std::vector<int> wxLut(static_cast<std::size_t>(dw));
  const double scaleX = static_cast<double>(sw) / static_cast<double>(dw);
  for (int x = 0; x < dw; ++x) {
    const double sx = std::clamp((x + 0.5) * scaleX - 0.5, 0.0, static_cast<double>(sw - 1));
    const int ix0 = static_cast<int>(std::floor(sx));
    const int ix1 = std::min(sw - 1, ix0 + 1);
    x0Lut[static_cast<std::size_t>(x)] = ix0;
    x1Lut[static_cast<std::size_t>(x)] = ix1;
    wxLut[static_cast<std::size_t>(x)] = static_cast<int>(std::lround((sx - ix0) * 256.0));
  }

  const double scaleY = static_cast<double>(sh) / static_cast<double>(dh);
  parallelForRange(0, dh, 64, [&](int yBegin, int yEnd, int /*threadId*/) {
    for (int y = yBegin; y < yEnd; ++y) {
      const double sy = std::clamp((y + 0.5) * scaleY - 0.5, 0.0, static_cast<double>(sh - 1));
      const int iy0 = static_cast<int>(std::floor(sy));
      const int iy1 = std::min(sh - 1, iy0 + 1);
      const int wy = static_cast<int>(std::lround((sy - iy0) * 256.0));
      const int invWy = 256 - wy;

      const std::uint8_t* r0 = srcGray.constScanLine(iy0);
      const std::uint8_t* r1 = srcGray.constScanLine(iy1);
      std::uint8_t* out = dst.scanLine(y);

      for (int x = 0; x < dw; ++x) {
        const int ix0 = x0Lut[static_cast<std::size_t>(x)];
        const int ix1 = x1Lut[static_cast<std::size_t>(x)];
        const int wx = wxLut[static_cast<std::size_t>(x)];
        const int invWx = 256 - wx;
        const int top = r0[ix0] * invWx + r0[ix1] * wx;
        const int bot = r1[ix0] * invWx + r1[ix1] * wx;
        const int val = (top * invWy + bot * wy + 32768) >> 16;
        out[x] = static_cast<std::uint8_t>(std::clamp(val, 0, 255));
      }
    }
  });
  return dst;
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

  commitState(std::move(next), QStringLiteral("新建图层"));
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
    commitState(std::move(next), QStringLiteral("复制图层"));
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

  commitState(std::move(next), QStringLiteral("复制图层组"));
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

  commitState(std::move(next), groupSelectedLayers ? QStringLiteral("图层编组") : QStringLiteral("新建图层组"));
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

  commitState(std::move(next), QStringLiteral("导入图像"));
  return addedCount;
}

bool PaintingDocumentModel::commitLayerImage(const QString& layerId, QImage updatedImage) {
  if (layerId.isEmpty() || updatedImage.isNull() || isLayerEffectivelyLocked(layerId)) {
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

  commitState(std::move(next), QStringLiteral("更新图层图像"));
  return true;
}

bool PaintingDocumentModel::commitLayerPatch(
    const QString& layerId,
    const CloneStrokePatch& patch,
    const ProgressCallback& onProgress) {
  auto report = [&](const QString& stage, double fraction) {
    if (onProgress) {
      onProgress(stage, fraction);
    }
  };
  if (layerId.isEmpty() || patch.isEmpty() || isLayerEffectivelyLocked(layerId)) {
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
    if (static_cast<std::int64_t>(cw) * ch > maxInMemoryCanvasPixels()) {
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

  commitState(std::move(next), QStringLiteral("绘制修复"));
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
  commitState(std::move(next), QStringLiteral("套索选区"));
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
    maskImg = scaleGrayscale8Bilinear(maskImg, canvasSize);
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
  commitState(std::move(next), QStringLiteral("色彩范围选区"));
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
  commitState(std::move(next), QStringLiteral("全选"));
  return true;
}

bool PaintingDocumentModel::clearPixelSelection() {
  if (!hasPixelSelection() && !present_.floatingSelection.isActive()) {
    return false;
  }
  PaintingDocumentSnapshot next = present_;
  flattenFloatingIntoSnapshot(next);
  next.selectionMask.reset();
  commitState(std::move(next), QStringLiteral("取消选区"));
  return true;
}

bool PaintingDocumentModel::invertPixelSelection() {
  if (!hasPixelSelection()) {
    return false;
  }
  PaintingDocumentSnapshot next = present_;
  flattenFloatingIntoSnapshot(next);
  next.selectionMask = present_.selectionMask->inverted();
  commitState(std::move(next), QStringLiteral("反向选择"));
  return true;
}

bool PaintingDocumentModel::translatePixelSelection(int dx, int dy) {
  if (!hasPixelSelection() || (dx == 0 && dy == 0)) {
    return false;
  }
  PaintingDocumentSnapshot next = present_;
  flattenFloatingIntoSnapshot(next);
  next.selectionMask = present_.selectionMask->translated(dx, dy);
  commitState(std::move(next), QStringLiteral("移动选区"));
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
  commitState(std::move(next), QStringLiteral("变换选区"));
  return true;
}

bool PaintingDocumentModel::clearSelectedPixels() {
  if (!hasPixelSelection()) {
    return false;
  }
  const PaintingLayerRecord* active = activeLayer();
  if (!active || isLayerEffectivelyLocked(active->id)) {
    return false;
  }

  // If pixels were already cut into an active floating selection, clearing simply discards them!
  if (present_.floatingSelection.isActive() && present_.floatingSelection.layerId == active->id) {
    PaintingDocumentSnapshot next = present_;
    next.floatingSelection = {};
    commitState(std::move(next), QStringLiteral("清除选区内容"));
    return true;
  }

  if (!active->surface || !active->surface->isValid()) {
    return false;
  }

  const QRect layerRect(
      active->offsetX, active->offsetY, active->surface->displayWidth(), active->surface->displayHeight());
  const SelectionMask& mask = *present_.selectionMask;
  const QRect clipped = mask.bounds().intersected(layerRect);
  if (clipped.isEmpty()) {
    return false;
  }

  // Out-of-core tiled path for ultra-large TIFF selections exceeding the in-memory pixel budget
  if (static_cast<std::int64_t>(clipped.width()) * clipped.height() > maxInMemoryCanvasPixels()) {
    if (!active->surface->isTiled()) {
      return false;
    }
    bool modified = false;
    auto updatedSource = ImageSurface::fromMaskedTiledSurface(
        active->surface,
        present_.selectionMask,
        QPoint(active->offsetX, active->offsetY),
        /*invertMask=*/true,
        &modified);
    if (!modified || !updatedSource || !updatedSource->isValid()) {
      return false;
    }
    PaintingDocumentSnapshot next = present_;
    bool found = false;
    for (auto& group : next.groups) {
      for (auto& layer : group.layers) {
        if (layer.id == active->id) {
          layer.surface = std::move(updatedSource);
          found = true;
          break;
        }
      }
      if (found) {
        break;
      }
    }
    if (!found) {
      return false;
    }
    commitState(std::move(next), QStringLiteral("清除选区内容"));
    return true;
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
  if (!active || (cutFromSource && isLayerEffectivelyLocked(active->id))) {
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

    commitState(
        std::move(next),
        cutFromSource ? QStringLiteral("通过剪切的图层") : QStringLiteral("通过拷贝的图层"));
    return findLayerById(createdId);
  }

  if (!active->surface || !active->surface->isValid()) {
    return nullptr;
  }

  const QRect layerRect(
      active->offsetX, active->offsetY, active->surface->displayWidth(), active->surface->displayHeight());
  const SelectionMask& mask = *present_.selectionMask;
  const QRect clipped = mask.bounds().intersected(layerRect);
  if (clipped.isEmpty()) {
    return nullptr;
  }

  const QSize canvasSize = resolveLayerCanvasDisplaySize(*active);

  // Out-of-core tiled path for ultra-large TIFF selections (e.g., Color Range / Select All > 64 MP)
  if (static_cast<std::int64_t>(clipped.width()) * clipped.height() > maxInMemoryCanvasPixels()) {
    if (!active->surface->isTiled()) {
      return nullptr;
    }

    bool anyVisiblePixel = false;
    auto extractedSurface = ImageSurface::fromMaskedTiledSurface(
        active->surface,
        present_.selectionMask,
        QPoint(active->offsetX, active->offsetY),
        /*invertMask=*/false,
        &anyVisiblePixel);
    if (!anyVisiblePixel || !extractedSurface || !extractedSurface->isValid()) {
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
      auto updatedSource = ImageSurface::fromMaskedTiledSurface(
          targetGroup.layers[layerIdx].surface,
          present_.selectionMask,
          QPoint(active->offsetX, active->offsetY),
          /*invertMask=*/true);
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
    newLayer.offsetX = active->offsetX;
    newLayer.offsetY = active->offsetY;
    newLayer.surface = std::move(extractedSurface);

    const QString createdId = newLayer.id;
    targetGroup.layers.insert(
        targetGroup.layers.begin() + static_cast<std::ptrdiff_t>(layerIdx + 1),
        std::move(newLayer));

    next.selection.selectedLayerIds = {createdId};
    next.selection.selectedGroupId = targetGroup.id;
    next.selection.anchorLayerId = createdId;
    next.selectionMask.reset();

    commitState(
        std::move(next),
        cutFromSource ? QStringLiteral("通过剪切的图层") : QStringLiteral("通过拷贝的图层"));
    return findLayerById(createdId);
  }

  const bool keepFullCanvasBounds =
      !active->surface->isTiled() && active->offsetX == 0 && active->offsetY == 0 &&
      QSize(active->surface->displayWidth(), active->surface->displayHeight()) == canvasSize &&
      static_cast<std::int64_t>(canvasSize.width()) * canvasSize.height() <= maxInMemoryCanvasPixels();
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

  commitState(
      std::move(next),
      cutFromSource ? QStringLiteral("通过剪切的图层") : QStringLiteral("通过拷贝的图层"));
  return findLayerById(createdId);
}

AiSelectionEvaluation PaintingDocumentModel::evaluateAiSelection(
    int contextPaddingPct,
    const QString& modelId) const {
  const PaintingLayerRecord* active = activeLayer();
  if (!active || !active->surface || !active->surface->isValid()) {
    return evaluateAiSelectionEligibility(false, {}, nullptr, contextPaddingPct, modelId);
  }
  const QRect layerRect(
      active->offsetX,
      active->offsetY,
      active->surface->displayWidth(),
      active->surface->displayHeight());
  return evaluateAiSelectionEligibility(
      true, layerRect, present_.selectionMask.get(), contextPaddingPct, modelId);
}

PreparedAiRestorationJob PaintingDocumentModel::prepareAiRestorationJob(
    const AiRestorationOptions& options,
    QString* outError) const {
  const PaintingLayerRecord* active = activeLayer();
  if (!active || !active->surface || !active->surface->isValid()) {
    if (outError) {
      *outError = QStringLiteral("请先打开并选中有效的书画图像图层。");
    }
    return {};
  }
  if (!hasPixelSelection()) {
    if (outError) {
      *outError = QStringLiteral("请先使用套索工具框选需要修复的局部区域。");
    }
    return {};
  }

  const QRect layerRect(
      active->offsetX,
      active->offsetY,
      active->surface->displayWidth(),
      active->surface->displayHeight());
  auto reader = [this](const QRect& canvasRect) {
    return readCompositeRegion(canvasRect, CloneSampleMode::CurrentLayer);
  };
  return xuandu::prepareAiRestorationJob(
      layerRect, *present_.selectionMask, reader, options, outError);
}

bool PaintingDocumentModel::commitAiRestoredPatch(
    const QString& targetLayerId,
    const ComposedAiRestorationPatch& patch,
    const QString& historyLabel) {
  if (!patch.isValid()) {
    return false;
  }

  PaintingDocumentSnapshot next = present_;
  flattenFloatingIntoSnapshot(next);

  const std::size_t groupIdx = findGroupIndexForLayer(next, targetLayerId);
  if (groupIdx >= next.groups.size()) {
    return false;
  }
  auto& targetGroup = next.groups[groupIdx];
  std::size_t layerIdx = targetGroup.layers.size();
  for (std::size_t i = 0; i < targetGroup.layers.size(); ++i) {
    if (targetGroup.layers[i].id == targetLayerId) {
      layerIdx = i;
      break;
    }
  }
  if (layerIdx >= targetGroup.layers.size()) {
    return false;
  }

  PaintingLayerRecord& targetLayer = targetGroup.layers[layerIdx];
  if (targetGroup.locked || targetLayer.locked || !targetLayer.surface ||
      !targetLayer.surface->isValid()) {
    return false;
  }

  const QRect layerRect(
      targetLayer.offsetX,
      targetLayer.offsetY,
      targetLayer.surface->displayWidth(),
      targetLayer.surface->displayHeight());
  const QRect overlap = patch.canvasRect.intersected(layerRect);
  if (overlap.isEmpty()) {
    return false;
  }

  const QRect localRect = overlap.translated(-targetLayer.offsetX, -targetLayer.offsetY);
  QImage mergedRegion = targetLayer.surface->readRegion(localRect);
  if (mergedRegion.isNull() || mergedRegion.size() != localRect.size()) {
    return false;
  }
  if (mergedRegion.format() != QImage::Format_ARGB32_Premultiplied) {
    mergedRegion = mergedRegion.convertToFormat(QImage::Format_ARGB32_Premultiplied);
  }

  const int srcOffX = overlap.left() - patch.canvasRect.left();
  const int srcOffY = overlap.top() - patch.canvasRect.top();
  for (int row = 0; row < localRect.height(); ++row) {
    const auto* pRow =
        reinterpret_cast<const QRgb*>(patch.premulPatchImage.constScanLine(srcOffY + row)) +
        srcOffX;
    auto* dRow = reinterpret_cast<QRgb*>(mergedRegion.scanLine(row));
    for (int col = 0; col < localRect.width(); ++col) {
      dRow[col] = compositePremulOver(dRow[col], pRow[col]);
    }
  }

  auto restoredSurface = targetLayer.surface->withPatchedRegion(localRect, mergedRegion);
  if (!restoredSurface || !restoredSurface->isValid()) {
    return false;
  }

  // Apply directly onto the current layer (keeps layer ID & canvas viewport zoom/pan intact!)
  targetLayer.surface = std::move(restoredSurface);
  next.selectionMask.reset();

  commitState(
      std::move(next),
      historyLabel.trimmed().isEmpty() ? QStringLiteral("AI 自动修复") : historyLabel.trimmed());
  return true;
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
  if (!active || isLayerEffectivelyLocked(active->id)) {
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
      commitState(
          std::move(next),
          duplicate ? QStringLiteral("复制移动选区") : QStringLiteral("移动选区内容"));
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
            maxInMemoryCanvasPixels()) {
      next.selectionMask = mask.translated(dx, dy);
      commitState(std::move(next), QStringLiteral("移动选区"));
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

    commitState(
        std::move(next),
        duplicate ? QStringLiteral("复制移动选区") : QStringLiteral("移动选区内容"));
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

  commitState(std::move(next), duplicate ? QStringLiteral("复制移动图层") : QStringLiteral("移动图层"));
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

MoveDragVisualLayers PaintingDocumentModel::buildMoveDragVisualLayers() const {
  MoveDragVisualLayers result;
  const PaintingLayerRecord* active = activeLayer();
  if (!active) {
    return result;
  }

  result.activeLayerLocked = isLayerEffectivelyLocked(active->id);
  result.activeSurface = active->surface;
  result.activeOffset = QPoint(active->offsetX, active->offsetY);
  if (present_.floatingSelection.isActive() && present_.floatingSelection.layerId == active->id) {
    result.committedFloatingImage = present_.floatingSelection.pixels;
    result.committedFloatingRectImg = present_.floatingSelection.currentRect();
  }

  std::size_t activeGroupIdx = present_.groups.size();
  std::size_t activeLayerIdx = 0;
  for (std::size_t g = 0; g < present_.groups.size(); ++g) {
    const auto& layers = present_.groups[g].layers;
    for (std::size_t l = 0; l < layers.size(); ++l) {
      if (layers[l].id == active->id) {
        activeGroupIdx = g;
        activeLayerIdx = l;
        break;
      }
    }
    if (activeGroupIdx < present_.groups.size()) {
      break;
    }
  }
  if (activeGroupIdx >= present_.groups.size()) {
    return result;
  }

  const auto& activeGroup = present_.groups[activeGroupIdx];
  result.activeLayerVisible =
      activeGroup.visible && activeGroup.opacity > 0 && active->visible && active->opacity > 0;
  result.activeLayerOpacity =
      std::clamp(static_cast<double>(activeGroup.opacity) / 100.0, 0.0, 1.0) *
      std::clamp(static_cast<double>(active->opacity) / 100.0, 0.0, 1.0);

  if (result.activeLayerLocked) {
    return result;
  }

  auto hasDrawable = [&](const PaintingLayerRecord& layer) {
    if (layer.surface && layer.surface->isValid()) {
      return true;
    }
    return present_.floatingSelection.isActive() &&
           present_.floatingSelection.layerId == layer.id;
  };

  int belowCount = 0;
  int aboveCount = 0;
  for (std::size_t g = 0; g < present_.groups.size(); ++g) {
    const auto& group = present_.groups[g];
    if (!group.visible || group.opacity <= 0) {
      continue;
    }
    for (std::size_t l = 0; l < group.layers.size(); ++l) {
      if (g == activeGroupIdx && l == activeLayerIdx) {
        continue;
      }
      const auto& layer = group.layers[l];
      if (!layer.visible || layer.opacity <= 0 || !hasDrawable(layer)) {
        continue;
      }
      if (g < activeGroupIdx || (g == activeGroupIdx && l < activeLayerIdx)) {
        ++belowCount;
      } else {
        ++aboveCount;
      }
    }
  }

  result.hasOtherVisibleLayers = (belowCount > 0 || aboveCount > 0);
  if (!result.hasOtherVisibleLayers) {
    return result;
  }

  const QSize dispSize = documentCanvasDisplaySize();
  if (dispSize.width() <= 0 || dispSize.height() <= 0) {
    return result;
  }

  auto makeSubsetSnapshot = [&](bool includeBelow, bool includeActive, bool includeAbove) {
    PaintingDocumentSnapshot sub;
    sub.selection = present_.selection;
    sub.floatingSelection = present_.floatingSelection;
    bool keptFloatingLayer = false;

    for (std::size_t g = 0; g < present_.groups.size(); ++g) {
      const auto& srcGroup = present_.groups[g];
      PaintingGroupRecord dstGroup = srcGroup;
      dstGroup.layers.clear();
      for (std::size_t l = 0; l < srcGroup.layers.size(); ++l) {
        const bool isBelow = (g < activeGroupIdx || (g == activeGroupIdx && l < activeLayerIdx));
        const bool isActive = (g == activeGroupIdx && l == activeLayerIdx);
        const bool isAbove = !isBelow && !isActive;
        if ((isBelow && includeBelow) || (isActive && includeActive) || (isAbove && includeAbove)) {
          if (sub.floatingSelection.isActive() &&
              sub.floatingSelection.layerId == srcGroup.layers[l].id) {
            keptFloatingLayer = true;
          }
          dstGroup.layers.push_back(srcGroup.layers[l]);
        }
      }
      if (!dstGroup.layers.empty()) {
        sub.groups.push_back(std::move(dstGroup));
      }
    }
    if (!keptFloatingLayer) {
      sub.floatingSelection = {};
    }
    return sub;
  };

  if (belowCount > 0) {
    const PaintingDocumentSnapshot belowSnap = makeSubsetSnapshot(true, false, false);
    result.belowSurface = compositor::buildCompositeDisplaySurface(
        belowSnap, active, dispSize, result.belowOffset);
  }

  if (aboveCount > 0) {
    const PaintingDocumentSnapshot aboveSnap = makeSubsetSnapshot(false, false, true);
    result.aboveImage =
        compositor::compositeVisibleLayersTight(aboveSnap, dispSize, result.aboveRectImg);
  }

  // Lazy builder for stationary base containing layers below + active layer (e.g. selection moves)
  auto belowAndActiveSnap =
      std::make_shared<PaintingDocumentSnapshot>(makeSubsetSnapshot(true, true, false));
  const QString activeId = active->id;
  const PaintingLayerRecord activeRefCopy = *active;
  result.buildStationaryBaseWithActive =
      [belowAndActiveSnap, activeId, activeRefCopy, dispSize](
          const QRect& cutRectLocal,
          const QImage& cutPatch,
          bool includeCommittedFloating,
          QPoint& outOffset) -> std::shared_ptr<const ImageSurface> {
    PaintingDocumentSnapshot snap = *belowAndActiveSnap;
    if (!includeCommittedFloating && snap.floatingSelection.isActive() &&
        snap.floatingSelection.layerId == activeId) {
      snap.floatingSelection = {};
    }
    if (!cutRectLocal.isEmpty() && !cutPatch.isNull()) {
      for (auto& group : snap.groups) {
        for (auto& layer : group.layers) {
          if (layer.id == activeId && layer.surface && layer.surface->isValid()) {
            auto patched = layer.surface->withPatchedRegion(cutRectLocal, cutPatch);
            if (patched && patched->isValid()) {
              layer.surface = std::move(patched);
            }
            break;
          }
        }
      }
    }
    return compositor::buildCompositeDisplaySurface(snap, &activeRefCopy, dispSize, outOffset);
  };

  return result;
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
  const std::size_t activeGroupIdx = findGroupIndexForLayer(present_, active->id);
  return compositeCloneSourceFull(present_, *active, activeGroupIdx, sampleMode);
}

QImage PaintingDocumentModel::buildUnderlayImage() const {
  const PaintingLayerRecord* active = activeLayer();
  if (!active) {
    return {};
  }
  const std::size_t activeGroupIdx = findGroupIndexForLayer(present_, active->id);
  return compositeUnderlayFull(present_, *active, activeGroupIdx);
}

QImage PaintingDocumentModel::readCompositeRegion(
    const QRect& canvasRect,
    CloneSampleMode sampleMode) const {
  const PaintingLayerRecord* active = activeLayer();
  if (!active) {
    return {};
  }
  const std::size_t activeGroupIdx = findGroupIndexForLayer(present_, active->id);
  return compositeRegion(present_, *active, activeGroupIdx, canvasRect, sampleMode);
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

  commitState(std::move(next), QStringLiteral("调整图层顺序"));
  return true;
}

bool PaintingDocumentModel::deleteLayers(const std::vector<QString>& layerIds) {
  if (layerIds.empty()) {
    return false;
  }

  std::unordered_set<QString> deleteSet;
  deleteSet.reserve(layerIds.size());
  for (const QString& id : layerIds) {
    if (!id.isEmpty() && !isLayerEffectivelyLocked(id)) {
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

  commitState(std::move(next), QStringLiteral("删除图层"));
  return true;
}

bool PaintingDocumentModel::undo() {
  if (undoStack_.empty()) {
    return false;
  }
  HistoryEntry entry = std::move(undoStack_.back());
  undoStack_.pop_back();
  redoStack_.push_back({std::move(entry.label), std::move(present_)});
  present_ = std::move(entry.snapshot);
  return true;
}

bool PaintingDocumentModel::redo() {
  if (redoStack_.empty()) {
    return false;
  }
  HistoryEntry entry = std::move(redoStack_.back());
  redoStack_.pop_back();
  undoStack_.push_back({std::move(entry.label), std::move(present_)});
  present_ = std::move(entry.snapshot);
  return true;
}

PaintingDocumentSnapshot PaintingDocumentModel::exportSnapshotForSave() const {
  PaintingDocumentSnapshot snap = present_;
  flattenFloatingIntoSnapshot(snap);
  return snap;
}

void PaintingDocumentModel::loadFromProjectSnapshot(
    PaintingDocumentSnapshot snapshot,
    std::vector<ColorSamplerPoint> samplers) {
  if (snapshot.groups.empty()) {
    snapshot.groups.push_back({kDefaultGroupId, QStringLiteral("组 1"), {}});
  }
  present_ = std::move(snapshot);
  colorSamplers_ = std::move(samplers);
  undoStack_.clear();
  redoStack_.clear();
}

std::vector<TrackGroupUiItem> PaintingDocumentModel::toTrackGroupUiItems() const {
  std::vector<TrackGroupUiItem> uiGroups;
  uiGroups.reserve(present_.groups.size());

  for (const auto& group : present_.groups) {
    TrackGroupUiItem uiGroup;
    uiGroup.id = group.id;
    uiGroup.label = group.label;
    uiGroup.visible = group.visible;
    uiGroup.locked = group.locked;
    uiGroup.opacity = group.opacity;
    uiGroup.blendMode = group.blendMode;
    uiGroup.layers.reserve(group.layers.size());

    for (const auto& layer : group.layers) {
      TrackLayerUiItem uiLayer;
      uiLayer.id = layer.id;
      uiLayer.name = layer.name;
      uiLayer.kind = layer.kind;
      uiLayer.width = layer.width;
      uiLayer.height = layer.height;
      uiLayer.visible = layer.visible;
      uiLayer.effectivelyVisible = group.visible && layer.visible;
      uiLayer.locked = layer.locked;
      uiLayer.effectivelyLocked = group.locked || layer.locked;
      uiLayer.opacity = layer.opacity;
      uiLayer.blendMode = layer.blendMode;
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

void PaintingDocumentModel::commitState(
    PaintingDocumentSnapshot nextState,
    const QString& label) {
  undoStack_.push_back({label, std::move(present_)});
  if (undoStack_.size() > maxHistoryDepth()) {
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

void PaintingDocumentModel::setColorAdjustmentPreviewEnabled(bool enabled) {
  present_.colorAdjustments.previewEnabled = enabled;
}

QString PaintingDocumentModel::addColorAdjustmentLayer(ColorAdjustmentType type) {
  PaintingDocumentSnapshot next = present_;
  std::unordered_set<QString> existing;
  for (const auto& l : next.colorAdjustments.layers) {
    existing.insert(l.name);
  }
  ColorAdjustmentLayer layer;
  layer.id = QUuid::createUuid().toString(QUuid::WithoutBraces);
  layer.type = type;
  layer.name = makeSequentialName(colorAdjustmentTypeName(type), existing);
  layer.enabled = true;
  layer.opacity = 100;
  const QString newId = layer.id;
  next.colorAdjustments.layers.push_back(std::move(layer));
  next.colorAdjustments.previewEnabled = true;
  commitState(std::move(next), QStringLiteral("新建调整图层「%1」").arg(colorAdjustmentTypeName(type)));
  return newId;
}

void PaintingDocumentModel::loadStandardCalibrationStack() {
  PaintingDocumentSnapshot next = present_;
  next.colorAdjustments = createStandardCalibrationStack();
  commitState(std::move(next), QStringLiteral("新建标准校色调整组"));
}

bool PaintingDocumentModel::replaceColorAdjustmentStack(
    ColorAdjustmentStack stack,
    const QString& historyLabel) {
  if (present_.colorAdjustments == stack) {
    return false;
  }
  PaintingDocumentSnapshot next = present_;
  next.colorAdjustments = std::move(stack);
  commitState(std::move(next), historyLabel);
  return true;
}

bool PaintingDocumentModel::previewColorAdjustmentLayer(const ColorAdjustmentLayer& updatedLayer) {
  for (auto& layer : present_.colorAdjustments.layers) {
    if (layer.id == updatedLayer.id) {
      if (layer == updatedLayer) {
        return false;
      }
      layer = updatedLayer;
      return true;
    }
  }
  return false;
}

bool PaintingDocumentModel::commitColorAdjustmentLayer(
    const ColorAdjustmentLayer& beforeLayer,
    const ColorAdjustmentLayer& afterLayer,
    const QString& historyLabel) {
  if (beforeLayer == afterLayer) {
    return false;
  }
  bool found = false;
  PaintingDocumentSnapshot beforeState = present_;
  for (auto& layer : beforeState.colorAdjustments.layers) {
    if (layer.id == beforeLayer.id) {
      layer = beforeLayer;
      found = true;
      break;
    }
  }
  if (!found) {
    return false;
  }
  PaintingDocumentSnapshot nextState = present_;
  for (auto& layer : nextState.colorAdjustments.layers) {
    if (layer.id == afterLayer.id) {
      layer = afterLayer;
      break;
    }
  }
  undoStack_.push_back({historyLabel, std::move(beforeState)});
  if (undoStack_.size() > maxHistoryDepth()) {
    undoStack_.erase(undoStack_.begin());
  }
  present_ = std::move(nextState);
  redoStack_.clear();
  return true;
}

bool PaintingDocumentModel::setColorAdjustmentLayerEnabled(const QString& layerId, bool enabled) {
  PaintingDocumentSnapshot next = present_;
  bool changed = false;
  for (auto& layer : next.colorAdjustments.layers) {
    if (layer.id == layerId) {
      if (layer.enabled == enabled) {
        return false;
      }
      layer.enabled = enabled;
      changed = true;
      break;
    }
  }
  if (!changed) {
    return false;
  }
  commitState(std::move(next), enabled ? QStringLiteral("显示调整图层") : QStringLiteral("隐藏调整图层"));
  return true;
}

bool PaintingDocumentModel::moveColorAdjustmentLayer(const QString& layerId, int delta) {
  if (delta == 0) {
    return false;
  }
  PaintingDocumentSnapshot next = present_;
  auto& vec = next.colorAdjustments.layers;
  for (std::size_t i = 0; i < vec.size(); ++i) {
    if (vec[i].id == layerId) {
      const int target = static_cast<int>(i) + delta;
      if (target < 0 || target >= static_cast<int>(vec.size())) {
        return false;
      }
      std::swap(vec[i], vec[static_cast<std::size_t>(target)]);
      commitState(std::move(next), QStringLiteral("调整校色图层顺序"));
      return true;
    }
  }
  return false;
}

bool PaintingDocumentModel::removeColorAdjustmentLayer(const QString& layerId) {
  PaintingDocumentSnapshot next = present_;
  auto& vec = next.colorAdjustments.layers;
  const auto it = std::find_if(vec.begin(), vec.end(), [&](const ColorAdjustmentLayer& l) {
    return l.id == layerId;
  });
  if (it == vec.end()) {
    return false;
  }
  vec.erase(it);
  commitState(std::move(next), QStringLiteral("删除调整图层"));
  return true;
}

bool PaintingDocumentModel::clearColorAdjustments() {
  if (present_.colorAdjustments.layers.empty()) {
    return false;
  }
  PaintingDocumentSnapshot next = present_;
  next.colorAdjustments.layers.clear();
  next.colorAdjustments.previewEnabled = true;
  commitState(std::move(next), QStringLiteral("清空调整图层"));
  return true;
}

bool PaintingDocumentModel::bakeColorAdjustmentsToActiveLayer() {
  if (!present_.colorAdjustments.hasActiveEffect()) {
    return false;
  }
  const PaintingLayerRecord* active = activeLayer();
  if (!active || isLayerEffectivelyLocked(active->id) || active->kind != PaintingLayerKind::Image ||
      !active->surface || !active->surface->isValid()) {
    return false;
  }

  auto adjustedSurface =
      ImageSurface::fromColorAdjustedSurface(active->surface, present_.colorAdjustments);
  if (!adjustedSurface || !adjustedSurface->isValid()) {
    return false;
  }

  PaintingDocumentSnapshot next = present_;
  bool updated = false;
  for (auto& group : next.groups) {
    for (auto& layer : group.layers) {
      if (layer.id == active->id) {
        layer.surface = std::move(adjustedSurface);
        updated = true;
        break;
      }
    }
    if (updated) {
      break;
    }
  }
  if (!updated) {
    return false;
  }
  next.colorAdjustments.layers.clear();
  next.colorAdjustments.previewEnabled = true;
  commitState(std::move(next), QStringLiteral("应用手动校色"));
  return true;
}

QColor PaintingDocumentModel::sampleRawCanvasColor(
    const QPointF& canvasPos,
    EyedropperSampleSize sampleSize) const {
  const QSize canvasSize = documentCanvasDisplaySize();
  if (canvasSize.width() <= 0 || canvasSize.height() <= 0) {
    return {};
  }

  const int cx = static_cast<int>(std::floor(canvasPos.x()));
  const int cy = static_cast<int>(std::floor(canvasPos.y()));
  if (cx < 0 || cy < 0 || cx >= canvasSize.width() || cy >= canvasSize.height()) {
    return {};
  }

  const int kernel = std::max(1, static_cast<int>(sampleSize));
  const int half = kernel / 2;
  const QRect region = QRect(cx - half, cy - half, kernel, kernel)
                           .intersected(QRect(0, 0, canvasSize.width(), canvasSize.height()));
  if (region.isEmpty()) {
    return {};
  }

  const QImage patch = compositeDocumentRegion(present_, region);
  if (patch.isNull()) {
    return {};
  }
  const QImage premul = (patch.format() == QImage::Format_ARGB32_Premultiplied)
                            ? patch
                            : patch.convertToFormat(QImage::Format_ARGB32_Premultiplied);

  double sumR = 0.0;
  double sumG = 0.0;
  double sumB = 0.0;
  double sumWeight = 0.0;
  for (int y = 0; y < premul.height(); ++y) {
    const auto* row = reinterpret_cast<const QRgb*>(premul.constScanLine(y));
    for (int x = 0; x < premul.width(); ++x) {
      const QRgb px = row[x];
      const int a = qAlpha(px);
      if (a <= 0) {
        continue;
      }
      const double w = static_cast<double>(a) / 255.0;
      const double r = std::min(255.0, static_cast<double>(qRed(px)) * 255.0 / a);
      const double g = std::min(255.0, static_cast<double>(qGreen(px)) * 255.0 / a);
      const double b = std::min(255.0, static_cast<double>(qBlue(px)) * 255.0 / a);
      sumR += r * w;
      sumG += g * w;
      sumB += b * w;
      sumWeight += w;
    }
  }
  if (sumWeight <= 1e-6) {
    return {};
  }
  return QColor(
      std::clamp(static_cast<int>(std::lround(sumR / sumWeight)), 0, 255),
      std::clamp(static_cast<int>(std::lround(sumG / sumWeight)), 0, 255),
      std::clamp(static_cast<int>(std::lround(sumB / sumWeight)), 0, 255),
      255);
}

SampledColorReading PaintingDocumentModel::sampleCanvasReading(
    const QPointF& canvasPos,
    EyedropperSampleSize sampleSize,
    const ColorSamplerPoint* target,
    double tolerancePct) const {
  const QColor raw = sampleRawCanvasColor(canvasPos, sampleSize);
  if (!raw.isValid()) {
    return {};
  }
  return evaluateSampledColorReading(raw, canvasPos, present_.colorAdjustments, target, tolerancePct);
}

std::array<int, 256> PaintingDocumentModel::computeActiveLayerHistogram() const {
  const PaintingLayerRecord* active = activeLayer();
  if (!active || active->kind != PaintingLayerKind::Image || !active->surface ||
      !active->surface->isValid()) {
    return {};
  }
  // Uses overview image for tiled BigTIFFs or fullImage for standard images -> always fast (< 3ms)!
  const QImage& img = active->surface->isTiled() ? active->surface->overviewImage()
                                                 : active->surface->fullImage();
  return computeLuminanceHistogram(img);
}

int PaintingDocumentModel::addColorSampler(const QPointF& canvasPos) {
  constexpr int kMaxSamplers = 8;
  if (static_cast<int>(colorSamplers_.size()) >= kMaxSamplers) {
    return -1;
  }
  int nextIndex = 1;
  std::unordered_set<int> used;
  for (const auto& s : colorSamplers_) {
    used.insert(s.index);
  }
  while (used.count(nextIndex) > 0) {
    ++nextIndex;
  }
  ColorSamplerPoint pt;
  pt.index = nextIndex;
  const QChar letter = QChar(QLatin1Char('a').unicode() + ((nextIndex - 1) % 26));
  pt.label = QStringLiteral("色卡 %1").arg(letter);
  pt.imagePos = canvasPos;
  colorSamplers_.push_back(std::move(pt));
  std::sort(colorSamplers_.begin(), colorSamplers_.end(), [](const ColorSamplerPoint& a, const ColorSamplerPoint& b) {
    return a.index < b.index;
  });
  return nextIndex;
}

bool PaintingDocumentModel::moveColorSampler(int index, const QPointF& canvasPos) {
  for (auto& pt : colorSamplers_) {
    if (pt.index == index) {
      pt.imagePos = canvasPos;
      return true;
    }
  }
  return false;
}

bool PaintingDocumentModel::updateColorSamplerTarget(
    int index,
    const QString& label,
    bool hasTarget,
    const CmykColor& targetCmyk,
    const HsbColor& targetHsb,
    const QColor& displayColor) {
  for (auto& pt : colorSamplers_) {
    if (pt.index == index) {
      if (!label.trimmed().isEmpty()) {
        pt.label = label.trimmed();
      }
      pt.hasTarget = hasTarget;
      pt.targetCmyk = targetCmyk;
      pt.targetHsb = targetHsb;
      pt.targetDisplayColor = displayColor.isValid() ? displayColor : hsbToRgb(targetHsb);
      return true;
    }
  }
  return false;
}

bool PaintingDocumentModel::removeColorSampler(int index) {
  const auto it = std::find_if(colorSamplers_.begin(), colorSamplers_.end(), [&](const ColorSamplerPoint& p) {
    return p.index == index;
  });
  if (it == colorSamplers_.end()) {
    return false;
  }
  colorSamplers_.erase(it);
  return true;
}

void PaintingDocumentModel::clearColorSamplers() {
  colorSamplers_.clear();
}

QSize PaintingDocumentModel::documentCanvasDisplaySize() const {
  if (const PaintingLayerRecord* active = activeLayer()) {
    const QSize sz = resolveLayerCanvasDisplaySize(*active);
    if (!sz.isEmpty()) {
      return sz;
    }
  }
  for (const auto& group : present_.groups) {
    for (const auto& layer : group.layers) {
      const QSize sz = resolveLayerCanvasDisplaySize(layer);
      if (!sz.isEmpty()) {
        return sz;
      }
    }
  }
  return {};
}

bool PaintingDocumentModel::isLayerEffectivelyVisible(const QString& layerId) const {
  if (layerId.isEmpty()) {
    return false;
  }
  for (const auto& group : present_.groups) {
    for (const auto& layer : group.layers) {
      if (layer.id == layerId) {
        return group.visible && layer.visible;
      }
    }
  }
  return false;
}

bool PaintingDocumentModel::isLayerEffectivelyLocked(const QString& layerId) const {
  if (layerId.isEmpty()) {
    return false;
  }
  for (const auto& group : present_.groups) {
    for (const auto& layer : group.layers) {
      if (layer.id == layerId) {
        return group.locked || layer.locked;
      }
    }
  }
  return false;
}

bool PaintingDocumentModel::isActiveLayerEditable(QString* outReason) const {
  const PaintingLayerRecord* active = activeLayer();
  if (!active) {
    if (outReason) {
      *outReason = QStringLiteral("当前没有选中的图层。");
    }
    return false;
  }
  if (isLayerEffectivelyLocked(active->id)) {
    if (outReason) {
      *outReason = QStringLiteral("当前图层或所属组已锁定，请先解锁后再编辑。");
    }
    return false;
  }
  return true;
}

std::shared_ptr<const ImageSurface> PaintingDocumentModel::buildCompositeDisplaySurface(
    QPoint& outSurfaceOffset) const {
  return compositor::buildCompositeDisplaySurface(
      present_, activeLayer(), documentCanvasDisplaySize(), outSurfaceOffset);
}

std::shared_ptr<const ImageSurface> PaintingDocumentModel::buildExportCompositeSurface() const {
  int maxW = 0;
  int maxH = 0;
  const PaintingLayerRecord* largestRef = nullptr;
  for (const auto& group : present_.groups) {
    if (!group.visible || group.opacity <= 0) {
      continue;
    }
    for (const auto& layer : group.layers) {
      if (!layer.visible || layer.opacity <= 0) {
        continue;
      }
      const QSize sz = resolveLayerCanvasDisplaySize(layer);
      if (sz.width() > maxW || sz.height() > maxH) {
        maxW = std::max(maxW, sz.width());
        maxH = std::max(maxH, sz.height());
        largestRef = &layer;
      }
    }
  }
  if (maxW <= 0 || maxH <= 0) {
    return nullptr;
  }
  QPoint unusedOffset;
  return compositor::buildCompositeDisplaySurface(
      present_, largestRef ? largestRef : activeLayer(), QSize(maxW, maxH), unusedOffset);
}

bool PaintingDocumentModel::setLayerVisible(const QString& layerId, bool visible) {
  if (layerId.isEmpty()) {
    return false;
  }
  PaintingDocumentSnapshot next = present_;
  bool changed = false;
  for (auto& group : next.groups) {
    for (auto& layer : group.layers) {
      if (layer.id == layerId) {
        if (layer.visible == visible) {
          return false;
        }
        layer.visible = visible;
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
  commitState(std::move(next), visible ? QStringLiteral("显示图层") : QStringLiteral("隐藏图层"));
  return true;
}

bool PaintingDocumentModel::soloLayerVisibility(const QString& layerId) {
  if (findLayerById(layerId) == nullptr) {
    return false;
  }
  // Check whether `layerId` is already the ONLY effectively visible layer
  bool targetVis = false;
  bool anyOtherVis = false;
  for (const auto& group : present_.groups) {
    for (const auto& layer : group.layers) {
      const bool eff = group.visible && layer.visible;
      if (layer.id == layerId) {
        targetVis = eff;
      } else if (eff) {
        anyOtherVis = true;
      }
    }
  }

  PaintingDocumentSnapshot next = present_;
  if (targetVis && !anyOtherVis) {
    // Already soloed -> restore all groups & layers to visible
    for (auto& group : next.groups) {
      group.visible = true;
      for (auto& layer : group.layers) {
        layer.visible = true;
      }
    }
    commitState(std::move(next), QStringLiteral("显示全部图层"));
    return true;
  }

  // Solo target layer (ensure its parent group is also visible)
  for (auto& group : next.groups) {
    bool containsTarget = false;
    for (auto& layer : group.layers) {
      if (layer.id == layerId) {
        layer.visible = true;
        containsTarget = true;
      } else {
        layer.visible = false;
      }
    }
    if (containsTarget) {
      group.visible = true;
    }
  }
  commitState(std::move(next), QStringLiteral("独奏显示图层"));
  return true;
}

bool PaintingDocumentModel::setLayerLocked(const QString& layerId, bool locked) {
  if (layerId.isEmpty()) {
    return false;
  }
  PaintingDocumentSnapshot next = present_;
  bool changed = false;
  for (auto& group : next.groups) {
    for (auto& layer : group.layers) {
      if (layer.id == layerId) {
        if (layer.locked == locked) {
          return false;
        }
        layer.locked = locked;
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
  commitState(std::move(next), locked ? QStringLiteral("锁定图层") : QStringLiteral("解锁图层"));
  return true;
}

bool PaintingDocumentModel::setLayerOpacity(const QString& layerId, int opacity) {
  if (layerId.isEmpty()) {
    return false;
  }
  const int clamped = std::clamp(opacity, 0, 100);
  PaintingDocumentSnapshot next = present_;
  bool changed = false;
  for (auto& group : next.groups) {
    for (auto& layer : group.layers) {
      if (layer.id == layerId) {
        if (layer.opacity == clamped) {
          return false;
        }
        layer.opacity = clamped;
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
  commitState(std::move(next), QStringLiteral("更改图层不透明度"));
  return true;
}

bool PaintingDocumentModel::setLayerBlendMode(const QString& layerId, LayerBlendMode mode) {
  if (layerId.isEmpty() || mode == LayerBlendMode::PassThrough) {
    return false;
  }
  PaintingDocumentSnapshot next = present_;
  bool changed = false;
  for (auto& group : next.groups) {
    for (auto& layer : group.layers) {
      if (layer.id == layerId) {
        if (layer.blendMode == mode) {
          return false;
        }
        layer.blendMode = mode;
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
  commitState(std::move(next), QStringLiteral("更改混合模式"));
  return true;
}

bool PaintingDocumentModel::renameLayer(const QString& layerId, const QString& newName) {
  const QString trimmed = newName.trimmed();
  if (layerId.isEmpty() || trimmed.isEmpty()) {
    return false;
  }
  PaintingDocumentSnapshot next = present_;
  bool changed = false;
  for (auto& group : next.groups) {
    for (auto& layer : group.layers) {
      if (layer.id == layerId) {
        if (layer.name == trimmed) {
          return false;
        }
        layer.name = trimmed;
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
  commitState(std::move(next), QStringLiteral("重命名图层"));
  return true;
}

bool PaintingDocumentModel::arrangeSelectedLayers(LayerArrangeAction action) {
  if (present_.selection.selectedLayerIds.empty()) {
    return false;
  }
  const PaintingLayerRecord* active = activeLayer();
  if (!active) {
    return false;
  }
  const std::size_t gIdx = findGroupIndexForLayer(present_, active->id);
  if (gIdx >= present_.groups.size()) {
    return false;
  }
  const auto& group = present_.groups[gIdx];
  const int count = static_cast<int>(group.layers.size());
  if (count <= 1) {
    return false;
  }

  std::vector<QString> selInGroup;
  int minIdx = count;
  int maxIdx = -1;
  for (int i = 0; i < count; ++i) {
    if (containsId(present_.selection.selectedLayerIds, group.layers[static_cast<std::size_t>(i)].id)) {
      selInGroup.push_back(group.layers[static_cast<std::size_t>(i)].id);
      minIdx = std::min(minIdx, i);
      maxIdx = std::max(maxIdx, i);
    }
  }
  if (selInGroup.empty()) {
    return false;
  }

  int targetSlot = 0;
  switch (action) {
    case LayerArrangeAction::BringToFront:
      targetSlot = count;
      break;
    case LayerArrangeAction::StepForward:
      if (maxIdx >= count - 1) {
        return false;
      }
      targetSlot = maxIdx + 2;
      break;
    case LayerArrangeAction::StepBackward:
      if (minIdx <= 0) {
        return false;
      }
      targetSlot = minIdx - 1;
      break;
    case LayerArrangeAction::SendToBack:
      targetSlot = 0;
      break;
  }
  return moveLayers(selInGroup, group.id, targetSlot);
}

bool PaintingDocumentModel::setGroupVisible(const QString& groupId, bool visible) {
  const std::size_t idx = findGroupIndex(present_, groupId);
  if (idx >= present_.groups.size() || present_.groups[idx].visible == visible) {
    return false;
  }
  PaintingDocumentSnapshot next = present_;
  next.groups[idx].visible = visible;
  commitState(std::move(next), visible ? QStringLiteral("显示图层组") : QStringLiteral("隐藏图层组"));
  return true;
}

bool PaintingDocumentModel::setGroupLocked(const QString& groupId, bool locked) {
  const std::size_t idx = findGroupIndex(present_, groupId);
  if (idx >= present_.groups.size() || present_.groups[idx].locked == locked) {
    return false;
  }
  PaintingDocumentSnapshot next = present_;
  next.groups[idx].locked = locked;
  commitState(std::move(next), locked ? QStringLiteral("锁定图层组") : QStringLiteral("解锁图层组"));
  return true;
}

bool PaintingDocumentModel::setGroupOpacity(const QString& groupId, int opacity) {
  const int clamped = std::clamp(opacity, 0, 100);
  const std::size_t idx = findGroupIndex(present_, groupId);
  if (idx >= present_.groups.size() || present_.groups[idx].opacity == clamped) {
    return false;
  }
  PaintingDocumentSnapshot next = present_;
  next.groups[idx].opacity = clamped;
  commitState(std::move(next), QStringLiteral("更改组不透明度"));
  return true;
}

bool PaintingDocumentModel::setGroupBlendMode(const QString& groupId, LayerBlendMode mode) {
  const std::size_t idx = findGroupIndex(present_, groupId);
  if (idx >= present_.groups.size() || present_.groups[idx].blendMode == mode) {
    return false;
  }
  PaintingDocumentSnapshot next = present_;
  next.groups[idx].blendMode = mode;
  commitState(std::move(next), QStringLiteral("更改组混合模式"));
  return true;
}

bool PaintingDocumentModel::renameGroup(const QString& groupId, const QString& newLabel) {
  const QString trimmed = newLabel.trimmed();
  const std::size_t idx = findGroupIndex(present_, groupId);
  if (trimmed.isEmpty() || idx >= present_.groups.size() || present_.groups[idx].label == trimmed) {
    return false;
  }
  PaintingDocumentSnapshot next = present_;
  next.groups[idx].label = trimmed;
  commitState(std::move(next), QStringLiteral("重命名图层组"));
  return true;
}

bool PaintingDocumentModel::moveGroup(const QString& groupId, int targetIndex) {
  const std::size_t srcIdx = findGroupIndex(present_, groupId);
  if (srcIdx >= present_.groups.size() || present_.groups.size() <= 1) {
    return false;
  }
  const int count = static_cast<int>(present_.groups.size());
  const int dstIdx = std::clamp(targetIndex, 0, count - 1);
  if (dstIdx == static_cast<int>(srcIdx)) {
    return false;
  }
  PaintingDocumentSnapshot next = present_;
  PaintingGroupRecord moved = std::move(next.groups[srcIdx]);
  next.groups.erase(next.groups.begin() + static_cast<std::ptrdiff_t>(srcIdx));
  next.groups.insert(next.groups.begin() + dstIdx, std::move(moved));
  commitState(std::move(next), QStringLiteral("调整图层组顺序"));
  return true;
}

bool PaintingDocumentModel::ungroupLayers(const QString& groupId) {
  const std::size_t idx = findGroupIndex(present_, groupId);
  if (idx >= present_.groups.size() || present_.groups.size() <= 1) {
    return false;
  }
  if (present_.groups[idx].locked) {
    return false;
  }

  PaintingDocumentSnapshot next = present_;
  PaintingGroupRecord dissolving = std::move(next.groups[idx]);
  next.groups.erase(next.groups.begin() + static_cast<std::ptrdiff_t>(idx));

  // Release children into the immediately preceding group (or group 0 if dissolving group 0)
  const std::size_t destIdx = (idx > 0) ? (idx - 1) : 0;
  auto& destGroup = next.groups[destIdx];
  std::vector<QString> releasedIds;
  releasedIds.reserve(dissolving.layers.size());
  for (auto& layer : dissolving.layers) {
    layer.groupId = destGroup.id;
    releasedIds.push_back(layer.id);
    destGroup.layers.push_back(std::move(layer));
  }

  if (!releasedIds.empty()) {
    next.selection.selectedLayerIds = releasedIds;
    next.selection.selectedGroupId.clear();
    next.selection.anchorLayerId = releasedIds.back();
  } else {
    next.selection.selectedLayerIds.clear();
    next.selection.selectedGroupId = destGroup.id;
    next.selection.anchorLayerId.clear();
  }

  commitState(std::move(next), QStringLiteral("取消图层编组"));
  return true;
}

bool PaintingDocumentModel::deleteGroup(const QString& groupId, bool deleteContents) {
  const std::size_t idx = findGroupIndex(present_, groupId);
  if (idx >= present_.groups.size()) {
    return false;
  }
  const auto& grp = present_.groups[idx];
  if (grp.locked) {
    return false;
  }
  if (deleteContents) {
    for (const auto& l : grp.layers) {
      if (l.locked) {
        return false;
      }
    }
  } else if (present_.groups.size() > 1) {
    return ungroupLayers(groupId);
  } else {
    // Only 1 group left and user chose "delete group only" -> nothing to dissolve into
    return false;
  }

  PaintingDocumentSnapshot next = present_;
  if (next.floatingSelection.isActive()) {
    for (const auto& l : next.groups[idx].layers) {
      if (l.id == next.floatingSelection.layerId) {
        next.floatingSelection = {};
        break;
      }
    }
  }
  next.groups.erase(next.groups.begin() + static_cast<std::ptrdiff_t>(idx));
  if (next.groups.empty()) {
    next.groups.push_back({kDefaultGroupId, QStringLiteral("组 1"), {}});
  }

  // Re-establish valid selection
  next.selection.selectedLayerIds.clear();
  next.selection.anchorLayerId.clear();
  const std::size_t pickG = std::min(idx, next.groups.size() - 1);
  if (!next.groups[pickG].layers.empty()) {
    const QString lid = next.groups[pickG].layers.back().id;
    next.selection.selectedLayerIds = {lid};
    next.selection.selectedGroupId.clear();
    next.selection.anchorLayerId = lid;
  } else {
    next.selection.selectedGroupId = next.groups[pickG].id;
    next.selectionMask.reset();
    next.floatingSelection = {};
  }

  commitState(std::move(next), QStringLiteral("删除图层组"));
  return true;
}

bool PaintingDocumentModel::mergeGroup(const QString& groupId) {
  const std::size_t idx = findGroupIndex(present_, groupId);
  if (idx >= present_.groups.size()) {
    return false;
  }
  const auto& grp = present_.groups[idx];
  if (grp.locked || grp.layers.empty()) {
    return false;
  }

  PaintingDocumentSnapshot next = present_;
  flattenFloatingIntoSnapshot(next);

  const QSize canvasSize = documentCanvasDisplaySize();
  if (canvasSize.isEmpty()) {
    return false;
  }

  PaintingDocumentSnapshot groupOnly;
  groupOnly.groups.push_back(next.groups[idx]);
  groupOnly.groups[0].visible = true;  // Composite group contents respecting its opacity/blend
  QPoint offset;
  auto mergedSurf = compositor::buildCompositeDisplaySurface(
      groupOnly, &next.groups[idx].layers.back(), canvasSize, offset);
  if (!mergedSurf || !mergedSurf->isValid()) {
    return false;
  }

  const PaintingLayerRecord& ref = next.groups[idx].layers.back();
  PaintingLayerRecord merged;
  merged.id = generateUuid();
  merged.groupId = next.groups[idx].id;
  merged.kind = PaintingLayerKind::Image;
  merged.name = next.groups[idx].label;
  merged.width = ref.width > 0 ? ref.width : canvasSize.width();
  merged.height = ref.height > 0 ? ref.height : canvasSize.height();
  merged.canvasDisplayWidth = canvasSize.width();
  merged.canvasDisplayHeight = canvasSize.height();
  merged.offsetX = offset.x();
  merged.offsetY = offset.y();
  merged.visible = next.groups[idx].visible;
  merged.opacity = 100;
  merged.blendMode = LayerBlendMode::Normal;
  merged.surface = std::move(mergedSurf);

  const QString mergedId = merged.id;
  next.groups[idx].layers.clear();
  next.groups[idx].layers.push_back(std::move(merged));
  next.groups[idx].opacity = 100;
  next.groups[idx].blendMode = LayerBlendMode::PassThrough;

  next.selection.selectedLayerIds = {mergedId};
  next.selection.selectedGroupId.clear();
  next.selection.anchorLayerId = mergedId;

  commitState(std::move(next), QStringLiteral("合并图层组"));
  return true;
}

bool PaintingDocumentModel::canMergeDownOrSelected() const {
  if (!present_.selection.selectedGroupId.isEmpty() &&
      present_.selection.selectedLayerIds.empty()) {
    const auto* g = findGroupById(present_.selection.selectedGroupId);
    return g != nullptr && !g->locked && !g->layers.empty();
  }
  if (present_.selection.selectedLayerIds.size() >= 2) {
    int unlockedCount = 0;
    for (const QString& id : present_.selection.selectedLayerIds) {
      if (!isLayerEffectivelyLocked(id)) {
        ++unlockedCount;
      }
    }
    return unlockedCount >= 2;
  }
  const PaintingLayerRecord* active = activeLayer();
  if (!active || isLayerEffectivelyLocked(active->id) || !isLayerEffectivelyVisible(active->id)) {
    return false;
  }
  const std::size_t gIdx = findGroupIndexForLayer(present_, active->id);
  if (gIdx >= present_.groups.size()) {
    return false;
  }
  const auto& layers = present_.groups[gIdx].layers;
  for (std::size_t i = 0; i < layers.size(); ++i) {
    if (layers[i].id == active->id) {
      if (i == 0) {
        return false;
      }
      const auto& below = layers[i - 1];
      return below.visible && !below.locked;
    }
  }
  return false;
}

bool PaintingDocumentModel::canMergeVisible() const {
  int visibleCount = 0;
  for (const auto& g : present_.groups) {
    if (!g.visible) {
      continue;
    }
    for (const auto& l : g.layers) {
      if (l.visible) {
        ++visibleCount;
      }
    }
  }
  return visibleCount >= 1;
}

bool PaintingDocumentModel::canUngroupActive() const {
  if (present_.groups.size() <= 1) {
    return false;
  }
  if (!present_.selection.selectedGroupId.isEmpty()) {
    const auto* g = findGroupById(present_.selection.selectedGroupId);
    return g != nullptr && !g->locked;
  }
  if (const auto* active = activeLayer()) {
    const auto* g = findGroupById(active->groupId);
    return g != nullptr && !g->locked;
  }
  return false;
}

bool PaintingDocumentModel::mergeDownOrSelected() {
  // Case 1: Group selected -> Merge Group (PS Ctrl+E on group)
  if (!present_.selection.selectedGroupId.isEmpty() &&
      present_.selection.selectedLayerIds.empty()) {
    return mergeGroup(present_.selection.selectedGroupId);
  }

  PaintingDocumentSnapshot next = present_;
  flattenFloatingIntoSnapshot(next);
  const QSize canvasSize = documentCanvasDisplaySize();
  if (canvasSize.isEmpty()) {
    return false;
  }

  // Case 2: Multiple layers selected -> Merge Selected Layers (PS Ctrl+E)
  if (next.selection.selectedLayerIds.size() >= 2) {
    std::unordered_set<QString> selSet(
        next.selection.selectedLayerIds.begin(), next.selection.selectedLayerIds.end());
    std::vector<const PaintingLayerRecord*> toMerge;
    std::size_t destGroupIdx = next.groups.size();
    std::size_t destLayerIdx = 0;
    QString mergedName;

    for (std::size_t g = 0; g < next.groups.size(); ++g) {
      if (next.groups[g].locked) {
        continue;
      }
      for (std::size_t i = 0; i < next.groups[g].layers.size(); ++i) {
        const auto& l = next.groups[g].layers[i];
        if (selSet.contains(l.id) && !l.locked) {
          toMerge.push_back(&l);
          destGroupIdx = g;
          destLayerIdx = i;
          mergedName = l.name;
        }
      }
    }
    if (toMerge.size() < 2 || destGroupIdx >= next.groups.size()) {
      return false;
    }

    PaintingDocumentSnapshot subset;
    PaintingGroupRecord tmpGrp;
    tmpGrp.id = QStringLiteral("merge-subset");
    for (const auto* lp : toMerge) {
      PaintingLayerRecord c = *lp;
      c.visible = true;
      tmpGrp.layers.push_back(std::move(c));
    }
    subset.groups.push_back(std::move(tmpGrp));

    QPoint offset;
    auto mergedSurf =
        compositor::buildCompositeDisplaySurface(subset, toMerge.back(), canvasSize, offset);
    if (!mergedSurf || !mergedSurf->isValid()) {
      return false;
    }

    PaintingLayerRecord merged = *toMerge.back();
    merged.id = generateUuid();
    merged.groupId = next.groups[destGroupIdx].id;
    merged.kind = PaintingLayerKind::Image;
    merged.name = mergedName;
    merged.canvasDisplayWidth = canvasSize.width();
    merged.canvasDisplayHeight = canvasSize.height();
    merged.offsetX = offset.x();
    merged.offsetY = offset.y();
    merged.visible = true;
    merged.locked = false;
    merged.opacity = 100;
    merged.blendMode = LayerBlendMode::Normal;
    merged.surface = std::move(mergedSurf);
    const QString mergedId = merged.id;

    // Remove all merged layers and insert `merged` at the position of the topmost merged layer
    std::size_t insertPos = 0;
    for (std::size_t g = 0; g < next.groups.size(); ++g) {
      auto& layers = next.groups[g].layers;
      std::vector<PaintingLayerRecord> kept;
      for (std::size_t i = 0; i < layers.size(); ++i) {
        if (selSet.contains(layers[i].id) && !layers[i].locked && !next.groups[g].locked) {
          if (g == destGroupIdx && i <= destLayerIdx) {
            insertPos = kept.size();
          }
        } else {
          kept.push_back(std::move(layers[i]));
        }
      }
      layers = std::move(kept);
    }

    auto& destLayers = next.groups[destGroupIdx].layers;
    insertPos = std::min(insertPos, destLayers.size());
    destLayers.insert(destLayers.begin() + static_cast<std::ptrdiff_t>(insertPos), std::move(merged));

    next.selection.selectedLayerIds = {mergedId};
    next.selection.selectedGroupId.clear();
    next.selection.anchorLayerId = mergedId;

    commitState(std::move(next), QStringLiteral("合并选中图层"));
    return true;
  }

  // Case 3: Single layer selected -> Merge Down into the visible layer directly beneath it (PS Ctrl+E)
  const PaintingLayerRecord* active = activeLayer();
  if (!active || isLayerEffectivelyLocked(active->id) || !isLayerEffectivelyVisible(active->id)) {
    return false;
  }
  const std::size_t gIdx = findGroupIndexForLayer(next, active->id);
  if (gIdx >= next.groups.size()) {
    return false;
  }
  auto& layers = next.groups[gIdx].layers;
  std::size_t aIdx = layers.size();
  for (std::size_t i = 0; i < layers.size(); ++i) {
    if (layers[i].id == active->id) {
      aIdx = i;
      break;
    }
  }
  if (aIdx == 0 || aIdx >= layers.size()) {
    return false;
  }
  const PaintingLayerRecord& below = layers[aIdx - 1];
  const PaintingLayerRecord& top = layers[aIdx];
  if (!below.visible || below.locked) {
    return false;
  }

  PaintingDocumentSnapshot pairSnap;
  PaintingGroupRecord pairGrp;
  pairGrp.id = QStringLiteral("merge-down-pair");
  pairGrp.layers.push_back(below);
  pairGrp.layers.push_back(top);
  pairSnap.groups.push_back(std::move(pairGrp));

  QPoint offset;
  auto mergedSurf = compositor::buildCompositeDisplaySurface(pairSnap, &below, canvasSize, offset);
  if (!mergedSurf || !mergedSurf->isValid()) {
    return false;
  }

  PaintingLayerRecord merged = below;
  merged.kind = PaintingLayerKind::Image;
  merged.canvasDisplayWidth = canvasSize.width();
  merged.canvasDisplayHeight = canvasSize.height();
  merged.offsetX = offset.x();
  merged.offsetY = offset.y();
  merged.opacity = 100;
  merged.blendMode = LayerBlendMode::Normal;
  merged.surface = std::move(mergedSurf);
  const QString keptId = merged.id;

  layers[aIdx - 1] = std::move(merged);
  layers.erase(layers.begin() + static_cast<std::ptrdiff_t>(aIdx));

  next.selection.selectedLayerIds = {keptId};
  next.selection.selectedGroupId.clear();
  next.selection.anchorLayerId = keptId;

  commitState(std::move(next), QStringLiteral("向下合并图层"));
  return true;
}

bool PaintingDocumentModel::mergeVisibleLayers() {
  if (!canMergeVisible()) {
    return false;
  }
  PaintingDocumentSnapshot next = present_;
  flattenFloatingIntoSnapshot(next);
  const QSize canvasSize = documentCanvasDisplaySize();
  if (canvasSize.isEmpty()) {
    return false;
  }

  QPoint offset;
  const PaintingLayerRecord* ref = activeLayer();
  auto mergedSurf = compositor::buildCompositeDisplaySurface(next, ref, canvasSize, offset);
  if (!mergedSurf || !mergedSurf->isValid()) {
    return false;
  }

  // Determine target group & name
  std::size_t targetGroupIdx = 0;
  if (ref) {
    const std::size_t found = findGroupIndexForLayer(next, ref->id);
    if (found < next.groups.size()) {
      targetGroupIdx = found;
    }
  }
  const auto existingNames = collectLayerNames(next);

  // Remove all currently visible layers (keep hidden layers untouched, matching Photoshop Ctrl+Shift+E!)
  for (auto& g : next.groups) {
    if (!g.visible) {
      continue;
    }
    std::vector<PaintingLayerRecord> kept;
    for (auto& l : g.layers) {
      if (!l.visible) {
        kept.push_back(std::move(l));
      }
    }
    g.layers = std::move(kept);
  }

  PaintingLayerRecord merged;
  merged.id = generateUuid();
  merged.groupId = next.groups[targetGroupIdx].id;
  merged.kind = PaintingLayerKind::Image;
  merged.name = makeSequentialName(QStringLiteral("合并图层"), existingNames);
  merged.width = (ref && ref->width > 0) ? ref->width : canvasSize.width();
  merged.height = (ref && ref->height > 0) ? ref->height : canvasSize.height();
  merged.canvasDisplayWidth = canvasSize.width();
  merged.canvasDisplayHeight = canvasSize.height();
  merged.offsetX = offset.x();
  merged.offsetY = offset.y();
  merged.visible = true;
  merged.opacity = 100;
  merged.blendMode = LayerBlendMode::Normal;
  merged.surface = std::move(mergedSurf);
  const QString mergedId = merged.id;

  next.groups[targetGroupIdx].visible = true;
  next.groups[targetGroupIdx].opacity = 100;
  next.groups[targetGroupIdx].blendMode = LayerBlendMode::PassThrough;
  next.groups[targetGroupIdx].layers.push_back(std::move(merged));

  next.selection.selectedLayerIds = {mergedId};
  next.selection.selectedGroupId.clear();
  next.selection.anchorLayerId = mergedId;

  commitState(std::move(next), QStringLiteral("合并可见图层"));
  return true;
}

bool PaintingDocumentModel::stampVisibleLayers() {
  if (!canMergeVisible()) {
    return false;
  }
  PaintingDocumentSnapshot next = present_;
  flattenFloatingIntoSnapshot(next);
  const QSize canvasSize = documentCanvasDisplaySize();
  if (canvasSize.isEmpty()) {
    return false;
  }

  QPoint offset;
  const PaintingLayerRecord* ref = activeLayer();
  auto stampedSurf = compositor::buildCompositeDisplaySurface(next, ref, canvasSize, offset);
  if (!stampedSurf || !stampedSurf->isValid()) {
    return false;
  }

  std::size_t targetGroupIdx = next.groups.size() - 1;
  std::size_t insertIdx = next.groups[targetGroupIdx].layers.size();
  if (ref) {
    const std::size_t gIdx = findGroupIndexForLayer(next, ref->id);
    if (gIdx < next.groups.size()) {
      targetGroupIdx = gIdx;
      const auto& layers = next.groups[gIdx].layers;
      insertIdx = layers.size();
      for (std::size_t i = 0; i < layers.size(); ++i) {
        if (layers[i].id == ref->id) {
          insertIdx = i + 1;
          break;
        }
      }
    }
  }

  const auto existingNames = collectLayerNames(next);
  PaintingLayerRecord stamped;
  stamped.id = generateUuid();
  stamped.groupId = next.groups[targetGroupIdx].id;
  stamped.kind = PaintingLayerKind::Image;
  stamped.name = makeSequentialName(QStringLiteral("盖印图层"), existingNames);
  stamped.width = (ref && ref->width > 0) ? ref->width : canvasSize.width();
  stamped.height = (ref && ref->height > 0) ? ref->height : canvasSize.height();
  stamped.canvasDisplayWidth = canvasSize.width();
  stamped.canvasDisplayHeight = canvasSize.height();
  stamped.offsetX = offset.x();
  stamped.offsetY = offset.y();
  stamped.visible = true;
  stamped.opacity = 100;
  stamped.blendMode = LayerBlendMode::Normal;
  stamped.surface = std::move(stampedSurf);
  const QString stampedId = stamped.id;

  auto& destLayers = next.groups[targetGroupIdx].layers;
  insertIdx = std::min(insertIdx, destLayers.size());
  destLayers.insert(destLayers.begin() + static_cast<std::ptrdiff_t>(insertIdx), std::move(stamped));

  next.selection.selectedLayerIds = {stampedId};
  next.selection.selectedGroupId.clear();
  next.selection.anchorLayerId = stampedId;

  commitState(std::move(next), QStringLiteral("盖印可见图层"));
  return true;
}

bool PaintingDocumentModel::flattenImage() {
  if (!canMergeVisible()) {
    return false;
  }
  PaintingDocumentSnapshot next = present_;
  flattenFloatingIntoSnapshot(next);
  const QSize canvasSize = documentCanvasDisplaySize();
  if (canvasSize.isEmpty()) {
    return false;
  }

  QPoint offset;
  const PaintingLayerRecord* ref = activeLayer();
  auto flatSurf = compositor::buildCompositeDisplaySurface(next, ref, canvasSize, offset);
  if (!flatSurf || !flatSurf->isValid()) {
    return false;
  }

  PaintingLayerRecord base;
  base.id = generateUuid();
  base.groupId = kDefaultGroupId;
  base.kind = PaintingLayerKind::Image;
  base.name = QStringLiteral("背景");
  base.width = (ref && ref->width > 0) ? ref->width : canvasSize.width();
  base.height = (ref && ref->height > 0) ? ref->height : canvasSize.height();
  base.canvasDisplayWidth = canvasSize.width();
  base.canvasDisplayHeight = canvasSize.height();
  base.offsetX = offset.x();
  base.offsetY = offset.y();
  base.visible = true;
  base.opacity = 100;
  base.blendMode = LayerBlendMode::Normal;
  base.surface = std::move(flatSurf);
  const QString baseId = base.id;

  PaintingGroupRecord rootGroup;
  rootGroup.id = kDefaultGroupId;
  rootGroup.label = QStringLiteral("组 1");
  rootGroup.layers.push_back(std::move(base));

  next.groups.clear();
  next.groups.push_back(std::move(rootGroup));
  next.selection.selectedLayerIds = {baseId};
  next.selection.selectedGroupId.clear();
  next.selection.anchorLayerId = baseId;
  next.selectionMask.reset();

  commitState(std::move(next), QStringLiteral("拼合图像"));
  return true;
}

}  // namespace xuandu
