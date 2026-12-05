// pt_types.h — shared CPU/GPU layouts for the Apple Silicon path-tracer lab.
//
// Every GPU struct is 16-byte aligned and mirrored byte-for-byte in
// kernels.metal. The static_assert block in kernels.metal guards the MSL side.
#pragma once

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <cstring>
#include <limits>

namespace pt {

constexpr float kPi = 3.14159265358979323846f;
constexpr float kInf = std::numeric_limits<float>::infinity();

inline float clampf(float x, float lo, float hi) { return std::fmin(hi, std::fmax(lo, x)); }
inline float saturate(float x) { return clampf(x, 0.0f, 1.0f); }
inline float luminance(float r, float g, float b) { return 0.2126f * r + 0.7152f * g + 0.0722f * b; }

struct V3 {
  float x = 0, y = 0, z = 0;
  V3() = default;
  V3(float a, float b, float c) : x(a), y(b), z(c) {}
  explicit V3(float s) : x(s), y(s), z(s) {}
  float operator[](int i) const { return i == 0 ? x : (i == 1 ? y : z); }
  float &operator[](int i) { return i == 0 ? x : (i == 1 ? y : z); }
};

inline V3 operator+(V3 a, V3 b) { return {a.x + b.x, a.y + b.y, a.z + b.z}; }
inline V3 operator-(V3 a, V3 b) { return {a.x - b.x, a.y - b.y, a.z - b.z}; }
inline V3 operator-(V3 a) { return {-a.x, -a.y, -a.z}; }
inline V3 operator*(V3 a, float s) { return {a.x * s, a.y * s, a.z * s}; }
inline V3 operator*(float s, V3 a) { return a * s; }
inline V3 operator*(V3 a, V3 b) { return {a.x * b.x, a.y * b.y, a.z * b.z}; }
inline V3 operator/(V3 a, float s) { return a * (1.0f / s); }
inline V3 &operator+=(V3 &a, V3 b) { a = a + b; return a; }
inline V3 &operator*=(V3 &a, float s) { a = a * s; return a; }
inline float dot(V3 a, V3 b) { return a.x * b.x + a.y * b.y + a.z * b.z; }
inline V3 cross(V3 a, V3 b) {
  return {a.y * b.z - a.z * b.y, a.z * b.x - a.x * b.z, a.x * b.y - a.y * b.x};
}
inline float length(V3 a) { return std::sqrt(dot(a, a)); }
inline V3 normalize(V3 a) {
  float l = length(a);
  return l > 0 ? a / l : V3(0, 0, 0);
}
inline V3 vmin(V3 a, V3 b) { return {std::fmin(a.x, b.x), std::fmin(a.y, b.y), std::fmin(a.z, b.z)}; }
inline V3 vmax(V3 a, V3 b) { return {std::fmax(a.x, b.x), std::fmax(a.y, b.y), std::fmax(a.z, b.z)}; }
inline V3 lerp(V3 a, V3 b, float t) { return a + (b - a) * t; }
inline void basis(V3 n, V3 &t, V3 &b) {
  float s = n.z >= 0.0f ? 1.0f : -1.0f;
  float a = -1.0f / (s + n.z);
  float c = n.x * n.y * a;
  t = V3(1.0f + s * n.x * n.x * a, s * c, -s * n.x);
  b = V3(c, s + n.y * n.y * a, -n.y);
}

// ── GPU-visible POD layouts (mirrored in kernels.metal) ─────────────────────
struct alignas(16) F4 {
  float x = 0, y = 0, z = 0, w = 0;
};

struct alignas(16) U4 {
  uint32_t x = 0, y = 0, z = 0, w = 0;
};

inline F4 f4(float x, float y, float z, float w) { return {x, y, z, w}; }
inline F4 f4(V3 v, float w = 0) { return {v.x, v.y, v.z, w}; }
inline F4 f4(float x) { return {x, x, x, x}; }
inline U4 u4(uint32_t x, uint32_t y, uint32_t z, uint32_t w) { return {x, y, z, w}; }
inline V3 xyz(F4 v) { return {v.x, v.y, v.z}; }

// 48 B. Traversal only: origin, two edges. Material/meta lives in TriMeta so
// the hot leaf test touches 3 vectors, not a 100+ B shading record.
struct alignas(16) Tri {
  F4 v0;  // xyz v0, w reserved
  F4 e1;  // xyz v1-v0
  F4 e2;  // xyz v2-v0
};
static_assert(sizeof(Tri) == 48, "Tri must be 48 B");

// 32 B. Fetched once per hit, on both software and hardware traversal paths.
struct alignas(16) TriMeta {
  F4 n;    // xyz unit geometric normal, w area
  U4 ids;  // x material, y light index (0xffffffff none), z original index
};
static_assert(sizeof(TriMeta) == 32, "TriMeta must be 32 B");

// 48 B. type: 0 diffuse, 1 metal, 2 dielectric.
struct alignas(16) Material {
  F4 albedo_rough;  // rgb albedo, w roughness
  F4 emission;      // rgb emission, w type
  F4 params;        // x ior, y transmission, z specular, w reserved
};
static_assert(sizeof(Material) == 48, "Material must be 48 B");

// 64 B. One record per emissive triangle. Two-sided area light.
struct alignas(16) Light {
  F4 v0;  // xyz v0, w area
  F4 e1;  // xyz v1-v0, w triangle index (uint bits)
  F4 e2;  // xyz v2-v0, w normalized CDF
  F4 le;  // rgb emission, w power weight
};
static_assert(sizeof(Light) == 64, "Light must be 64 B");

// 32 B. w lanes hold uint bit patterns: bmin.w=leftFirst, bmax.w=count.
// count==0 => internal node; leftFirst is the left child, right=left+1.
struct alignas(16) BVHNode {
  F4 bmin;
  F4 bmax;
};
static_assert(sizeof(BVHNode) == 32, "BVHNode must be 32 B");

struct alignas(16) Camera {
  F4 pos;
  F4 forward;
  F4 right;
  F4 up;
  F4 params;  // x tanHalfFov, y aspect, z focusDist, w aperture
};
static_assert(sizeof(Camera) == 80, "Camera must be 80 B");

struct alignas(16) Params {
  U4 dims;      // width, height, samplesPerDispatch, sampleOffset
  U4 path;      // maxBounces, frameSeed, lightCount, flags
  F4 misc;      // x sceneEps, y exposure, z clamp, w reserved
  F4 envSky;    // rgb sky, w intensity
  F4 envGround; // rgb ground
  U4 counts;    // triCount, nodeCount, materialCount, pathCount
  U4 extra;     // rayCapacity, shadowCapacity, deadCapacity, pad
};
static_assert(sizeof(Params) == 112, "Params must be 112 B");

struct alignas(16) Stage {
  U4 slots;  // x read queue slot, y write queue slot
};
static_assert(sizeof(Stage) == 16, "Stage must be 16 B");

// 48 B. flags bit0 = primary, bit1 = shadow? (reserved)
struct alignas(16) Ray {
  F4 o;
  F4 d;
  U4 info;  // x path id, y flags, z bounce
};
static_assert(sizeof(Ray) == 48, "Ray must be 48 B");

// 32 B. tuv = (t, bary u, bary v, primitive id).
struct alignas(16) Hit {
  F4 tuv;
  U4 info;  // x path id, y bounce, z hit flag
};
static_assert(sizeof(Hit) == 32, "Hit must be 32 B");

// 64 B. d.w = max distance; weight = throughput * f * cos * Le * MIS / p_light.
struct alignas(16) ShadowRay {
  F4 o;
  F4 d;
  F4 weight;
  U4 info;  // x path id, y bounce
};
static_assert(sizeof(ShadowRay) == 64, "ShadowRay must be 64 B");

// 80 B. One per primary sample path; survives between wavefront stages.
struct alignas(16) PathState {
  F4 throughput;  // rgb, w previous BSDF pdf
  F4 radiance;    // rgb, w previous BSDF was delta (0/1)
  F4 prevPos;     // xyz previous shading point
  F4 prevN;       // xyz previous shading normal
  U4 meta;        // x pixel, y rng state, z rng inc, w bounce
};
static_assert(sizeof(PathState) == 80, "PathState must be 80 B");

}  // namespace pt
