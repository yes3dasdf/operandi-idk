// tetopath — CPU reference for the procedural SDF transport (M0).
//
// The built-in Mandelbulb is the fixed target for the OSL compiler slice
// (docs/design/29 §6, docs/design/29-osl-gpu-compiler.md O0a). The Menger
// sponge, quaternion Julia, Mandelbox, quaternion Mandelbrot, Sierpinski
// tetrahedron, Mandelbulb Julia, Burning Ship, Mandelbar, Celtic, bicomplex
// Mandelbrot, the Kleinian limit set, the Apollonian gasket, the Koch
// snowflake prism, the polyhedral KIFS, the true 3D Koch surface, the
// bicomplex Julia set, the periodic surfaces (gyroid, Schwarz P/D) and the
// planar escape-time reliefs (Mandelbrot, Burning Ship, Tricorn, Celtic,
// Buffalo) are the other built-in programs (0–18).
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
inline constexpr int kSdfApollonianProgram = 12;
inline constexpr int kSdfKochProgram = 13;
inline constexpr int kSdfPolyhedralProgram = 14;
inline constexpr int kSdfKochSurfaceProgram = 15;
inline constexpr int kSdfBicomplexJuliaProgram = 16;
inline constexpr int kSdfPeriodicSurfaceProgram = 17;
// Periodic-surface kinds (program 17), carried in `meta2.x` (the same slot as
// the quaternion variant, which this program does not use). They are
// trigonometric fields, not escape-time fractals.
inline constexpr int kSdfPeriodicGyroid = 0;
inline constexpr int kSdfPeriodicSchwarzP = 1;
inline constexpr int kSdfPeriodicSchwarzD = 2;
inline constexpr int kSdfPeriodicSurfaceCount = 3;
// Frequency (surfaces per unit) rides `params.x` (the plan's `power`, which
// the program does not otherwise use). The default 2 puts one period of the
// gyroid in about 3 world units; the range keeps the approximate estimate
// useful without a march that crawls.
inline constexpr double kSdfPeriodicFrequencyMin = 0.25;
inline constexpr double kSdfPeriodicFrequencyMax = 8.0;
// The periodic estimate is |g|/|grad g|, not a true bound far from the
// surface (the catalogue's warning), so the march step is capped at half a
// distance estimate even when a hand-built plan asks for more.
inline constexpr double kSdfPeriodicStepScaleMax = 0.5;
// Planar escape-time relief (program 18): a 2D escape-time set extruded into
// a slab. `meta2.x` (the variant lane) selects the set, `julia_c[0]` is the
// slab half-thickness (the Koch/periodic slot). The signed interior is a
// heuristic (the catalogue's caveat), so the march step is capped like the
// periodic surfaces'.
inline constexpr int kSdfPlanarReliefProgram = 18;
inline constexpr int kSdfPlanarMandelbrot = 0;
inline constexpr int kSdfPlanarBurningShip = 1;
inline constexpr int kSdfPlanarTricorn = 2;
inline constexpr int kSdfPlanarCeltic = 3;
inline constexpr int kSdfPlanarBuffalo = 4;
inline constexpr int kSdfPlanarCount = 5;
inline constexpr double kSdfPlanarStepScaleMax = 0.5;
// The 2D distance estimator `0.5 log(r) r / |z'|` needs r >= 1 for a
// non-negative estimate; the orbit of an interior point can sit below that,
// so clamp and floor the interior value instead of letting it reach zero.
inline constexpr double kSdfPlanarInteriorFloor = 1e-4;
// Polyhedral KIFS fold modes (`meta2.w`): the solid whose face planes are the
// kaleidoscope's mirrors.
inline constexpr int kSdfPolyhedronTetrahedron = 0;
inline constexpr int kSdfPolyhedronOctahedron = 1;
inline constexpr int kSdfPolyhedronDodecahedron = 2;
inline constexpr int kSdfPolyhedronIcosahedron = 3;
inline constexpr int kSdfPolyhedronCount = 4;
// The KIFS scale step is the IFS ratio; 1 is degenerate and the catalogue
// caps it at 4 (denser folds cost more steps).
inline constexpr double kSdfKifsScaleMin = 1.0;
inline constexpr double kSdfKifsScaleMax = 4.0;
// Menger sponge fold period (the catalogue's "fold offset"). 2 is the classic
// sponge; smaller values widen the tunnels and larger ones thin them. The
// range is the span the coarse-vs-fine probe found hole-free at the default
// 0.9 step. It rides `julia_c[0]`, which program 1 does not otherwise use.
inline constexpr double kSdfMengerFoldOffsetMin = 1.6;
inline constexpr double kSdfMengerFoldOffsetMax = 2.4;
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
// The published fold-based Koch snowflake estimate is ~3x the true 2D
// distance (measured max 3.00, min 1.40 across the cross-section), so divide
// by 3 to make it a conservative 1-Lipschitz bound before marching. This is
// what lets the prism use the standard 0.9 step.
inline constexpr double kSdfKochDistanceScale = 3.0;
// The tetrahedral Koch surface estimate divides the distance to the folded
// attractor's base triangle by 2 each iteration and then halves it again.
// A coarse-vs-fine scan found up to 1.65x the sampled attractor distance
// before that safety factor, so 0.5 keeps the march conservative at step 0.9.
inline constexpr double kSdfKochSurfaceDistanceFactor = 0.5;

