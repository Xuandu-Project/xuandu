#include "core/threading/ParallelFor.h"

#include <algorithm>
#include <atomic>
#include <condition_variable>
#include <cstdint>
#include <mutex>
#include <thread>
#include <vector>

namespace xuandu {

namespace {

int detectWorkerThreadCount() {
  static const int kThreads = []() {
    const unsigned int hw = std::thread::hardware_concurrency();
    return std::clamp(static_cast<int>(hw == 0 ? 4 : hw), 1, 8);
  }();
  return kThreads;
}

class PersistentParallelPool {
 public:
  static PersistentParallelPool& instance() {
    static PersistentParallelPool pool;
    return pool;
  }

  void run(
      int begin,
      int end,
      int minChunkPerThread,
      const std::function<void(int, int, int)>& fn) {
    const int total = end - begin;
    if (total <= 0) {
      return;
    }
    const int maxThreads = static_cast<int>(workers_.size()) + 1;
    const int threads =
        std::min(maxThreads, std::max(1, total / std::max(1, minChunkPerThread)));
    if (threads <= 1) {
      fn(begin, end, 0);
      return;
    }

    std::unique_lock<std::mutex> callLock(callMutex_);
    currentFn_ = [&](int tid) {
      const int s = begin + (total * tid) / threads;
      const int e = begin + (total * (tid + 1)) / threads;
      fn(s, e, tid);
    };
    activeWorkers_ = threads - 1;
    remaining_.store(threads - 1, std::memory_order_release);

    {
      std::lock_guard<std::mutex> lk(mutex_);
      ++generation_;
    }
    cv_.notify_all();

    currentFn_(0);

    if (remaining_.load(std::memory_order_acquire) > 0) {
      std::unique_lock<std::mutex> lk(doneMutex_);
      doneCv_.wait(lk, [&]() { return remaining_.load(std::memory_order_acquire) == 0; });
    }
    currentFn_ = nullptr;
  }

 private:
  PersistentParallelPool() {
    const int numWorkers = std::max(0, detectWorkerThreadCount() - 1);
    workers_.reserve(static_cast<std::size_t>(numWorkers));
    for (int i = 0; i < numWorkers; ++i) {
      workers_.emplace_back([this, tid = i + 1]() { workerLoop(tid); });
    }
  }

  ~PersistentParallelPool() {
    {
      std::lock_guard<std::mutex> lk(mutex_);
      stopping_ = true;
      ++generation_;
    }
    cv_.notify_all();
    for (auto& w : workers_) {
      if (w.joinable()) {
        w.join();
      }
    }
  }

  void workerLoop(int tid) {
    std::uint64_t seenGen = 0;
    while (true) {
      {
        std::unique_lock<std::mutex> lk(mutex_);
        cv_.wait(lk, [&]() { return generation_ != seenGen; });
        if (stopping_) {
          return;
        }
        seenGen = generation_;
      }

      if (tid <= activeWorkers_) {
        currentFn_(tid);
        if (remaining_.fetch_sub(1, std::memory_order_acq_rel) == 1) {
          std::lock_guard<std::mutex> lk(doneMutex_);
          doneCv_.notify_one();
        }
      }
    }
  }

  std::mutex callMutex_;
  std::mutex mutex_;
  std::condition_variable cv_;
  std::mutex doneMutex_;
  std::condition_variable doneCv_;
  std::uint64_t generation_ = 0;
  bool stopping_ = false;
  int activeWorkers_ = 0;
  std::atomic<int> remaining_{0};
  std::function<void(int)> currentFn_;
  std::vector<std::thread> workers_;
};

}  // namespace

void parallelForRange(
    int begin,
    int end,
    int minChunkPerThread,
    const std::function<void(int start, int stop, int threadId)>& fn) {
  PersistentParallelPool::instance().run(begin, end, minChunkPerThread, fn);
}

int parallelWorkerCount() {
  return detectWorkerThreadCount();
}

}  // namespace xuandu
