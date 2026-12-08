#include "core/imaging/SpotHealingEngine.h"

#include <QRgb>

#include <algorithm>
#include <array>
#include <atomic>
#include <cmath>
#include <condition_variable>
#include <cstdint>
#include <functional>
#include <limits>
#include <mutex>
#include <numbers>
#include <thread>
#include <vector>

#include "core/imaging/SelectionMask.h"

namespace xuandu {

namespace {

constexpr int kMaxPyramidDepth = 5;

struct RoiRgb {
  int w = 0;
  int h = 0;
  std::vector<float> r;
  std::vector<float> g;
  std::vector<float> b;
  std::vector<std::uint8_t> hole;      // 1 = inside repair hole, 0 = outside
  std::vector<std::uint8_t> validSrc;  // 1 = valid non-hole, opaque source pixel
};

int workerThreadCount() {
  static const int kThreads = []() {
    const unsigned int hw = std::thread::hardware_concurrency();
    return std::clamp(static_cast<int>(hw == 0 ? 4 : hw), 1, 8);
  }();
  return kThreads;
}

// Persistent lightweight worker pool eliminating per-iteration OS thread spawn/join overhead.
class PersistentParallelRunner {
 public:
  static PersistentParallelRunner& instance() {
    static PersistentParallelRunner pool;
    return pool;
  }

  template <typename Fn>
  void run(int begin, int end, int minChunkPerThread, Fn&& fn) {
    const int total = end - begin;
    if (total <= 0) {
      return;
    }
    const int maxThreads = static_cast<int>(workers_.size()) + 1;
    const int threads = std::min(maxThreads, std::max(1, total / std::max(1, minChunkPerThread)));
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

    // Main thread executes slice 0
    currentFn_(0);

    // Wait for worker threads to finish
    if (remaining_.load(std::memory_order_acquire) > 0) {
      std::unique_lock<std::mutex> lk(doneMutex_);
      doneCv_.wait(lk, [&]() { return remaining_.load(std::memory_order_acquire) == 0; });
    }
    currentFn_ = nullptr;
  }

 private:
  PersistentParallelRunner() {
    const int numWorkers = std::max(0, workerThreadCount() - 1);
    workers_.reserve(static_cast<std::size_t>(numWorkers));
    for (int i = 0; i < numWorkers; ++i) {
      workers_.emplace_back([this, tid = i + 1]() { workerLoop(tid); });
    }
  }