// Warp axis code -> direction or component mask. The plan reader accepts only
// the seven codes below, so the defaults here never reach a shipped scene.
inline Vec3 sdf_warp_axis(int code) {
  switch (code) {
    case kWarpAxisX:
      return {1, 0, 0};
    case kWarpAxisY:
      return {0, 1, 0};
    case kWarpAxisZ:
      return {0, 0, 1};
    case kWarpAxisXY:
      return Vec3{1, 1, 0}.normalize();
    case kWarpAxisXZ:
      return Vec3{1, 0, 1}.normalize();
    case kWarpAxisYZ:
      return Vec3{0, 1, 1}.normalize();
    case kWarpAxisXYZ:
    default:
      return Vec3{1, 1, 1}.normalize();
  }
}

inline Vec3 sdf_warp_mask(int code) {
  switch (code) {
    case kWarpAxisX:
      return {1, 0, 0};
    case kWarpAxisY:
      return {0, 1, 0};
    case kWarpAxisZ:
      return {0, 0, 1};
    case kWarpAxisXY:
      return {1, 1, 0};
    case kWarpAxisXZ:
      return {1, 0, 1};
    case kWarpAxisYZ:
      return {0, 1, 1};
    case kWarpAxisXYZ:
    default:
      return {1, 1, 1};
  }
}

// Rodrigues rotation; a zero axis or angle is the identity. Mirrors
// sdf_rotate_axis() in kernels.metal.
inline Vec3 sdf_warp_rotate(const Vec3& v, const Vec3& axis, double angle) {
  if (axis.len() < 1e-12 || angle == 0.0) return v;
  const Vec3 k = axis.normalize();
  const double c = std::cos(angle);
  const double s = std::sin(angle);
  return v * c + cross(k, v) * s + k * (k.dot(v) * (1.0 - c));
}

