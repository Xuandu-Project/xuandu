#include "core/imaging/PoissonBlender.h"

#include <algorithm>
#include <cmath>
#include <cstddef>
#include <vector>

#include "core/threading/ParallelFor.h"

namespace xuandu {

namespace {

inline int clampInt(int v, int lo, int hi) {
  return std::clamp(v, lo, hi);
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

void downsampleOrig2x(
    const RoiRgb& refSrc,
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
}

}  // namespace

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

  struct PoissonLevel {
    RoiRgb guidance;
    std::vector<float> origR;
    std::vector<float> origG;
    std::vector<float> origB;
  };

  std::vector<PoissonLevel> levels;
  levels.push_back({synthesized, origR, origG, origB});

  const int maxLevels = (holeCount >= 600) ? 4 : 1;
  while (static_cast<int>(levels.size()) < maxLevels &&
         std::min(levels.back().guidance.w, levels.back().guidance.h) >= 24) {
    const auto& prev = levels.back();
    PoissonLevel next;
    next.guidance = downsampleRoi2x(prev.guidance);
    downsampleOrig2x(
        prev.guidance, prev.origR, prev.origG, prev.origB, next.origR, next.origG, next.origB);
    levels.push_back(std::move(next));
  }

  std::vector<float> solR;
  std::vector<float> solG;
  std::vector<float> solB;

  for (int lvl = static_cast<int>(levels.size()) - 1; lvl >= 0; --lvl) {
    const auto& cur = levels[static_cast<std::size_t>(lvl)];
    const int w = cur.guidance.w;
    const int h = cur.guidance.h;

    if (lvl == static_cast<int>(levels.size()) - 1) {
      solR = cur.guidance.r;
      solG = cur.guidance.g;
      solB = cur.guidance.b;
    } else {
      // Upsample coarse solution offset (sol_coarse - guidance_coarse) + guidance_fine:
      // preserves 100% of fine-level high-frequency texture immediately before smoothing.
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
    solvePoissonLevel(
        cur.guidance, cur.origR, cur.origG, cur.origB, solR, solG, solB, iters, omega);
  }

  for (std::size_t i = 0; i < synthesized.hole.size(); ++i) {
    if (synthesized.hole[i]) {
      synthesized.r[i] = std::clamp(solR[i], 0.0f, 255.0f);
      synthesized.g[i] = std::clamp(solG[i], 0.0f, 255.0f);
      synthesized.b[i] = std::clamp(solB[i], 0.0f, 255.0f);
    }
  }
}

}  // namespace xuandu
