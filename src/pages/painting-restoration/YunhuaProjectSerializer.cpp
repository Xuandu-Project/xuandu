#include "pages/painting-restoration/YunhuaProjectSerializer.h"

#include <QCoreApplication>
#include <QDateTime>
#include <QFileInfo>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QPainter>

#include <algorithm>
#include <cstring>
#include <memory>
#include <vector>

#include "core/imaging/SelectionMask.h"
#include "core/imaging/TiledImagePyramid.h"
#include "core/io/Lz4Codec.h"
#include "core/threading/ParallelFor.h"
#include "pages/painting-restoration/LayerCompositor.h"

namespace xuandu {

namespace {

constexpr int kTileBatchSize = 32;

inline std::uint64_t packTileKey(int tx, int ty) noexcept {
  return (static_cast<std::uint64_t>(static_cast<std::uint32_t>(ty)) << 32) |
         static_cast<std::uint64_t>(static_cast<std::uint32_t>(tx));
}

QString blendModeToKey(LayerBlendMode mode) {
  switch (mode) {
    case LayerBlendMode::PassThrough:
      return QStringLiteral("pass_through");
    case LayerBlendMode::Normal:
      return QStringLiteral("normal");
    case LayerBlendMode::Multiply:
      return QStringLiteral("multiply");
    case LayerBlendMode::Screen:
      return QStringLiteral("screen");
    case LayerBlendMode::Overlay:
      return QStringLiteral("overlay");
    case LayerBlendMode::SoftLight:
      return QStringLiteral("soft_light");
    case LayerBlendMode::Darken:
      return QStringLiteral("darken");
    case LayerBlendMode::Lighten:
      return QStringLiteral("lighten");
    case LayerBlendMode::Difference:
      return QStringLiteral("difference");
  }
  return QStringLiteral("normal");
}

LayerBlendMode blendModeFromKey(const QString& key, LayerBlendMode fallback) {
  if (key == QStringLiteral("pass_through")) return LayerBlendMode::PassThrough;
  if (key == QStringLiteral("normal")) return LayerBlendMode::Normal;
  if (key == QStringLiteral("multiply")) return LayerBlendMode::Multiply;
  if (key == QStringLiteral("screen")) return LayerBlendMode::Screen;
  if (key == QStringLiteral("overlay")) return LayerBlendMode::Overlay;
  if (key == QStringLiteral("soft_light")) return LayerBlendMode::SoftLight;
  if (key == QStringLiteral("darken")) return LayerBlendMode::Darken;
  if (key == QStringLiteral("lighten")) return LayerBlendMode::Lighten;
  if (key == QStringLiteral("difference")) return LayerBlendMode::Difference;
  return fallback;
}

QPainter::CompositionMode toPreviewPainterMode(LayerBlendMode mode) {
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

QJsonObject chunkRefToJson(const YunhuaChunkRef& ref) {
  QJsonObject o;
  o.insert(QStringLiteral("offset"), static_cast<double>(ref.offset));
  o.insert(QStringLiteral("offsetHex"), QString::number(ref.offset, 16));
  o.insert(QStringLiteral("storedSize"), static_cast<qint64>(ref.storedSize));
  o.insert(QStringLiteral("rawSize"), static_cast<qint64>(ref.rawSize));
  o.insert(QStringLiteral("crc32"), static_cast<qint64>(ref.crc32));
  o.insert(QStringLiteral("codec"), static_cast<int>(ref.codec));
  o.insert(QStringLiteral("width"), static_cast<int>(ref.width));
  o.insert(QStringLiteral("height"), static_cast<int>(ref.height));
  return o;
}

bool chunkRefFromJson(const QJsonObject& o, YunhuaChunkRef& outRef) {
  if (o.isEmpty()) {
    return false;
  }
  bool okHex = false;
  const QString hex = o.value(QStringLiteral("offsetHex")).toString();
  if (!hex.isEmpty()) {
    outRef.offset = hex.toULongLong(&okHex, 16);
  }
  if (!okHex) {
    outRef.offset = static_cast<std::uint64_t>(o.value(QStringLiteral("offset")).toDouble(0.0));
  }
  outRef.storedSize = static_cast<std::uint32_t>(o.value(QStringLiteral("storedSize")).toInteger(0));
  outRef.rawSize = static_cast<std::uint32_t>(o.value(QStringLiteral("rawSize")).toInteger(0));
  outRef.crc32 = static_cast<std::uint32_t>(o.value(QStringLiteral("crc32")).toInteger(0));
  outRef.codec = static_cast<YunhuaCodec>(o.value(QStringLiteral("codec")).toInt(0));
  outRef.width = static_cast<std::uint16_t>(o.value(QStringLiteral("width")).toInt(0));
  outRef.height = static_cast<std::uint16_t>(o.value(QStringLiteral("height")).toInt(0));
  return outRef.isValid();
}

bool isPremulImageFullyTransparent(const QImage& img) noexcept {
  if (img.isNull() || img.width() <= 0 || img.height() <= 0) {
    return true;
  }
  const int w = img.width();
  const int h = img.height();
  for (int y = 0; y < h; ++y) {
    const auto* row = reinterpret_cast<const std::uint32_t*>(img.constScanLine(y));
    for (int x = 0; x < w; ++x) {
      if ((row[x] & 0xff000000u) != 0u) {
        return false;
      }
    }
  }
  return true;
}

struct EncodedTilePayload {
  int tx = 0;
  int ty = 0;
  std::uint16_t width = 0;
  std::uint16_t height = 0;
  std::uint32_t rawSize = 0;
  YunhuaCodec codec = YunhuaCodec::Raw;
  QByteArray storedBytes;
  bool empty = true;
  qint64 sourceCacheKey = 0;
};

EncodedTilePayload encodeBgraImagePayload(const QImage& img, int tx, int ty) {
  EncodedTilePayload out;
  out.tx = tx;
  out.ty = ty;
  if (img.isNull() || img.width() <= 0 || img.height() <= 0) {
    return out;
  }

  const QImage bgra = (img.format() == QImage::Format_ARGB32_Premultiplied)
                          ? img
                          : img.convertToFormat(QImage::Format_ARGB32_Premultiplied);
  if (isPremulImageFullyTransparent(bgra)) {
    return out;
  }

  out.empty = false;
  out.width = static_cast<std::uint16_t>(bgra.width());
  out.height = static_cast<std::uint16_t>(bgra.height());
  out.sourceCacheKey = img.cacheKey();

  const std::size_t rowBytes = static_cast<std::size_t>(bgra.width()) * 4u;
  const std::size_t rawSize = rowBytes * static_cast<std::size_t>(bgra.height());
  out.rawSize = static_cast<std::uint32_t>(rawSize);

  QByteArray compressed = compressBgraDeltaLz4(
      bgra.constBits(), bgra.width(), bgra.height(), static_cast<int>(bgra.bytesPerLine()));
  if (!compressed.isEmpty() && static_cast<std::size_t>(compressed.size()) < rawSize) {
    out.codec = YunhuaCodec::Lz4BgraDelta;
    out.storedBytes = std::move(compressed);
  } else {
    out.codec = YunhuaCodec::Raw;
    out.storedBytes.resize(static_cast<qsizetype>(rawSize));
    auto* dst = reinterpret_cast<std::uint8_t*>(out.storedBytes.data());
    for (int y = 0; y < bgra.height(); ++y) {
      std::memcpy(dst + static_cast<std::size_t>(y) * rowBytes, bgra.constScanLine(y), rowBytes);
    }
  }
  return out;
}

bool writeBgraImageChunk(
    YunhuaTileStoreWriter& writer,
    const QImage& img,
    YunhuaChunkRef& outRef,
    QString* outError = nullptr) {
  const QImage bgra = (img.format() == QImage::Format_ARGB32_Premultiplied)
                          ? img
                          : img.convertToFormat(QImage::Format_ARGB32_Premultiplied);
  if (bgra.isNull() || bgra.width() <= 0 || bgra.height() <= 0) {
    if (outError) {
      *outError = QStringLiteral("无法写入空图像数据块。");
    }
    return false;
  }

  const std::size_t rowBytes = static_cast<std::size_t>(bgra.width()) * 4u;
  const std::size_t rawSize = rowBytes * static_cast<std::size_t>(bgra.height());
  QByteArray compressed = compressBgraDeltaLz4(
      bgra.constBits(), bgra.width(), bgra.height(), static_cast<int>(bgra.bytesPerLine()));
  if (!compressed.isEmpty() && static_cast<std::size_t>(compressed.size()) < rawSize) {
    return writer.appendPrecompressedChunk(
        compressed.constData(),
        static_cast<std::uint32_t>(compressed.size()),
        static_cast<std::uint32_t>(rawSize),
        YunhuaCodec::Lz4BgraDelta,
        static_cast<std::uint16_t>(bgra.width()),
        static_cast<std::uint16_t>(bgra.height()),
        outRef,
        outError);
  }

  QByteArray raw(static_cast<qsizetype>(rawSize), Qt::Uninitialized);
  auto* dst = reinterpret_cast<std::uint8_t*>(raw.data());
  for (int y = 0; y < bgra.height(); ++y) {
    std::memcpy(dst + static_cast<std::size_t>(y) * rowBytes, bgra.constScanLine(y), rowBytes);
  }
  return writer.appendPrecompressedChunk(
      raw.constData(),
      static_cast<std::uint32_t>(raw.size()),
      static_cast<std::uint32_t>(rawSize),
      YunhuaCodec::Raw,
      static_cast<std::uint16_t>(bgra.width()),
      static_cast<std::uint16_t>(bgra.height()),
      outRef,
      outError);
}

bool readBgraImageChunk(
    const YunhuaTileStoreReader& reader,
    const YunhuaChunkRef& ref,
    QImage& outImage,
    QString* outError) {
  if (!ref.isValid() || ref.width == 0 || ref.height == 0) {
    if (outError) {
      *outError = QStringLiteral("图像数据块尺寸无效。");
    }
    return false;
  }
  QImage img(ref.width, ref.height, QImage::Format_ARGB32_Premultiplied);
  if (img.isNull()) {
    if (outError) {
      *outError = QStringLiteral("分配图像解码内存失败。");
    }
    return false;
  }
  if (!reader.readBgraTile(ref, img.bits(), static_cast<int>(img.bytesPerLine()), outError)) {
    return false;
  }
  outImage = std::move(img);
  return true;
}

// Lightweight preview composer operating strictly on resident overview/mipmap images (< 5 ms
// even for 10 GB multi-layer calligraphy projects).
QImage buildFastProjectPreview(const PaintingDocumentSnapshot& snap) {
  QSize canvasSize;
  for (const auto& g : snap.groups) {
    for (const auto& l : g.layers) {
      const QSize sz = compositor::resolveLayerCanvasDisplaySize(l);
      if (!sz.isEmpty()) {
        canvasSize = sz;
        break;
      }
    }
    if (!canvasSize.isEmpty()) {
      break;
    }
  }
  if (canvasSize.isEmpty()) {
    return {};
  }

  const double scale =
      std::min({1.0, 512.0 / std::max(1, canvasSize.width()), 512.0 / std::max(1, canvasSize.height())});
  const int pw = std::max(1, static_cast<int>(std::lround(canvasSize.width() * scale)));
  const int ph = std::max(1, static_cast<int>(std::lround(canvasSize.height() * scale)));

  QImage thumb(pw, ph, QImage::Format_ARGB32_Premultiplied);
  thumb.fill(Qt::transparent);

  bool anyDrawn = false;
  {
    QPainter p(&thumb);
    p.setRenderHint(QPainter::SmoothPixmapTransform, true);
    for (const auto& group : snap.groups) {
      if (!group.visible || group.opacity <= 0) {
        continue;
      }
      const double grpOp = std::clamp(group.opacity / 100.0, 0.0, 1.0);
      for (const auto& layer : group.layers) {
        if (!layer.visible || layer.opacity <= 0 || !layer.surface || !layer.surface->isValid()) {
          continue;
        }
        const QImage& src = layer.surface->selectMipLevel(
            layer.surface->displayWidth() * scale, layer.surface->displayHeight() * scale);
        if (src.isNull()) {
          continue;
        }
        const QRectF dstRect(
            layer.offsetX * scale,
            layer.offsetY * scale,
            layer.surface->displayWidth() * scale,
            layer.surface->displayHeight() * scale);
        p.save();
        p.setCompositionMode(toPreviewPainterMode(
            group.blendMode != LayerBlendMode::PassThrough ? group.blendMode : layer.blendMode));
        p.setOpacity(std::clamp(layer.opacity / 100.0, 0.0, 1.0) * grpOp);
        p.drawImage(dstRect, src);
        p.restore();
        anyDrawn = true;
      }
    }
  }

  if (!anyDrawn) {
    return {};
  }
  if (snap.colorAdjustments.hasActiveEffect()) {
    applyColorAdjustmentStackToPremulImage(thumb, snap.colorAdjustments);
  }
  return thumb;
}

bool copyStoredChunkBetweenFiles(
    const YunhuaTileStoreReader& oldReader,
    const YunhuaChunkRef& oldRef,
    YunhuaTileStoreWriter& writer,
    YunhuaChunkRef& outNewRef,
    QString* outError) {
  QByteArray storedBytes;
  if (!oldReader.readChunkStoredBytes(oldRef, storedBytes, outError)) {
    return false;
  }
  return writer.appendPrecompressedChunk(
      storedBytes.constData(),
      static_cast<std::uint32_t>(storedBytes.size()),
      oldRef.rawSize,
      oldRef.codec,
      oldRef.width,
      oldRef.height,
      outNewRef,
      outError);
}

bool writeTileIndexChunk(
    YunhuaTileStoreWriter& writer,
    const std::unordered_map<std::uint64_t, YunhuaChunkRef>& tileMap,
    YunhuaChunkRef& outIndexChunk,
    QString* outError) {
  std::vector<YunhuaTileIndexEntry> entries;
  entries.reserve(tileMap.size());
  for (const auto& [packed, ref] : tileMap) {
    YunhuaTileIndexEntry e;
    e.tx = static_cast<std::uint32_t>(packed & 0xffffffffu);
    e.ty = static_cast<std::uint32_t>(packed >> 32);
    e.chunk = ref;
    entries.push_back(e);
  }
  std::sort(entries.begin(), entries.end(), [](const YunhuaTileIndexEntry& a, const YunhuaTileIndexEntry& b) {
    return (a.ty != b.ty) ? (a.ty < b.ty) : (a.tx < b.tx);
  });
  const QByteArray indexBytes = encodeTileIndexTable(entries);
  return writer.appendBlobAutoCompress(indexBytes, outIndexChunk, outError);
}

}  // namespace

bool saveYunhuaProject(
    const PaintingDocumentSnapshot& snapshot,
    const std::vector<ColorSamplerPoint>& colorSamplers,
    const QString& filePath,
    const ProjectIoProgressCallback& onProgress,
    QString* outError,
    YunhuaSaveSession* session,
    YunhuaSaveStats* outStats) {
  auto report = [&](const QString& stage, double frac) {
    if (onProgress) {
      onProgress(stage, std::clamp(frac, 0.0, 1.0));
    }
  };

  YunhuaSaveStats stats;
  const QString absTarget = QFileInfo(filePath).absoluteFilePath();
  report(QStringLiteral("正在准备保存 .yunhua 项目…"), 0.02);

  // Determine whether we can perform a crash-safe append-only incremental save in-place
  YunhuaTileStoreWriter writer;
  bool useAppendMode = false;
  if (session && !session->filePath.isEmpty() && session->generation > 0 &&
      QString::compare(session->filePath, absTarget, Qt::CaseInsensitive) == 0 &&
      QFileInfo::exists(absTarget)) {
    QString appendOpenErr;
    if (writer.openForAppend(absTarget, &appendOpenErr) &&
        writer.baseSuperblock().generation == session->generation) {
      useAppendMode = true;
    } else {
      writer.abort();
    }
  }

  if (!useAppendMode) {
    if (!writer.openCreateNew(absTarget, outError)) {
      return false;
    }
  }
  stats.incrementalAppend = useAppendMode;

  const std::shared_ptr<const YunhuaTileStoreReader> prevReader =
      (session && session->reader && session->reader->isOpen()) ? session->reader : nullptr;

  int totalLayers = 0;
  for (const auto& g : snapshot.groups) {
    totalLayers += static_cast<int>(g.layers.size());
  }
  totalLayers = std::max(1, totalLayers);

  // Build updated session baseline alongside the write (committed only on success)
  YunhuaSaveSession nextSession;
  nextSession.filePath = absTarget;
  if (useAppendMode && session) {
    // Preserve prior surface & pyramid baselines so undo/redo saves can also reuse old offsets
    nextSession.surfacesById = session->surfacesById;
    nextSession.pyramidsById = session->pyramidsById;
  }

  std::uint64_t liveDataBytes = 0;
  QJsonArray groupsArr;
  int processedLayers = 0;

  for (const auto& group : snapshot.groups) {
    QJsonObject gObj;
    gObj.insert(QStringLiteral("id"), group.id);
    gObj.insert(QStringLiteral("label"), group.label);
    gObj.insert(QStringLiteral("visible"), group.visible);
    gObj.insert(QStringLiteral("locked"), group.locked);
    gObj.insert(QStringLiteral("opacity"), group.opacity);
    gObj.insert(QStringLiteral("blendMode"), blendModeToKey(group.blendMode));

    QJsonArray layersArr;
    for (const auto& layer : group.layers) {
      const double layerBaseFrac = 0.05 + 0.82 * (static_cast<double>(processedLayers) / totalLayers);
      const double layerSpan = 0.82 / totalLayers;
      report(QStringLiteral("正在保存图层「%1」…").arg(layer.name), layerBaseFrac);

      QJsonObject lObj;
      lObj.insert(QStringLiteral("id"), layer.id);
      lObj.insert(QStringLiteral("groupId"), group.id);
      lObj.insert(
          QStringLiteral("kind"),
          layer.kind == PaintingLayerKind::Image ? QStringLiteral("image") : QStringLiteral("blank"));
      lObj.insert(QStringLiteral("name"), layer.name);
      lObj.insert(QStringLiteral("sourcePath"), layer.sourcePath);
      lObj.insert(QStringLiteral("width"), layer.width);
      lObj.insert(QStringLiteral("height"), layer.height);
      lObj.insert(QStringLiteral("canvasDisplayWidth"), layer.canvasDisplayWidth);
      lObj.insert(QStringLiteral("canvasDisplayHeight"), layer.canvasDisplayHeight);
      lObj.insert(QStringLiteral("offsetX"), layer.offsetX);
      lObj.insert(QStringLiteral("offsetY"), layer.offsetY);
      lObj.insert(QStringLiteral("visible"), layer.visible);
      lObj.insert(QStringLiteral("locked"), layer.locked);
      lObj.insert(QStringLiteral("opacity"), layer.opacity);
      lObj.insert(QStringLiteral("blendMode"), blendModeToKey(layer.blendMode));

      if (layer.kind == PaintingLayerKind::Image && layer.surface && layer.surface->isValid()) {
        const auto& surf = *layer.surface;
        const std::uint64_t surfId = surf.surfaceId();
        const bool isTiled = surf.isTiled();
        const int surfW = surf.displayWidth();
        const int surfH = surf.displayHeight();

        lObj.insert(QStringLiteral("isProxy"), surf.isProxy());
        lObj.insert(QStringLiteral("format"), surf.format());
        lObj.insert(QStringLiteral("fileSizeBytes"), static_cast<qint64>(surf.fileSizeBytes()));
        lObj.insert(QStringLiteral("surfaceWidth"), surfW);
        lObj.insert(QStringLiteral("surfaceHeight"), surfH);
        lObj.insert(QStringLiteral("tileSize"), kPyramidTileSize);
        lObj.insert(
            QStringLiteral("storage"),
            isTiled ? QStringLiteral("tiled_store") : QStringLiteral("inmemory_tiled_store"));

        // FAST PATH 1: Exact immutable surfaceId hit in append-only mode -> ZERO bytes written!
        bool handled = false;
        if (useAppendMode && session) {
          auto it = session->surfacesById.find(surfId);
          if (it != session->surfacesById.end() && it->second.tileIndexChunk.isValid()) {
            const auto& cached = it->second;
            lObj.insert(QStringLiteral("tileIndexChunk"), chunkRefToJson(cached.tileIndexChunk));
            if (isTiled && cached.overviewChunk.isValid()) {
              lObj.insert(QStringLiteral("overviewChunk"), chunkRefToJson(cached.overviewChunk));
              lObj.insert(QStringLiteral("overviewLevel"), cached.overviewLevel);
            }
            stats.tilesReused += cached.tiles.size();
            liveDataBytes += cached.liveBytes;
            nextSession.surfacesById[surfId] = cached;
            handled = true;
          }
        }

        // FAST PATH 2: Same surfaceId in Save-As mode -> copy compressed chunks verbatim (no re-encode!)
        if (!handled && !useAppendMode && session && prevReader) {
          auto it = session->surfacesById.find(surfId);
          if (it != session->surfacesById.end() && !it->second.tiles.empty()) {
            const auto& cached = it->second;
            YunhuaSaveSession::ArchivedSurface copiedSurf;
            copiedSurf.overviewLevel = cached.overviewLevel;
            std::uint64_t layerLiveBytes = 0;

            bool copyOk = true;
            std::size_t copiedCount = 0;
            const std::size_t totalToCopy = std::max<std::size_t>(1, cached.tiles.size());
            for (const auto& [packedKey, oldRef] : cached.tiles) {
              YunhuaChunkRef newRef;
              if (!copyStoredChunkBetweenFiles(*prevReader, oldRef, writer, newRef, outError)) {
                copyOk = false;
                break;
              }
              copiedSurf.tiles[packedKey] = newRef;
              layerLiveBytes += newRef.storedSize;
              ++copiedCount;
              if ((copiedCount & 31u) == 0u) {
                report(
                    QStringLiteral("正在快速迁移图层「%1」瓦片…").arg(layer.name),
                    layerBaseFrac + layerSpan * (static_cast<double>(copiedCount) / totalToCopy));
              }
            }

            if (copyOk && isTiled && cached.overviewChunk.isValid()) {
              copyOk = copyStoredChunkBetweenFiles(
                  *prevReader, cached.overviewChunk, writer, copiedSurf.overviewChunk, outError);
              layerLiveBytes += copiedSurf.overviewChunk.storedSize;
            }
            if (copyOk) {
              copyOk = writeTileIndexChunk(
                  writer, copiedSurf.tiles, copiedSurf.tileIndexChunk, outError);
              layerLiveBytes += copiedSurf.tileIndexChunk.storedSize;
            }
            if (!copyOk) {
              return false;
            }

            copiedSurf.liveBytes = layerLiveBytes;
            lObj.insert(QStringLiteral("tileIndexChunk"), chunkRefToJson(copiedSurf.tileIndexChunk));
            if (isTiled && copiedSurf.overviewChunk.isValid()) {
              lObj.insert(QStringLiteral("overviewChunk"), chunkRefToJson(copiedSurf.overviewChunk));
              lObj.insert(QStringLiteral("overviewLevel"), copiedSurf.overviewLevel);
            }
            stats.tilesCopiedRaw += copiedSurf.tiles.size();
            liveDataBytes += layerLiveBytes;
            nextSession.surfacesById[surfId] = copiedSurf;
            if (isTiled && surf.tiledPyramid()) {
              const std::uint64_t pid = surf.tiledPyramid()->pyramidId();
              if (!surf.dirtyTiles() || surf.dirtyTiles()->empty()) {
                nextSession.pyramidsById[pid].baseTiles = copiedSurf.tiles;
              }
            }
            handled = true;
          }
        }

        // GENERAL & INCREMENTAL DIRTY-TILE PATH
        if (!handled) {
          const int tileCols = (surfW + kPyramidTileSize - 1) / kPyramidTileSize;
          const int tileRows = (surfH + kPyramidTileSize - 1) / kPyramidTileSize;
          const int totalTiles = std::max(1, tileCols * tileRows);

          YunhuaSaveSession::ArchivedSurface archivedSurf;
          std::uint64_t layerLiveBytes = 0;

          if (isTiled) {
            auto pyr = surf.tiledPyramid();
            const std::uint64_t pid = pyr->pyramidId();
            const DirtyTileMap* dirtyMap = surf.dirtyTiles();

            const YunhuaSaveSession::ArchivedPyramid* prevPyr = nullptr;
            if (session) {
              auto pit = session->pyramidsById.find(pid);
              if (pit != session->pyramidsById.end()) {
                prevPyr = &pit->second;
              }
            }

            YunhuaSaveSession::ArchivedPyramid nextPyr;
            if (useAppendMode && prevPyr) {
              nextPyr = *prevPyr;
            }

            // Collect which tiles actually need reading & compression
            struct TileWorkItem {
              int tx = 0;
              int ty = 0;
              QImage preloadedDirty;  // non-null when coming from COW dirtyTiles_
            };
            struct CopyWorkItem {
              std::uint64_t packedKey = 0;
              YunhuaChunkRef oldRef;
              bool fromDirty = false;
              qint64 dirtyCacheKey = 0;
            };
            std::vector<TileWorkItem> workItems;
            std::vector<CopyWorkItem> copyItems;

            for (int ty = 0; ty < tileRows; ++ty) {
              for (int tx = 0; tx < tileCols; ++tx) {
                const std::uint64_t pk = packTileKey(tx, ty);
                const TileKey tk{0, tx, ty};

                if (dirtyMap) {
                  auto dit = dirtyMap->find(tk);
                  if (dit != dirtyMap->end() && !dit->second.isNull()) {
                    const qint64 key = dit->second.cacheKey();
                    if (!prevPyr || prevPyr->baseTiles.find(pk) == prevPyr->baseTiles.end()) {
                      nextPyr.unarchivedBaseTiles.insert(pk);
                    }
                    if (prevPyr) {
                      auto prevDirtyIt = prevPyr->dirtyTiles.find(pk);
                      if (prevDirtyIt != prevPyr->dirtyTiles.end() &&
                          prevDirtyIt->second.first == key) {
                        if (useAppendMode) {
                          archivedSurf.tiles[pk] = prevDirtyIt->second.second;
                          layerLiveBytes += prevDirtyIt->second.second.storedSize;
                          ++stats.tilesReused;
                          continue;
                        }
                        if (prevReader) {
                          copyItems.push_back({pk, prevDirtyIt->second.second, true, key});
                          continue;
                        }
                      }
                    }
                    workItems.push_back({tx, ty, dit->second});
                    continue;
                  }
                }

                // Undirtied base tile
                if (prevPyr &&
                    prevPyr->unarchivedBaseTiles.find(pk) == prevPyr->unarchivedBaseTiles.end()) {
                  auto bit = prevPyr->baseTiles.find(pk);
                  if (bit != prevPyr->baseTiles.end()) {
                    if (useAppendMode) {
                      archivedSurf.tiles[pk] = bit->second;
                      layerLiveBytes += bit->second.storedSize;
                      ++stats.tilesReused;
                      continue;
                    }
                    if (prevReader) {
                      copyItems.push_back({pk, bit->second, false, 0});
                      continue;
                    }
                  } else if (useAppendMode || prevReader) {
                    // Confirmed sparse empty base tile from previous archive -> still empty!
                    ++stats.emptyTilesSkipped;
                    continue;
                  }
                }

                workItems.push_back({tx, ty, {}});
              }
            }

            // Copy unchanged compressed tiles in Save-As mode
            for (const auto& ci : copyItems) {
              YunhuaChunkRef newRef;
              if (!copyStoredChunkBetweenFiles(*prevReader, ci.oldRef, writer, newRef, outError)) {
                return false;
              }
              archivedSurf.tiles[ci.packedKey] = newRef;
              layerLiveBytes += newRef.storedSize;
              ++stats.tilesCopiedRaw;
              if (ci.fromDirty) {
                nextPyr.dirtyTiles[ci.packedKey] = {ci.dirtyCacheKey, newRef};
              } else {
                nextPyr.baseTiles[ci.packedKey] = newRef;
                nextPyr.unarchivedBaseTiles.erase(ci.packedKey);
              }
            }

            // Encode only new/modified tiles in bounded-memory parallel batches
            const std::size_t totalWork = workItems.size();
            for (std::size_t batchStart = 0; batchStart < totalWork; batchStart += kTileBatchSize) {
              const std::size_t batchEnd = std::min(totalWork, batchStart + kTileBatchSize);
              const int batchCount = static_cast<int>(batchEnd - batchStart);
              std::vector<EncodedTilePayload> encodedBatch(static_cast<std::size_t>(batchCount));

              // Decode & compress tiles in parallel across CPU cores
              parallelForRange(0, batchCount, 1, [&](int start, int stop, int /*threadId*/) {
                for (int idx = start; idx < stop; ++idx) {
                  const auto& item = workItems[batchStart + static_cast<std::size_t>(idx)];
                  const QImage tileImg = !item.preloadedDirty.isNull()
                                             ? item.preloadedDirty
                                             : pyr->getTileSync(TileKey{0, item.tx, item.ty});
                  encodedBatch[static_cast<std::size_t>(idx)] =
                      encodeBgraImagePayload(tileImg, item.tx, item.ty);
                }
              });

              for (int idx = 0; idx < batchCount; ++idx) {
                const auto& item = workItems[batchStart + static_cast<std::size_t>(idx)];
                const auto& enc = encodedBatch[static_cast<std::size_t>(idx)];
                const std::uint64_t pk = packTileKey(enc.tx, enc.ty);
                if (enc.empty) {
                  ++stats.emptyTilesSkipped;
                  continue;
                }
                YunhuaChunkRef ref;
                if (!writer.appendPrecompressedChunk(
                        enc.storedBytes.constData(),
                        static_cast<std::uint32_t>(enc.storedBytes.size()),
                        enc.rawSize,
                        enc.codec,
                        enc.width,
                        enc.height,
                        ref,
                        outError)) {
                  return false;
                }
                archivedSurf.tiles[pk] = ref;
                layerLiveBytes += ref.storedSize;
                ++stats.tilesEncoded;

                if (!item.preloadedDirty.isNull()) {
                  nextPyr.dirtyTiles[pk] = {enc.sourceCacheKey, ref};
                } else {
                  nextPyr.baseTiles[pk] = ref;
                  nextPyr.unarchivedBaseTiles.erase(pk);
                }
              }

              report(
                  QStringLiteral("正在写入分块图层「%1」（%2 / %3）…")
                      .arg(layer.name)
                      .arg(batchEnd)
                      .arg(totalWork),
                  layerBaseFrac +
                      layerSpan * 0.90 * (static_cast<double>(batchEnd) / std::max<std::size_t>(1, totalWork)));
            }

            // Store resident overview image directly in archive for instant O(1) open!
            archivedSurf.overviewLevel = pyr->overviewLevel();
            if (!writeBgraImageChunk(
                    writer, surf.overviewImage(), archivedSurf.overviewChunk, outError)) {
              return false;
            }
            layerLiveBytes += archivedSurf.overviewChunk.storedSize;

            if (!writeTileIndexChunk(
                    writer, archivedSurf.tiles, archivedSurf.tileIndexChunk, outError)) {
              return false;
            }
            layerLiveBytes += archivedSurf.tileIndexChunk.storedSize;
            archivedSurf.liveBytes = layerLiveBytes;

            lObj.insert(QStringLiteral("tileIndexChunk"), chunkRefToJson(archivedSurf.tileIndexChunk));
            lObj.insert(QStringLiteral("overviewChunk"), chunkRefToJson(archivedSurf.overviewChunk));
            lObj.insert(QStringLiteral("overviewLevel"), archivedSurf.overviewLevel);

            nextSession.pyramidsById[pid] = std::move(nextPyr);
            nextSession.surfacesById[surfId] = std::move(archivedSurf);
            liveDataBytes += layerLiveBytes;
          } else {
            // In-memory surface (<= 64 MP): split into sparse 512x512 tiles and parallel-LZ4 compress!
            const QImage& full = surf.fullImage();
            const QImage bgra = (full.format() == QImage::Format_ARGB32_Premultiplied)
                                    ? full
                                    : full.convertToFormat(QImage::Format_ARGB32_Premultiplied);

            std::vector<EncodedTilePayload> encodedTiles(static_cast<std::size_t>(totalTiles));
            parallelForRange(0, totalTiles, 1, [&](int start, int stop, int /*threadId*/) {
              for (int idx = start; idx < stop; ++idx) {
                const int ty = idx / tileCols;
                const int tx = idx % tileCols;
                const int x0 = tx * kPyramidTileSize;
                const int y0 = ty * kPyramidTileSize;
                const int tw = std::min(kPyramidTileSize, surfW - x0);
                const int th = std::min(kPyramidTileSize, surfH - y0);
                const QImage slice = bgra.copy(x0, y0, tw, th);
                encodedTiles[static_cast<std::size_t>(idx)] = encodeBgraImagePayload(slice, tx, ty);
              }
            });

            for (const auto& enc : encodedTiles) {
              if (enc.empty) {
                ++stats.emptyTilesSkipped;
                continue;
              }
              YunhuaChunkRef ref;
              if (!writer.appendPrecompressedChunk(
                      enc.storedBytes.constData(),
                      static_cast<std::uint32_t>(enc.storedBytes.size()),
                      enc.rawSize,
                      enc.codec,
                      enc.width,
                      enc.height,
                      ref,
                      outError)) {
                return false;
              }
              archivedSurf.tiles[packTileKey(enc.tx, enc.ty)] = ref;
              layerLiveBytes += ref.storedSize;
              ++stats.tilesEncoded;
            }

            if (!writeTileIndexChunk(
                    writer, archivedSurf.tiles, archivedSurf.tileIndexChunk, outError)) {
              return false;
            }
            layerLiveBytes += archivedSurf.tileIndexChunk.storedSize;
            archivedSurf.liveBytes = layerLiveBytes;

            lObj.insert(QStringLiteral("tileIndexChunk"), chunkRefToJson(archivedSurf.tileIndexChunk));
            nextSession.surfacesById[surfId] = std::move(archivedSurf);
            liveDataBytes += layerLiveBytes;
          }
        }
      } else {
        lObj.insert(QStringLiteral("storage"), QStringLiteral("none"));
      }

      layersArr.append(lObj);
      ++processedLayers;
    }

    gObj.insert(QStringLiteral("layers"), layersArr);
    groupsArr.append(gObj);
  }

  // Optional active pixel selection mask (LZ4 raw grayscale bytes, reused if unchanged)
  QJsonObject selMaskObj;
  if (snapshot.selectionMask && !snapshot.selectionMask->isEmpty()) {
    YunhuaChunkRef maskRef;
    const auto prevMaskLocked = session ? session->lastSelectionMask.lock() : nullptr;
    const bool sameMask = useAppendMode && prevMaskLocked &&
                          prevMaskLocked.get() == snapshot.selectionMask.get() &&
                          session->lastSelectionMaskChunk.isValid();
    if (sameMask) {
      maskRef = session->lastSelectionMaskChunk;
    } else {
      const QImage alphaImg =
          snapshot.selectionMask->alphaImage().convertToFormat(QImage::Format_Grayscale8);
      if (!alphaImg.isNull() && alphaImg.width() > 0 && alphaImg.height() > 0) {
        const std::size_t rowBytes = static_cast<std::size_t>(alphaImg.width());
        const std::size_t rawSize = rowBytes * static_cast<std::size_t>(alphaImg.height());
        QByteArray rawMask(static_cast<qsizetype>(rawSize), Qt::Uninitialized);
        for (int y = 0; y < alphaImg.height(); ++y) {
          std::memcpy(
              rawMask.data() + static_cast<std::size_t>(y) * rowBytes,
              alphaImg.constScanLine(y),
              rowBytes);
        }
        if (!writer.appendBlobAutoCompress(rawMask, maskRef, outError)) {
          return false;
        }
        maskRef.width = static_cast<std::uint16_t>(alphaImg.width());
        maskRef.height = static_cast<std::uint16_t>(alphaImg.height());
      }
    }
    if (maskRef.isValid()) {
      liveDataBytes += maskRef.storedSize;
      selMaskObj.insert(QStringLiteral("chunk"), chunkRefToJson(maskRef));
      selMaskObj.insert(QStringLiteral("maskWidth"), snapshot.selectionMask->alphaImage().width());
      selMaskObj.insert(QStringLiteral("maskHeight"), snapshot.selectionMask->alphaImage().height());
      selMaskObj.insert(QStringLiteral("originX"), snapshot.selectionMask->origin().x());
      selMaskObj.insert(QStringLiteral("originY"), snapshot.selectionMask->origin().y());
      selMaskObj.insert(QStringLiteral("canvasWidth"), snapshot.selectionMask->width());
      selMaskObj.insert(QStringLiteral("canvasHeight"), snapshot.selectionMask->height());

      nextSession.lastSelectionMask = snapshot.selectionMask;
      nextSession.lastSelectionMaskChunk = maskRef;
      nextSession.lastSelectionMaskOriginX = snapshot.selectionMask->origin().x();
      nextSession.lastSelectionMaskOriginY = snapshot.selectionMask->origin().y();
      nextSession.lastSelectionMaskCanvasW = snapshot.selectionMask->width();
      nextSession.lastSelectionMaskCanvasH = snapshot.selectionMask->height();
    }
  }

  // Fast project preview thumbnail from resident mipmap/overview
  report(QStringLiteral("正在生成项目缩略图…"), 0.90);
  QJsonObject previewObj;
  const QImage previewImg = buildFastProjectPreview(snapshot);
  if (!previewImg.isNull()) {
    YunhuaChunkRef previewRef;
    if (writeBgraImageChunk(writer, previewImg, previewRef)) {
      liveDataBytes += previewRef.storedSize;
      previewObj = chunkRefToJson(previewRef);
    }
  }

  // Selection state
  QJsonObject selObj;
  QJsonArray selIds;
  for (const QString& id : snapshot.selection.selectedLayerIds) {
    selIds.append(id);
  }
  selObj.insert(QStringLiteral("selectedLayerIds"), selIds);
  selObj.insert(QStringLiteral("selectedGroupId"), snapshot.selection.selectedGroupId);
  selObj.insert(QStringLiteral("anchorLayerId"), snapshot.selection.anchorLayerId);

  // Color card sampler pins (#1..#8)
  QJsonArray samplersArr;
  for (const ColorSamplerPoint& pt : colorSamplers) {
    QJsonObject po;
    po.insert(QStringLiteral("index"), pt.index);
    po.insert(QStringLiteral("label"), pt.label);
    po.insert(QStringLiteral("x"), pt.imagePos.x());
    po.insert(QStringLiteral("y"), pt.imagePos.y());
    po.insert(QStringLiteral("hasTarget"), pt.hasTarget);
    po.insert(QStringLiteral("targetC"), pt.targetCmyk.c);
    po.insert(QStringLiteral("targetM"), pt.targetCmyk.m);
    po.insert(QStringLiteral("targetY"), pt.targetCmyk.y);
    po.insert(QStringLiteral("targetK"), pt.targetCmyk.k);
    po.insert(QStringLiteral("targetH"), pt.targetHsb.h);
    po.insert(QStringLiteral("targetS"), pt.targetHsb.s);
    po.insert(QStringLiteral("targetB"), pt.targetHsb.b);
    po.insert(QStringLiteral("targetColor"), pt.targetDisplayColor.name(QColor::HexRgb));
    samplersArr.append(po);
  }

  QJsonObject manifest;
  manifest.insert(QStringLiteral("formatVersion"), kYunhuaFormatVersion);
  manifest.insert(QStringLiteral("appVersion"), QCoreApplication::applicationVersion());
  manifest.insert(
      QStringLiteral("savedAtUtc"), QDateTime::currentDateTimeUtc().toString(Qt::ISODate));
  manifest.insert(QStringLiteral("groups"), groupsArr);
  manifest.insert(QStringLiteral("selection"), selObj);
  manifest.insert(
      QStringLiteral("colorAdjustments"), serializeColorAdjustmentStack(snapshot.colorAdjustments));
  manifest.insert(QStringLiteral("colorSamplers"), samplersArr);
  if (!selMaskObj.isEmpty()) {
    manifest.insert(QStringLiteral("selectionMask"), selMaskObj);
  }
  if (!previewObj.isEmpty()) {
    manifest.insert(QStringLiteral("previewChunk"), previewObj);
  }

  report(QStringLiteral("正在提交项目索引与原子落盘…"), 0.95);
  const QByteArray manifestBytes = QJsonDocument(manifest).toJson(QJsonDocument::Compact);
  YunhuaSuperblock committedSb;
  if (!writer.commit(manifestBytes, liveDataBytes, &committedSb, outError)) {
    return false;
  }

  stats.generation = committedSb.generation;
  if (session) {
    nextSession.generation = committedSb.generation;
    auto freshReader = std::make_shared<YunhuaTileStoreReader>();
    if (freshReader->open(absTarget)) {
      nextSession.reader = std::move(freshReader);
    }
    *session = std::move(nextSession);
  }
  if (outStats) {
    *outStats = stats;
  }

  report(QStringLiteral("项目保存完成"), 1.0);
  return true;
}

bool loadYunhuaProject(
    const QString& filePath,
    LoadedYunhuaProject& outProject,
    const ProjectIoProgressCallback& onProgress,
    QString* outError) {
  auto report = [&](const QString& stage, double frac) {
    if (onProgress) {
      onProgress(stage, std::clamp(frac, 0.0, 1.0));
    }
  };

  report(QStringLiteral("正在打开 .yunhua 项目索引…"), 0.05);
  auto reader = std::make_shared<YunhuaTileStoreReader>();
  if (!reader->open(filePath, outError)) {
    return false;
  }

  QByteArray manifestBytes;
  if (!reader->readManifestJson(manifestBytes, outError)) {
    return false;
  }

  QJsonParseError parseErr;
  const QJsonDocument doc = QJsonDocument::fromJson(manifestBytes, &parseErr);
  if (parseErr.error != QJsonParseError::NoError || !doc.isObject()) {
    if (outError) {
      *outError = QStringLiteral("项目清单解析失败：%1").arg(parseErr.errorString());
    }
    return false;
  }

  const QJsonObject root = doc.object();
  const int version = root.value(QStringLiteral("formatVersion")).toInt(0);
  if (version != kYunhuaFormatVersion) {
    if (outError) {
      *outError = QStringLiteral("不支持的 .yunhua 项目格式版本（%1）。").arg(version);
    }
    return false;
  }

  LoadedYunhuaProject loaded;
  loaded.formatVersion = version;
  loaded.saveSession = std::make_shared<YunhuaSaveSession>();
  loaded.saveSession->filePath = reader->filePath();
  loaded.saveSession->generation = reader->superblock().generation;
  loaded.saveSession->reader = reader;

  const QJsonArray groupsArr = root.value(QStringLiteral("groups")).toArray();
  int totalLayers = 0;
  for (const QJsonValue& gv : groupsArr) {
    totalLayers += gv.toObject().value(QStringLiteral("layers")).toArray().size();
  }
  totalLayers = std::max(1, totalLayers);

  int processedLayers = 0;
  for (const QJsonValue& gv : groupsArr) {
    const QJsonObject gObj = gv.toObject();
    PaintingGroupRecord group;
    group.id = gObj.value(QStringLiteral("id")).toString();
    group.label = gObj.value(QStringLiteral("label")).toString(QStringLiteral("组 1"));
    group.visible = gObj.value(QStringLiteral("visible")).toBool(true);
    group.locked = gObj.value(QStringLiteral("locked")).toBool(false);
    group.opacity = std::clamp(gObj.value(QStringLiteral("opacity")).toInt(100), 0, 100);
    group.blendMode =
        blendModeFromKey(gObj.value(QStringLiteral("blendMode")).toString(), LayerBlendMode::PassThrough);

    const QJsonArray layersArr = gObj.value(QStringLiteral("layers")).toArray();
    for (const QJsonValue& lv : layersArr) {
      const QJsonObject lObj = lv.toObject();
      const double baseFrac = 0.12 + 0.80 * (static_cast<double>(processedLayers) / totalLayers);

      PaintingLayerRecord layer;
      layer.id = lObj.value(QStringLiteral("id")).toString();
      layer.groupId = group.id;
      const QString kindStr = lObj.value(QStringLiteral("kind")).toString(QStringLiteral("blank"));
      layer.kind = (kindStr == QStringLiteral("image")) ? PaintingLayerKind::Image
                                                        : PaintingLayerKind::Blank;
      layer.name = lObj.value(QStringLiteral("name")).toString(QStringLiteral("图层"));
      layer.sourcePath = lObj.value(QStringLiteral("sourcePath")).toString();
      layer.width = std::max(1, lObj.value(QStringLiteral("width")).toInt(kDefaultBlankCanvasWidth));
      layer.height = std::max(1, lObj.value(QStringLiteral("height")).toInt(kDefaultBlankCanvasHeight));
      layer.canvasDisplayWidth = lObj.value(QStringLiteral("canvasDisplayWidth")).toInt(0);
      layer.canvasDisplayHeight = lObj.value(QStringLiteral("canvasDisplayHeight")).toInt(0);
      layer.offsetX = lObj.value(QStringLiteral("offsetX")).toInt(0);
      layer.offsetY = lObj.value(QStringLiteral("offsetY")).toInt(0);
      layer.visible = lObj.value(QStringLiteral("visible")).toBool(true);
      layer.locked = lObj.value(QStringLiteral("locked")).toBool(false);
      layer.opacity = std::clamp(lObj.value(QStringLiteral("opacity")).toInt(100), 0, 100);
      layer.blendMode =
          blendModeFromKey(lObj.value(QStringLiteral("blendMode")).toString(), LayerBlendMode::Normal);

      report(QStringLiteral("正在载入图层「%1」…").arg(layer.name), baseFrac);

      const QString storage = lObj.value(QStringLiteral("storage")).toString(QStringLiteral("none"));
      const bool isProxy = lObj.value(QStringLiteral("isProxy")).toBool(false);
      const QString fmt = lObj.value(QStringLiteral("format")).toString(QStringLiteral("yunhua"));
      const std::int64_t fbytes =
          static_cast<std::int64_t>(lObj.value(QStringLiteral("fileSizeBytes")).toDouble(0.0));
      const int surfW = std::max(1, lObj.value(QStringLiteral("surfaceWidth")).toInt(layer.width));
      const int surfH = std::max(1, lObj.value(QStringLiteral("surfaceHeight")).toInt(layer.height));

      if (storage == QStringLiteral("tiled_store") ||
          storage == QStringLiteral("inmemory_tiled_store")) {
        YunhuaChunkRef indexRef;
        if (!chunkRefFromJson(lObj.value(QStringLiteral("tileIndexChunk")).toObject(), indexRef)) {
          if (outError) {
            *outError = QStringLiteral("图层「%1」缺少有效的瓦片索引块。").arg(layer.name);
          }
          return false;
        }

        QByteArray indexBytes;
        if (!reader->readChunkBytes(indexRef, indexBytes, outError)) {
          return false;
        }
        std::vector<YunhuaTileIndexEntry> entries;
        if (!decodeTileIndexTable(indexBytes, entries, outError)) {
          return false;
        }

        std::unordered_map<std::uint64_t, YunhuaChunkRef> tileMap;
        tileMap.reserve(entries.size());
        std::uint64_t liveBytes = indexRef.storedSize;
        for (const auto& e : entries) {
          tileMap[packTileKey(static_cast<int>(e.tx), static_cast<int>(e.ty))] = e.chunk;
          liveBytes += e.chunk.storedSize;
        }

        if (storage == QStringLiteral("tiled_store")) {
          // Instant O(1) open for ultra-large tiled layers: read resident overview + bind tile map
          YunhuaChunkRef overviewRef;
          if (!chunkRefFromJson(lObj.value(QStringLiteral("overviewChunk")).toObject(), overviewRef)) {
            if (outError) {
              *outError = QStringLiteral("超大图图层「%1」缺少概览数据块。").arg(layer.name);
            }
            return false;
          }
          QImage overviewImg;
          if (!readBgraImageChunk(*reader, overviewRef, overviewImg, outError)) {
            return false;
          }
          liveBytes += overviewRef.storedSize;
          const int overviewLevel = std::max(0, lObj.value(QStringLiteral("overviewLevel")).toInt(0));

          auto pyr = TiledImagePyramid::openYunhuaTiles(
              reader,
              tileMap,
              surfW,
              surfH,
              overviewLevel,
              std::move(overviewImg),
              reader->filePath(),
              fbytes);
          if (!pyr) {
            if (outError) {
              *outError = QStringLiteral("无法挂载超大图图层「%1」瓦片存储。").arg(layer.name);
            }
            return false;
          }
          const std::uint64_t pid = pyr->pyramidId();
          layer.surface = ImageSurface::fromTiledPyramid(std::move(pyr), fmt);
          if (!layer.surface || !layer.surface->isValid()) {
            if (outError) {
              *outError = QStringLiteral("重建超大图图层「%1」表面失败。").arg(layer.name);
            }
            return false;
          }
          layer.kind = PaintingLayerKind::Image;

          YunhuaSaveSession::ArchivedSurface as;
          as.tileIndexChunk = indexRef;
          as.overviewChunk = overviewRef;
          as.overviewLevel = overviewLevel;
          as.liveBytes = liveBytes;
          as.tiles = tileMap;
          loaded.saveSession->surfacesById[layer.surface->surfaceId()] = std::move(as);
          loaded.saveSession->pyramidsById[pid].baseTiles = std::move(tileMap);
        } else {
          // Parallel tile decode for in-memory layers (10-20x faster than single-threaded PNG)
          QImage decoded(surfW, surfH, QImage::Format_ARGB32_Premultiplied);
          decoded.fill(Qt::transparent);
          if (decoded.isNull()) {
            if (outError) {
              *outError = QStringLiteral("分配图层「%1」图像内存失败。").arg(layer.name);
            }
            return false;
          }
          (void)decoded.bits();

          std::atomic<bool> decodeFailed{false};
          const int entryCount = static_cast<int>(entries.size());
          parallelForRange(0, entryCount, 1, [&](int start, int stop, int /*threadId*/) {
            for (int i = start; i < stop; ++i) {
              if (decodeFailed.load(std::memory_order_relaxed)) {
                return;
              }
              const auto& e = entries[static_cast<std::size_t>(i)];
              const int x0 = static_cast<int>(e.tx) * kPyramidTileSize;
              const int y0 = static_cast<int>(e.ty) * kPyramidTileSize;
              if (x0 < 0 || y0 < 0 || x0 + static_cast<int>(e.chunk.width) > surfW ||
                  y0 + static_cast<int>(e.chunk.height) > surfH) {
                decodeFailed.store(true, std::memory_order_relaxed);
                return;
              }
              std::uint8_t* dstPtr = decoded.scanLine(y0) + static_cast<std::size_t>(x0) * 4u;
              if (!reader->readBgraTile(
                      e.chunk, dstPtr, static_cast<int>(decoded.bytesPerLine()))) {
                decodeFailed.store(true, std::memory_order_relaxed);
                return;
              }
            }
          });

          if (decodeFailed.load(std::memory_order_relaxed)) {
            if (outError) {
              *outError = QStringLiteral("解码图层「%1」瓦片像素失败。").arg(layer.name);
            }
            return false;
          }

          layer.surface = ImageSurface::fromDecodedImage(
              std::move(decoded), layer.width, layer.height, isProxy, fmt, fbytes);
          if (!layer.surface || !layer.surface->isValid()) {
            if (outError) {
              *outError = QStringLiteral("重建图层「%1」图像表面失败。").arg(layer.name);
            }
            return false;
          }
          layer.kind = PaintingLayerKind::Image;

          YunhuaSaveSession::ArchivedSurface as;
          as.tileIndexChunk = indexRef;
          as.liveBytes = liveBytes;
          as.tiles = std::move(tileMap);
          loaded.saveSession->surfacesById[layer.surface->surfaceId()] = std::move(as);
        }
      }

      group.layers.push_back(std::move(layer));
      ++processedLayers;
    }

    loaded.snapshot.groups.push_back(std::move(group));
  }

  // Restore selection
  const QJsonObject selObj = root.value(QStringLiteral("selection")).toObject();
  const QJsonArray selIds = selObj.value(QStringLiteral("selectedLayerIds")).toArray();
  for (const QJsonValue& idVal : selIds) {
    const QString id = idVal.toString();
    if (!id.isEmpty()) {
      loaded.snapshot.selection.selectedLayerIds.push_back(id);
    }
  }
  loaded.snapshot.selection.selectedGroupId = selObj.value(QStringLiteral("selectedGroupId")).toString();
  loaded.snapshot.selection.anchorLayerId = selObj.value(QStringLiteral("anchorLayerId")).toString();

  // Restore non-destructive color adjustments
  if (root.contains(QStringLiteral("colorAdjustments")) &&
      root.value(QStringLiteral("colorAdjustments")).isObject()) {
    ColorAdjustmentStack stack;
    if (deserializeColorAdjustmentStack(
            root.value(QStringLiteral("colorAdjustments")).toObject(), stack)) {
      loaded.snapshot.colorAdjustments = std::move(stack);
    }
  }

  // Restore fixed color-card samplers
  const QJsonArray samplersArr = root.value(QStringLiteral("colorSamplers")).toArray();
  for (const QJsonValue& sv : samplersArr) {
    const QJsonObject po = sv.toObject();
    ColorSamplerPoint pt;
    pt.index = po.value(QStringLiteral("index")).toInt(1);
    pt.label = po.value(QStringLiteral("label")).toString();
    pt.imagePos = QPointF(po.value(QStringLiteral("x")).toDouble(), po.value(QStringLiteral("y")).toDouble());
    pt.hasTarget = po.value(QStringLiteral("hasTarget")).toBool(false);
    pt.targetCmyk = {
        po.value(QStringLiteral("targetC")).toDouble(),
        po.value(QStringLiteral("targetM")).toDouble(),
        po.value(QStringLiteral("targetY")).toDouble(),
        po.value(QStringLiteral("targetK")).toDouble(),
    };
    pt.targetHsb = {
        po.value(QStringLiteral("targetH")).toDouble(),
        po.value(QStringLiteral("targetS")).toDouble(),
        po.value(QStringLiteral("targetB")).toDouble(),
    };
    pt.targetDisplayColor = QColor(po.value(QStringLiteral("targetColor")).toString());
    loaded.colorSamplers.push_back(std::move(pt));
  }

  // Restore active selection mask if saved
  if (root.contains(QStringLiteral("selectionMask")) &&
      root.value(QStringLiteral("selectionMask")).isObject()) {
    const QJsonObject smObj = root.value(QStringLiteral("selectionMask")).toObject();
    YunhuaChunkRef maskRef;
    if (chunkRefFromJson(smObj.value(QStringLiteral("chunk")).toObject(), maskRef)) {
      const int mw = smObj.value(QStringLiteral("maskWidth")).toInt(maskRef.width);
      const int mh = smObj.value(QStringLiteral("maskHeight")).toInt(maskRef.height);
      QByteArray rawMask;
      if (mw > 0 && mh > 0 && reader->readChunkBytes(maskRef, rawMask) &&
          rawMask.size() == static_cast<qsizetype>(mw) * mh) {
        QImage maskImg(mw, mh, QImage::Format_Grayscale8);
        for (int y = 0; y < mh; ++y) {
          std::memcpy(maskImg.scanLine(y), rawMask.constData() + static_cast<std::size_t>(y) * mw, mw);
        }
        const QPoint origin(
            smObj.value(QStringLiteral("originX")).toInt(0),
            smObj.value(QStringLiteral("originY")).toInt(0));
        const int cw = smObj.value(QStringLiteral("canvasWidth")).toInt(0);
        const int ch = smObj.value(QStringLiteral("canvasHeight")).toInt(0);
        loaded.snapshot.selectionMask = SelectionMask::fromGrayscaleMask(maskImg, origin, cw, ch);

        loaded.saveSession->lastSelectionMask = loaded.snapshot.selectionMask;
        loaded.saveSession->lastSelectionMaskChunk = maskRef;
        loaded.saveSession->lastSelectionMaskOriginX = origin.x();
        loaded.saveSession->lastSelectionMaskOriginY = origin.y();
        loaded.saveSession->lastSelectionMaskCanvasW = cw;
        loaded.saveSession->lastSelectionMaskCanvasH = ch;
      }
    }
  }

  report(QStringLiteral("项目载入完成"), 1.0);
  outProject = std::move(loaded);
  return true;
}

}  // namespace xuandu