// Apply the plan's warp stack to a local query point. `de_scale` accumulates
// the factor that maps a distance in warped space back to the unwarped field:
// a warp that magnifies the point by k contributes 1/k. Mirrors
// sdf_apply_warps() in kernels.metal, including the order.
inline void sdf_apply_warps(const PlanSdf& s, Vec3* p, double* de_scale) {
  for (const PlanWarp& w : s.warps) {
    switch (w.kind) {
      case kWarpMirror: {
        const Vec3 mask = sdf_warp_mask(w.axis);
        if (mask.x > 0.5) p->x = std::fabs(p->x);
        if (mask.y > 0.5) p->y = std::fabs(p->y);
        if (mask.z > 0.5) p->z = std::fabs(p->z);
        break;
      }
      case kWarpRotate:
        *p = sdf_warp_rotate(*p, sdf_warp_axis(w.axis), w.amount);
        break;
      case kWarpScale: {
        const double factor = w.amount > 0.0 ? w.amount : 1.0;
        *p = *p * (1.0 / factor);
        *de_scale *= factor;
        break;
      }
      case kWarpBoxFold: {
        const double limit = w.amount > 0.0 ? w.amount : 1.0;
        p->x = std::max(-limit, std::min(limit, p->x)) * 2.0 - p->x;
        p->y = std::max(-limit, std::min(limit, p->y)) * 2.0 - p->y;
        p->z = std::max(-limit, std::min(limit, p->z)) * 2.0 - p->z;
        break;
      }
      case kWarpSphereFold: {
        const double min_radius = w.amount > 0.0 ? w.amount : 1.0;
        const double fixed_radius =
            w.amount2 > min_radius ? w.amount2 : min_radius + 1.0;
        const double min2 = min_radius * min_radius;
        const double fixed2 = fixed_radius * fixed_radius;
        const double r2 = p->dot(*p);
        double k = 1.0;
        if (r2 < min2) {
          k = fixed2 / std::max(min2, 1e-12);
        } else if (r2 < fixed2) {
          k = fixed2 / std::max(r2, 1e-12);
        }
        *p = *p * k;
        *de_scale /= k;
        break;
      }
      case kWarpTwist: {
        const Vec3 axis = sdf_warp_axis(w.axis);
        *p = sdf_warp_rotate(*p, axis, w.amount * p->dot(axis));
        break;
      }
      case kWarpBend: {
        const Vec3 axis = sdf_warp_axis(w.axis);
        const double radius = w.amount > 0.0 ? w.amount : 1.0;
        const double along = p->dot(axis);
        const Vec3 across = *p - axis * along;
        *p = axis * along + sdf_warp_rotate(across, axis, along / radius);
        break;
      }
      case kWarpRepeat: {
        const Vec3 mask = sdf_warp_mask(w.axis);
        const double spacing = w.amount > 0.0 ? w.amount : 1.0;
        if (mask.x > 0.5) p->x -= spacing * std::round(p->x / spacing);
        if (mask.y > 0.5) p->y -= spacing * std::round(p->y / spacing);
        if (mask.z > 0.5) p->z -= spacing * std::round(p->z / spacing);
        break;
      }
      default:
        break;
    }
  }
}

