#pragma once

#include <functional>

namespace xuandu {

// Persistent lightweight CPU parallel-for runner dedicated to image-processing hot loops
// (avoids per-call OS thread spawn overhead and never starves Qt's QThreadPool used by disk I/O).
void parallelForRange(
    int begin,
    int end,
    int minChunkPerThread,
    const std::function<void(int start, int stop, int threadId)>& fn);

int parallelWorkerCount();

}  // namespace xuandu