  ~PersistentParallelRunner() {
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

template <typename Fn>
void parallelForRange(int begin, int end, int minChunkPerThread, Fn&& fn) {
  PersistentParallelRunner::instance().run(begin, end, minChunkPerThread, std::forward<Fn>(fn));
}

inline std::uint32_t xorshift32(std::uint32_t& state) {
  state ^= state << 13;
  state ^= state >> 17;
  state ^= state << 5;
  return state;
}

inline int clampInt(int v, int lo, int hi) {
  return std::clamp(v, lo, hi);
}

inline std::uint8_t clampU8(float v) {
  return static_cast<std::uint8_t>(std::clamp(static_cast<int>(v + 0.5f), 0, 255));
}

inline std::uint32_t clampByte(float v) {
  return static_cast<std::uint32_t>(std::clamp(static_cast<int>(std::lround(v)), 0, 255));
}

QImage ensurePremultipliedArgb32(const QImage& input) {
  if (input.isNull()) {
    return {};
  }
  if (input.format() == QImage::Format_ARGB32_Premultiplied) {
    return input;
  }
  return input.convertToFormat(QImage::Format_ARGB32_Premultiplied);
}

inline QRgb blendPremulOver(QRgb dstPremul, float srcR, float srcG, float srcB, float alpha) {
  const float a = std::clamp(alpha, 0.0f, 1.0f);
  if (a <= 0.0005f) {
    return dstPremul;
  }
  const float invA = 1.0f - a;
  const float outA = a * 255.0f + qAlpha(dstPremul) * invA;
  const float outR = srcR * a + qRed(dstPremul) * invA;
  const float outG = srcG * a + qGreen(dstPremul) * invA;
  const float outB = srcB * a + qBlue(dstPremul) * invA;
  return qRgba(clampByte(outR), clampByte(outG), clampByte(outB), clampByte(outA));
}

// Rasterizes the circular brush trail into a soft [0..1] alpha mask inside `roiRect`.
std::vector<float> rasterizeStrokeSoftMask(
    const QRect& roiRect,
    const std::vector<QPointF>& points,
    int sizePx,
    int hardness,
    const QImage& selectionMask,
    const SelectionMask* selectionMaskObj = nullptr) {
  const int w = roiRect.width();
  const int h = roiRect.height();
  std::vector<float> softMask(static_cast<std::size_t>(w) * h, 0.0f);
  if (points.empty() || w <= 0 || h <= 0) {
    return softMask;
  }

  const double radius = std::max(0.5, sizePx * 0.5);
  const int halfSpan = static_cast<int>(std::ceil(radius)) + 1;
  const int kDim = halfSpan * 2 + 1;
  std::vector<float> kernel(static_cast<std::size_t>(kDim) * kDim, 0.0f);

  const double hardnessRatio = std::clamp(hardness, 0, 100) / 100.0;
  const double innerRadius = radius * hardnessRatio;
  const double featherSpan = std::max(1.0, radius - innerRadius);

  for (int ky = 0; ky < kDim; ++ky) {
    const double dy = static_cast<double>(ky - halfSpan);
    for (int kx = 0; kx < kDim; ++kx) {
      const double dx = static_cast<double>(kx - halfSpan);
      const double dist = std::hypot(dx, dy);
      float a = 0.0f;
      if (sizePx <= 1) {
        a = (kx == halfSpan && ky == halfSpan) ? 1.0f : 0.0f;
      } else if (dist <= innerRadius) {
        a = 1.0f;
      } else if (dist < radius + 0.5) {
        if (hardness >= 100) {
          a = static_cast<float>(std::clamp(radius + 0.5 - dist, 0.0, 1.0));
        } else {
          const double t = std::clamp((dist - innerRadius) / featherSpan, 0.0, 1.0);
          a = static_cast<float>(0.5 * (1.0 + std::cos(std::numbers::pi * t)));
        }
      }
      kernel[static_cast<std::size_t>(ky) * kDim + kx] = a;
    }
  }

  auto stampCircle = [&](const QPointF& pt) {
    const int cx = static_cast<int>(std::lround(pt.x())) - roiRect.left();
    const int cy = static_cast<int>(std::lround(pt.y())) - roiRect.top();
    const int y0 = std::max(0, cy - halfSpan);
    const int y1 = std::min(h - 1, cy + halfSpan);
    const int x0 = std::max(0, cx - halfSpan);
    const int x1 = std::min(w - 1, cx + halfSpan);

    for (int y = y0; y <= y1; ++y) {
      const int ky = y - (cy - halfSpan);
      const float* kRow = &kernel[static_cast<std::size_t>(ky) * kDim];
      float* mRow = &softMask[static_cast<std::size_t>(y) * w];
      for (int x = x0; x <= x1; ++x) {
        const int kx = x - (cx - halfSpan);
        const float v = kRow[kx];
        if (v > mRow[x]) {
          mRow[x] = v;
        }
      }
    }
  };

  stampCircle(points[0]);
  const double step = std::max(1.0, sizePx * 0.18);
  for (std::size_t i = 1; i < points.size(); ++i) {
    const QPointF a = points[i - 1];
    const QPointF b = points[i];
    const double dx = b.x() - a.x();
    const double dy = b.y() - a.y();
    const double dist = std::hypot(dx, dy);
    if (dist < 0.25) {
      continue;
    }
    const int count = std::max(1, static_cast<int>(std::ceil(dist / step)));
    for (int s = 1; s <= count; ++s) {
      const double t = static_cast<double>(s) / count;
      stampCircle(QPointF(a.x() + dx * t, a.y() + dy * t));
    }
  }

  if (!selectionMask.isNull()) {
    for (int y = 0; y < h; ++y) {
      const int imgY = roiRect.top() + y;
      const std::uint8_t* selRow =
          (imgY >= 0 && imgY < selectionMask.height()) ? selectionMask.constScanLine(imgY) : nullptr;
      float* mRow = &softMask[static_cast<std::size_t>(y) * w];
      for (int x = 0; x < w; ++x) {
        if (mRow[x] <= 0.0f) {
          continue;
        }
        const int imgX = roiRect.left() + x;
        if (!selRow || imgX < 0 || imgX >= selectionMask.width()) {
          mRow[x] = 0.0f;
        } else {
          mRow[x] *= (selRow[imgX] / 255.0f);
        }
      }
    }
  } else if (selectionMaskObj != nullptr && !selectionMaskObj->isEmpty()) {
    for (int y = 0; y < h; ++y) {
      const int imgY = roiRect.top() + y;
      float* mRow = &softMask[static_cast<std::size_t>(y) * w];
      for (int x = 0; x < w; ++x) {
        if (mRow[x] <= 0.0f) {
          continue;
        }
        const std::uint8_t m = selectionMaskObj->alphaAt(roiRect.left() + x, imgY);
        mRow[x] *= (m / 255.0f);
      }
    }
  }

  return softMask;
}

// Downsamples RoiRgb by 2x for Gaussian pyramid construction.
RoiRgb downsampleRoi2x(const RoiRgb& src) {
  RoiRgb dst;
  dst.w = std::max(1, (src.w + 1) / 2);
  dst.h = std::max(1, (src.h + 1) / 2);
  const std::size_t n = static_cast<std::size_t>(dst.w) * dst.h;
  dst.r.assign(n, 0.0f);
  dst.g.assign(n, 0.0f);
  dst.b.assign(n, 0.0f);
  dst.hole.assign(n, 0);
  dst.validSrc.assign(n, 0);

  for (int y = 0; y < dst.h; ++y) {
    const int sy0 = y * 2;
    const int sy1 = std::min(src.h - 1, sy0 + 1);
    for (int x = 0; x < dst.w; ++x) {
      const int sx0 = x * 2;
      const int sx1 = std::min(src.w - 1, sx0 + 1);

      const std::size_t c00 = static_cast<std::size_t>(sy0 * src.w + sx0);
      const std::size_t c10 = static_cast<std::size_t>(sy0 * src.w + sx1);
      const std::size_t c01 = static_cast<std::size_t>(sy1 * src.w + sx0);
      const std::size_t c11 = static_cast<std::size_t>(sy1 * src.w + sx1);

      const bool anyHole = src.hole[c00] || src.hole[c10] || src.hole[c01] || src.hole[c11];
      const bool allValid =
          src.validSrc[c00] && src.validSrc[c10] && src.validSrc[c01] && src.validSrc[c11];

      const std::size_t dIdx = static_cast<std::size_t>(y * dst.w + x);
      dst.hole[dIdx] = anyHole ? 1 : 0;
      dst.validSrc[dIdx] = (!anyHole && allValid) ? 1 : 0;

      float sr = 0.0f;
      float sg = 0.0f;
      float sb = 0.0f;
      int cnt = 0;
      for (std::size_t c : {c00, c10, c01, c11}) {
        if (!src.hole[c]) {
          sr += src.r[c];
          sg += src.g[c];
          sb += src.b[c];
          ++cnt;
        }
      }
      if (cnt == 0) {
        sr = src.r[c00] + src.r[c10] + src.r[c01] + src.r[c11];
        sg = src.g[c00] + src.g[c10] + src.g[c01] + src.g[c11];
        sb = src.b[c00] + src.b[c10] + src.b[c01] + src.b[c11];
        cnt = 4;
      }
      const float inv = 1.0f / static_cast<float>(cnt);
      dst.r[dIdx] = sr * inv;
      dst.g[dIdx] = sg * inv;
      dst.b[dIdx] = sb * inv;
    }
  }
  return dst;
}

// Bilinearly upsamples hole pixel values from a coarser level into `fine`.
void upsampleHoleFromCoarser(const RoiRgb& coarse, RoiRgb& fine) {
  parallelForRange(0, fine.h, 32, [&](int yStart, int yEnd, int) {
    for (int y = yStart; y < yEnd; ++y) {
      const float cy = (y + 0.5f) * 0.5f - 0.5f;
      const int y0 = clampInt(static_cast<int>(std::floor(cy)), 0, coarse.h - 1);
      const int y1 = std::min(coarse.h - 1, y0 + 1);
      const float wy = std::clamp(cy - y0, 0.0f, 1.0f);
      const float invWy = 1.0f - wy;

      for (int x = 0; x < fine.w; ++x) {
        const std::size_t fIdx = static_cast<std::size_t>(y * fine.w + x);
        if (!fine.hole[fIdx]) {
          continue;
        }
        const float cx = (x + 0.5f) * 0.5f - 0.5f;
        const int x0 = clampInt(static_cast<int>(std::floor(cx)), 0, coarse.w - 1);
        const int x1 = std::min(coarse.w - 1, x0 + 1);
        const float wx = std::clamp(cx - x0, 0.0f, 1.0f);
        const float invWx = 1.0f - wx;

        const std::size_t i00 = static_cast<std::size_t>(y0 * coarse.w + x0);
        const std::size_t i10 = static_cast<std::size_t>(y0 * coarse.w + x1);
        const std::size_t i01 = static_cast<std::size_t>(y1 * coarse.w + x0);
        const std::size_t i11 = static_cast<std::size_t>(y1 * coarse.w + x1);

        fine.r[fIdx] = (coarse.r[i00] * invWx + coarse.r[i10] * wx) * invWy +
                       (coarse.r[i01] * invWx + coarse.r[i11] * wx) * wy;
        fine.g[fIdx] = (coarse.g[i00] * invWx + coarse.g[i10] * wx) * invWy +
                       (coarse.g[i01] * invWx + coarse.g[i11] * wx) * wy;
        fine.b[fIdx] = (coarse.b[i00] * invWx + coarse.b[i10] * wx) * invWy +
                       (coarse.b[i01] * invWx + coarse.b[i11] * wx) * wy;
      }
    }
  });
}

// Fast Red-Black SOR harmonic diffusion solving \Delta I = 0 inside hole.
void solveHarmonicSingleLevel(RoiRgb& roi, int iterations, bool initializeMean) {
  const int w = roi.w;
  const int h = roi.h;

  std::vector<int> redPixels;
  std::vector<int> blackPixels;
  double sumR = 0.0;
  double sumG = 0.0;
  double sumB = 0.0;
  int bndCount = 0;

  for (int y = 0; y < h; ++y) {
    for (int x = 0; x < w; ++x) {
      const int idx = y * w + x;
      const std::size_t u = static_cast<std::size_t>(idx);
      if (roi.hole[u]) {
        if (((x + y) & 1) == 0) {
          redPixels.push_back(idx);
        } else {
          blackPixels.push_back(idx);
        }
      } else if (initializeMean && roi.validSrc[u]) {
        const bool adj = (x > 0 && roi.hole[u - 1]) || (x + 1 < w && roi.hole[u + 1]) ||
                         (y > 0 && roi.hole[u - static_cast<std::size_t>(w)]) ||
                         (y + 1 < h && roi.hole[u + static_cast<std::size_t>(w)]);
        if (adj) {
          sumR += roi.r[u];
          sumG += roi.g[u];
          sumB += roi.b[u];
          ++bndCount;
        }
      }
    }
  }
  if (redPixels.empty() && blackPixels.empty()) {
    return;
  }

  if (initializeMean && bndCount > 0) {
    const float mr = static_cast<float>(sumR / bndCount);
    const float mg = static_cast<float>(sumG / bndCount);
    const float mb = static_cast<float>(sumB / bndCount);
    for (int idx : redPixels) {
      const std::size_t u = static_cast<std::size_t>(idx);
      roi.r[u] = mr;
      roi.g[u] = mg;
      roi.b[u] = mb;
    }
    for (int idx : blackPixels) {
      const std::size_t u = static_cast<std::size_t>(idx);
      roi.r[u] = mr;
      roi.g[u] = mg;
      roi.b[u] = mb;
    }
  }

  constexpr float kOmega = 1.65f;
  auto relaxSubset = [&](const std::vector<int>& subset) {
    const int count = static_cast<int>(subset.size());
    parallelForRange(0, count, 2048, [&](int s, int e, int) {
      for (int k = s; k < e; ++k) {
        const int idx = subset[static_cast<std::size_t>(k)];
        const int x = idx % w;
        const int y = idx / w;
        const std::size_t u = static_cast<std::size_t>(idx);
        float sr = 0.0f;
        float sg = 0.0f;
        float sb = 0.0f;
        int n = 0;
        if (x > 0) {
          sr += roi.r[u - 1];
          sg += roi.g[u - 1];
          sb += roi.b[u - 1];
          ++n;
        }
        if (x + 1 < w) {
          sr += roi.r[u + 1];
          sg += roi.g[u + 1];
          sb += roi.b[u + 1];
          ++n;
        }
        if (y > 0) {
          const std::size_t nu = u - static_cast<std::size_t>(w);
          sr += roi.r[nu];
          sg += roi.g[nu];
          sb += roi.b[nu];
          ++n;
        }
        if (y + 1 < h) {
          const std::size_t nu = u + static_cast<std::size_t>(w);
          sr += roi.r[nu];
          sg += roi.g[nu];
          sb += roi.b[nu];
          ++n;
        }
        if (n > 0) {
          const float invN = 1.0f / static_cast<float>(n);
          roi.r[u] += kOmega * (sr * invN - roi.r[u]);
          roi.g[u] += kOmega * (sg * invN - roi.g[u]);
          roi.b[u] += kOmega * (sb * invN - roi.b[u]);
        }
      }
    });
  };

  for (int iter = 0; iter < iterations; ++iter) {
    relaxSubset(redPixels);
    relaxSubset(blackPixels);
  }
}

// Multi-scale coarse-to-fine harmonic diffusion (converges huge holes in ~1-2 ms).
void solveHarmonicMultigrid(RoiRgb& roi) {
  std::vector<RoiRgb> pyr;
  pyr.push_back(roi);
  while (pyr.size() < 4 && std::min(pyr.back().w, pyr.back().h) >= 24) {
    pyr.push_back(downsampleRoi2x(pyr.back()));
  }
  solveHarmonicSingleLevel(pyr.back(), 40, true);
  for (int lvl = static_cast<int>(pyr.size()) - 2; lvl >= 0; --lvl) {
    upsampleHoleFromCoarser(pyr[static_cast<std::size_t>(lvl + 1)], pyr[static_cast<std::size_t>(lvl)]);
    solveHarmonicSingleLevel(pyr[static_cast<std::size_t>(lvl)], (lvl == 0) ? 18 : 24, false);
  }
  roi = std::move(pyr[0]);
}

// Marks which pixel centers can legally anchor a full (2*patchR+1)^2 source patch without touching the hole.
std::vector<std::uint8_t> buildValidPatchCenters(const RoiRgb& roi, int patchR) {
  const int w = roi.w;
  const int h = roi.h;
  const int sw = w + 1;
  std::vector<int> sat(static_cast<std::size_t>(h + 1) * sw, 0);
  for (int y = 0; y < h; ++y) {
    int rowAcc = 0;
    const std::size_t satRow = static_cast<std::size_t>(y + 1) * sw;
    const std::size_t satPrev = static_cast<std::size_t>(y) * sw;
    for (int x = 0; x < w; ++x) {
      const std::size_t idx = static_cast<std::size_t>(y * w + x);
      rowAcc += (roi.hole[idx] || !roi.validSrc[idx]) ? 1 : 0;
      sat[satRow + static_cast<std::size_t>(x + 1)] =
          sat[satPrev + static_cast<std::size_t>(x + 1)] + rowAcc;
    }
  }

  std::vector<std::uint8_t> validCenters(static_cast<std::size_t>(w) * h, 0);
  for (int y = patchR; y < h - patchR; ++y) {
    const std::size_t y0 = static_cast<std::size_t>(y - patchR) * sw;
    const std::size_t y1 = static_cast<std::size_t>(y + patchR + 1) * sw;
    for (int x = patchR; x < w - patchR; ++x) {
      const std::size_t x0 = static_cast<std::size_t>(x - patchR);
      const std::size_t x1 = static_cast<std::size_t>(x + patchR + 1);
      const int badCount = sat[y1 + x1] - sat[y0 + x1] - sat[y1 + x0] + sat[y0 + x0];
      if (badCount == 0) {
        validCenters[static_cast<std::size_t>(y * w + x)] = 1;
      }
    }
  }
  return validCenters;
}

// Fast 5x5 integer perceptual + luminance-gradient patch distance with per-row early exit.
// Combining RGB (3:6:1) with local gradients (Gx, Gy) aligns both silk weave phase & structural edges!
inline int patchDistance5x5GradInt(
    const std::uint8_t* qR,
    const std::uint8_t* qG,
    const std::uint8_t* qB,
    const std::uint8_t* qGx,
    const std::uint8_t* qGy,
    int w,
    int ax,
    int ay,
    int bx,
    int by,
    int bestSoFar) {
  int dist = 0;
  for (int dy = -2; dy <= 2; ++dy) {
    const int baseA = (ay + dy) * w + (ax - 2);
    const int baseB = (by + dy) * w + (bx - 2);
    const std::uint8_t* ar = qR + baseA;
    const std::uint8_t* ag = qG + baseA;
    const std::uint8_t* ab = qB + baseA;
    const std::uint8_t* agx = qGx + baseA;
    const std::uint8_t* agy = qGy + baseA;
    const std::uint8_t* br = qR + baseB;
    const std::uint8_t* bg = qG + baseB;
    const std::uint8_t* bb = qB + baseB;
    const std::uint8_t* bgx = qGx + baseB;
    const std::uint8_t* bgy = qGy + baseB;

    for (int k = 0; k < 5; ++k) {
      const int dr = static_cast<int>(ar[k]) - static_cast<int>(br[k]);
      const int dg = static_cast<int>(ag[k]) - static_cast<int>(bg[k]);
      const int db = static_cast<int>(ab[k]) - static_cast<int>(bb[k]);
      const int dgx = static_cast<int>(agx[k]) - static_cast<int>(bgx[k]);
      const int dgy = static_cast<int>(agy[k]) - static_cast<int>(bgy[k]);
      dist += 3 * dr * dr + 6 * dg * dg + db * db + 2 * (dgx * dgx + dgy * dgy);
    }
    if (dist >= bestSoFar) {
      return dist;
    }
  }
  return dist;
}

// Multi-scale Parallel Pyramid PatchMatch (Barnes et al. SIGGRAPH 2009) + lock-free Gather Voting.
void runMultiScalePatchMatch(RoiRgb& baseRoi) {
  // 1. Build pyramid from finest (0) to coarsest
  std::vector<RoiRgb> pyramid;
  pyramid.push_back(baseRoi);
  while (static_cast<int>(pyramid.size()) < kMaxPyramidDepth) {
    const RoiRgb& top = pyramid.back();
    if (std::min(top.w, top.h) <= 16) {
      break;
    }
    int minX = top.w;
    int maxX = -1;
    int minY = top.h;
    int maxY = -1;
    for (int y = 0; y < top.h; ++y) {
      for (int x = 0; x < top.w; ++x) {
        if (top.hole[static_cast<std::size_t>(y * top.w + x)]) {
          minX = std::min(minX, x);
          maxX = std::max(maxX, x);
          minY = std::min(minY, y);
          maxY = std::max(maxY, y);
        }
      }
    }
    if (maxX < minX || std::max(maxX - minX + 1, maxY - minY + 1) <= 10) {
      break;
    }
    pyramid.push_back(downsampleRoi2x(top));
  }

  // 2. Initialize coarsest level with harmonic diffusion
  solveHarmonicSingleLevel(pyramid.back(), 36, true);

  std::vector<int> prevNnfX;
  std::vector<int> prevNnfY;
  int prevW = 0;
  int prevH = 0;

  constexpr int kPatchR = 2;  // Crisp 5x5 patch: 2x faster & sharper than 7x7!

  // 3. Coarse-to-fine PatchMatch + Lock-Free Parallel Gather M-step
  for (int lvl = static_cast<int>(pyramid.size()) - 1; lvl >= 0; --lvl) {
    RoiRgb& roi = pyramid[static_cast<std::size_t>(lvl)];
    if (lvl < static_cast<int>(pyramid.size()) - 1) {
      upsampleHoleFromCoarser(pyramid[static_cast<std::size_t>(lvl + 1)], roi);
    }

    const int w = roi.w;
    const int h = roi.h;
    const std::size_t totalPx = static_cast<std::size_t>(w) * h;
    const std::vector<std::uint8_t> validCenters = buildValidPatchCenters(roi, kPatchR);

    std::vector<int> validPool;
    validPool.reserve(totalPx / 2);
    for (int y = kPatchR; y < h - kPatchR; ++y) {
      for (int x = kPatchR; x < w - kPatchR; ++x) {
        if (validCenters[static_cast<std::size_t>(y * w + x)]) {
          validPool.push_back(y * w + x);
        }
      }
    }
    if (validPool.empty()) {
      solveHarmonicSingleLevel(roi, 24, false);
      prevW = 0;
      prevH = 0;
      continue;
    }

    // Active pixels: hole dilated by kPatchR (only patches overlapping the hole)
    std::vector<std::uint8_t> active(totalPx, 0);
    std::vector<int> holeList;
    int actMinX = w;
    int actMaxX = -1;
    int actMinY = h;
    int actMaxY = -1;
    for (int y = 0; y < h; ++y) {
      for (int x = 0; x < w; ++x) {
        if (!roi.hole[static_cast<std::size_t>(y * w + x)]) {
          continue;
        }
        holeList.push_back(y * w + x);
        const int y0 = std::max(kPatchR, y - kPatchR);
        const int y1 = std::min(h - 1 - kPatchR, y + kPatchR);
        const int x0 = std::max(kPatchR, x - kPatchR);
        const int x1 = std::min(w - 1 - kPatchR, x + kPatchR);
        for (int ay = y0; ay <= y1; ++ay) {
          for (int ax = x0; ax <= x1; ++ax) {
            active[static_cast<std::size_t>(ay * w + ax)] = 1;
          }
        }
        actMinX = std::min(actMinX, x0);
        actMaxX = std::max(actMaxX, x1);
        actMinY = std::min(actMinY, y0);
        actMaxY = std::max(actMaxY, y1);
      }
    }
    if (actMaxX < actMinX || actMaxY < actMinY || holeList.empty()) {
      prevW = 0;
      prevH = 0;
      continue;
    }

    // Quantized uint8 RGB + luminance-gradient buffers for fast structure/weave-aware 5x5 matching
    std::vector<std::uint8_t> qR(totalPx);
    std::vector<std::uint8_t> qG(totalPx);
    std::vector<std::uint8_t> qB(totalPx);
    std::vector<std::uint8_t> qGx(totalPx, 128);
    std::vector<std::uint8_t> qGy(totalPx, 128);
    auto refreshQuantized = [&]() {
      for (std::size_t i = 0; i < totalPx; ++i) {
        qR[i] = clampU8(roi.r[i]);
        qG[i] = clampU8(roi.g[i]);
        qB[i] = clampU8(roi.b[i]);
      }
      parallelForRange(0, h, 32, [&](int yStart, int yEnd, int) {
        for (int y = yStart; y < yEnd; ++y) {
          const int ym = std::max(0, y - 1);
          const int yp = std::min(h - 1, y + 1);
          for (int x = 0; x < w; ++x) {
            const int xm = std::max(0, x - 1);
            const int xp = std::min(w - 1, x + 1);
            const std::size_t iL = static_cast<std::size_t>(y * w + xm);
            const std::size_t iR = static_cast<std::size_t>(y * w + xp);
            const std::size_t iU = static_cast<std::size_t>(ym * w + x);
            const std::size_t iD = static_cast<std::size_t>(yp * w + x);
            const int lumL = (3 * qR[iL] + 6 * qG[iL] + qB[iL]) / 10;
            const int lumR = (3 * qR[iR] + 6 * qG[iR] + qB[iR]) / 10;
            const int lumU = (3 * qR[iU] + 6 * qG[iU] + qB[iU]) / 10;
            const int lumD = (3 * qR[iD] + 6 * qG[iD] + qB[iD]) / 10;
            const std::size_t idx = static_cast<std::size_t>(y * w + x);
            qGx[idx] = static_cast<std::uint8_t>(std::clamp(128 + (lumR - lumL) / 2, 0, 255));
            qGy[idx] = static_cast<std::uint8_t>(std::clamp(128 + (lumD - lumU) / 2, 0, 255));
          }
        }
      });
    };

    std::vector<int> nnfX(totalPx, 0);
    std::vector<int> nnfY(totalPx, 0);
    std::vector<int> nnfDist(totalPx, std::numeric_limits<int>::max());

    // Initialize NNF from coarser level (2x upscaled) or random valid source pool, AND seed hole
    // pixels directly with 1:1 texture from the upscaled NNF so fine-level E-step never matches
    // crisp source patches against blurry bilinear upsampling!
    parallelForRange(actMinY, actMaxY + 1, 24, [&](int yStart, int yEnd, int tid) {
      std::uint32_t rng = 0x9e3779b9u ^ static_cast<std::uint32_t>(tid * 2654435761u + lvl * 97);
      for (int y = yStart; y < yEnd; ++y) {
        for (int x = actMinX; x <= actMaxX; ++x) {
          const std::size_t idx = static_cast<std::size_t>(y * w + x);
          if (!active[idx]) {
            continue;
          }
          bool initialized = false;
          if (prevW > 0 && prevH > 0) {
            const int px = clampInt(x / 2, 0, prevW - 1);
            const int py = clampInt(y / 2, 0, prevH - 1);
            const std::size_t pIdx = static_cast<std::size_t>(py * prevW + px);
            const int candX = clampInt(prevNnfX[pIdx] * 2 + (x & 1), kPatchR, w - 1 - kPatchR);
            const int candY = clampInt(prevNnfY[pIdx] * 2 + (y & 1), kPatchR, h - 1 - kPatchR);
            if (validCenters[static_cast<std::size_t>(candY * w + candX)]) {
              nnfX[idx] = candX;
              nnfY[idx] = candY;
              initialized = true;
            }
          }
          if (!initialized) {
            const int pick = validPool[xorshift32(rng) % validPool.size()];
            nnfX[idx] = pick % w;
            nnfY[idx] = pick / w;
          }
        }
      }
    });

    // NNF-guided crisp texture seeding for fine levels (replaces blurry bilinear upsample in hole!)
    if (prevW > 0 && prevH > 0) {
      const int holeCount = static_cast<int>(holeList.size());
      for (int k = 0; k < holeCount; ++k) {
        const std::size_t idx = static_cast<std::size_t>(holeList[static_cast<std::size_t>(k)]);
        if (active[idx]) {
          const std::size_t sIdx = static_cast<std::size_t>(nnfY[idx] * w + nnfX[idx]);
          if (roi.validSrc[sIdx]) {
            roi.r[idx] = roi.r[sIdx];
            roi.g[idx] = roi.g[sIdx];
            roi.b[idx] = roi.b[sIdx];
          }
        }
      }
    }

    refreshQuantized();
    parallelForRange(actMinY, actMaxY + 1, 24, [&](int yStart, int yEnd, int) {
      for (int y = yStart; y < yEnd; ++y) {
        for (int x = actMinX; x <= actMaxX; ++x) {
          const std::size_t idx = static_cast<std::size_t>(y * w + x);
          if (active[idx]) {
            nnfDist[idx] = patchDistance5x5GradInt(
                qR.data(), qG.data(), qB.data(), qGx.data(), qGy.data(), w, x, y,
                nnfX[idx], nnfY[idx], std::numeric_limits<int>::max());
          }
        }
      }
    });

    // Coarse-to-fine work budget (Photoshop Content-Aware quality):
    // - Coarse levels (lvl >= 2): 4 EM passes, full ROI global search
    // - Mid level (lvl == 1): 3 EM passes, wide search window
    // - Finest level (lvl == 0): 3 EM passes with unbroken full-region propagation to lock 1:1 weave phase!
    const int emPasses = (lvl == 0) ? 3 : ((lvl == 1) ? 3 : 4);
    const int pmIters = (lvl == 0) ? 3 : ((lvl == 1) ? 3 : 4);
    const int maxSearchR =
        (lvl == 0) ? std::min(std::max(w, h), 48)
                   : ((lvl == 1) ? std::min(std::max(w, h), 64) : std::max(w, h));

    std::vector<float> patchWeight(totalPx, 0.0f);
    std::vector<float> nextR(holeList.size());
    std::vector<float> nextG(holeList.size());
    std::vector<float> nextB(holeList.size());

    for (int em = 0; em < emPasses; ++em) {
      if (em > 0) {
        refreshQuantized();
        parallelForRange(actMinY, actMaxY + 1, 24, [&](int yStart, int yEnd, int) {
          for (int y = yStart; y < yEnd; ++y) {
            for (int x = actMinX; x <= actMaxX; ++x) {
              const std::size_t idx = static_cast<std::size_t>(y * w + x);
              if (active[idx]) {
                nnfDist[idx] = patchDistance5x5GradInt(
                    qR.data(), qG.data(), qB.data(), qGx.data(), qGy.data(), w, x, y,
                    nnfX[idx], nnfY[idx], std::numeric_limits<int>::max());
              }
            }
          }
        });
      }

      // E-step: Unbroken full-region PatchMatch propagation (H + V + diagonal coherence) + random search
      for (int iter = 0; iter < pmIters; ++iter) {
        const bool forward = ((iter & 1) == 0);
        const int xStart = forward ? actMinX : actMaxX;
        const int xEnd = forward ? (actMaxX + 1) : (actMinX - 1);
        const int xStep = forward ? 1 : -1;
        const int yStart = forward ? actMinY : actMaxY;
        const int yEnd = forward ? (actMaxY + 1) : (actMinY - 1);
        const int yStep = forward ? 1 : -1;

        std::uint32_t rng = 0x85ebca6bu ^ static_cast<std::uint32_t>(
                                              lvl * 2246822519u + iter * 3266489917u + em * 97u);

        for (int y = yStart; y != yEnd; y += yStep) {
          for (int x = xStart; x != xEnd; x += xStep) {
            const std::size_t idx = static_cast<std::size_t>(y * w + x);
            if (!active[idx]) {
              continue;
            }
            int bestX = nnfX[idx];
            int bestY = nnfY[idx];
            int bestD = nnfDist[idx];

            auto tryCandidate = [&](int cx, int cy, bool coherentBonus) {
              if (cx < kPatchR || cy < kPatchR || cx >= w - kPatchR || cy >= h - kPatchR) {
                return;
              }
              if (!validCenters[static_cast<std::size_t>(cy * w + cx)]) {
                return;
              }
              const int thresh = coherentBonus ? (bestD + (bestD / 16) + 1) : bestD;
              const int d = patchDistance5x5GradInt(
                  qR.data(), qG.data(), qB.data(), qGx.data(), qGy.data(), w, x, y, cx, cy, thresh);
              if (coherentBonus ? (d * 100 < bestD * 96) : (d < bestD)) {
                bestD = d;
                bestX = cx;
                bestY = cy;
              }
            };

            // Horizontal, vertical, and diagonal propagation across the full active region
            const int nx = x - xStep;
            const int ny = y - yStep;
            const bool hasNx =
                (nx >= actMinX && nx <= actMaxX && active[static_cast<std::size_t>(y * w + nx)]);
            const bool hasNy =
                (ny >= actMinY && ny <= actMaxY && active[static_cast<std::size_t>(ny * w + x)]);
            if (hasNx) {
              const std::size_t nIdx = static_cast<std::size_t>(y * w + nx);
              tryCandidate(nnfX[nIdx] + xStep, nnfY[nIdx], true);
            }
            if (hasNy) {
              const std::size_t nIdx = static_cast<std::size_t>(ny * w + x);
              tryCandidate(nnfX[nIdx], nnfY[nIdx] + yStep, true);
            }
            if (hasNx && hasNy && active[static_cast<std::size_t>(ny * w + nx)]) {
              const std::size_t nIdx = static_cast<std::size_t>(ny * w + nx);
              tryCandidate(nnfX[nIdx] + xStep, nnfY[nIdx] + yStep, true);
            }

            // Shrinking random search window
            for (int sr = maxSearchR; sr >= 1; sr >>= 1) {
              const int span = sr * 2 + 1;
              const int rx =
                  bestX + static_cast<int>(xorshift32(rng) % static_cast<std::uint32_t>(span)) - sr;
              const int ry =
                  bestY + static_cast<int>(xorshift32(rng) % static_cast<std::uint32_t>(span)) - sr;
              tryCandidate(rx, ry, false);
            }

            nnfX[idx] = bestX;
            nnfY[idx] = bestY;
            nnfDist[idx] = bestD;
          }
        }
      }

      // Sharp cubic similarity weights favoring exact matches over mismatched patches
      const float invScale = (lvl == 0) ? (1.0f / 22000.0f) : (1.0f / 75000.0f);
      parallelForRange(actMinY, actMaxY + 1, 32, [&](int yStart, int yEnd, int) {
        for (int y = yStart; y < yEnd; ++y) {
          for (int x = actMinX; x <= actMaxX; ++x) {
            const std::size_t idx = static_cast<std::size_t>(y * w + x);
            if (active[idx]) {
              const float t = 1.0f + static_cast<float>(nnfDist[idx]) * invScale;
              patchWeight[idx] = 1.0f / (t * t * t);
            }
          }
        }
      });

      // M-step:
      // - On coarse levels (lvl > 0): weighted gather voting stabilizes global structure & tone.
      // - On full-res (lvl == 0): Coherent Shift-Cluster Consensus selects the dominant coherent
      //   source shift among the 25 covering anchors instead of averaging out-of-phase weaves,
      //   preserving 100% razor-sharp 1:1 antique silk weave & paper grain!
      const int holeCount = static_cast<int>(holeList.size());
      const bool useCoherentDominantShift = (lvl == 0);
      const bool finalCrispPass = (lvl == 0 && em == emPasses - 1);

      parallelForRange(0, holeCount, 1024, [&](int s, int e, int) {
        struct ShiftCluster {
          int sx = 0;
          int sy = 0;
          float w = 0.0f;
        };
        ShiftCluster clusters[25];

        for (int k = s; k < e; ++k) {
          const int tIdxInt = holeList[static_cast<std::size_t>(k)];
          const int tx = tIdxInt % w;
          const int ty = tIdxInt / w;

          const int ay0 = std::max(actMinY, ty - kPatchR);
          const int ay1 = std::min(actMaxY, ty + kPatchR);
          const int ax0 = std::max(actMinX, tx - kPatchR);
          const int ax1 = std::min(actMaxX, tx + kPatchR);

          if (useCoherentDominantShift) {
            int numClusters = 0;
            float avgR = 0.0f;
            float avgG = 0.0f;
            float avgB = 0.0f;
            float totalW = 0.0f;

            for (int ay = ay0; ay <= ay1; ++ay) {
              const int dy = ty - ay;
              const int aRow = ay * w;
              for (int ax = ax0; ax <= ax1; ++ax) {
                const std::size_t aIdx = static_cast<std::size_t>(aRow + ax);
                if (!active[aIdx]) {
                  continue;
                }
                const int dx = tx - ax;
                const int sx = nnfX[aIdx] + dx;
                const int sy = nnfY[aIdx] + dy;
                const float wt = patchWeight[aIdx];

                if (!finalCrispPass) {
                  const std::size_t sIdx = static_cast<std::size_t>(sy * w + sx);
                  avgR += roi.r[sIdx] * wt;
                  avgG += roi.g[sIdx] * wt;
                  avgB += roi.b[sIdx] * wt;
                  totalW += wt;
                }

                // Exact integer source coordinate consensus (anchors agreeing on the exact shift!)
                int found = -1;
                for (int c = 0; c < numClusters; ++c) {
                  if (clusters[c].sx == sx && clusters[c].sy == sy) {
                    found = c;
                    break;
                  }
                }
                if (found >= 0) {
                  clusters[found].w += wt;
                } else if (numClusters < 25) {
                  clusters[numClusters++] = {sx, sy, wt};
                }
              }
            }

            if (numClusters > 0) {
              int bestC = 0;
              for (int c = 1; c < numClusters; ++c) {
                if (clusters[c].w > clusters[bestC].w) {
                  bestC = c;
                }
              }
              const std::size_t winIdx =
                  static_cast<std::size_t>(clusters[bestC].sy * w + clusters[bestC].sx);
              if (finalCrispPass || totalW <= 0.0f) {
                // 100% unblurred 1:1 original texture pixel from the dominant coherent patch!
                nextR[static_cast<std::size_t>(k)] = roi.r[winIdx];
                nextG[static_cast<std::size_t>(k)] = roi.g[winIdx];
                nextB[static_cast<std::size_t>(k)] = roi.b[winIdx];
              } else {
                // Intermediate pass: 85% dominant coherent texture + 15% soft guide for smooth convergence
                const float invW = 1.0f / totalW;
                nextR[static_cast<std::size_t>(k)] = 0.85f * roi.r[winIdx] + 0.15f * (avgR * invW);
                nextG[static_cast<std::size_t>(k)] = 0.85f * roi.g[winIdx] + 0.15f * (avgG * invW);
                nextB[static_cast<std::size_t>(k)] = 0.85f * roi.b[winIdx] + 0.15f * (avgB * invW);
              }
            } else {
              const std::size_t tIdx = static_cast<std::size_t>(tIdxInt);
              nextR[static_cast<std::size_t>(k)] = roi.r[tIdx];
              nextG[static_cast<std::size_t>(k)] = roi.g[tIdx];
              nextB[static_cast<std::size_t>(k)] = roi.b[tIdx];
            }
          } else {
            float sumR = 0.0f;
            float sumG = 0.0f;
            float sumB = 0.0f;
            float sumW = 0.0f;

            for (int ay = ay0; ay <= ay1; ++ay) {
              const int dy = ty - ay;
              const int aRow = ay * w;
              for (int ax = ax0; ax <= ax1; ++ax) {
                const std::size_t aIdx = static_cast<std::size_t>(aRow + ax);
                if (!active[aIdx]) {
                  continue;
                }
                const int dx = tx - ax;
                const int sx = nnfX[aIdx] + dx;
                const int sy = nnfY[aIdx] + dy;
                const std::size_t sIdx = static_cast<std::size_t>(sy * w + sx);
                const float wt = patchWeight[aIdx];
                sumR += roi.r[sIdx] * wt;
                sumG += roi.g[sIdx] * wt;
                sumB += roi.b[sIdx] * wt;
                sumW += wt;
              }
            }

            if (sumW > 0.0f) {
              const float invW = 1.0f / sumW;
              nextR[static_cast<std::size_t>(k)] = sumR * invW;
              nextG[static_cast<std::size_t>(k)] = sumG * invW;
              nextB[static_cast<std::size_t>(k)] = sumB * invW;
            } else {
              const std::size_t tIdx = static_cast<std::size_t>(tIdxInt);
              nextR[static_cast<std::size_t>(k)] = roi.r[tIdx];
              nextG[static_cast<std::size_t>(k)] = roi.g[tIdx];
              nextB[static_cast<std::size_t>(k)] = roi.b[tIdx];
            }
          }
        }
      });

      for (int k = 0; k < holeCount; ++k) {
        const std::size_t tIdx = static_cast<std::size_t>(holeList[static_cast<std::size_t>(k)]);
        roi.r[tIdx] = nextR[static_cast<std::size_t>(k)];
        roi.g[tIdx] = nextG[static_cast<std::size_t>(k)];
        roi.b[tIdx] = nextB[static_cast<std::size_t>(k)];
      }
    }

    prevNnfX = std::move(nnfX);
    prevNnfY = std::move(nnfY);
    prevW = w;
    prevH = h;
  }

  baseRoi = std::move(pyramid[0]);
}

// Mode 2: Proximity Match — searches for the single best nearby non-overlapping coherent patch offset.
bool runProximityMatch(RoiRgb& roi) {
  const int w = roi.w;
  const int h = roi.h;

  int hMinX = w;
  int hMaxX = -1;
  int hMinY = h;
  int hMaxY = -1;
  std::vector<int> holePixels;
  std::vector<int> ringPixels;

  std::vector<std::uint8_t> ringMask(static_cast<std::size_t>(w) * h, 0);
  for (int y = 0; y < h; ++y) {
    for (int x = 0; x < w; ++x) {
      const std::size_t idx = static_cast<std::size_t>(y * w + x);
      if (roi.hole[idx]) {
        holePixels.push_back(y * w + x);
        hMinX = std::min(hMinX, x);
        hMaxX = std::max(hMaxX, x);
        hMinY = std::min(hMinY, y);
        hMaxY = std::max(hMaxY, y);
      }
    }
  }
  if (holePixels.empty()) {
    return true;
  }

  constexpr int kRing = 4;
  for (int idx : holePixels) {
    const int x = idx % w;
    const int y = idx / w;
    for (int dy = -kRing; dy <= kRing; ++dy) {
      const int ny = y + dy;
      if (ny < 0 || ny >= h) continue;
      for (int dx = -kRing; dx <= kRing; ++dx) {
        const int nx = x + dx;
        if (nx < 0 || nx >= w) continue;
        const std::size_t nIdx = static_cast<std::size_t>(ny * w + nx);
        if (!roi.hole[nIdx] && roi.validSrc[nIdx] && !ringMask[nIdx]) {
          ringMask[nIdx] = 1;
          ringPixels.push_back(ny * w + nx);
        }
      }
    }
  }
  if (ringPixels.empty()) {
    return false;
  }

  const int ringStride = std::max(1, static_cast<int>(ringPixels.size()) / 180);
  const int holeStride = std::max(1, static_cast<int>(holePixels.size()) / 240);

  const int minDx = -hMinX;
  const int maxDx = (w - 1) - hMaxX;
  const int minDy = -hMinY;
  const int maxDy = (h - 1) - hMaxY;
  if (minDx > maxDx || minDy > maxDy) {
    return false;
  }

  auto isOffsetValid = [&](int dx, int dy, bool exact) -> bool {
    const int stride = exact ? 1 : holeStride;
    for (std::size_t i = 0; i < holePixels.size(); i += static_cast<std::size_t>(stride)) {
      const int idx = holePixels[i];
      const int sx = (idx % w) + dx;
      const int sy = (idx / w) + dy;
      if (sx < 0 || sy < 0 || sx >= w || sy >= h) {
        return false;
      }
      const std::size_t sIdx = static_cast<std::size_t>(sy * w + sx);
      if (roi.hole[sIdx] || !roi.validSrc[sIdx]) {
        return false;
      }
    }
    return true;
  };

  auto scoreOffset = [&](int dx, int dy, bool exact) -> float {
    const int stride = exact ? 1 : ringStride;
    float sumErr = 0.0f;
    int cnt = 0;
    for (std::size_t i = 0; i < ringPixels.size(); i += static_cast<std::size_t>(stride)) {
      const int idx = ringPixels[i];
      const int sx = (idx % w) + dx;
      const int sy = (idx / w) + dy;
      if (sx < 0 || sy < 0 || sx >= w || sy >= h) {
        continue;
      }
      const std::size_t sIdx = static_cast<std::size_t>(sy * w + sx);
      if (roi.hole[sIdx] || !roi.validSrc[sIdx]) {
        continue;
      }
      const std::size_t u = static_cast<std::size_t>(idx);
      const float dr = roi.r[u] - roi.r[sIdx];
      const float dg = roi.g[u] - roi.g[sIdx];
      const float db = roi.b[u] - roi.b[sIdx];
      sumErr += 0.30f * dr * dr + 0.59f * dg * dg + 0.11f * db * db;
      ++cnt;
    }
    if (cnt == 0) {
      return std::numeric_limits<float>::max();
    }
    const float distPenalty = 0.015f * static_cast<float>(dx * dx + dy * dy);
    return (sumErr / static_cast<float>(cnt)) + distPenalty;
  };

  const int coarseStep = std::max(2, std::min(6, std::max(hMaxX - hMinX, hMaxY - hMinY) / 14));
  std::vector<int> dyValues;
  for (int dy = minDy; dy <= maxDy; dy += coarseStep) {
    dyValues.push_back(dy);
  }

  struct BestCand {
    bool found = false;
    int dx = 0;
    int dy = 0;
    float score = std::numeric_limits<float>::max();
  };
  std::vector<BestCand> threadBest(static_cast<std::size_t>(workerThreadCount()));

  parallelForRange(0, static_cast<int>(dyValues.size()), 6, [&](int s, int e, int tid) {
    BestCand local;
    for (int i = s; i < e; ++i) {
      const int dy = dyValues[static_cast<std::size_t>(i)];
      for (int dx = minDx; dx <= maxDx; dx += coarseStep) {
        if (dx == 0 && dy == 0) continue;
        if (!isOffsetValid(dx, dy, false)) continue;
        const float sc = scoreOffset(dx, dy, false);
        if (sc < local.score) {
          local.score = sc;
          local.dx = dx;
          local.dy = dy;
          local.found = true;
        }
      }
    }
    threadBest[static_cast<std::size_t>(tid)] = local;
  });

  BestCand best;
  for (const auto& c : threadBest) {
    if (c.found && c.score < best.score) {
      best = c;
    }
  }
  if (!best.found) {
    return false;
  }

  // Fine 1px refinement around best coarse offset
  BestCand refined;
  for (int dy = std::max(minDy, best.dy - coarseStep); dy <= std::min(maxDy, best.dy + coarseStep);
       ++dy) {
    for (int dx = std::max(minDx, best.dx - coarseStep);
         dx <= std::min(maxDx, best.dx + coarseStep);
         ++dx) {
      if (!isOffsetValid(dx, dy, true)) continue;
      const float sc = scoreOffset(dx, dy, true);
      if (sc < refined.score) {
        refined.score = sc;
        refined.dx = dx;
        refined.dy = dy;
        refined.found = true;
      }
    }
  }
  if (!refined.found) {
    return false;
  }

  for (int idx : holePixels) {
    const int sx = (idx % w) + refined.dx;
    const int sy = (idx / w) + refined.dy;
    const std::size_t dstU = static_cast<std::size_t>(idx);
    const std::size_t srcU = static_cast<std::size_t>(sy * w + sx);
    roi.r[dstU] = roi.r[srcU];
    roi.g[dstU] = roi.g[srcU];
    roi.b[dstU] = roi.b[srcU];
  }
  return true;
}

// Mode 3: Create Texture — multigrid harmonic base + synthesized local high-frequency grain residual.
void runCreateTexture(RoiRgb& roi) {
  const int w = roi.w;
  const int h = roi.h;

  solveHarmonicMultigrid(roi);

  const std::size_t totalPx = static_cast<std::size_t>(w) * h;
  std::vector<float> resR(totalPx, 0.0f);
  std::vector<float> resG(totalPx, 0.0f);
  std::vector<float> resB(totalPx, 0.0f);
  std::vector<int> grainCenters;

  constexpr int kBlurR = 2;
  for (int y = kBlurR; y < h - kBlurR; ++y) {
    for (int x = kBlurR; x < w - kBlurR; ++x) {
      const std::size_t idx = static_cast<std::size_t>(y * w + x);
      if (roi.hole[idx] || !roi.validSrc[idx]) {
        continue;
      }
      float sr = 0.0f;
      float sg = 0.0f;
      float sb = 0.0f;
      int cnt = 0;
      for (int dy = -kBlurR; dy <= kBlurR; ++dy) {
        for (int dx = -kBlurR; dx <= kBlurR; ++dx) {
          const std::size_t nIdx = static_cast<std::size_t>((y + dy) * w + (x + dx));
          if (!roi.hole[nIdx] && roi.validSrc[nIdx]) {
            sr += roi.r[nIdx];
            sg += roi.g[nIdx];
            sb += roi.b[nIdx];
            ++cnt;
          }
        }
      }
      if (cnt == 25) {
        constexpr float kInv25 = 1.0f / 25.0f;
        resR[idx] = roi.r[idx] - sr * kInv25;
        resG[idx] = roi.g[idx] - sg * kInv25;
        resB[idx] = roi.b[idx] - sb * kInv25;
        grainCenters.push_back(y * w + x);
      }
    }
  }
  if (grainCenters.empty()) {
    return;
  }

  constexpr int kTileR = 5;
  constexpr int kTileStep = 6;
  std::vector<float> accR(totalPx, 0.0f);
  std::vector<float> accG(totalPx, 0.0f);
  std::vector<float> accB(totalPx, 0.0f);
  std::vector<float> accW(totalPx, 0.0f);

  std::uint32_t rng = 0x517cc1b7u;
  for (int cy = 0; cy < h; cy += kTileStep) {
    for (int cx = 0; cx < w; cx += kTileStep) {
      bool hitsHole = false;
      for (int dy = -kTileR; dy <= kTileR && !hitsHole; ++dy) {
        const int ty = cy + dy;
        if (ty < 0 || ty >= h) continue;
        for (int dx = -kTileR; dx <= kTileR; ++dx) {
          const int tx = cx + dx;
          if (tx >= 0 && tx < w && roi.hole[static_cast<std::size_t>(ty * w + tx)]) {
            hitsHole = true;
            break;
          }
        }
      }
      if (!hitsHole) {
        continue;
      }

      const int pick = grainCenters[xorshift32(rng) % grainCenters.size()];
      const int sx = clampInt(pick % w, kTileR, w - 1 - kTileR);
      const int sy = clampInt(pick / w, kTileR, h - 1 - kTileR);

      for (int dy = -kTileR; dy <= kTileR; ++dy) {
        const int ty = cy + dy;
        if (ty < 0 || ty >= h) continue;
        const float wy = 1.0f - std::abs(dy) / static_cast<float>(kTileR + 1);
        for (int dx = -kTileR; dx <= kTileR; ++dx) {
          const int tx = cx + dx;
          if (tx < 0 || tx >= w) continue;
          const std::size_t tIdx = static_cast<std::size_t>(ty * w + tx);
          if (!roi.hole[tIdx]) continue;
          const std::size_t sIdx = static_cast<std::size_t>((sy + dy) * w + (sx + dx));
          if (roi.hole[sIdx]) continue;
          const float wx = 1.0f - std::abs(dx) / static_cast<float>(kTileR + 1);
          const float wt = wx * wy;
          accR[tIdx] += resR[sIdx] * wt;
          accG[tIdx] += resG[sIdx] * wt;
          accB[tIdx] += resB[sIdx] * wt;
          accW[tIdx] += wt;
        }
      }
    }
  }

  for (std::size_t i = 0; i < totalPx; ++i) {
    if (roi.hole[i] && accW[i] > 0.0f) {
      const float invW = 1.0f / accW[i];
      roi.r[i] = std::clamp(roi.r[i] + accR[i] * invW, 0.0f, 255.0f);
      roi.g[i] = std::clamp(roi.g[i] + accG[i] * invW, 0.0f, 255.0f);
      roi.b[i] = std::clamp(roi.b[i] + accB[i] * invW, 0.0f, 255.0f);
    }
  }
}

// Single-level Parallel Red-Black SOR Poisson solver given an initial guess in `solR/G/B`.
void solvePoissonLevel(
    const RoiRgb& guidance,
    const std::vector<float>& origR,
    const std::vector<float>& origG,
    const std::vector<float>& origB,
    std::vector<float>& solR,
    std::vector<float>& solG,
    std::vector<float>& solB,
    int sorIters,
    float omega) {
  const int w = guidance.w;
  const int h = guidance.h;
  const std::size_t n = static_cast<std::size_t>(w) * h;

  std::vector<int> redPixels;
  std::vector<int> blackPixels;
  std::vector<float> rhsR(n, 0.0f);
  std::vector<float> rhsG(n, 0.0f);
  std::vector<float> rhsB(n, 0.0f);
  std::vector<float> invDeg(n, 0.25f);

  for (int y = 0; y < h; ++y) {
    for (int x = 0; x < w; ++x) {
      const int idx = y * w + x;
      const std::size_t u = static_cast<std::size_t>(idx);
      if (!guidance.hole[u]) {
        solR[u] = origR[u];
        solG[u] = origG[u];
        solB[u] = origB[u];
        continue;
      }

      float br = 0.0f;
      float bg = 0.0f;
      float bb = 0.0f;
      int d = 0;

      auto addNeighbor = [&](int nx, int ny) {
        const std::size_t nu = static_cast<std::size_t>(ny * w + nx);
        ++d;
        if (guidance.hole[nu]) {
          br += (guidance.r[u] - guidance.r[nu]);
          bg += (guidance.g[u] - guidance.g[nu]);
          bb += (guidance.b[u] - guidance.b[nu]);
        } else {
          br += origR[nu];
          bg += origG[nu];
          bb += origB[nu];
        }
      };

      if (x > 0) addNeighbor(x - 1, y);
      if (x + 1 < w) addNeighbor(x + 1, y);
      if (y > 0) addNeighbor(x, y - 1);
      if (y + 1 < h) addNeighbor(x, y + 1);

      invDeg[u] = (d > 0) ? (1.0f / static_cast<float>(d)) : 0.25f;
      rhsR[u] = br;
      rhsG[u] = bg;
      rhsB[u] = bb;

      if (((x + y) & 1) == 0) {
        redPixels.push_back(idx);
      } else {
        blackPixels.push_back(idx);
      }
    }
  }

  if (redPixels.empty() && blackPixels.empty()) {
    return;
  }

  auto relaxSubset = [&](const std::vector<int>& subset) {
    const int count = static_cast<int>(subset.size());
    parallelForRange(0, count, 2048, [&](int s, int e, int) {
      for (int k = s; k < e; ++k) {
        const int idx = subset[static_cast<std::size_t>(k)];
        const int x = idx % w;
        const int y = idx / w;
        const std::size_t u = static_cast<std::size_t>(idx);

        float sr = rhsR[u];
        float sg = rhsG[u];
        float sb = rhsB[u];

        if (x > 0 && guidance.hole[u - 1]) {
          sr += solR[u - 1];
          sg += solG[u - 1];
          sb += solB[u - 1];
        }
        if (x + 1 < w && guidance.hole[u + 1]) {
          sr += solR[u + 1];
          sg += solG[u + 1];
          sb += solB[u + 1];
        }
        if (y > 0) {
          const std::size_t nu = u - static_cast<std::size_t>(w);
          if (guidance.hole[nu]) {
            sr += solR[nu];
            sg += solG[nu];
            sb += solB[nu];
          }
        }
        if (y + 1 < h) {
          const std::size_t nu = u + static_cast<std::size_t>(w);
          if (guidance.hole[nu]) {
            sr += solR[nu];
            sg += solG[nu];
            sb += solB[nu];
          }
        }

        const float invD = invDeg[u];
        solR[u] += omega * (sr * invD - solR[u]);
        solG[u] += omega * (sg * invD - solG[u]);
        solB[u] += omega * (sb * invD - solB[u]);
      }
    });
  };

  for (int iter = 0; iter < sorIters; ++iter) {
    relaxSubset(redPixels);
    relaxSubset(blackPixels);
  }
}

// Coarse-to-Fine Multigrid Parallel Poisson Seamless Blending (Pérez et al. SIGGRAPH 2003):
// Low-frequency illumination converges on 1/4 & 1/2 grids in <1 ms; full-res only needs ~22 SOR passes!
void applyPoissonSeamlessBlendMultigrid(
    RoiRgb& synthesized,
    const std::vector<float>& origR,
    const std::vector<float>& origG,
    const std::vector<float>& origB) {
  int holeCount = 0;
  for (std::uint8_t h : synthesized.hole) {
    holeCount += h;
  }
  if (holeCount == 0) {
    return;
  }

  // Build coarse pyramid for both guidance (synthesized) and boundary (orig)
  struct PoissonLevel {
    RoiRgb guidance;
    std::vector<float> origR;
    std::vector<float> origG;
    std::vector<float> origB;
  };

  auto downsampleOrig2x = [](const RoiRgb& refSrc,
                             const std::vector<float>& oR,
                             const std::vector<float>& oG,
                             const std::vector<float>& oB,
                             std::vector<float>& dR,
                             std::vector<float>& dG,
                             std::vector<float>& dB) {
    const int dw = std::max(1, (refSrc.w + 1) / 2);
    const int dh = std::max(1, (refSrc.h + 1) / 2);
    const std::size_t dn = static_cast<std::size_t>(dw) * dh;
    dR.assign(dn, 0.0f);
    dG.assign(dn, 0.0f);
    dB.assign(dn, 0.0f);
    for (int y = 0; y < dh; ++y) {
      const int sy0 = y * 2;
      const int sy1 = std::min(refSrc.h - 1, sy0 + 1);
      for (int x = 0; x < dw; ++x) {
        const int sx0 = x * 2;
        const int sx1 = std::min(refSrc.w - 1, sx0 + 1);
        const std::size_t c00 = static_cast<std::size_t>(sy0 * refSrc.w + sx0);
        const std::size_t c10 = static_cast<std::size_t>(sy0 * refSrc.w + sx1);
        const std::size_t c01 = static_cast<std::size_t>(sy1 * refSrc.w + sx0);
        const std::size_t c11 = static_cast<std::size_t>(sy1 * refSrc.w + sx1);
        float sr = 0.0f;
        float sg = 0.0f;
        float sb = 0.0f;
        int cnt = 0;
        for (std::size_t c : {c00, c10, c01, c11}) {
          if (!refSrc.hole[c]) {
            sr += oR[c];
            sg += oG[c];
            sb += oB[c];
            ++cnt;
          }
        }
        if (cnt == 0) {
          sr = oR[c00] + oR[c10] + oR[c01] + oR[c11];
          sg = oG[c00] + oG[c10] + oG[c01] + oG[c11];
          sb = oB[c00] + oB[c10] + oB[c01] + oB[c11];
          cnt = 4;
        }
        const std::size_t dIdx = static_cast<std::size_t>(y * dw + x);
        const float inv = 1.0f / static_cast<float>(cnt);
        dR[dIdx] = sr * inv;
        dG[dIdx] = sg * inv;
        dB[dIdx] = sb * inv;
      }
    }
  };

  std::vector<PoissonLevel> levels;
  levels.push_back({synthesized, origR, origG, origB});

  const int maxLevels = (holeCount >= 600) ? 4 : 1;
  while (static_cast<int>(levels.size()) < maxLevels &&
         std::min(levels.back().guidance.w, levels.back().guidance.h) >= 24) {
    const auto& prev = levels.back();
    PoissonLevel next;
    next.guidance = downsampleRoi2x(prev.guidance);
    downsampleOrig2x(prev.guidance, prev.origR, prev.origG, prev.origB, next.origR, next.origG, next.origB);
    levels.push_back(std::move(next));
  }

  std::vector<float> solR;
  std::vector<float> solG;
  std::vector<float> solB;

  for (int lvl = static_cast<int>(levels.size()) - 1; lvl >= 0; --lvl) {
    const auto& cur = levels[static_cast<std::size_t>(lvl)];
    const int w = cur.guidance.w;
    const int h = cur.guidance.h;
    const std::size_t n = static_cast<std::size_t>(w) * h;

    if (lvl == static_cast<int>(levels.size()) - 1) {
      solR = cur.guidance.r;
      solG = cur.guidance.g;
      solB = cur.guidance.b;
    } else {
      // Upsample coarse solution offset (sol_coarse - guidance_coarse) + guidance_fine!
      // Preserves 100% of fine-level high-frequency texture immediately before smoothing!
      const auto& coarse = levels[static_cast<std::size_t>(lvl + 1)];
      const int cw = coarse.guidance.w;
      const int ch = coarse.guidance.h;

      std::vector<float> diffR(static_cast<std::size_t>(cw) * ch, 0.0f);
      std::vector<float> diffG(static_cast<std::size_t>(cw) * ch, 0.0f);
      std::vector<float> diffB(static_cast<std::size_t>(cw) * ch, 0.0f);
      for (std::size_t i = 0; i < diffR.size(); ++i) {
        if (coarse.guidance.hole[i]) {
          diffR[i] = solR[i] - coarse.guidance.r[i];
          diffG[i] = solG[i] - coarse.guidance.g[i];
          diffB[i] = solB[i] - coarse.guidance.b[i];
        }
      }

      std::vector<float> fineR = cur.guidance.r;
      std::vector<float> fineG = cur.guidance.g;
      std::vector<float> fineB = cur.guidance.b;

      parallelForRange(0, h, 32, [&](int yStart, int yEnd, int) {
        for (int y = yStart; y < yEnd; ++y) {
          const float cy = (y + 0.5f) * 0.5f - 0.5f;
          const int y0 = clampInt(static_cast<int>(std::floor(cy)), 0, ch - 1);
          const int y1 = std::min(ch - 1, y0 + 1);
          const float wy = std::clamp(cy - y0, 0.0f, 1.0f);
          const float invWy = 1.0f - wy;

          for (int x = 0; x < w; ++x) {
            const std::size_t fIdx = static_cast<std::size_t>(y * w + x);
            if (!cur.guidance.hole[fIdx]) {
              continue;
            }
            const float cx = (x + 0.5f) * 0.5f - 0.5f;
            const int x0 = clampInt(static_cast<int>(std::floor(cx)), 0, cw - 1);
            const int x1 = std::min(cw - 1, x0 + 1);
            const float wx = std::clamp(cx - x0, 0.0f, 1.0f);
            const float invWx = 1.0f - wx;

            const std::size_t i00 = static_cast<std::size_t>(y0 * cw + x0);
            const std::size_t i10 = static_cast<std::size_t>(y0 * cw + x1);
            const std::size_t i01 = static_cast<std::size_t>(y1 * cw + x0);
            const std::size_t i11 = static_cast<std::size_t>(y1 * cw + x1);

            const float dR = (diffR[i00] * invWx + diffR[i10] * wx) * invWy +
                             (diffR[i01] * invWx + diffR[i11] * wx) * wy;
            const float dG = (diffG[i00] * invWx + diffG[i10] * wx) * invWy +
                             (diffG[i01] * invWx + diffG[i11] * wx) * wy;
            const float dB = (diffB[i00] * invWx + diffB[i10] * wx) * invWy +
                             (diffB[i01] * invWx + diffB[i11] * wx) * wy;
            fineR[fIdx] += dR;
            fineG[fIdx] += dG;
            fineB[fIdx] += dB;
          }
        }
      });

      solR = std::move(fineR);
      solG = std::move(fineG);
      solB = std::move(fineB);
    }

    const bool isCoarsest = (lvl == static_cast<int>(levels.size()) - 1);
    const int iters = isCoarsest ? 55 : ((lvl == 0) ? 24 : 28);
    const float omega = isCoarsest ? 1.72f : 1.65f;
    solvePoissonLevel(cur.guidance, cur.origR, cur.origG, cur.origB, solR, solG, solB, iters, omega);
    (void)n;
  }

  for (std::size_t i = 0; i < synthesized.hole.size(); ++i) {
    if (synthesized.hole[i]) {
      synthesized.r[i] = std::clamp(solR[i], 0.0f, 255.0f);
      synthesized.g[i] = std::clamp(solG[i], 0.0f, 255.0f);
      synthesized.b[i] = std::clamp(solB[i], 0.0f, 255.0f);
    }
  }
}

}  // namespace

void SpotHealingEngine::setOptions(const SpotHealingUiOptions& options) {
  options_ = options;
  options_.sizePx = clampCloneBrushSize(options_.sizePx);
  options_.hardness = std::clamp(options_.hardness, 0, 100);
}

void SpotHealingEngine::beginStroke(
    const QImage& targetBase,
    const QImage& sourceImage,
    const QPointF& startPoint,
    const QImage& selectionMask) {
  if (targetBase.isNull() || sourceImage.isNull()) {
    return;
  }
  targetBase_ = ensurePremultipliedArgb32(targetBase);
  sourceImage_ = ensurePremultipliedArgb32(sourceImage);
  canvasWidth_ = sourceImage_.width();
  canvasHeight_ = sourceImage_.height();
  targetReader_ = {};
  sourceReader_ = {};
  selectionMaskObj_.reset();
  if (!selectionMask.isNull() && selectionMask.size() == targetBase_.size()) {
    selectionMask_ = (selectionMask.format() == QImage::Format_Grayscale8)
                         ? selectionMask
                         : selectionMask.convertToFormat(QImage::Format_Grayscale8);
  } else {
    selectionMask_ = {};
  }
  strokePoints_.clear();
  strokePoints_.push_back(startPoint);
  strokeActive_ = true;
}

void SpotHealingEngine::beginStrokeTiled(
    int canvasWidth,
    int canvasHeight,
    PixelRegionReader targetReader,
    PixelRegionReader sourceReader,
    const QPointF& startPoint,
    std::shared_ptr<const SelectionMask> selectionMask) {
  if (canvasWidth <= 0 || canvasHeight <= 0 || !targetReader || !sourceReader) {
    return;
  }
  targetBase_ = {};
  sourceImage_ = {};
  selectionMask_ = {};
  canvasWidth_ = canvasWidth;
  canvasHeight_ = canvasHeight;
  targetReader_ = std::move(targetReader);
  sourceReader_ = std::move(sourceReader);
  selectionMaskObj_ = std::move(selectionMask);
  strokePoints_.clear();
  strokePoints_.push_back(startPoint);
  strokeActive_ = true;
}

void SpotHealingEngine::continueStroke(const QPointF& nextPoint) {
  if (!strokeActive_) {
    return;
  }
  if (strokePoints_.empty() ||
      std::hypot(
          nextPoint.x() - strokePoints_.back().x(), nextPoint.y() - strokePoints_.back().y()) >=
          0.75) {
    strokePoints_.push_back(nextPoint);
  }
}

void SpotHealingEngine::cancelStroke() {
  strokeActive_ = false;
  canvasWidth_ = 0;
  canvasHeight_ = 0;
  targetBase_ = {};
  sourceImage_ = {};
  selectionMask_ = {};
  targetReader_ = {};
  sourceReader_ = {};
  selectionMaskObj_.reset();
  strokePoints_.clear();
}

CloneStrokePatch SpotHealingEngine::endStrokeAndHeal(const ProgressCallback& onProgress) {
  auto report = [&](const QString& stage, double fraction) {
    if (onProgress) {
      onProgress(stage, fraction);
    }
  };
  const bool hasInMemory = (!targetBase_.isNull() && !sourceImage_.isNull());
  const bool hasTiled = (canvasWidth_ > 0 && canvasHeight_ > 0 && targetReader_ && sourceReader_);
  if (!strokeActive_ || strokePoints_.empty() || (!hasInMemory && !hasTiled)) {
    cancelStroke();
    return {};
  }

  report(QStringLiteral("正在准备修复区域..."), 0.08);

  const int imgW = hasInMemory ? sourceImage_.width() : canvasWidth_;
  const int imgH = hasInMemory ? sourceImage_.height() : canvasHeight_;
  const QImage targetBase = std::move(targetBase_);
  const QImage sourceImage = std::move(sourceImage_);
  const QImage selectionMask = std::move(selectionMask_);
  const PixelRegionReader targetReader = std::move(targetReader_);
  const PixelRegionReader sourceReader = std::move(sourceReader_);
  const std::shared_ptr<const SelectionMask> selectionMaskObj = std::move(selectionMaskObj_);
  const std::vector<QPointF> points = std::move(strokePoints_);
  strokeActive_ = false;
  canvasWidth_ = 0;
  canvasHeight_ = 0;
  strokePoints_.clear();

  const double radius = options_.sizePx * 0.5;
  const int padBrush = static_cast<int>(std::ceil(radius)) + 2;

  double minX = points[0].x();
  double maxX = points[0].x();
  double minY = points[0].y();
  double maxY = points[0].y();
  for (const QPointF& pt : points) {
    minX = std::min(minX, pt.x());
    maxX = std::max(maxX, pt.x());
    minY = std::min(minY, pt.y());
    maxY = std::max(maxY, pt.y());
  }

  const QRect strokeRect = QRect(
                               static_cast<int>(std::floor(minX)) - padBrush,
                               static_cast<int>(std::floor(minY)) - padBrush,
                               static_cast<int>(std::ceil(maxX - minX)) + 2 * padBrush + 2,
                               static_cast<int>(std::ceil(maxY - minY)) + 2 * padBrush + 2)
                               .intersected(QRect(0, 0, imgW, imgH));
  if (strokeRect.isEmpty()) {
    return {};
  }

  // Compact context ROI around the stroke (44..120px provides >100k clean texture samples without bloat)
  const int span = std::max(strokeRect.width(), strokeRect.height());
  const int contextMargin = std::clamp(span, 44, 120);
  const QRect roiRect =
      strokeRect.adjusted(-contextMargin, -contextMargin, contextMargin, contextMargin)
          .intersected(QRect(0, 0, imgW, imgH));

  const int rw = roiRect.width();
  const int rh = roiRect.height();
  report(QStringLiteral("正在生成笔迹蒙版..."), 0.16);
  const std::vector<float> softMask = rasterizeStrokeSoftMask(
      roiRect, points, options_.sizePx, options_.hardness, selectionMask, selectionMaskObj.get());

  QImage roiSourceTile;
  if (!hasInMemory) {
    report(QStringLiteral("正在从大图读取局部瓦片..."), 0.24);
    roiSourceTile = ensurePremultipliedArgb32(sourceReader(roiRect));
    if (roiSourceTile.isNull() || roiSourceTile.width() != rw || roiSourceTile.height() != rh) {
      return {};
    }
  }

  RoiRgb roi;
  roi.w = rw;
  roi.h = rh;
  const std::size_t n = static_cast<std::size_t>(rw) * rh;
  roi.r.resize(n);
  roi.g.resize(n);
  roi.b.resize(n);
  roi.hole.assign(n, 0);
  roi.validSrc.assign(n, 0);

  int dirtyMinX = rw;
  int dirtyMinY = rh;
  int dirtyMaxX = -1;
  int dirtyMaxY = -1;

  for (int y = 0; y < rh; ++y) {
    const auto* srcRow =
        hasInMemory
            ? (reinterpret_cast<const QRgb*>(sourceImage.constScanLine(roiRect.top() + y)) +
               roiRect.left())
            : reinterpret_cast<const QRgb*>(roiSourceTile.constScanLine(y));
    for (int x = 0; x < rw; ++x) {
      const std::size_t idx = static_cast<std::size_t>(y * rw + x);
      const QRgb px = srcRow[x];
      const int a = qAlpha(px);
      if (a > 0) {
        const float invA = 255.0f / static_cast<float>(a);
        roi.r[idx] = std::min(255.0f, qRed(px) * invA);
        roi.g[idx] = std::min(255.0f, qGreen(px) * invA);
        roi.b[idx] = std::min(255.0f, qBlue(px) * invA);
      } else {
        roi.r[idx] = 0.0f;
        roi.g[idx] = 0.0f;
        roi.b[idx] = 0.0f;
      }

      if (softMask[idx] >= 0.02f) {
        roi.hole[idx] = 1;
        dirtyMinX = std::min(dirtyMinX, x);
        dirtyMaxX = std::max(dirtyMaxX, x);
        dirtyMinY = std::min(dirtyMinY, y);
        dirtyMaxY = std::max(dirtyMaxY, y);
      } else if (a >= 128) {
        roi.validSrc[idx] = 1;
      }
    }
  }

  if (dirtyMaxX < dirtyMinX || dirtyMaxY < dirtyMinY) {
    return {};
  }

  const std::vector<float> origR = roi.r;
  const std::vector<float> origG = roi.g;
  const std::vector<float> origB = roi.b;

  switch (options_.type) {
    case SpotHealingType::ContentAware:
      report(QStringLiteral("正在执行内容识别纹理匹配..."), 0.36);
      runMultiScalePatchMatch(roi);
      break;
    case SpotHealingType::ProximityMatch:
      report(QStringLiteral("正在搜索近似纹理区域..."), 0.36);
      if (!runProximityMatch(roi)) {
        runMultiScalePatchMatch(roi);
      }
      break;
    case SpotHealingType::CreateTexture:
      report(QStringLiteral("正在合成局部纹理..."), 0.36);
      runCreateTexture(roi);
      break;
  }

  report(QStringLiteral("正在执行泊松无缝融合..."), 0.72);
  applyPoissonSeamlessBlendMultigrid(roi, origR, origG, origB);

  const QRect dirtyRoi(dirtyMinX, dirtyMinY, dirtyMaxX - dirtyMinX + 1, dirtyMaxY - dirtyMinY + 1);
  const QRect dirtyImg = dirtyRoi.translated(roiRect.topLeft());

  report(QStringLiteral("正在合成修复结果..."), 0.90);
  QImage dirtyBaseTile;
  if (!hasInMemory) {
    dirtyBaseTile = ensurePremultipliedArgb32(targetReader(dirtyImg));
    if (dirtyBaseTile.isNull() || dirtyBaseTile.size() != dirtyImg.size()) {
      return {};
    }
  }

  QImage patched(dirtyImg.size(), QImage::Format_ARGB32_Premultiplied);
  for (int row = 0; row < dirtyImg.height(); ++row) {
    const int ry = dirtyRoi.top() + row;
    const auto* baseRow =
        hasInMemory
            ? (reinterpret_cast<const QRgb*>(targetBase.constScanLine(dirtyImg.top() + row)) +
               dirtyImg.left())
            : reinterpret_cast<const QRgb*>(dirtyBaseTile.constScanLine(row));
    auto* outRow = reinterpret_cast<QRgb*>(patched.scanLine(row));

    for (int col = 0; col < dirtyImg.width(); ++col) {
      const int rx = dirtyRoi.left() + col;
      const std::size_t idx = static_cast<std::size_t>(ry * rw + rx);
      const float alpha = softMask[idx];
      if (alpha <= 0.001f) {
        outRow[col] = baseRow[col];
      } else {
        outRow[col] = blendPremulOver(baseRow[col], roi.r[idx], roi.g[idx], roi.b[idx], alpha);
      }
    }
  }

  CloneStrokePatch patch;
  patch.dirtyRect = dirtyImg;
  patch.patchedRegion = std::move(patched);
  return patch;
}

}  // namespace xuandu
