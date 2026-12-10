// tetopath — environment importance sampling (docs/design/66 §6.2, §13).
//
// A host-built luminance CDF over an equirectangular environment. Both the CPU
// oracle and the Metal host build the same distribution from the same
// `environment_radiance` function, so the estimator agrees across backends.
//
// The distribution samples a cell proportional to radiance * solid angle and
// then uniformly inside it. With `theta = pi * v`, the reserved cell solid
// angle is `2*pi^2*sin(theta)/(W*H)`, which cancels the equirect Jacobian and
// leaves the simple solid-angle density
//
//   pdf_sa(cell) = luminance(cell) / total
//
// where `total = sum(luminance * cell_solid_angle)`. Storing
// `scale = 1 / total` makes the kernel lookup one multiply.
#pragma once
#include <cstddef>
#include <cstdint>
#include <vector>

#include "tetopath/image.h"
#include "tetopath/vec.h"

namespace tetopath {

struct PlanEnvironment;

// Mirror of `EnvCdfHeader` in src/gpu/kernels.metal. 32 B so the arrays that
// follow (after four 112 B EnvRecords) stay naturally aligned.
struct EnvironmentCdfHeader {
  uint32_t width = 0;
  uint32_t height = 0;
  uint32_t valid = 0;    // 0 = uniform-sphere fallback
  uint32_t reserved = 0;
  float scale = 0.0f;    // pdf_sa = luminance[cell] * scale
  float total = 0.0f;    // sum(radiance * solid angle), for diagnostics
  float pad0 = 0.0f;
  float pad1 = 0.0f;
};
static_assert(sizeof(EnvironmentCdfHeader) == 32,
              "EnvironmentCdfHeader layout drifted from kernels.metal");

inline constexpr uint32_t kEnvironmentCdfWidth = 256;
inline constexpr uint32_t kEnvironmentCdfHeight = 128;
inline constexpr size_t kEnvironmentCdfCells =
    size_t(kEnvironmentCdfWidth) * size_t(kEnvironmentCdfHeight);

// A flattened 2D CDF:
//   row_cdf[height]          cumulative row probability (last == 1)
//   col_cdf[height*width]    per-row cumulative column probability
//   luminance[height*width]  the cell radiance used by pdf_sa
struct EnvironmentCdf {
  EnvironmentCdfHeader header;
  std::vector<float> row_cdf;
  std::vector<float> col_cdf;
  std::vector<float> luminance;

  bool valid() const { return header.valid != 0; }

  // `u1`, `u2` are uniforms in [0,1). Returns the world-space direction and
  // the solid-angle pdf. Invalid CDFs fall back to the historical uniform
  // sphere so callers never need a second branch.
  Vec3 sample(double u1, double u2, double* pdf_sa) const;

  // Solid-angle pdf of the discrete distribution at `dir` (world space).
  double pdf(const Vec3& dir) const;

  // Header + arrays: the byte layout appended after the four EnvRecords in
  // the GPU environment buffer.
  size_t byte_size() const;
};

// Resolved environment radiance for one ray class. Shared by the CPU oracle,
// the CDF builder, and the Metal host so the estimator and its importance
// distribution cannot disagree about the sky.
Vec3 environment_radiance(const PlanEnvironment& env, const Vec3& direction,
                          const std::vector<PlanImage>& images);

// Build the CDF for one resolved environment record. Returns false (and marks
// `out` invalid) when the environment is black or the image is missing, which
// keeps the uniform-sphere fallback exact.
bool build_environment_cdf(const PlanEnvironment& env,
                           const std::vector<PlanImage>& images,
                           EnvironmentCdf* out);

}  // namespace tetopath