// Program numbers the plan reader and the distance dispatcher both accept.
inline bool sdf_program_supported(int program) {
  return program >= kSdfMandelbulbProgram &&
         program <= kSdfPlanarReliefProgram;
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
// depth. `julia_c[0]` is the fold period (the catalogue's "fold offset"), 2
// for the classic sponge; any other value widens or narrows the tunnels.
// `power` and `bailout` are Mandelbulb-only and unused here.
inline double menger_sponge_distance(const PlanSdf& s, const Vec3& p) {
  const double scale = s.scale > 0.0 ? s.scale : 1.0;
  const Vec3 local = (p - s.center) * (1.0 / scale);
  const Vec3 q{std::fabs(local.x) - 1.0, std::fabs(local.y) - 1.0,
               std::fabs(local.z) - 1.0};
  const double outside =
      Vec3{std::max(q.x, 0.0), std::max(q.y, 0.0), std::max(q.z, 0.0)}.len();
  const double inside = std::min(std::max(q.x, std::max(q.y, q.z)), 0.0);
  double d = outside + inside;
  // An unset slot (an older plan's default) keeps the classic 2.
  const double period =
      std::isfinite(s.julia_c[0]) && s.julia_c[0] >= kSdfMengerFoldOffsetMin &&
              s.julia_c[0] <= kSdfMengerFoldOffsetMax
          ? s.julia_c[0]
          : 2.0;
  const double half = period * 0.5;
  double fold = 1.0;
  const int iterations =
      std::max(1, std::min(kSdfMaxIterations, s.iterations));
  for (int m = 0; m < iterations; ++m) {
    const Vec3 scaled = local * fold;
    // GLSL-style mod(x, period) centred on zero, which is periodic for
    // negative coordinates too. `std::fmod` would keep the sign instead.
    const Vec3 a{
        scaled.x - period * std::floor(scaled.x / period) - half,
        scaled.y - period * std::floor(scaled.y / period) - half,
        scaled.z - period * std::floor(scaled.z / period) - half,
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

// Bicomplex Julia distance estimator (program 16). The bicomplex square with
// a fixed constant c = julia_c, starting from (x, y, z, slice). The slice
// rides `fixed_radius`, which this program does not otherwise use (the same
// kind of slot reuse as the Koch prism's half-thickness in julia_c[0]); the
// plan's `fixedRadius` channel carries it. The constant does not move, so the
// derivative bound has no Mandelbrot +1 term.
inline double bicomplex_julia_distance(const PlanSdf& s, const Vec3& p) {
  const double scale = s.scale > 0.0 ? s.scale : 1.0;
  const Vec3 local = (p - s.center) * (1.0 / scale);
  double a = local.x;
  double b = local.y;
  double c = local.z;
  double d = std::isfinite(s.fixed_radius) ? s.fixed_radius : 0.0;
  const double ca = s.julia_c[0];
  const double cb = s.julia_c[1];
  const double cc = s.julia_c[2];
  const double cd = s.julia_c[3];
  double dr = 1.0;
  double r = std::sqrt(a * a + b * b + c * c + d * d);
  const int iterations =
      std::max(1, std::min(kSdfMaxIterations, s.iterations));
  const double bailout = std::max(1e-9, s.bailout);
  for (int i = 0; i < iterations && r < bailout; ++i) {
    // The critical point has no derivative; stop there instead of dividing
    // by a vanishing dr (the point is then treated as inside).
    if (r < 1e-12) break;
    dr = 2.0 * r * dr;
    const double a2 = a * a - b * b - c * c + d * d;
    const double b2 = 2.0 * a * b - 2.0 * c * d;
    const double c2 = 2.0 * a * c - 2.0 * b * d;
    const double d2 = 2.0 * a * d + 2.0 * b * c;
    a = a2 + ca;
    b = b2 + cb;
    c = c2 + cc;
    d = d2 + cd;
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

// Apollonian gasket distance estimator (program 12). The catalogue's
// "Apollonian gasket (tetrahedral)" construction: fold the point into the
// tetrahedral chamber with the mirror swaps x+y=0, x+z=0 and y+z=0 (all
// isometries), then apply the same sphere inversion and similarity as the
// Kleinian program. `inversion_radius` is R, `similarity_scale` S and the
// offset is julia_c.xyz. This is one published convention, not the unique 3D
// Apollonian.
inline double apollonian_distance(const PlanSdf& s, const Vec3& p) {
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
    // The three mirror planes select the fundamental chamber of the
    // tetrahedral group. Each swap is a reflection, so dr is unchanged.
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
    const double z2 = std::max(z.dot(z), min_r2);
    const double k = r2 / z2;
    z = z * k;
    z = z * sim - offset;
    dr *= sim * k;
    if (!std::isfinite(dr) || dr > 1e30) {
      dr = 1e30;
      break;
    }
    if (z.dot(z) > 1e12) break;
  }
  return z.len() / std::max(dr, 1e-12) * scale;
}

// Koch snowflake prism distance estimator (program 13). The cross-section is
// the fold-based Koch snowflake SDF published by Kathy kfahn22
// (sdf/kochSDF.glsl). It folds the plane onto the snowflake's symmetry, then
// takes the distance to the base triangle's edge. Its raw output is ~3x the
// true distance, so kSdfKochDistanceScale makes it conservative. `julia_c[0]`
// is the slab half-thickness: the prism is the cross-section extruded along z,
// and max(cross, |z| - half) is a safe bound at the sharp edge.
inline double koch_prism_distance(const PlanSdf& s, const Vec3& p) {
  const double scale = s.scale > 0.0 ? s.scale : 1.0;
  const Vec3 q = (p - s.center) * (1.0 / scale);
  const double half = std::max(1e-6, s.julia_c[0]);
  const double r3 = std::sqrt(3.0);
  // Work in the integer-triangle space the fold is written for.
  double x = std::fabs(3.0 * q.x);
  double y = std::fabs(3.0 * q.y);
  {
    const double nx = x - r3 * y;
    const double ny = y + r3 * x;
    x = nx;
    y = ny;
  }
  y -= 1.0;
  double w = 0.5;
  const int iterations =
      std::max(1, std::min(kSdfMaxIterations, s.iterations));
  for (int i = 0; i < iterations; ++i) {
    const double ax = std::fabs(x);
    const double mx = 0.5 * (r3 * y - 3.0 * ax);
    const double my = 0.5 * (3.0 * y + r3 * ax);
    x = -0.5 * r3 - mx;
    y = 1.5 - my;
    w /= r3;
  }
  const double ex = std::fabs(x) - r3;
  const double edge = std::max(0.0, ex);
  const double cross = (y < 0.0 ? -1.0 : 1.0) *
                       std::sqrt(y * y + edge * edge) * w /
                       kSdfKochDistanceScale;
  const double slab = std::fabs(q.z) - half;
  return std::max(cross, slab) * scale;
}

// True 3D Koch surface (program 15). The attractor of four maps f_i(p) =
// (p + v_i)/2 at the tetrahedron's unit vertices is a surface of dimension 2
// (4 maps x 1/2) with no interior: the Koch tetrahedron, bumps on every face.
// The tetrahedral mirror fold maps any point of the attractor into the piece
// at v0, whose first approximation is the face opposite v0 (the triangle with
// vertices (1,0,0)/sqrt(3), (0,1,0)/sqrt(3), (0,0,1)/sqrt(3)). Peeling that
// map back with z -> 2z - v0 and dividing by the accumulated 2^n gives a
// distance to the attractor; the minimum over levels keeps the estimate
// conservative. `julia_c[0]` is the shell's half-thickness, so the zero set is
// the thickened surface rather than an infinitely thin sheet.
inline void koch_surface_chamber_fold(Vec3* point) {
  Vec3 z = *point;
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
  *point = z;
}

inline double koch_surface_triangle_distance(const Vec3& z) {
  const double inv_sqrt3 = 1.0 / std::sqrt(3.0);
  const double t = (z.x + z.y + z.z) * inv_sqrt3 - 1.0 / 3.0;
  const Vec3 projected{z.x - t * inv_sqrt3, z.y - t * inv_sqrt3,
                       z.z - t * inv_sqrt3};
  const double lateral = std::max({0.0, -projected.x, -projected.y,
                                   -projected.z}) *
                         std::sqrt(1.5);
  return std::hypot(t, lateral);
}

inline double koch_surface_distance(const PlanSdf& s, const Vec3& p) {
  const double scale = s.scale > 0.0 ? s.scale : 1.0;
  const Vec3 q = (p - s.center) * (1.0 / scale);
  const double half = std::max(1e-6, s.julia_c[0]);
  const double inv_sqrt3 = 1.0 / std::sqrt(3.0);
  const Vec3 v0{inv_sqrt3, inv_sqrt3, inv_sqrt3};
  Vec3 z = q;
  double dr = 1.0;
  double best = 1e30;
  const int iterations =
      std::max(1, std::min(kSdfMaxIterations, s.iterations));
  for (int i = 0; i < iterations; ++i) {
    koch_surface_chamber_fold(&z);
    best = std::min(best, koch_surface_triangle_distance(z) / dr);
    z = z * 2.0 - v0;
    dr *= 2.0;
    if (!std::isfinite(z.x) || !std::isfinite(z.y) || !std::isfinite(z.z) ||
        dr > 1e30) {
      break;
    }
  }
  return (best * kSdfKochSurfaceDistanceFactor - half) * scale;
}

// Polyhedral KIFS (program 14): a kaleidoscopic IFS that reflects the point
// across each face plane of a regular solid (a reflection is an isometry),
// then scales and translates. A plane and its negative cut the same plane, so
// the table keeps one of each antipodal pair: tetrahedron 4, octahedron 4,
// dodecahedron 6, icosahedron 10. The scale multiplies the derivative
// exactly, as in the Sierpinski fold.
inline int sdf_polyhedron_planes(int mode, Vec3* planes) {
  constexpr double kPhi = 1.6180339887498949;
  const double inv_sqrt3 = 1.0 / std::sqrt(3.0);
  const double inv_dodeca = 1.0 / std::sqrt(1.0 + kPhi * kPhi);
  switch (mode) {
    case kSdfPolyhedronOctahedron:
      planes[0] = Vec3{1.0, 1.0, 1.0} * inv_sqrt3;
      planes[1] = Vec3{1.0, 1.0, -1.0} * inv_sqrt3;
      planes[2] = Vec3{1.0, -1.0, 1.0} * inv_sqrt3;
      planes[3] = Vec3{-1.0, 1.0, 1.0} * inv_sqrt3;
      return 4;
    case kSdfPolyhedronDodecahedron:
      planes[0] = Vec3{0.0, 1.0, kPhi} * inv_dodeca;
      planes[1] = Vec3{0.0, 1.0, -kPhi} * inv_dodeca;
      planes[2] = Vec3{1.0, kPhi, 0.0} * inv_dodeca;
      planes[3] = Vec3{1.0, -kPhi, 0.0} * inv_dodeca;
      planes[4] = Vec3{kPhi, 0.0, 1.0} * inv_dodeca;
      planes[5] = Vec3{kPhi, 0.0, -1.0} * inv_dodeca;
      return 6;
    case kSdfPolyhedronIcosahedron:
      planes[0] = Vec3{1.0, 1.0, 1.0} * inv_sqrt3;
      planes[1] = Vec3{1.0, 1.0, -1.0} * inv_sqrt3;
      planes[2] = Vec3{1.0, -1.0, 1.0} * inv_sqrt3;
      planes[3] = Vec3{-1.0, 1.0, 1.0} * inv_sqrt3;
      planes[4] = Vec3{0.0, 1.0 / kPhi, kPhi} * inv_sqrt3;
      planes[5] = Vec3{0.0, 1.0 / kPhi, -kPhi} * inv_sqrt3;
      planes[6] = Vec3{1.0 / kPhi, kPhi, 0.0} * inv_sqrt3;
      planes[7] = Vec3{1.0 / kPhi, -kPhi, 0.0} * inv_sqrt3;
      planes[8] = Vec3{kPhi, 0.0, 1.0 / kPhi} * inv_sqrt3;
      planes[9] = Vec3{kPhi, 0.0, -1.0 / kPhi} * inv_sqrt3;
      return 10;
    case kSdfPolyhedronTetrahedron:
    default:
      planes[0] = Vec3{1.0, 1.0, 1.0} * inv_sqrt3;
      planes[1] = Vec3{1.0, -1.0, -1.0} * inv_sqrt3;
      planes[2] = Vec3{-1.0, 1.0, -1.0} * inv_sqrt3;
      planes[3] = Vec3{-1.0, -1.0, 1.0} * inv_sqrt3;
      return 4;
  }
}

inline double polyhedral_kifs_distance(const PlanSdf& s, const Vec3& p) {
  const double scale = s.scale > 0.0 ? s.scale : 1.0;
  Vec3 z = (p - s.center) * (1.0 / scale);
  const Vec3 offset{s.julia_c[0], s.julia_c[1], s.julia_c[2]};
  Vec3 planes[10];
  const int plane_count = sdf_polyhedron_planes(s.polyhedron, planes);
  const int iterations =
      std::max(1, std::min(kSdfMaxIterations, s.iterations));
  double fold = 1.0;
  for (int i = 0; i < iterations; ++i) {
    // Mirror the point into the solid's fundamental chamber. Reflections are
    // isometries, so only the scale step changes the derivative.
    for (int j = 0; j < plane_count; ++j) {
      const double d = z.dot(planes[j]);
      if (d < 0.0) z = z - planes[j] * (2.0 * d);
    }
    z = z * s.fold_scale - offset;
    fold *= s.fold_scale;
  }
  return z.len() / std::max(std::fabs(fold), 1e-12) * scale;
}

// Periodic minimal surfaces (program 17): gyroid, Schwarz P and Schwarz D.
// These are trigonometric fields, not fractals. The catalogue's estimate is
// `d = |g| / |grad g|`, which is the distance to the zero set only close to
// it; `kSdfPeriodicStepScaleMax` caps the march because it is not a true
// bound far away. `params.x` (the plan's `power`) is the frequency: the point
// is multiplied before the trig, so a larger value repeats the surface more
// often. `julia_c[0]` is the shell's half-thickness (the Koch row's slot), so
// the zero set is `|d| = half` rather than an infinitely thin sheet.
inline double periodic_surface_distance(const PlanSdf& s, const Vec3& p) {
  const double scale = s.scale > 0.0 ? s.scale : 1.0;
  const Vec3 q = (p - s.center) * (1.0 / scale);
  const double frequency = s.power > 0.0 ? s.power : 1.0;
  const double x = q.x * frequency;
  const double y = q.y * frequency;
  const double z = q.z * frequency;
  const double sx = std::sin(x), cx = std::cos(x);
  const double sy = std::sin(y), cy = std::cos(y);
  const double sz = std::sin(z), cz = std::cos(z);
  double g = 0.0;
  Vec3 grad;
  switch (s.variant) {
    case kSdfPeriodicSchwarzP:
      // cos x + cos y + cos z.
      g = cx + cy + cz;
      grad = Vec3{-sx, -sy, -sz};
      break;
    case kSdfPeriodicSchwarzD:
      // cos x cos y cos z - sin x sin y sin z.
      g = cx * cy * cz - sx * sy * sz;
      grad = Vec3{-sx * cy * cz - cx * sy * sz,
                  -cx * sy * cz - sx * cy * sz,
                  -cx * cy * sz - sx * sy * cz};
      break;
    case kSdfPeriodicGyroid:
    default:
      // sin x cos y + sin y cos z + sin z cos x.
      g = sx * cy + sy * cz + sz * cx;
      grad = Vec3{cx * cy - sz * sx, -sx * sy + cy * cz, -sy * sz + cz * cx};
      break;
  }
  // The gradient is with respect to the scaled point, so the frequency
  // multiplies it and `scale` converts the local estimate back to scene units.
  const double grad_len = grad.len() * frequency;
  const double distance = std::fabs(g) / std::max(grad_len, 1e-9);
  const double half = std::max(1e-6, s.julia_c[0]);
  return (distance - half) * scale;
}

// Planar escape-time reliefs (program 18): a 2D escape-time set in (x, y)
// extruded into a slab along z. `meta2.x` selects the set (Mandelbrot, Burning
// Ship, Tricorn, Celtic, Buffalo) and `julia_c[0]` is the slab half-thickness.
// The estimate is the usual escape-time distance estimator
// `0.5 log(r) r / |z'|`, positive outside the set and negative inside (the
// catalogue's practical signed form). The interior magnitude is only
// heuristic, so the march caps its step at `kSdfPlanarStepScaleMax`, and the
// slab is the exact intersection `max(2D, |z| - half)` (with the diagonal
// distance outside both).
inline double planar_relief_distance(const PlanSdf& s, const Vec3& p) {
  const double scale = s.scale > 0.0 ? s.scale : 1.0;
  const Vec3 q = (p - s.center) * (1.0 / scale);
  // c = the 2D point; every listed set is a Mandelbrot-family iteration.
  const double cx = q.x;
  const double cy = q.y;
  double zx = 0.0, zy = 0.0;
  // Derivative of the orbit with respect to c: dz = d z / d c.
  double dx = 0.0, dy = 0.0;
  double r2 = 0.0;
  const double bailout = std::max(1e-9, s.bailout);
  const double bailout2 = bailout * bailout;
  const int iterations = std::max(1, std::min(kSdfMaxIterations, s.iterations));
  for (int i = 0; i < iterations; ++i) {
    if (r2 > bailout2) break;
    // Use the previous z in every branch; the derivative is updated from it.
    double nx = 0.0, ny = 0.0;
    double ndx = 0.0, ndy = 0.0;
    switch (s.variant) {
      case kSdfPlanarBurningShip: {
        // (|Re z| + i |Im z|)^2 + c.
        const double ax = std::fabs(zx), ay = std::fabs(zy);
        const double sx = zx < 0.0 ? -1.0 : 1.0;
        const double sy = zy < 0.0 ? -1.0 : 1.0;
        const double adx = sx * dx, ady = sy * dy;
        nx = ax * ax - ay * ay + cx;
        ny = 2.0 * ax * ay + cy;
        ndx = 2.0 * (ax * adx - ay * ady) + 1.0;
        ndy = 2.0 * (ax * ady + ay * adx);
        break;
      }
      case kSdfPlanarTricorn: {
        // conj(z)^2 + c.
        nx = zx * zx - zy * zy + cx;
        ny = -2.0 * zx * zy + cy;
        ndx = 2.0 * (zx * dx - zy * dy) + 1.0;
        ndy = -2.0 * (zx * dy + zy * dx);
        break;
      }
      case kSdfPlanarCeltic: {
        // (|Re(z^2)| + i Im(z^2)) + c.
        const double wx = zx * zx - zy * zy;
        const double wy = 2.0 * zx * zy;
        const double dwx = 2.0 * (zx * dx - zy * dy);
        const double dwy = 2.0 * (zx * dy + zy * dx);
        const double sw = wx < 0.0 ? -1.0 : 1.0;
        nx = std::fabs(wx) + cx;
        ny = wy + cy;
        ndx = sw * dwx + 1.0;
        ndy = dwy;
        break;
      }
      case kSdfPlanarBuffalo: {
        // (|Re z| - i |Im z|)^2 + c.
        const double ax = std::fabs(zx), ay = -std::fabs(zy);
        const double sx = zx < 0.0 ? -1.0 : 1.0;
        const double sy = zy < 0.0 ? -1.0 : 1.0;
        const double adx = sx * dx, ady = -sy * dy;
        nx = ax * ax - ay * ay + cx;
        ny = 2.0 * ax * ay + cy;
        ndx = 2.0 * (ax * adx - ay * ady) + 1.0;
        ndy = 2.0 * (ax * ady + ay * adx);
        break;
      }
      case kSdfPlanarMandelbrot:
      default: {
        // z^2 + c (the Mandelbrot set; also the Julia template when a
        // constant is added later).
        nx = zx * zx - zy * zy + cx;
        ny = 2.0 * zx * zy + cy;
        ndx = 2.0 * (zx * dx - zy * dy) + 1.0;
        ndy = 2.0 * (zx * dy + zy * dx);
        break;
      }
    }
    zx = nx;
    zy = ny;
    dx = ndx;
    dy = ndy;
    r2 = zx * zx + zy * zy;
  }
  const double r = std::sqrt(r2);
  const double rr = std::max(r, 1.0);
  const double dlen = std::sqrt(dx * dx + dy * dy);
  const double estimate = 0.5 * std::log(rr) * rr / std::max(dlen, 1e-9);
  const bool escaped = r2 > bailout2;
  const double d2 =
      escaped ? estimate : -std::max(estimate, kSdfPlanarInteriorFloor);
  const double half = std::max(1e-6, s.julia_c[0]);
  const double slab = std::fabs(q.z) - half;
  // Outside both the 2D set and the slab, the diagonal is the true distance;
  // everywhere else the intersection's max is the conservative bound.
  const double d = d2 > 0.0 && slab > 0.0
                       ? std::sqrt(d2 * d2 + slab * slab)
                       : std::max(d2, slab);
  return d * scale;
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
    case kSdfApollonianProgram:
      return apollonian_distance(s, p);
    case kSdfKochProgram:
      return koch_prism_distance(s, p);
    case kSdfPolyhedralProgram:
      return polyhedral_kifs_distance(s, p);
    case kSdfKochSurfaceProgram:
      return koch_surface_distance(s, p);
    case kSdfBicomplexJuliaProgram:
      return bicomplex_julia_distance(s, p);
    case kSdfPeriodicSurfaceProgram:
      return periodic_surface_distance(s, p);
    case kSdfPlanarReliefProgram:
      return planar_relief_distance(s, p);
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

// The program's DE with the optional warp stack in front. Warps live in the
// item's local space, so the query point is mapped in, deformed, mapped back
// and the base estimate is rescaled by the warps' accumulated distance
// factor. No warps is exactly the old path (one call, no arithmetic).
inline double sdf_shape_distance(const PlanSdf& s, const Vec3& p) {
  if (s.warps.empty()) return sdf_program_distance(s, p);
  const double scale = s.scale > 0.0 ? s.scale : 1.0;
  Vec3 local = (p - s.center) * (1.0 / scale);
  double de_scale = 1.0;
  sdf_apply_warps(s, &local, &de_scale);
  const Vec3 warped = s.center + local * scale;
  return sdf_program_distance(s, warped) * de_scale;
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
  // The periodic-surface estimate is only a local bound, so cap its step too.
  if (s.program == kSdfPeriodicSurfaceProgram) {
    step = std::min(step, kSdfPeriodicStepScaleMax);
  }
  // The planar relief's interior sign is heuristic, so cap its step too.
  if (s.program == kSdfPlanarReliefProgram) {
    step = std::min(step, kSdfPlanarStepScaleMax);
  }
  const int steps = std::max(1, std::min(kSdfMaxSteps, s.max_steps));
  double t = start;
  for (int i = 0; i < steps; ++i) {
    const Vec3 p = r.o + r.d * t;
    const double dist = sdf_shape_distance(s, p);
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
  const Vec3 n = k0 * sdf_shape_distance(s, p + k0 * h) +
                 k1 * sdf_shape_distance(s, p + k1 * h) +
                 k2 * sdf_shape_distance(s, p + k2 * h) +
                 k3 * sdf_shape_distance(s, p + k3 * h);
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
