#pragma once

#include <QImage>
#include <QString>

#include <cstddef>
#include <cstdint>
#include <functional>
#include <memory>
#include <unordered_map>
#include <unordered_set>
#include <utility>
#include <vector>

#include "core/imaging/ColorAdjustmentEngine.h"
#include "core/io/YunhuaTileStore.h"
#include "pages/painting-restoration/PaintingDocumentModel.h"

namespace xuandu {

inline constexpr const char* kYunhuaFileExtension = ".yunhua";
inline constexpr int kYunhuaFormatVersion = 2;

using ProjectIoProgressCallback = std::function<void(const QString& stage, double fraction)>;

// Tracks on-disk chunk locations from the last open/save so subsequent saves to the same
// .yunhua file perform O(modified_tiles) append-only incremental commits, and Save-As copies
// unchanged compressed tile payloads directly without re-encoding.
struct YunhuaSaveSession {
  struct ArchivedSurface {
    YunhuaChunkRef tileIndexChunk;
    YunhuaChunkRef overviewChunk;
    int overviewLevel = 0;
    std::uint64_t liveBytes = 0;
    std::unordered_map<std::uint64_t, YunhuaChunkRef> tiles;
  };

  struct ArchivedPyramid {
    std::unordered_map<std::uint64_t, YunhuaChunkRef> baseTiles;
    // Keyed by packed (tx, ty): stores {QImage::cacheKey(), on-disk YunhuaChunkRef}
    std::unordered_map<std::uint64_t, std::pair<qint64, YunhuaChunkRef>> dirtyTiles;
    // Tiles whose underlying base pixels were shadowed by dirtyTiles on first save
    // (must be read from pyramid if the user later undoes the dirty edit).
    std::unordered_set<std::uint64_t> unarchivedBaseTiles;
  };

  QString filePath;
  std::uint64_t generation = 0;
  std::shared_ptr<const YunhuaTileStoreReader> reader;
  std::unordered_map<std::uint64_t, ArchivedSurface> surfacesById;
  std::unordered_map<std::uint64_t, ArchivedPyramid> pyramidsById;

  std::weak_ptr<const SelectionMask> lastSelectionMask;
  YunhuaChunkRef lastSelectionMaskChunk;
  int lastSelectionMaskOriginX = 0;
  int lastSelectionMaskOriginY = 0;
  int lastSelectionMaskCanvasW = 0;
  int lastSelectionMaskCanvasH = 0;

  void clear() {
    filePath.clear();
    generation = 0;
    reader.reset();
    surfacesById.clear();
    pyramidsById.clear();
    lastSelectionMask.reset();
    lastSelectionMaskChunk = {};
  }
};

struct YunhuaSaveStats {
  bool incrementalAppend = false;
  std::uint64_t generation = 0;
  std::size_t tilesReused = 0;
  std::size_t tilesCopiedRaw = 0;
  std::size_t tilesEncoded = 0;
  std::size_t emptyTilesSkipped = 0;
};

struct LoadedYunhuaProject {
  PaintingDocumentSnapshot snapshot;
  std::vector<ColorSamplerPoint> colorSamplers;
  int formatVersion = kYunhuaFormatVersion;
  std::shared_ptr<YunhuaSaveSession> saveSession;
};

// Saves the entire document into a self-contained .yunhua v2 tiled random-access container.
// When `session` points to the same target file and matches its on-disk generation, performs a
// crash-safe append-only incremental commit touching ONLY modified tiles & metadata.
bool saveYunhuaProject(
    const PaintingDocumentSnapshot& snapshot,
    const std::vector<ColorSamplerPoint>& colorSamplers,
    const QString& filePath,
    const ProjectIoProgressCallback& onProgress = {},
    QString* outError = nullptr,
    YunhuaSaveSession* session = nullptr,
    YunhuaSaveStats* outStats = nullptr);

// Opens a .yunhua v2 project directly from disk with zero temporary extraction and zero
// full-image overview scan (instant open for 10 GB+ calligraphy documents).
bool loadYunhuaProject(
    const QString& filePath,
    LoadedYunhuaProject& outProject,
    const ProjectIoProgressCallback& onProgress = {},
    QString* outError = nullptr);

}  // namespace xuandu
