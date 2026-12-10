#pragma once

#include <cstddef>
#include <cstdint>

namespace xuandu {

// Centralized runtime memory & cache budget for multi-gigabyte image editing.
struct MemoryBudget {
  std::int64_t maxInMemoryCanvasPixels = 64LL * 1024 * 1024;  // 64 MP (~256 MB ARGB32)
  std::size_t maxRamPyramidTiles = 512;                       // 512 x 512x512 RGBA (~512 MB RAM)
  std::size_t maxGpuStreamedTiles = 256;                      // 256 x 512x512 RGBA (~256 MB VRAM)
  std::size_t maxHistorySteps = 100;
  int maxGpuTileUploadsPerFrame = 24;
  int progressDialogDelayMs = 120;
};

const MemoryBudget& memoryBudget();
void setMemoryBudget(const MemoryBudget& budget);

}  // namespace xuandu
