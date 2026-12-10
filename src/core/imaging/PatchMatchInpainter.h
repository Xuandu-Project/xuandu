#pragma once

#include "core/imaging/PoissonBlender.h"

namespace xuandu {

// Fast Red-Black SOR harmonic diffusion solving \Delta I = 0 inside `roi.hole`.
void solveHarmonicSingleLevel(RoiRgb& roi, int iterations, bool initializeMean);

// Multi-scale coarse-to-fine harmonic diffusion (converges large holes in ~1-2 ms).
void solveHarmonicMultigrid(RoiRgb& roi);

// Mode 1: Content-Aware Multi-Scale Pyramid PatchMatch (Barnes et al. SIGGRAPH 2009)
// with gradient-aware 5x5 distance, NNF-guided crisp texture seeding, and Coherent Shift-Cluster Consensus.
void runMultiScalePatchMatch(RoiRgb& baseRoi);

// Mode 2: Proximity Match — searches for the single best nearby non-overlapping coherent patch offset.
bool runProximityMatch(RoiRgb& roi);

// Mode 3: Create Texture — multigrid harmonic base + synthesized local high-frequency grain residual.
void runCreateTexture(RoiRgb& roi);

}  // namespace xuandu
