#include "core/imaging/PatchMatchInpainter.h"

#include <algorithm>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <limits>
#include <vector>

#include "core/threading/ParallelFor.h"

namespace xuandu {

namespace {

constexpr int kMaxPyramidDepth = 5;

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
// Combining RGB (3:6:1) with local gradients (Gx, Gy) aligns both silk weave phase & structural edges.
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

}  // namespace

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

void solveHarmonicMultigrid(RoiRgb& roi) {
  std::vector<RoiRgb> pyr;
  pyr.push_back(roi);
  while (pyr.size() < 4 && std::min(pyr.back().w, pyr.back().h) >= 24) {
    pyr.push_back(downsampleRoi2x(pyr.back()));
  }
  solveHarmonicSingleLevel(pyr.back(), 40, true);
  for (int lvl = static_cast<int>(pyr.size()) - 2; lvl >= 0; --lvl) {
    upsampleHoleFromCoarser(
        pyr[static_cast<std::size_t>(lvl + 1)], pyr[static_cast<std::size_t>(lvl)]);
    solveHarmonicSingleLevel(pyr[static_cast<std::size_t>(lvl)], (lvl == 0) ? 18 : 24, false);
  }
  roi = std::move(pyr[0]);
}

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

  constexpr int kPatchR = 2;  // Crisp 5x5 patch: 2x faster & sharper than 7x7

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
    // crisp source patches against blurry bilinear upsampling.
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

    // NNF-guided crisp texture seeding for fine levels (replaces blurry bilinear upsample in hole)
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
                qR.data(), qG.data(), qB.data(), qGx.data(), qGy.data(), w, x, y, nnfX[idx],
                nnfY[idx], std::numeric_limits<int>::max());
          }
        }
      }
    });

    // Coarse-to-fine work budget (Photoshop Content-Aware quality):
    const int emPasses = (lvl == 0) ? 3 : ((lvl == 1) ? 3 : 4);
    const int pmIters = (lvl == 0) ? 3 : ((lvl == 1) ? 3 : 4);
    const int maxSearchR = (lvl == 0) ? std::min(std::max(w, h), 48)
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
                    qR.data(), qG.data(), qB.data(), qGx.data(), qGy.data(), w, x, y, nnfX[idx],
                    nnfY[idx], std::numeric_limits<int>::max());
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

      // M-step: Coherent Shift-Cluster Consensus on lvl==0, weighted gather voting on coarse levels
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
                nextR[static_cast<std::size_t>(k)] = roi.r[winIdx];
                nextG[static_cast<std::size_t>(k)] = roi.g[winIdx];
                nextB[static_cast<std::size_t>(k)] = roi.b[winIdx];
              } else {
                const float invW = 1.0f / totalW;
                nextR[static_cast<std::size_t>(k)] =
                    0.85f * roi.r[winIdx] + 0.15f * (avgR * invW);
                nextG[static_cast<std::size_t>(k)] =
                    0.85f * roi.g[winIdx] + 0.15f * (avgG * invW);
                nextB[static_cast<std::size_t>(k)] =
                    0.85f * roi.b[winIdx] + 0.15f * (avgB * invW);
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
  std::vector<BestCand> threadBest(static_cast<std::size_t>(parallelWorkerCount()));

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

}  // namespace xuandu
