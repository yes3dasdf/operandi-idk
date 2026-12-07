// tetopath — CPU reference for the procedural SDF transport (M0).
//
// The built-in Mandelbulb is the fixed target for the OSL compiler slice
// (docs/design/29 §6, docs/design/29-osl-gpu-compiler.md O0a). The Menger
// sponge, quaternion Julia, Mandelbox, quaternion Mandelbrot, Sierpinski
// tetrahedron, Mandelbulb Julia, Burning Ship, Mandelbar, Celtic, bicomplex
// Mandelbrot and the Kleinian limit set are the other built-in programs
// (0–11).
// This header is the CPU half of the contract; src/gpu/kernels.metal mirrors
// the formulas and tests/mandelbulb_smoke.cpp gates the shared behaviour.
// Keep the arithmetic order identical on both sides: the programs are fixed
// targets, not a look.
#pragma once

#include <algorithm>
#include <cmath>

#include "tetopath/plan.h"

namespace tetopath {

inline constexpr int kSdfMandelbulbProgram = 0;
inline constexpr int kSdfMengerProgram = 1;
inline constexpr int kSdfJuliaProgram = 2;
inline constexpr int kSdfMandelboxProgram = 3;
inline constexpr int kSdfQuaternionProgram = 4;
inline constexpr int kSdfSierpinskiProgram = 5;
inline constexpr int kSdfBulbJuliaProgram = 6;
inline constexpr int kSdfBurningShipProgram = 7;
inline constexpr int kSdfMandelbarProgram = 8;
inline constexpr int kSdfCelticProgram = 9;
inline constexpr int kSdfBicomplexProgram = 10;
inline constexpr int kSdfKleinianProgram = 11;
inline constexpr int kSdfMaxIterations = 64;
inline constexpr int kSdfMaxSteps = 4096;
// March step as a fraction of the distance estimate. 0.9 is the historical
// safe step; a lower value costs steps but is safer where the estimate is not
// an exact bound (anti-holomorphic or bicomplex programs).
inline constexpr double kSdfStepScaleMin = 0.1;
inline constexpr double kSdfStepScaleMax = 1.0;
// Quaternion step variants (programs 2 and 4). Conjugate/abs are not
// holomorphic, so the derivative bound is conservative; cap the march step.
inline constexpr int kSdfQuatStandard = 0;
inline constexpr int kSdfQuatConjugate = 1;
inline constexpr int kSdfQuatAbs = 2;
inline constexpr int kSdfQuatCeltic = 3;
inline constexpr int kSdfQuatVariantCount = 4;
inline constexpr double kSdfVariantStepScaleMax = 0.75;

// Program numbers the plan reader and the distance dispatcher both accept.
inline bool sdf_program_supported(int program) {
  return program >= kSdfMandelbulbProgram && program <= kSdfKleinianProgram;
}

// Mandelbulb distance estimator from docs/design/29 §6.1. `p` is scene space;
// `center`/`scale` map it into the fractal's local space. The estimate is
// scaled back so the caller can march in scene units.
inline double mandelbulb_distance(const PlanSdf& s, const Vec3& p) {
  const double scale = s.scale > 0.0 ? s.scale : 1.0;
  const Vec3 c = (p - s.center) * (1.0 / scale);
  Vec3 z = c;
  double dr = 1.0;
  double zr = z.len();
  const int iterations =
      std::max(1, std::min(kSdfMaxIterations, s.iterations));
  const double power = s.power;
  const double bailout = std::max(1e-9, s.bailout);
  for (int i = 0; i < iterations && zr < bailout; ++i) {
    if (zr < 1e-12) break;
    const double theta =
        std::acos(std::max(-1.0, std::min(1.0, z.z / zr))) * power;
    const double phi = std::atan2(z.y, z.x) * power;
    const double rp = std::pow(zr, power - 1.0) * power;
    dr = rp * dr + 1.0;
    const double zr_pow = std::pow(zr, power);
    z = Vec3{std::sin(theta) * std::cos(phi),
             std::sin(theta) * std::sin(phi), std::cos(theta)} *
            zr_pow +
        c;
    zr = z.len();
  }
  return 0.5 * std::log(std::max(zr, 1e-9)) * zr / dr * scale;
}

// Menger sponge distance estimator. The unit cube is cut by the three
// orthogonal square tunnels at every scale: `iterations` is the recursion
// depth. `power` and `bailout` are Mandelbulb-only and unused here.
inline double menger_sponge_distance(const PlanSdf& s, const Vec3& p) {
  const double scale = s.scale > 0.0 ? s.scale : 1.0;
  const Vec3 local = (p - s.center) * (1.0 / scale);
  const Vec3 q{std::fabs(local.x) - 1.0, std::fabs(local.y) - 1.0,
               std::fabs(local.z) - 1.0};
  const double outside =
      Vec3{std::max(q.x, 0.0), std::max(q.y, 0.0), std::max(q.z, 0.0)}.len();
  const double inside = std::min(std::max(q.x, std::max(q.y, q.z)), 0.0);
  double d = outside + inside;
  double fold = 1.0;
  const int iterations =
      std::max(1, std::min(kSdfMaxIterations, s.iterations));
  for (int m = 0; m < iterations; ++m) {
    const Vec3 scaled = local * fold;
    // GLSL-style mod(x, 2) - 1, which is periodic for negative coordinates
    // too. `std::fmod` would keep the sign instead.
    const Vec3 a{
        scaled.x - 2.0 * std::floor(scaled.x * 0.5) - 1.0,
        scaled.y - 2.0 * std::floor(scaled.y * 0.5) - 1.0,
        scaled.z - 2.0 * std::floor(scaled.z * 0.5) - 1.0,
    };
    fold *= 3.0;
    const Vec3 r{
        std::fabs(1.0 - 3.0 * std::fabs(a.x)),
        std::fabs(1.0 - 3.0 * std::fabs(a.y)),
        std::fabs(1.0 - 3.0 * std::fabs(a.z)),
    };
    const double da = std::max(r.x, r.y);
    const double db = std::max(r.y, r.z);
    const double dc = std::max(r.z, r.x);
    const double c = (std::min(da, std::min(db, dc)) - 1.0) / fold;
    d = std::max(d, c);
  }
  return d * scale;
}

// Quaternion helpers for the Julia program. The distance estimator only needs
// the length and the product; keeping the type explicit makes the arithmetic
// reviewable against kernels.metal.
struct SdfQuat {
  double w = 1, x = 0, y = 0, z = 0;
};

inline SdfQuat sdf_quat_mul(const SdfQuat& a, const SdfQuat& b) {
  return SdfQuat{
      a.w * b.w - a.x * b.x - a.y * b.y - a.z * b.z,
      a.w * b.x + a.x * b.w + a.y * b.z - a.z * b.y,
      a.w * b.y - a.x * b.z + a.y * b.w + a.z * b.x,
      a.w * b.z + a.x * b.y - a.y * b.x + a.z * b.w,
  };
}

inline double sdf_quat_len(const SdfQuat& q) {
  return std::sqrt(q.w * q.w + q.x * q.x + q.y * q.y + q.z * q.z);
}

// The quaternion step variant's pre-power map. Celtic (3) leaves z alone
// and folds the product's real part instead, in the estimator loop.
inline SdfQuat sdf_quat_variant(const SdfQuat& z, int variant) {
  switch (variant) {
    case kSdfQuatConjugate:
      return SdfQuat{z.w, -z.x, -z.y, -z.z};
    case kSdfQuatAbs:
      return SdfQuat{std::fabs(z.w), std::fabs(z.x), std::fabs(z.y),
                     std::fabs(z.z)};
    default:
      return z;
  }
}

// Rotate `v` about `axis` by `angle` radians (Rodrigues). A zero axis or
// angle is the identity, so an unset rotation is free of error.
inline Vec3 sdf_rotate_axis(const Vec3& v, const Vec3& axis, double angle) {
  const double len = axis.len();
  if (len < 1e-12 || angle == 0.0) return v;
  const Vec3 k = axis * (1.0 / len);
  const double c = std::cos(angle);
  const double s = std::sin(angle);
  return v * c + cross(k, v) * s + k * (k.dot(v) * (1.0 - c));
}

// Quaternion Julia distance estimator (program 2). `julia_c` holds the
// constant as (x, y, z, w); `power` is an integer 2..8 (the plan reader
// checks it). `dr` tracks the derivative length; the constant is fixed, so
// unlike the Mandelbulb there is no +1 term.
inline double quaternion_julia_distance(const PlanSdf& s, const Vec3& p) {
  const double scale = s.scale > 0.0 ? s.scale : 1.0;
  const Vec3 local = (p - s.center) * (1.0 / scale);
  const SdfQuat c{s.julia_c[3], s.julia_c[0], s.julia_c[1], s.julia_c[2]};
  SdfQuat z{0.0, local.x, local.y, local.z};
  const int power = std::max(2, std::min(8, int(std::llround(s.power))));
  double dr = 1.0;
  double zr = sdf_quat_len(z);
  const int iterations =
      std::max(1, std::min(kSdfMaxIterations, s.iterations));
  const double bailout = std::max(1e-9, s.bailout);
  for (int i = 0; i < iterations && zr < bailout; ++i) {
    dr = double(power) * std::pow(std::max(zr, 1e-12), power - 1) * dr;
    const SdfQuat base = sdf_quat_variant(z, s.variant);
    SdfQuat zn = base;
    for (int k = 1; k < power; ++k) zn = sdf_quat_mul(zn, base);
    if (s.variant == kSdfQuatCeltic) zn.w = std::fabs(zn.w);
    z = SdfQuat{zn.w + c.w, zn.x + c.x, zn.y + c.y, zn.z + c.z};
    zr = sdf_quat_len(z);
  }
  const double estimate =
      0.5 * std::log(std::max(zr, 1e-9)) * zr / std::max(dr, 1e-12);
  return std::max(0.0, estimate) * scale;
}

// Mandelbox distance estimator (program 3): box fold, sphere fold, then the
// scale-and-offset step. `fold_scale` may be negative (the classic -2 variant
// is a different set); `dr` follows |fold_scale|.
inline double mandelbox_distance(const PlanSdf& s, const Vec3& p) {
  const double scale = s.scale > 0.0 ? s.scale : 1.0;
  const Vec3 c = (p - s.center) * (1.0 / scale);
  Vec3 z = c;
  double dr = 1.0;
  const double min2 = s.min_radius * s.min_radius;
  const double fixed2 = s.fixed_radius * s.fixed_radius;
  const int iterations =
      std::max(1, std::min(kSdfMaxIterations, s.iterations));
  const double limit = s.box_limit > 0.0 ? s.box_limit : 1.0;
  const Vec3 axis{s.julia_c[0], s.julia_c[1], s.julia_c[2]};
  for (int i = 0; i < iterations; ++i) {
    z = Vec3{std::max(-limit, std::min(limit, z.x)) * 2.0 - z.x,
             std::max(-limit, std::min(limit, z.y)) * 2.0 - z.y,
             std::max(-limit, std::min(limit, z.z)) * 2.0 - z.z};
    const double r2 = z.dot(z);
    if (r2 < min2) {
      const double k = fixed2 / std::max(min2, 1e-12);
      z = z * k;
      dr *= k;
    } else if (r2 < fixed2) {
      const double k = fixed2 / std::max(r2, 1e-12);
      z = z * k;
      dr *= k;
    }
    if (s.rotate) z = sdf_rotate_axis(z, axis, s.julia_c[3]);
    z = z * s.fold_scale + c;
    dr = dr * std::fabs(s.fold_scale) + 1.0;
  }
  return z.len() / std::max(std::fabs(dr), 1e-12) * scale;
}

// Quaternion Mandelbrot distance estimator (program 4): the constant is the
// query point itself (with a fixed w slice), so the derivative carries the
// +1 term that the fixed-c Julia iteration does not. Mirrors
// sdf_quaternion_distance() in kernels.metal.
inline double quaternion_mandelbrot_distance(const PlanSdf& s, const Vec3& p) {
  const double scale = s.scale > 0.0 ? s.scale : 1.0;
  const Vec3 local = (p - s.center) * (1.0 / scale);
  const SdfQuat c{s.julia_c[3], local.x, local.y, local.z};
  SdfQuat z{0.0, 0.0, 0.0, 0.0};
  const int power = std::max(2, std::min(8, int(std::llround(s.power))));
  double dr = 1.0;
  double zr = 0.0;
  const int iterations =
      std::max(1, std::min(kSdfMaxIterations, s.iterations));
  const double bailout = std::max(1e-9, s.bailout);
  for (int i = 0; i < iterations && zr < bailout; ++i) {
    dr = double(power) * std::pow(std::max(zr, 1e-12), power - 1) * dr + 1.0;
    const SdfQuat base = sdf_quat_variant(z, s.variant);
    SdfQuat zn = base;
    for (int k = 1; k < power; ++k) zn = sdf_quat_mul(zn, base);
    if (s.variant == kSdfQuatCeltic) zn.w = std::fabs(zn.w);
    z = SdfQuat{zn.w + c.w, zn.x + c.x, zn.y + c.y, zn.z + c.z};
    zr = sdf_quat_len(z);
  }
  const double estimate =
      0.5 * std::log(std::max(zr, 1e-9)) * zr / std::max(dr, 1e-12);
  return std::max(0.0, estimate) * scale;
}

// Sierpinski tetrahedron distance estimator (program 5). The tetrahedral
// mirrors x+y=0, x+z=0 and y+z=0 fold a point into the chamber nearest the
// vertex (1,1,1); the scale-2 step is the inverse of the four corner maps.
// `iterations` is the recursion depth (12 is a fine-detail default).
inline double sierpinski_tetrahedron_distance(const PlanSdf& s, const Vec3& p) {
  const double scale = s.scale > 0.0 ? s.scale : 1.0;
  Vec3 z = (p - s.center) * (1.0 / scale);
  double fold = 1.0;
  const int iterations =
      std::max(1, std::min(kSdfMaxIterations, s.iterations));
  for (int i = 0; i < iterations; ++i) {
    // Reflections across the three tetrahedral mirror planes. Each is an
    // isometry, so `fold` only tracks the scale-2 step.
    if (z.x + z.y < 0.0) {
      const double x = -z.y;
      z.y = -z.x;
      z.x = x;
    }
    if (z.x + z.z < 0.0) {
      const double x = -z.z;
      z.z = -z.x;
      z.x = x;
    }
    if (z.y + z.z < 0.0) {
      const double y = -z.z;
      z.z = -z.y;
      z.y = y;
    }
    z = z * 2.0 - Vec3{1.0, 1.0, 1.0};
    fold *= 2.0;
  }
  return z.len() / fold * scale;
}

// Triplex power used by the triplex escape-time programs (0 and 6..9). It is
// the spherical-coordinate Mandelbulb step; `r == 0` stays at the origin.
inline Vec3 sdf_triplex_pow(const Vec3& z, double power) {
  const double r = z.len();
  if (r < 1e-12) return Vec3{0.0, 0.0, 0.0};
  const double theta =
      std::acos(std::max(-1.0, std::min(1.0, z.z / r))) * power;
  const double phi = std::atan2(z.y, z.x) * power;
  const double rp = std::pow(r, power);
  return Vec3{std::sin(theta) * std::cos(phi),
              std::sin(theta) * std::sin(phi), std::cos(theta)} *
         rp;
}

// Mandelbulb Julia distance estimator (program 6): the triplex step with a
// fixed constant c = julia_c (x, y, z). The constant does not move, so `dr`
// carries no +1 term.
inline double bulb_julia_distance(const PlanSdf& s, const Vec3& p) {
  const double scale = s.scale > 0.0 ? s.scale : 1.0;
  const Vec3 c{s.julia_c[0], s.julia_c[1], s.julia_c[2]};
  Vec3 z = (p - s.center) * (1.0 / scale);
  const double power = s.power;
  double dr = 1.0;
  double zr = z.len();
  const int iterations =
      std::max(1, std::min(kSdfMaxIterations, s.iterations));
  const double bailout = std::max(1e-9, s.bailout);
  for (int i = 0; i < iterations && zr < bailout; ++i) {
    if (zr < 1e-12) break;
    dr = std::pow(zr, power - 1.0) * power * dr;
    z = sdf_triplex_pow(z, power) + c;
    zr = z.len();
  }
  const double estimate =
      0.5 * std::log(std::max(zr, 1e-9)) * zr / std::max(dr, 1e-12);
  return std::max(0.0, estimate) * scale;
}

// Triplex Burning Ship distance estimator (program 7): component-wise
// absolute value before the triplex step, c = the query point. The absolute
// value is an isometry, so the derivative bound keeps the +1 term.
inline double burning_ship_distance(const PlanSdf& s, const Vec3& p) {
  const double scale = s.scale > 0.0 ? s.scale : 1.0;
  const Vec3 c = (p - s.center) * (1.0 / scale);
  Vec3 z{0.0, 0.0, 0.0};
  const double power = s.power;
  double dr = 1.0;
  double zr = 0.0;
  const int iterations =
      std::max(1, std::min(kSdfMaxIterations, s.iterations));
  const double bailout = std::max(1e-9, s.bailout);
  for (int i = 0; i < iterations && zr < bailout; ++i) {
    dr = std::pow(std::max(zr, 1e-12), power - 1.0) * power * dr + 1.0;
    const Vec3 a{std::fabs(z.x), std::fabs(z.y), std::fabs(z.z)};
    z = sdf_triplex_pow(a, power) + c;
    zr = z.len();
  }
  const double estimate =
      0.5 * std::log(std::max(zr, 1e-9)) * zr / std::max(dr, 1e-12);
  return std::max(0.0, estimate) * scale;
}

// Triplex Mandelbar (Tricorn) distance estimator (program 8): conjugate the
// y and z parts before the triplex step, c = the query point. The
// conjugation is an isometry, so the derivative bound is unchanged.
inline double mandelbar_distance(const PlanSdf& s, const Vec3& p) {
  const double scale = s.scale > 0.0 ? s.scale : 1.0;
  const Vec3 c = (p - s.center) * (1.0 / scale);
  Vec3 z{0.0, 0.0, 0.0};
  const double power = s.power;
  double dr = 1.0;
  double zr = 0.0;
  const int iterations =
      std::max(1, std::min(kSdfMaxIterations, s.iterations));
  const double bailout = std::max(1e-9, s.bailout);
  for (int i = 0; i < iterations && zr < bailout; ++i) {
    dr = std::pow(std::max(zr, 1e-12), power - 1.0) * power * dr + 1.0;
    z = sdf_triplex_pow(Vec3{z.x, -z.y, -z.z}, power) + c;
    zr = z.len();
  }
  const double estimate =
      0.5 * std::log(std::max(zr, 1e-9)) * zr / std::max(dr, 1e-12);
  return std::max(0.0, estimate) * scale;
}

// Triplex Celtic distance estimator (program 9): take the absolute value of
// the power's x component, then add c = the query point. It is the triplex
// reading of the Celtic square.
inline double celtic_distance(const PlanSdf& s, const Vec3& p) {
  const double scale = s.scale > 0.0 ? s.scale : 1.0;
  const Vec3 c = (p - s.center) * (1.0 / scale);
  Vec3 z{0.0, 0.0, 0.0};
  const double power = s.power;
  double dr = 1.0;
  double zr = 0.0;
  const int iterations =
      std::max(1, std::min(kSdfMaxIterations, s.iterations));
  const double bailout = std::max(1e-9, s.bailout);
  for (int i = 0; i < iterations && zr < bailout; ++i) {
    dr = std::pow(std::max(zr, 1e-12), power - 1.0) * power * dr + 1.0;
    Vec3 zn = sdf_triplex_pow(z, power);
    zn.x = std::fabs(zn.x);
    z = zn + c;
    zr = z.len();
  }
  const double estimate =
      0.5 * std::log(std::max(zr, 1e-9)) * zr / std::max(dr, 1e-12);
  return std::max(0.0, estimate) * scale;
}

// Bicomplex Mandelbrot distance estimator (program 10). Bicomplex numbers
// have i^2 = j^2 = -1 and k^2 = +1, so the square is
//   (a^2-b^2-c^2+d^2, 2ab-2cd, 2ac-2bd, 2ad+2bc).
// The 3D slice fixes the second imaginary part at julia_c[3]; the derivative
// bound is the quaternion Mandelbrot one.
inline double bicomplex_distance(const PlanSdf& s, const Vec3& p) {
  const double scale = s.scale > 0.0 ? s.scale : 1.0;
  const Vec3 local = (p - s.center) * (1.0 / scale);
  const double x = local.x;
  const double y = local.y;
  const double z = local.z;
  const double w = s.julia_c[3];
  double a = 0.0, b = 0.0, c = 0.0, d = 0.0;
  double dr = 1.0;
  double r = 0.0;
  const int iterations =
      std::max(1, std::min(kSdfMaxIterations, s.iterations));
  const double bailout = std::max(1e-9, s.bailout);
  for (int i = 0; i < iterations && r < bailout; ++i) {
    dr = 2.0 * r * dr + 1.0;
    const double a2 = a * a - b * b - c * c + d * d;
    const double b2 = 2.0 * a * b - 2.0 * c * d;
    const double c2 = 2.0 * a * c - 2.0 * b * d;
    const double d2 = 2.0 * a * d + 2.0 * b * c;
    a = a2 + x;
    b = b2 + y;
    c = c2 + z;
    d = d2 + w;
    r = std::sqrt(a * a + b * b + c * c + d * d);
  }
  const double estimate =
      0.5 * std::log(std::max(r, 1e-9)) * r / std::max(dr, 1e-12);
  return std::max(0.0, estimate) * scale;
}

// Kleinian limit set distance estimator (program 11). The catalogue's
// convention: fold the point into the positive octant with abs(p) (three
// plane reflections, an isometry), invert in the sphere of radius R
// (derivative factor R^2 / max(|p|^2, min_radius^2)), then apply the
// similarity p*S - offset. The offset is julia_c.xyz. The clamp keeps the
// derivative finite near the inversion centre; the escape break stops the
// loop once the point is far outside the field.
inline double kleinian_distance(const PlanSdf& s, const Vec3& p) {
  const double scale = s.scale > 0.0 ? s.scale : 1.0;
  Vec3 z = (p - s.center) * (1.0 / scale);
  const double r = std::max(1e-9, s.inversion_radius);
  const double r2 = r * r;
  const double sim = std::max(1e-9, s.similarity_scale);
  const double min_r = std::max(1e-9, s.min_radius);
  const double min_r2 = min_r * min_r;
  const Vec3 offset{s.julia_c[0], s.julia_c[1], s.julia_c[2]};
  double dr = 1.0;
  const int iterations =
      std::max(1, std::min(kSdfMaxIterations, s.iterations));
  for (int i = 0; i < iterations; ++i) {
    z = Vec3{std::fabs(z.x), std::fabs(z.y), std::fabs(z.z)};
    const double z2 = std::max(z.dot(z), min_r2);
    const double k = r2 / z2;
    z = z * k;
    z = z * sim - offset;
    dr *= sim * k;
    // A near-centre inversion can grow dr past what a float can hold. The
    // point is then deep in the limit set, so the smallest estimate is the
    // safe answer; stop instead of overflowing.
    if (!std::isfinite(dr) || dr > 1e30) {
      dr = 1e30;
      break;
    }
    if (z.dot(z) > 1e12) break;
  }
  return z.len() / std::max(dr, 1e-12) * scale;
}

// One dispatch point for every built-in program, so the march, the normal
// and the shadow query cannot drift apart. The plan reader refuses unknown
// programs before they reach this.
inline double sdf_program_distance(const PlanSdf& s, const Vec3& p) {
  switch (s.program) {
    case kSdfBulbJuliaProgram:
      return bulb_julia_distance(s, p);
    case kSdfBurningShipProgram:
      return burning_ship_distance(s, p);
    case kSdfMandelbarProgram:
      return mandelbar_distance(s, p);
    case kSdfCelticProgram:
      return celtic_distance(s, p);
    case kSdfBicomplexProgram:
      return bicomplex_distance(s, p);
    case kSdfKleinianProgram:
      return kleinian_distance(s, p);
    case kSdfSierpinskiProgram:
      return sierpinski_tetrahedron_distance(s, p);
    case kSdfMengerProgram:
      return menger_sponge_distance(s, p);
    case kSdfJuliaProgram:
      return quaternion_julia_distance(s, p);
    case kSdfMandelboxProgram:
      return mandelbox_distance(s, p);
    case kSdfQuaternionProgram:
      return quaternion_mandelbrot_distance(s, p);
    case kSdfMandelbulbProgram:
    default:
      return mandelbulb_distance(s, p);
  }
}

// Slab test against the plan's bound box. Returns the ray interval in scene
// units; an origin inside the box yields a negative t0.
inline bool sdf_bounds_interval(const PlanSdf& s, const Ray& r, double* t0,
                                double* t1) {
  double lo = -1e30, hi = 1e30;
  const double o[3] = {r.o.x, r.o.y, r.o.z};
  const double d[3] = {r.d.x, r.d.y, r.d.z};
  const double bmin[3] = {s.bounds_min.x, s.bounds_min.y, s.bounds_min.z};
  const double bmax[3] = {s.bounds_max.x, s.bounds_max.y, s.bounds_max.z};
  for (int axis = 0; axis < 3; ++axis) {
    if (std::fabs(d[axis]) < 1e-12) {
      if (o[axis] < bmin[axis] || o[axis] > bmax[axis]) return false;
      continue;
    }
    double a = (bmin[axis] - o[axis]) / d[axis];
    double b = (bmax[axis] - o[axis]) / d[axis];
    if (a > b) std::swap(a, b);
    lo = std::max(lo, a);
    hi = std::min(hi, b);
    if (lo > hi) return false;
  }
  *t0 = lo;
  *t1 = hi;
  return true;
}

// Fused sphere-trace march (docs/design/29 §6.4): t += max(dist * step,
// epsilon), stop at dist < epsilon * t, at max_steps, or past the bound box.
// `step_scale` is the plan's per-item safety factor, clamped so a hand-built
// plan cannot stall (0) or overshoot (above 1).
inline bool sdf_march(const PlanSdf& s, const Ray& r, double t_min,
                      double t_max, double* t_hit) {
  double box0 = 0.0, box1 = 0.0;
  if (!sdf_bounds_interval(s, r, &box0, &box1)) return false;
  const double start = std::max(std::max(t_min, box0), 1e-4);
  const double end = std::min(std::min(t_max, box1), s.max_distance);
  if (start > end) return false;
  const double epsilon = std::max(s.epsilon, 1e-9);
  double step =
      std::min(kSdfStepScaleMax, std::max(kSdfStepScaleMin, s.step_scale));
  // The non-standard quaternion steps are not holomorphic, so their scalar
  // derivative is only a conservative bound. Cap the step even when an item
  // asks for the standard 0.9.
  if ((s.program == kSdfJuliaProgram || s.program == kSdfQuaternionProgram) &&
      s.variant != kSdfQuatStandard) {
    step = std::min(step, kSdfVariantStepScaleMax);
  }
  const int steps = std::max(1, std::min(kSdfMaxSteps, s.max_steps));
  double t = start;
  for (int i = 0; i < steps; ++i) {
    const Vec3 p = r.o + r.d * t;
    const double dist = sdf_program_distance(s, p);
    if (dist < epsilon * std::max(1.0, t)) {
      *t_hit = t;
      return true;
    }
    t += std::max(dist * step, epsilon);
    if (t > end) return false;
  }
  return false;
}

// Tetrahedron normal: four extra distance evaluations, no finite differences
// on a grid. Mirrors the MSL helper.
inline Vec3 sdf_normal(const PlanSdf& s, const Vec3& p) {
  const double h = std::max(s.epsilon, 1e-5);
  const Vec3 k0{1, -1, -1};
  const Vec3 k1{-1, -1, 1};
  const Vec3 k2{-1, 1, -1};
  const Vec3 k3{1, 1, 1};
  const Vec3 n = k0 * sdf_program_distance(s, p + k0 * h) +
                 k1 * sdf_program_distance(s, p + k1 * h) +
                 k2 * sdf_program_distance(s, p + k2 * h) +
                 k3 * sdf_program_distance(s, p + k3 * h);
  const double len = n.len();
  return len > 1e-12 ? n * (1.0 / len) : Vec3{0, 1, 0};
}

// Shadow-ray visibility: the same DE marched toward the light, capped at the
// distance to the emitter. A hit inside the cap is an occluder.
inline bool sdf_occluded(const PlanSdf& s, const Ray& r, double max_t) {
  double hit = 0.0;
  return sdf_march(s, r, 1e-3, max_t, &hit);
}

}  // namespace tetopath
