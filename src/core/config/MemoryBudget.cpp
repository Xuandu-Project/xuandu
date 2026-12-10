#include "core/config/MemoryBudget.h"

#include <algorithm>
#include <mutex>

namespace xuandu {

namespace {

std::mutex& budgetMutex() {
  static std::mutex m;
  return m;
}

MemoryBudget& mutableBudget() {
  static MemoryBudget b;
  return b;
}

}  // namespace

const MemoryBudget& memoryBudget() {
  std::lock_guard<std::mutex> lk(budgetMutex());
  return mutableBudget();
}

void setMemoryBudget(const MemoryBudget& budget) {
  std::lock_guard<std::mutex> lk(budgetMutex());
  MemoryBudget sanitized = budget;
  sanitized.maxInMemoryCanvasPixels =
      std::max<std::int64_t>(1LL * 1024 * 1024, sanitized.maxInMemoryCanvasPixels);
  sanitized.maxRamPyramidTiles = std::max<std::size_t>(16, sanitized.maxRamPyramidTiles);
  sanitized.maxGpuStreamedTiles = std::max<std::size_t>(16, sanitized.maxGpuStreamedTiles);
  sanitized.maxHistorySteps = std::max<std::size_t>(1, sanitized.maxHistorySteps);
  sanitized.maxGpuTileUploadsPerFrame = std::clamp(sanitized.maxGpuTileUploadsPerFrame, 1, 128);
  sanitized.progressDialogDelayMs = std::max(0, sanitized.progressDialogDelayMs);
  mutableBudget() = sanitized;
}

}  // namespace xuandu
