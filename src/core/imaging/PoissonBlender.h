#pragma once

#include <cstdint>
#include <vector>

namespace xuandu {

// Planar float RGB + mask ROI buffer shared by inpainting and Poisson blending engines.
struct RoiRgb {
  int w = 0;
  int h = 0;
  std::vector<float> r;
  std::vector<float> g;
  std::vector<float> b;
  std::vector<std::uint8_t> hole;      // 1 = inside repair hole, 0 = outside
  std::vector<std::uint8_t> validSrc;  // 1 = valid non-hole, opaque source pixel
};

// Downsamples RoiRgb by 2x for Gaussian pyramid construction.
RoiRgb downsampleRoi2x(const RoiRgb& src);

// Bilinearly upsamples hole pixel values from a coarser level into `fine`.
void upsampleHoleFromCoarser(const RoiRgb& coarse, RoiRgb& fine);

// Coarse-to-Fine Multigrid Parallel Poisson Seamless Blending (Pérez et al. SIGGRAPH 2003):
// Low-frequency illumination converges on 1/4 & 1/2 grids in <1 ms; full-res only needs ~24 SOR passes.
void applyPoissonSeamlessBlendMultigrid(
    RoiRgb& synthesized,
    const std::vector<float>& origR,
    const std::vector<float>& origG,
    const std::vector<float>& origB);

}  // namespace xuandu
