// tetopath — O2 noise-family gate (docs/design/29-osl-gpu-compiler.md O2,
// docs/design/29 §3/§9).
//
// Hermetic: the committed `noise_stage_a.oso` fixture plus generated `.oso`
// matrix cases go through the real pipeline (reader → IR → MSL → Metal). The
// expected values come from a direct C++ transcription of OSL 1.15.3.0's
// non-SIMD `oslnoise.h` reference path.
//
// This is *not* the `osl_parity` gate: liboslexec is test-only and not
// installed here. Noise is compared against the reference implementation with
// a small float tolerance and, independently, against basic statistical
// invariants (mean, range, periodicity). docs/design/29 §9 names noise as
// "targeted at bit-exactness; compared statistically until that gate is
// green" — this test is the CPU-reference step, not the final OSL oracle.
#include <algorithm>
#include <array>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <sstream>
#include <string>
#include <vector>

#include "osl/ir.h"
#include "osl/msl_emitter.h"
#include "osl/oso_reader.h"
#include "tetopath/json.h"
#include "tetopath/material.h"
#include "tetopath/osl_surface.h"
#include "tetopath/shader_gpu.h"

using namespace tetopath;
using namespace tetopath::osl;

namespace {

int checks = 0;

void ok(bool condition, const std::string& what) {
  ++checks;
  if (!condition) {
    std::printf("FAIL %d: %s\n", checks, what.c_str());
    std::exit(1);
  }
}

void note(const std::string& what) {
  std::printf("osl_noise_smoke: %s\n", what.c_str());
}

std::string read_text(const std::string& path) {
  std::ifstream file(path, std::ios::binary);
  if (!file) return std::string();
  std::ostringstream buffer;
  buffer << file.rdbuf();
  return buffer.str();
}

std::string fmt_float(float v) {
  char buffer[64];
  std::snprintf(buffer, sizeof(buffer), "%.9g", double(v));
  return buffer;
}

// ── C++ reference: OSL 1.15.3.0 oslnoise.h, non-SIMD reference path ─────────

struct F2 {
  float x = 0, y = 0;
};
struct F3 {
  float x = 0, y = 0, z = 0;
};
struct F4 {
  float x = 0, y = 0, z = 0, w = 0;
};

uint32_t rotl(uint32_t x, uint32_t n) { return (x << n) | (x >> (32u - n)); }

std::array<uint32_t, 3> bjmix(std::array<uint32_t, 3> v) {
  uint32_t a = v[0], b = v[1], c = v[2];
  a -= c; a ^= rotl(c, 4);  c += b;
  b -= a; b ^= rotl(a, 6);  a += c;
  c -= b; c ^= rotl(b, 8);  b += a;
  a -= c; a ^= rotl(c, 16); c += b;
  b -= a; b ^= rotl(a, 19); a += c;
  c -= b; c ^= rotl(b, 4);  b += a;
  return {a, b, c};
}

uint32_t bjfinal(uint32_t a, uint32_t b, uint32_t c) {
  c ^= b; c -= rotl(b, 14);
  a ^= c; a -= rotl(c, 11);
  b ^= a; b -= rotl(a, 25);
  c ^= b; c -= rotl(b, 16);
  a ^= c; a -= rotl(c, 4);
  b ^= a; b -= rotl(a, 14);
  c ^= b; c -= rotl(b, 24);
  return c;
}

uint32_t inthash1(uint32_t k0) {
  const uint32_t start = 0xdeadbeefu + (1u << 2) + 13u;
  return bjfinal(start + k0, start, start);
}
uint32_t inthash2(uint32_t k0, uint32_t k1) {
  const uint32_t start = 0xdeadbeefu + (2u << 2) + 13u;
  return bjfinal(start + k0, start + k1, start);
}
uint32_t inthash3(uint32_t k0, uint32_t k1, uint32_t k2) {
  const uint32_t start = 0xdeadbeefu + (3u << 2) + 13u;
  return bjfinal(start + k0, start + k1, start + k2);
}
uint32_t inthash4(uint32_t k0, uint32_t k1, uint32_t k2, uint32_t k3) {
  const uint32_t start = 0xdeadbeefu + (4u << 2) + 13u;
  auto m = bjmix({start + k0, start + k1, start + k2});
  return bjfinal(m[0] + k3, m[1], m[2]);
}
uint32_t inthash5(uint32_t k0, uint32_t k1, uint32_t k2, uint32_t k3,
                  uint32_t k4) {
  const uint32_t start = 0xdeadbeefu + (5u << 2) + 13u;
  auto m = bjmix({start + k0, start + k1, start + k2});
  return bjfinal(m[0] + k3, m[1] + k4, m[2]);
}

float bits_to_01(uint32_t bits) {
  return float(bits) * float(1.0 / 4294967295.0);
}

float fade(float t) { return t * t * t * (t * (t * 6.0f - 15.0f) + 10.0f); }

int ifloor(float x) { return int(std::floor(x)); }

int imod(int a, int b) {
  int r = a % b;
  return r < 0 ? r + b : r;
}

int period_int(float p) {
  int v = int(std::floor(p));
  return v < 1 ? 1 : v;
}

float wrap(float s, float period) {
  period = std::floor(period);
  if (period < 1.0f) period = 1.0f;
  return s - period * std::floor(s / period);
}

int sel(int h, int shift) {
  return shift < 0 ? h : ((h >> shift) & 0xFF);
}

int lattice(int dim, const int key[4], const int period[4], bool periodic) {
  uint32_t k[4];
  for (int i = 0; i < 4; ++i)
    k[i] = periodic ? uint32_t(imod(key[i], period[i])) : uint32_t(key[i]);
  uint32_t h = 0;
  switch (dim) {
    case 1: h = inthash1(k[0]); break;
    case 2: h = inthash2(k[0], k[1]); break;
    case 3: h = inthash3(k[0], k[1], k[2]); break;
    default: h = inthash4(k[0], k[1], k[2], k[3]); break;
  }
  return int(h);
}

float grad1(int hash, float x) {
  int h = hash & 15;
  float g = 1.0f + float(h & 7);
  if (h & 8) g = -g;
  return g * x;
}
float grad2(int hash, float x, float y) {
  int h = hash & 7;
  float u = h < 4 ? x : y;
  float v = 2.0f * (h < 4 ? y : x);
  if (h & 1) u = -u;
  if (h & 2) v = -v;
  return u + v;
}
float grad3(int hash, float x, float y, float z) {
  int h = hash & 15;
  float u = h < 8 ? x : y;
  float v = (h < 4) ? y : ((h == 12 || h == 14) ? x : z);
  if (h & 1) u = -u;
  if (h & 2) v = -v;
  return u + v;
}
float grad4(int hash, float x, float y, float z, float w) {
  int h = hash & 31;
  float u = h < 24 ? x : y;
  float v = h < 16 ? y : z;
  float s = h < 8 ? z : w;
  if (h & 1) u = -u;
  if (h & 2) v = -v;
  if (h & 4) s = -s;
  return u + v + s;
}

float lerp(float v0, float v1, float x) { return v0 * (1.0f - x) + v1 * x; }

float bilerp(float v0, float v1, float v2, float v3, float s, float t) {
  float s1 = 1.0f - s;
  return (1.0f - t) * (v0 * s1 + v1 * s) + t * (v2 * s1 + v3 * s);
}

float trilerp(float v0, float v1, float v2, float v3, float v4, float v5,
              float v6, float v7, float s, float t, float r) {
  float s1 = 1.0f - s, t1 = 1.0f - t, r1 = 1.0f - r;
  return r1 * (t1 * (v0 * s1 + v1 * s) + t * (v2 * s1 + v3 * s)) +
         r * (t1 * (v4 * s1 + v5 * s) + t * (v6 * s1 + v7 * s));
}

float perlin_comp(int dim, F4 p, const int period[4], bool periodic,
                  int shift) {
  if (dim == 1) {
    int X = ifloor(p.x);
    float fx = p.x - float(X);
    float u = fade(fx);
    int k0[4] = {X, 0, 0, 0}, k1[4] = {X + 1, 0, 0, 0};
    float g0 = grad1(sel(lattice(1, k0, period, periodic), shift), fx);
    float g1 = grad1(sel(lattice(1, k1, period, periodic), shift), fx - 1.0f);
    return 0.2500f * lerp(g0, g1, u);
  }
  if (dim == 2) {
    int X = ifloor(p.x), Y = ifloor(p.y);
    float fx = p.x - float(X), fy = p.y - float(Y);
    float u = fade(fx), v = fade(fy);
    int k00[4] = {X, Y, 0, 0}, k10[4] = {X + 1, Y, 0, 0};
    int k01[4] = {X, Y + 1, 0, 0}, k11[4] = {X + 1, Y + 1, 0, 0};
    float g00 = grad2(sel(lattice(2, k00, period, periodic), shift), fx, fy);
    float g10 =
        grad2(sel(lattice(2, k10, period, periodic), shift), fx - 1.0f, fy);
    float g01 =
        grad2(sel(lattice(2, k01, period, periodic), shift), fx, fy - 1.0f);
    float g11 = grad2(sel(lattice(2, k11, period, periodic), shift), fx - 1.0f,
                      fy - 1.0f);
    return 0.6616f * bilerp(g00, g10, g01, g11, u, v);
  }
  if (dim == 3) {
    int X = ifloor(p.x), Y = ifloor(p.y), Z = ifloor(p.z);
    float fx = p.x - float(X), fy = p.y - float(Y), fz = p.z - float(Z);
    float u = fade(fx), v = fade(fy), w = fade(fz);
    int key[8][4] = {{X, Y, Z, 0},     {X + 1, Y, Z, 0},
                     {X, Y + 1, Z, 0}, {X + 1, Y + 1, Z, 0},
                     {X, Y, Z + 1, 0}, {X + 1, Y, Z + 1, 0},
                     {X, Y + 1, Z + 1, 0}, {X + 1, Y + 1, Z + 1, 0}};
    float dx[8] = {fx, fx - 1.0f, fx, fx - 1.0f,
                   fx, fx - 1.0f, fx, fx - 1.0f};
    float dy[8] = {fy, fy, fy - 1.0f, fy - 1.0f,
                   fy, fy, fy - 1.0f, fy - 1.0f};
    float dz[8] = {fz, fz, fz, fz, fz - 1.0f, fz - 1.0f, fz - 1.0f,
                   fz - 1.0f};
    float g[8];
    for (int i = 0; i < 8; ++i)
      g[i] = grad3(sel(lattice(3, key[i], period, periodic), shift), dx[i],
                   dy[i], dz[i]);
    return 0.9820f * trilerp(g[0], g[1], g[2], g[3], g[4], g[5], g[6], g[7],
                             u, v, w);
  }
  int X = ifloor(p.x), Y = ifloor(p.y), Z = ifloor(p.z), W = ifloor(p.w);
  float fx = p.x - float(X), fy = p.y - float(Y);
  float fz = p.z - float(Z), fw = p.w - float(W);
  float u = fade(fx), v = fade(fy), t = fade(fz), s = fade(fw);
  int key[16][4];
  float dx[16], dy[16], dz[16], dw[16];
  for (int corner = 0; corner < 16; ++corner) {
    int cx = corner & 1, cy = (corner >> 1) & 1;
    int cz = (corner >> 2) & 1, cw = (corner >> 3) & 1;
    key[corner][0] = X + cx;
    key[corner][1] = Y + cy;
    key[corner][2] = Z + cz;
    key[corner][3] = W + cw;
    dx[corner] = fx - float(cx);
    dy[corner] = fy - float(cy);
    dz[corner] = fz - float(cz);
    dw[corner] = fw - float(cw);
  }
  float g[16];
  for (int i = 0; i < 16; ++i)
    g[i] = grad4(sel(lattice(4, key[i], period, periodic), shift), dx[i],
                 dy[i], dz[i], dw[i]);
  float lo = trilerp(g[0], g[1], g[2], g[3], g[4], g[5], g[6], g[7], u, v, t);
  float hi =
      trilerp(g[8], g[9], g[10], g[11], g[12], g[13], g[14], g[15], u, v, t);
  return 0.8344f * lerp(lo, hi, s);
}

uint32_t coord_bits(int kind, float v, float period, bool periodic) {
  float q = periodic ? wrap(v, period) : v;
  if (kind == 2) return uint32_t(int(std::floor(q)));
  uint32_t bits;
  std::memcpy(&bits, &q, sizeof(bits));
  return bits;
}

uint32_t hash_coords(int dim, const uint32_t k[4], int seed, bool has_seed) {
  if (has_seed) {
    uint32_t s = uint32_t(seed);
    switch (dim) {
      case 1: return inthash2(k[0], s);
      case 2: return inthash3(k[0], k[1], s);
      case 3: return inthash4(k[0], k[1], k[2], s);
      default: return inthash5(k[0], k[1], k[2], k[3], s);
    }
  }
  switch (dim) {
    case 1: return inthash1(k[0]);
    case 2: return inthash2(k[0], k[1]);
    case 3: return inthash3(k[0], k[1], k[2]);
    default: return inthash4(k[0], k[1], k[2], k[3]);
  }
}

void cell_key(int kind, int dim, F4 p, F4 period, bool periodic, uint32_t k[4]) {
  float coord[4] = {p.x, p.y, p.z, p.w};
  float per[4] = {period.x, period.y, period.z, period.w};
  for (int i = 0; i < 4; ++i)
    k[i] = i < dim ? coord_bits(kind, coord[i], per[i], periodic) : 0u;
}

float ref_noise_f(int kind, int dim, F4 p, F4 period, bool periodic) {
  if (kind == 2 || kind == 3) {
    uint32_t k[4];
    cell_key(kind, dim, p, period, periodic, k);
    return bits_to_01(hash_coords(dim, k, 0, false));
  }
  int pi[4] = {period_int(period.x), period_int(period.y),
               period_int(period.z), period_int(period.w)};
  float r = perlin_comp(dim, p, pi, periodic, -1);
  return kind == 0 ? 0.5f * (r + 1.0f) : r;
}

F3 ref_noise_v(int kind, int dim, F4 p, F4 period, bool periodic) {
  if (kind == 2 || kind == 3) {
    uint32_t k[4];
    cell_key(kind, dim, p, period, periodic, k);
    return {bits_to_01(hash_coords(dim, k, 0, true)),
            bits_to_01(hash_coords(dim, k, 1, true)),
            bits_to_01(hash_coords(dim, k, 2, true))};
  }
  int pi[4] = {period_int(period.x), period_int(period.y),
               period_int(period.z), period_int(period.w)};
  F3 r;
  r.x = perlin_comp(dim, p, pi, periodic, 0);
  r.y = perlin_comp(dim, p, pi, periodic, 8);
  r.z = perlin_comp(dim, p, pi, periodic, 16);
  if (kind == 0) {
    r.x = 0.5f * (r.x + 1.0f);
    r.y = 0.5f * (r.y + 1.0f);
    r.z = 0.5f * (r.z + 1.0f);
  }
  return r;
}

// ── C++ reference: OSL 1.15.3.0 gabornoise.cpp/h ───────────────────────────
//
// The reference evaluates the non-SIMD `gabor`/`gabor3` path without the Dual2
// machinery, but keeps the filter setup and the sliced 2D kernel when
// `do_filter` is enabled (the OSL default). Matrices use Imath's raw
// `x[row][col]` arithmetic so the transcription follows the source directly.

constexpr float kGaborPi = 3.14159265358979323846f;
constexpr float kGaborTwoPi = 6.28318530717958647692f;

F3 gabor_add(F3 a, F3 b) { return {a.x + b.x, a.y + b.y, a.z + b.z}; }
F3 gabor_sub(F3 a, F3 b) { return {a.x - b.x, a.y - b.y, a.z - b.z}; }
F3 gabor_mul(F3 a, float s) { return {a.x * s, a.y * s, a.z * s}; }
float gabor_dot(F3 a, F3 b) { return a.x * b.x + a.y * b.y + a.z * b.z; }
float gabor_length(F3 a) { return std::sqrt(gabor_dot(a, a)); }
F3 gabor_floor(F3 a) {
  return {std::floor(a.x), std::floor(a.y), std::floor(a.z)};
}
F3 gabor_wrap3(F3 s, F3 period) {
  return {wrap(s.x, period.x), wrap(s.y, period.y), wrap(s.z, period.z)};
}

// Imath Matrix22/Matrix33 are row/column indexed; helper operators below are
// transcribed from Imath and Imathx rather than re-derived.
struct G22 {
  float x00 = 1, x01 = 0, x10 = 0, x11 = 1;
};
struct G33 {
  float x00 = 1, x01 = 0, x02 = 0;
  float x10 = 0, x11 = 1, x12 = 0;
  float x20 = 0, x21 = 0, x22 = 1;
};

G33 gabor_m33_cols(F3 a, F3 b, F3 c) {
  G33 m;
  m.x00 = a.x; m.x01 = b.x; m.x02 = c.x;
  m.x10 = a.y; m.x11 = b.y; m.x12 = c.y;
  m.x20 = a.z; m.x21 = b.z; m.x22 = c.z;
  return m;
}

G33 gabor_m33_mul(G33 a, G33 b) {
  G33 m;
  m.x00 = a.x00 * b.x00 + a.x01 * b.x10 + a.x02 * b.x20;
  m.x01 = a.x00 * b.x01 + a.x01 * b.x11 + a.x02 * b.x21;
  m.x02 = a.x00 * b.x02 + a.x01 * b.x12 + a.x02 * b.x22;
  m.x10 = a.x10 * b.x00 + a.x11 * b.x10 + a.x12 * b.x20;
  m.x11 = a.x10 * b.x01 + a.x11 * b.x11 + a.x12 * b.x21;
  m.x12 = a.x10 * b.x02 + a.x11 * b.x12 + a.x12 * b.x22;
  m.x20 = a.x20 * b.x00 + a.x21 * b.x10 + a.x22 * b.x20;
  m.x21 = a.x20 * b.x01 + a.x21 * b.x11 + a.x22 * b.x21;
  m.x22 = a.x20 * b.x02 + a.x21 * b.x12 + a.x22 * b.x22;
  return m;
}

F3 gabor_m33_mulv(G33 m, F3 v) {
  return {v.x * m.x00 + v.y * m.x10 + v.z * m.x20,
          v.x * m.x01 + v.y * m.x11 + v.z * m.x21,
          v.x * m.x02 + v.y * m.x12 + v.z * m.x22};
}

G22 gabor_m22_add(G22 a, G22 b) {
  G22 m;
  m.x00 = a.x00 + b.x00; m.x01 = a.x01 + b.x01;
  m.x10 = a.x10 + b.x10; m.x11 = a.x11 + b.x11;
  return m;
}

G22 gabor_m22_scale(G22 a, float s) {
  G22 m;
  m.x00 = a.x00 * s; m.x01 = a.x01 * s;
  m.x10 = a.x10 * s; m.x11 = a.x11 * s;
  return m;
}

G22 gabor_m22_mul(G22 a, G22 b) {
  G22 m;
  m.x00 = a.x00 * b.x00 + a.x01 * b.x10;
  m.x01 = a.x00 * b.x01 + a.x01 * b.x11;
  m.x10 = a.x10 * b.x00 + a.x11 * b.x10;
  m.x11 = a.x10 * b.x01 + a.x11 * b.x11;
  return m;
}

F2 gabor_m22_mulv(G22 m, F2 v) {
  return {m.x00 * v.x + m.x10 * v.y, m.x01 * v.x + m.x11 * v.y};
}

G22 gabor_m22_transpose(G22 m) {
  return {m.x00, m.x10, m.x01, m.x11};
}

float gabor_m22_det(G22 m) { return m.x00 * m.x11 - m.x01 * m.x10; }

G22 gabor_m22_inverse(G22 m) {
  const float r = m.x00 * m.x11 - m.x10 * m.x01;
  return {m.x11 / r, -m.x01 / r, -m.x10 / r, m.x00 / r};
}

void gabor_orthonormals(F3& v, F3& a, F3& b) {
  const float len = gabor_length(v);
  v = {v.x / len, v.y / len, v.z / len};
  a = std::fabs(v.x) < 0.9f ? F3{0.0f, v.z, -v.y} : F3{-v.z, 0.0f, v.x};
  const float alen = gabor_length(a);
  a = {a.x / alen, a.y / alen, a.z / alen};
  b = {v.y * a.z - v.z * a.y, v.z * a.x - v.x * a.z,
       v.x * a.y - v.y * a.x};
}

struct GaborParams {
  F3 omega;
  int anisotropic = 0;
  bool do_filter = true;
  float a = 0;
  float weight = 1.0f;
  float lambda = 0;
  float sqrt_lambda_inv = 0;
  float radius = 0, radius2 = 0, radius3 = 0, radius_inv = 0;
  bool periodic = false;
  F3 period;
  F3 N;
  G22 filter;
  G33 local;
  float det_filter = 0;
};

void gabor_setup_filter(GaborParams& gp, F3 dPdx, F3 dPdy) {
  F3 n{dPdx.y * dPdy.z - dPdx.z * dPdy.y,
       dPdx.z * dPdy.x - dPdx.x * dPdy.z,
       dPdx.x * dPdy.y - dPdx.y * dPdy.x};
  if (gabor_dot(n, n) < 1.0e-6f) {
    gp.do_filter = false;
    return;
  }
  F3 t, b;
  gabor_orthonormals(n, t, b);

  const G33 mtex_to_tan = gabor_m33_cols(t, b, n);
  const G33 mscreen_to_tex = gabor_m33_cols(dPdx, dPdy, F3{0.0f, 0.0f, 0.0f});
  const G33 mscreen_to_tan = gabor_m33_mul(mscreen_to_tex, mtex_to_tan);
  const G22 m_scr_tan{mscreen_to_tan.x00, mscreen_to_tan.x01,
                      mscreen_to_tan.x10, mscreen_to_tan.x11};

  constexpr float sigma_f_scr = 0.5f;
  const G22 sigma_f_scr_m{sigma_f_scr * sigma_f_scr, 0.0f, 0.0f,
                          sigma_f_scr * sigma_f_scr};
  const G22 sigma_f_tan = gabor_m22_mul(
      gabor_m22_mul(gabor_m22_transpose(m_scr_tan), sigma_f_scr_m), m_scr_tan);

  gp.N = n;
  gp.filter = sigma_f_tan;
  gp.det_filter = gabor_m22_det(sigma_f_tan);
  gp.local = mtex_to_tan;
  if (gp.det_filter < 1.0e-18f) gp.do_filter = false;
}

GaborParams gabor_params(int do_filter, F3 dPdx, F3 dPdy, int anisotropic,
                         F3 direction, float bandwidth, float impulses,
                         bool periodic, F3 period) {
  GaborParams gp;
  gp.omega = direction;
  gp.anisotropic = anisotropic;
  gp.do_filter = do_filter != 0;
  gp.weight = 1.0f;
  gp.periodic = periodic;
  gp.period = period;
  const float bw = std::min(std::max(bandwidth, 0.01f), 100.0f);
  const float two_to_bandwidth = std::exp2(bw);
  gp.a = 2.0f * ((two_to_bandwidth - 1.0f) / (two_to_bandwidth + 1.0f)) *
         2.12893403886245235863f;
  gp.radius = std::sqrt(-std::log(0.02f) / kGaborPi) / gp.a;
  gp.radius2 = gp.radius * gp.radius;
  gp.radius3 = gp.radius2 * gp.radius;
  gp.radius_inv = 1.0f / gp.radius;
  const float imp = std::min(std::max(impulses, 1.0f), 32.0f);
  gp.lambda = imp / (1.33333f * kGaborPi * gp.radius3);
  gp.sqrt_lambda_inv = 1.0f / std::sqrt(gp.lambda);
  if (gp.do_filter) gabor_setup_filter(gp, dPdx, dPdy);
  return gp;
}

void gabor_rng_init(uint32_t* seed, F3 p, int s) {
  *seed = inthash4(uint32_t(ifloor(p.x)), uint32_t(ifloor(p.y)),
                   uint32_t(ifloor(p.z)), uint32_t(s));
  if (*seed == 0) *seed = 1;
}

float gabor_rng_next(uint32_t* seed) {
  *seed *= 3039177861u;
  return float(*seed) / 4294967296.0f;
}

int gabor_poisson(uint32_t* seed, float mean) {
  const float g = std::exp(-mean);
  int em = 0;
  float t = gabor_rng_next(seed);
  while (t > g) {
    ++em;
    t *= gabor_rng_next(seed);
  }
  return em;
}

void gabor_sample(const GaborParams& gp, uint32_t* seed, F3* omega, float* phi) {
  if (gp.anisotropic == 1) {
    *omega = gp.omega;
  } else if (gp.anisotropic == 0) {
    const float omega_t = kGaborTwoPi * gabor_rng_next(seed);
    const float r = gabor_rng_next(seed);
    const float cos_omega_p = -1.0f * (1.0f - r) + 1.0f * r;
    const float sin_omega_p =
        std::sqrt(std::max(0.0f, 1.0f - cos_omega_p * cos_omega_p));
    const F3 v{std::cos(omega_t) * sin_omega_p,
               std::sin(omega_t) * sin_omega_p, cos_omega_p};
    const float l = std::sqrt(v.x * v.x + v.y * v.y + v.z * v.z);
    *omega = {v.x / l, v.y / l, v.z / l};
  } else {
    const float omega_r = std::sqrt(gp.omega.x * gp.omega.x +
                                    gp.omega.y * gp.omega.y +
                                    gp.omega.z * gp.omega.z);
    const float omega_t = kGaborTwoPi * gabor_rng_next(seed);
    *omega = {omega_r * std::cos(omega_t), omega_r * std::sin(omega_t), 0.0f};
  }
  *phi = kGaborTwoPi * gabor_rng_next(seed);
}

float gabor_kernel(float weight, F3 omega, float phi, float bandwidth, F3 x) {
  const float g = std::exp(-kGaborPi * (bandwidth * bandwidth) * gabor_dot(x, x));
  const float h = std::cos(kGaborTwoPi * gabor_dot(omega, x) + phi);
  return weight * g * h;
}

float gabor_kernel2(float weight, F2 omega, float phi, float bandwidth, F2 x) {
  const float g = std::exp(-kGaborPi * (bandwidth * bandwidth) *
                           (x.x * x.x + x.y * x.y));
  const float h = std::cos(kGaborTwoPi * (omega.x * x.x + omega.y * x.y) + phi);
  return weight * g * h;
}

// Equation 10, as in the reference `filter_gabor_kernel_2d`.
void gabor_filter2d(G22 filter, float w, float a, F2 omega, float phi,
                    float* w_f, float* a_f, F2* omega_f, float* phi_f) {
  const G22 sigma_f = filter;
  const float c_G = w;
  const F2 mu_G = omega;
  G22 sigma_G;
  sigma_G.x00 = a * a / kGaborTwoPi;
  sigma_G.x01 = 0.0f;
  sigma_G.x10 = 0.0f;
  sigma_G.x11 = a * a / kGaborTwoPi;
  const float c_F = 1.0f / (kGaborTwoPi * std::sqrt(gabor_m22_det(sigma_f)));
  const G22 sigma_F = gabor_m22_scale(
      gabor_m22_inverse(sigma_f), 1.0f / (4.0f * kGaborPi * kGaborPi));
  const G22 sigma_G_sigma_F = gabor_m22_add(sigma_G, sigma_F);
  const F2 sigma_gsf_inv_mu =
      gabor_m22_mulv(gabor_m22_inverse(sigma_G_sigma_F), mu_G);
  const float c_GF =
      c_F * c_G *
      (1.0f / (kGaborTwoPi * std::sqrt(gabor_m22_det(sigma_G_sigma_F)))) *
      std::exp(-0.5f * (sigma_gsf_inv_mu.x * mu_G.x +
                        sigma_gsf_inv_mu.y * mu_G.y));
  const G22 sigma_G_i = gabor_m22_inverse(sigma_G);
  const G22 sigma_GF = gabor_m22_inverse(
      gabor_m22_add(gabor_m22_inverse(sigma_F), sigma_G_i));
  const G22 sigma_GF_Gi = gabor_m22_mul(sigma_GF, sigma_G_i);
  const F2 mu_GF = gabor_m22_mulv(sigma_GF_Gi, mu_G);
  *w_f = c_GF;
  *a_f = std::sqrt(kGaborTwoPi * std::sqrt(gabor_m22_det(sigma_GF)));
  *omega_f = mu_GF;
  *phi_f = phi;
}

float gabor_cell(const GaborParams& gp, F3 c_i, F3 x_c_i, int seed_index) {
  uint32_t seed = 0;
  const F3 rng_p = gp.periodic ? gabor_wrap3(c_i, gp.period) : c_i;
  gabor_rng_init(&seed, rng_p, seed_index);
  const int n_impulses = gabor_poisson(&seed, gp.lambda * gp.radius3);
  float sum = 0.0f;
  for (int i = 0; i < n_impulses; ++i) {
    const float z_rng = gabor_rng_next(&seed);
    const float y_rng = gabor_rng_next(&seed);
    const float x_rng = gabor_rng_next(&seed);
    const F3 x_i_c{x_rng, y_rng, z_rng};
    const F3 x_k_i = gabor_mul(gabor_sub(x_c_i, x_i_c), gp.radius);
    F3 omega_i;
    float phi_i = 0;
    gabor_sample(gp, &seed, &omega_i, &phi_i);
    if (gabor_dot(x_k_i, x_k_i) >= gp.radius2) continue;
    if (!gp.do_filter) {
      sum += gabor_kernel(gp.weight, omega_i, phi_i, gp.a, x_k_i);
      continue;
    }
    const F3 omega_i_t = gabor_m33_mulv(gp.local, omega_i);
    const float d_i = -gabor_dot(gp.N, x_k_i);
    const float w_i_t_s = gp.weight * std::exp(-kGaborPi * (gp.a * gp.a) *
                                               (d_i * d_i));
    const F2 omega_i_t_s{omega_i_t.x, omega_i_t.y};
    const float phi_i_t_s = phi_i - kGaborTwoPi * d_i * omega_i_t.z;

    float w_i_t_s_f = 0, a_i_t_s_f = 0, phi_i_t_s_f = 0;
    F2 omega_i_t_s_f;
    gabor_filter2d(gp.filter, w_i_t_s, gp.a, omega_i_t_s, phi_i_t_s,
                   &w_i_t_s_f, &a_i_t_s_f, &omega_i_t_s_f, &phi_i_t_s_f);

    const F3 xkit = gabor_m33_mulv(gp.local, x_k_i);
    const F2 x_k_i_t{xkit.x, xkit.y};
    float gk = gabor_kernel2(w_i_t_s_f, omega_i_t_s_f, phi_i_t_s_f, a_i_t_s_f,
                             x_k_i_t);
    if (!std::isfinite(gk))
      gk = gabor_kernel(gp.weight, omega_i, phi_i, gp.a, x_k_i);
    sum += gk;
  }
  return sum;
}

float gabor_grid(const GaborParams& gp, F3 x_g, int seed) {
  const F3 floor_x_g = gabor_floor(x_g);
  const F3 x_c = gabor_sub(x_g, floor_x_g);
  float sum = 0.0f;
  for (int k = -1; k <= 1; ++k) {
    for (int j = -1; j <= 1; ++j) {
      for (int i = -1; i <= 1; ++i) {
        const F3 c{float(i), float(j), float(k)};
        sum += gabor_cell(gp, gabor_add(floor_x_g, c), gabor_sub(x_c, c), seed);
      }
    }
  }
  return sum * gp.sqrt_lambda_inv;
}

float gabor_evaluate(const GaborParams& gp, F3 p, int seed) {
  return gabor_grid(gp, gabor_mul(p, gp.radius_inv), seed);
}

float gabor_scale(const GaborParams& gp) {
  const float variance = 1.0f / (4.0f * std::sqrt(2.0f) * (gp.a * gp.a * gp.a));
  float scale = 1.0f / (3.0f * std::sqrt(variance));
  scale *= 0.5f;
  return scale;
}

float ref_gabor_f(int do_filter, F3 dPdx, F3 dPdy, int anisotropic,
                  F3 direction, float bandwidth, float impulses,
                  bool periodic, F3 p, F3 period) {
  const GaborParams gp =
      gabor_params(do_filter, dPdx, dPdy, anisotropic, direction, bandwidth,
                   impulses, periodic, period);
  return gabor_evaluate(gp, p, 0) * gabor_scale(gp);
}

F3 ref_gabor_v(int do_filter, F3 dPdx, F3 dPdy, int anisotropic,
               F3 direction, float bandwidth, float impulses, bool periodic,
               F3 p, F3 period) {
  const GaborParams gp =
      gabor_params(do_filter, dPdx, dPdy, anisotropic, direction, bandwidth,
                   impulses, periodic, period);
  const float scale = gabor_scale(gp);
  return {gabor_evaluate(gp, p, 0) * scale, gabor_evaluate(gp, p, 1) * scale,
          gabor_evaluate(gp, p, 2) * scale};
}

// ── Pipeline helpers ────────────────────────────────────────────────────────

bool metal_compile(const std::string& msl, const std::string& air) {
  const char* metal = std::getenv("TETOPATH_OSL_METAL");
  if (metal && std::string(metal) == "0") return true;
  std::string prefix;
  if (!std::getenv("DEVELOPER_DIR") &&
      std::filesystem::exists("/Applications/Xcode.app/Contents/Developer")) {
    prefix = "DEVELOPER_DIR=/Applications/Xcode.app/Contents/Developer ";
  }
  const std::string cmd = prefix + "xcrun -sdk macosx metal -x metal -c '" +
                          msl + "' -o '" + air + "'";
  return std::system(cmd.c_str()) == 0;
}

bool field_ok(double a, double b, double tol = 2e-5) {
  if (std::isfinite(a) != std::isfinite(b)) return false;
  if (!std::isfinite(a)) return true;
  return std::fabs(a - b) <= tol * std::max(1.0, std::max(std::fabs(a), std::fabs(b)));
}

struct Emitted {
  MslArtifact artifact;
  std::string error;
};

Emitted emit_oso(const std::string& text, const std::string& tag) {
  Emitted out;
  std::error_code mkdir_error;
  std::filesystem::create_directories("build/osl_noise", mkdir_error);
  const std::string path = "build/osl_noise/" + tag + ".oso";
  {
    std::ofstream file(path, std::ios::binary);
    ok(static_cast<bool>(file), "create " + path);
    file << text;
  }
  Program program;
  ParseError parse_error;
  if (!parse_oso_file(path, &program, &parse_error)) {
    out.error = "parse: " + parse_error.format();
    return out;
  }
  ir::Module module;
  ir::IrError ir_error;
  if (!ir::build_ir(program, &module, &ir_error)) {
    out.error = "IR: " + ir_error.format();
    return out;
  }
  MslEmitOptions options;
  options.role = "surface";
  MslError emit_error;
  if (!emit_msl(module, options, &out.artifact, &emit_error)) {
    out.error = emit_error.format();
    return out;
  }
  return out;
}

struct Case {
  std::string op;
  std::string name;  // optional noise-type string constant
  int dim = 3;
  int kind = 0;
  bool periodic = false;
  bool vector_result = false;
};

std::string coords_for(int dim, bool periodic) {
  switch (dim) {
    case 1: return periodic ? "u $px" : "u";
    case 2: return periodic ? "u v $px $py" : "u v";
    case 4: return periodic ? "P time $pp $pt" : "P time";
    default: return periodic ? "P $pp" : "P";
  }
}

std::string periods_expr(int dim, bool periodic) {
  if (!periodic) return "float4(0.0f)";
  switch (dim) {
    case 1: return "float4(vpx, 0.0f, 0.0f, 0.0f)";
    case 2: return "float4(vpx, vpy, 0.0f, 0.0f)";
    case 4: return "float4(vpp, vpt)";
    default: return "float4(vpp, 0.0f)";
  }
}

std::string coords_expr(int dim) {
  switch (dim) {
    case 1: return "float4(u, 0.0f, 0.0f, 0.0f)";
    case 2: return "float4(u, v, 0.0f, 0.0f)";
    case 4: return "float4(P, time)";
    default: return "float4(P, 0.0f)";
  }
}

std::string expected_call(const Case& c, const std::string& dst) {
  std::ostringstream out;
  out << dst << " = " << (c.vector_result ? "osl_noise_v" : "osl_noise_f")
      << '(' << c.kind << ", " << c.dim << ", " << coords_expr(c.dim) << ", "
      << periods_expr(c.dim, c.periodic) << ", " << (c.periodic ? 1 : 0)
      << ");";
  return out.str();
}

std::string noise_header(const std::string& shader_name,
                         const std::vector<std::string>& outputs) {
  std::ostringstream out;
  out << "OpenShadingLanguage 1.00\n";
  out << "shader " << shader_name << "\n";
  for (const std::string& line : outputs) out << line << "\n";
  out << "global\tpoint\tP\t%read{0,0} %write{2147483647,-1}\n";
  out << "global\tfloat\tu\t%read{0,0} %write{2147483647,-1}\n";
  out << "global\tfloat\tv\t%read{0,0} %write{2147483647,-1}\n";
  out << "global\tfloat\ttime\t%read{0,0} %write{2147483647,-1}\n";
  out << "const\tfloat\t$px\t4\t\t%read{0,0} %write{2147483647,-1}\n";
  out << "const\tfloat\t$py\t5\t\t%read{0,0} %write{2147483647,-1}\n";
  out << "const\tpoint\t$pp\t2 3 4\t\t%read{0,0} %write{2147483647,-1}\n";
  out << "const\tfloat\t$pt\t6\t\t%read{0,0} %write{2147483647,-1}\n";
  out << "const\tfloat\t$zero\t0\t\t%read{0,0} %write{2147483647,-1}\n";
  return out.str();
}

std::string call_line(const Case& c, const std::string& dst,
                      const std::string& name_symbol) {
  std::ostringstream out;
  out << '\t' << c.op << '\t' << dst;
  if (!c.name.empty()) out << '\t' << name_symbol;
  out << '\t' << coords_for(c.dim, c.periodic) << '\n';
  return out.str();
}

F4 sample_coords(int dim, const GpuOslSurfaceSample& s) {
  F4 p;
  switch (dim) {
    case 1: p.x = s.u; break;
    case 2: p.x = s.u; p.y = s.v; break;
    case 4: p.x = s.P[0]; p.y = s.P[1]; p.z = s.P[2]; p.w = s.time; break;
    default: p.x = s.P[0]; p.y = s.P[1]; p.z = s.P[2]; break;
  }
  return p;
}

F4 sample_periods(int dim, bool periodic) {
  F4 per;
  if (!periodic) return per;
  switch (dim) {
    case 1: per.x = 4.0f; break;
    case 2: per.x = 4.0f; per.y = 5.0f; break;
    case 4: per.x = 2.0f; per.y = 3.0f; per.z = 4.0f; per.w = 6.0f; break;
    default: per.x = 2.0f; per.y = 3.0f; per.z = 4.0f; break;
  }
  return per;
}

std::vector<GpuOslSurfaceSample> sample_corpus() {
  std::vector<GpuOslSurfaceSample> samples(64);
  for (int i = 0; i < int(samples.size()); ++i) {
    GpuOslSurfaceSample& s = samples[size_t(i)];
    s.P[0] = 0.37f * float(i % 8) - 1.84f;
    s.P[1] = 0.41f * float(i / 8) - 1.42f;
    s.P[2] = 0.07f * float(i) - 2.13f;
    s.N[0] = 0.0f;
    s.N[1] = 1.0f;
    s.N[2] = 0.0f;
    s.Ng[0] = 0.0f;
    s.Ng[1] = 1.0f;
    s.Ng[2] = 0.0f;
    s.I[0] = 0.0f;
    s.I[1] = 0.0f;
    s.I[2] = -1.0f;
    s.u = 0.11f * float(i) - 3.07f;
    s.v = 0.17f * float(i) + 0.53f;
    s.time = 0.23f * float(i) - 4.19f;
    // Non-degenerate screen derivatives so filtered gabor stays enabled:
    // |dPdx x dPdy|^2 and the uv determinant are both well above 1e-6.
    s.dPdx[0] = 0.35f;
    s.dPdx[1] = 0.10f;
    s.dPdx[2] = -0.20f;
    s.dPdy[0] = -0.05f;
    s.dPdy[1] = 0.31f;
    s.dPdy[2] = 0.12f;
    s.dudx = 0.32f;
    s.dudy = -0.03f;
    s.dvdx = 0.04f;
    s.dvdy = 0.29f;
  }
  return samples;
}

struct DispatchResult {
  bool ran = false;
  std::string error;
  std::vector<OslSurfaceValues> values;
};

DispatchResult dispatch(const MslArtifact& artifact, const std::string& tag,
                        const std::vector<GpuOslSurfaceSample>& samples) {
  DispatchResult out;
  const std::string msl = "build/osl_noise/" + tag + ".msl";
  const std::string air = "build/osl_noise/" + tag + ".air";
  {
    std::ofstream file(msl, std::ios::binary);
    ok(static_cast<bool>(file), "create " + msl);
    file << artifact.source;
  }
  ok(metal_compile(msl, air), "generated noise MSL compiles: " + tag);

  GpuOslSurfaceProgram program;
  program.source = artifact.source;
  program.entry_name = artifact.entry_name;
  program.params_struct = artifact.params_struct;
  program.result_struct = artifact.result_struct;
  program.token = artifact.entry_name.substr(std::string("osl_shade_").size());
  out.values.resize(samples.size());
  GpuOslSurfaceTiming timing;
  out.ran = gpu_osl_surface_eval(program, nullptr, 0, samples.data(),
                                 int(samples.size()), out.values.data(),
                                 &timing, &out.error);
  return out;
}

void check_value(double got, double want, const std::string& what) {
  ok(field_ok(got, want), what + " (got " + fmt_float(float(got)) + ", want " +
                              fmt_float(float(want)) + ")");
}

// ── Generated matrix batches ────────────────────────────────────────────────

std::vector<Case> scalar_matrix() {
  std::vector<Case> cases;
  const char* ops[4][2] = {{"noise", "pnoise"},
                           {"snoise", "psnoise"},
                           {"cellnoise", "pcellnoise"},
                           {"hashnoise", "phashnoise"}};
  for (int kind = 0; kind < 4; ++kind) {
    for (int dim = 1; dim <= 4; ++dim) {
      for (int periodic = 0; periodic <= 1; ++periodic) {
        Case c;
        c.op = ops[kind][periodic];
        c.kind = kind;
        c.dim = dim;
        c.periodic = periodic != 0;
        c.vector_result = false;
        cases.push_back(c);
      }
    }
  }
  // The optional noise-type string, including the real-world noise("cell",P).
  const char* names[4] = {"uperlin", "snoise", "cell", "hash"};
  for (int kind = 0; kind < 4; ++kind) {
    for (int periodic = 0; periodic <= 1; ++periodic) {
      Case c;
      c.op = periodic ? "pnoise" : "noise";
      c.name = names[kind];
      c.kind = kind;
      c.dim = 3;
      c.periodic = periodic != 0;
      c.vector_result = false;
      cases.push_back(c);
    }
  }
  return cases;
}

std::vector<Case> vector_matrix() {
  std::vector<Case> cases;
  const char* ops[4][2] = {{"noise", "pnoise"},
                           {"snoise", "psnoise"},
                           {"cellnoise", "pcellnoise"},
                           {"hashnoise", "phashnoise"}};
  for (int kind = 0; kind < 4; ++kind) {
    for (int dim = 1; dim <= 4; ++dim) {
      Case c;
      c.op = ops[kind][0];
      c.kind = kind;
      c.dim = dim;
      c.periodic = false;
      c.vector_result = true;
      cases.push_back(c);
    }
  }
  // Periodic vectors: 3D dedicated and 4D through the string-name form.
  for (int kind = 0; kind < 4; ++kind) {
    Case c;
    c.op = ops[kind][1];
    c.kind = kind;
    c.dim = 3;
    c.periodic = true;
    c.vector_result = true;
    cases.push_back(c);
  }
  const char* names[4] = {"uperlin", "snoise", "cell", "hash"};
  for (int kind = 0; kind < 4; ++kind) {
    Case c;
    c.op = "pnoise";
    c.name = names[kind];
    c.kind = kind;
    c.dim = 4;
    c.periodic = true;
    c.vector_result = true;
    cases.push_back(c);
  }
  return cases;
}

void run_scalar_batch(const std::vector<Case>& cases, int batch) {
  std::ostringstream tag;
  tag << "scalar_" << batch;
  std::ostringstream oso;
  oso << noise_header("noise_scalar_" + std::to_string(batch),
                      {"oparam\tcolor\talbedo\t0 0 0\t\t%read{2147483647,-1} %write{0,0}",
                       "oparam\tfloat\troughness\t0\t\t%read{2147483647,-1} %write{0,0}",
                       "oparam\tcolor\tf0\t0 0 0\t\t%read{2147483647,-1} %write{0,0}",
                       "oparam\tfloat\ttransmission\t0\t\t%read{2147483647,-1} %write{0,0}",
                       "oparam\tcolor\temissionColor\t0 0 0\t\t%read{2147483647,-1} %write{0,0}",
                       "oparam\tfloat\temissionWeight\t0\t\t%read{2147483647,-1} %write{0,0}"});
  for (int i = 0; i < 12; ++i) {
    oso << "temp\tfloat\t$s" << i
        << "\t%read{0,0} %write{0,0}\n";
    if (i < int(cases.size()) && !cases[size_t(i)].name.empty())
      oso << "const\tstring\t$n" << i << "\t\"" << cases[size_t(i)].name
          << "\"\t\t%read{0,0} %write{2147483647,-1}\n";
  }
  oso << "temp\tcolor\t$c0\t%read{0,0} %write{0,0}\n";
  oso << "temp\tcolor\t$c1\t%read{0,0} %write{0,0}\n";
  oso << "temp\tcolor\t$c2\t%read{0,0} %write{0,0}\n";
  oso << "code ___main___\n";
  for (int i = 0; i < 12; ++i) {
    if (i < int(cases.size())) {
      const Case& c = cases[size_t(i)];
      std::string dst = "$s" + std::to_string(i);
      oso << call_line(c, dst, "$n" + std::to_string(i));
    } else {
      oso << "\tassign\t$s" << i << "\t$zero\n";
    }
  }
  oso << "\tcolor\t$c0\t$s0\t$s1\t$s2\n";
  oso << "\tcolor\t$c1\t$s3\t$s4\t$s5\n";
  oso << "\tcolor\t$c2\t$s6\t$s7\t$s8\n";
  oso << "\tassign\troughness\t$s9\n";
  oso << "\tassign\ttransmission\t$s10\n";
  oso << "\tassign\temissionWeight\t$s11\n";
  oso << "\tassign\talbedo\t$c0\n";
  oso << "\tassign\tf0\t$c1\n";
  oso << "\tassign\temissionColor\t$c2\n";
  oso << "\tend\n";

  Emitted emitted = emit_oso(oso.str(), tag.str());
  ok(emitted.error.empty(), tag.str() + " emits: " + emitted.error);

  for (int i = 0; i < int(cases.size()); ++i) {
    const std::string expected =
        expected_call(cases[size_t(i)], "$s" + std::to_string(i));
    // The emitter mangles `$s0` to `vs0`.
    std::string mangled = expected;
    std::string::size_type at = 0;
    while ((at = mangled.find('$', at)) != std::string::npos) {
      mangled.replace(at, 1, "v");
      ++at;
    }
    ok(emitted.artifact.source.find(mangled) != std::string::npos,
       tag.str() + " emits " + mangled);
  }

  const auto samples = sample_corpus();
  DispatchResult result = dispatch(emitted.artifact, tag.str(), samples);
  if (!result.ran) {
    if (result.error.find("no Metal device") != std::string::npos) {
      note("no Metal device; GPU dispatch skipped (compile gate still ran)");
      return;
    }
    ok(false, tag.str() + " dispatch: " + result.error);
  }
  for (size_t i = 0; i < cases.size(); ++i) {
    const Case& c = cases[i];
    for (size_t s = 0; s < samples.size(); ++s) {
      const OslSurfaceValues& v = result.values[s];
      std::array<double, 12> slots = {v.albedo.x, v.albedo.y, v.albedo.z,
                                      v.f0.x, v.f0.y, v.f0.z,
                                      v.emission_color.x, v.emission_color.y,
                                      v.emission_color.z, v.roughness,
                                      v.transmission, v.emission_weight};
      const double got = slots[i];
      const float want = ref_noise_f(c.kind, c.dim, sample_coords(c.dim, samples[s]),
                                     sample_periods(c.dim, c.periodic),
                                     c.periodic);
      check_value(got, want, tag.str() + " case " + std::to_string(i) +
                                 " sample " + std::to_string(s));
    }
  }
}

void run_vector_batch(const std::vector<Case>& cases, int batch) {
  std::ostringstream tag;
  tag << "vector_" << batch;
  std::ostringstream oso;
  oso << noise_header("noise_vector_" + std::to_string(batch),
                      {"oparam\tcolor\talbedo\t0 0 0\t\t%read{2147483647,-1} %write{0,0}",
                       "oparam\tcolor\tf0\t0 0 0\t\t%read{2147483647,-1} %write{0,0}",
                       "oparam\tcolor\temissionColor\t0 0 0\t\t%read{2147483647,-1} %write{0,0}"});
  const char* slots[3] = {"albedo", "f0", "emissionColor"};
  for (int i = 0; i < 3; ++i) {
    oso << "temp\tcolor\t$v" << i << "\t%read{0,0} %write{0,0}\n";
    if (i < int(cases.size()) && !cases[size_t(i)].name.empty())
      oso << "const\tstring\t$n" << i << "\t\"" << cases[size_t(i)].name
          << "\"\t\t%read{0,0} %write{2147483647,-1}\n";
  }
  oso << "code ___main___\n";
  for (int i = 0; i < int(cases.size()); ++i) {
    const Case& c = cases[size_t(i)];
    oso << call_line(c, "$v" + std::to_string(i), "$n" + std::to_string(i));
    oso << "\tassign\t" << slots[i] << "\t$v" << i << "\n";
  }
  oso << "\tend\n";

  Emitted emitted = emit_oso(oso.str(), tag.str());
  ok(emitted.error.empty(), tag.str() + " emits: " + emitted.error);
  for (int i = 0; i < int(cases.size()); ++i) {
    std::string expected =
        expected_call(cases[size_t(i)], "$v" + std::to_string(i));
    std::string::size_type at = 0;
    while ((at = expected.find('$', at)) != std::string::npos) {
      expected.replace(at, 1, "v");
      ++at;
    }
    ok(emitted.artifact.source.find(expected) != std::string::npos,
       tag.str() + " emits " + expected);
  }

  const auto samples = sample_corpus();
  DispatchResult result = dispatch(emitted.artifact, tag.str(), samples);
  if (!result.ran) {
    if (result.error.find("no Metal device") != std::string::npos) {
      note("no Metal device; GPU dispatch skipped (compile gate still ran)");
      return;
    }
    ok(false, tag.str() + " dispatch: " + result.error);
  }
  for (size_t i = 0; i < cases.size(); ++i) {
    const Case& c = cases[i];
    for (size_t s = 0; s < samples.size(); ++s) {
      const OslSurfaceValues& v = result.values[s];
      const F3 got =
          i == 0 ? F3{float(v.albedo.x), float(v.albedo.y), float(v.albedo.z)}
          : i == 1
              ? F3{float(v.f0.x), float(v.f0.y), float(v.f0.z)}
              : F3{float(v.emission_color.x), float(v.emission_color.y),
                   float(v.emission_color.z)};
      const F3 want = ref_noise_v(c.kind, c.dim,
                                  sample_coords(c.dim, samples[s]),
                                  sample_periods(c.dim, c.periodic), c.periodic);
      check_value(got.x, want.x,
                  tag.str() + " case " + std::to_string(i) + " sample " +
                      std::to_string(s) + " x");
      check_value(got.y, want.y,
                  tag.str() + " case " + std::to_string(i) + " sample " +
                      std::to_string(s) + " y");
      check_value(got.z, want.z,
                  tag.str() + " case " + std::to_string(i) + " sample " +
                      std::to_string(s) + " z");
    }
  }
}

// ── Generated gabor batches ─────────────────────────────────────────────────

struct GaborCase {
  int dim = 3;
  bool periodic = false;
  bool vector_result = false;
  int anisotropic = 0;
  F3 direction{1.0f, 0.0f, 0.0f};
  float bandwidth = 1.0f;
  float impulses = 16.0f;
  int do_filter = 1;
};

std::string gabor_an_symbol(int anisotropic) {
  switch (anisotropic) {
    case 0: return "$an_iso";
    case 1: return "$an_aniso";
    default: return "$an_hybrid";
  }
}

std::string gabor_dir_symbol(F3 direction) {
  return direction.x != 0.0f ? "$dir_x" : "$dir_y";
}

std::string gabor_bw_symbol(float bandwidth) {
  if (bandwidth == 1.0f) return "$bw1";
  return bandwidth == 2.0f ? "$bw2" : "$bw4";
}

std::string gabor_imp_symbol(float impulses) {
  return impulses == 8.0f ? "$imp8" : "$imp16";
}

std::string gabor_coords_operands(int dim, bool periodic) {
  switch (dim) {
    case 1: return periodic ? "u $px" : "u";
    case 2: return periodic ? "u v $px $py" : "u v";
    case 4: return periodic ? "P time $pp $pt" : "P time";
    default: return periodic ? "P $pp" : "P";
  }
}

F3 gabor_sample_coords(int dim, const GpuOslSurfaceSample& s) {
  switch (dim) {
    case 1: return {s.u, 0.0f, 0.0f};
    case 2: return {s.u, s.v, 0.0f};
    default: return {s.P[0], s.P[1], s.P[2]};
  }
}

F3 gabor_periods_for(int dim) {
  switch (dim) {
    case 1: return {4.0f, 0.0f, 0.0f};
    case 2: return {4.0f, 5.0f, 0.0f};
    default: return {2.0f, 3.0f, 4.0f};
  }
}

// Mirrors the emitter's coordinate -> derivative mapping: a scalar coordinate
// uses du/dx, two scalars use (du/dx, dv/dx), and the 3D/4D forms use P's
// screen derivatives (the 4D gabor deliberately ignores t).
F3 gabor_dPdx(int dim, const GpuOslSurfaceSample& s) {
  switch (dim) {
    case 1: return {s.dudx, 0.0f, 0.0f};
    case 2: return {s.dudx, s.dvdx, 0.0f};
    default: return {s.dPdx[0], s.dPdx[1], s.dPdx[2]};
  }
}

F3 gabor_dPdy(int dim, const GpuOslSurfaceSample& s) {
  switch (dim) {
    case 1: return {s.dudy, 0.0f, 0.0f};
    case 2: return {s.dudy, s.dvdy, 0.0f};
    default: return {s.dPdy[0], s.dPdy[1], s.dPdy[2]};
  }
}

std::string gabor_header(const std::string& shader_name,
                         const std::vector<std::string>& outputs) {
  std::ostringstream out;
  out << "OpenShadingLanguage 1.00\nshader " << shader_name << "\n";
  for (const std::string& line : outputs) out << line << "\n";
  out << "global\tpoint\tP\t%read{0,0} %write{2147483647,-1}\n";
  out << "global\tfloat\tu\t%read{0,0} %write{2147483647,-1}\n";
  out << "global\tfloat\tv\t%read{0,0} %write{2147483647,-1}\n";
  out << "global\tfloat\ttime\t%read{0,0} %write{2147483647,-1}\n";
  out << "const\tfloat\t$px\t4\t\t%read{0,0} %write{2147483647,-1}\n";
  out << "const\tfloat\t$py\t5\t\t%read{0,0} %write{2147483647,-1}\n";
  out << "const\tpoint\t$pp\t2 3 4\t\t%read{0,0} %write{2147483647,-1}\n";
  out << "const\tfloat\t$pt\t6\t\t%read{0,0} %write{2147483647,-1}\n";
  out << "const\tstring\t$g\t\"gabor\"\t\t%read{0,0} %write{2147483647,-1}\n";
  out << "const\tstring\t$an_key\t\"anisotropic\"\t\t%read{0,0} %write{2147483647,-1}\n";
  out << "const\tstring\t$dir_key\t\"direction\"\t\t%read{0,0} %write{2147483647,-1}\n";
  out << "const\tstring\t$bw_key\t\"bandwidth\"\t\t%read{0,0} %write{2147483647,-1}\n";
  out << "const\tstring\t$imp_key\t\"impulses\"\t\t%read{0,0} %write{2147483647,-1}\n";
  out << "const\tstring\t$df_key\t\"do_filter\"\t\t%read{0,0} %write{2147483647,-1}\n";
  out << "const\tint\t$an_iso\t0\t\t%read{0,0} %write{2147483647,-1}\n";
  out << "const\tint\t$an_aniso\t1\t\t%read{0,0} %write{2147483647,-1}\n";
  out << "const\tint\t$an_hybrid\t2\t\t%read{0,0} %write{2147483647,-1}\n";
  out << "const\tvector\t$dir_x\t1 0 0\t\t%read{0,0} %write{2147483647,-1}\n";
  out << "const\tvector\t$dir_y\t0 1 0\t\t%read{0,0} %write{2147483647,-1}\n";
  out << "const\tfloat\t$bw1\t1\t\t%read{0,0} %write{2147483647,-1}\n";
  out << "const\tfloat\t$bw2\t2\t\t%read{0,0} %write{2147483647,-1}\n";
  out << "const\tfloat\t$bw4\t4\t\t%read{0,0} %write{2147483647,-1}\n";
  out << "const\tfloat\t$imp8\t8\t\t%read{0,0} %write{2147483647,-1}\n";
  out << "const\tfloat\t$imp16\t16\t\t%read{0,0} %write{2147483647,-1}\n";
  out << "const\tint\t$df0\t0\t\t%read{0,0} %write{2147483647,-1}\n";
  out << "const\tint\t$df1\t1\t\t%read{0,0} %write{2147483647,-1}\n";
  return out.str();
}

std::string gabor_call_line(const GaborCase& c, const std::string& dst) {
  std::ostringstream out;
  out << '\t' << (c.periodic ? "pnoise" : "noise") << '\t' << dst << "\t$g\t"
      << gabor_coords_operands(c.dim, c.periodic) << "\t$an_key\t"
      << gabor_an_symbol(c.anisotropic) << "\t$dir_key\t"
      << gabor_dir_symbol(c.direction) << "\t$bw_key\t"
      << gabor_bw_symbol(c.bandwidth) << "\t$imp_key\t"
      << gabor_imp_symbol(c.impulses) << "\t$df_key\t"
      << (c.do_filter == 0 ? "$df0" : "$df1") << "\n";
  return out.str();
}

void run_gabor_batch(const std::vector<GaborCase>& cases, bool vector_batch,
                     int batch) {
  std::ostringstream tag;
  tag << "gabor_" << (vector_batch ? "vector_" : "scalar_") << batch;
  std::ostringstream oso;
  const std::string albedo =
      "oparam\tcolor\talbedo\t0 0 0\t\t%read{2147483647,-1} %write{0,0}";
  const std::string f0 =
      "oparam\tcolor\tf0\t0 0 0\t\t%read{2147483647,-1} %write{0,0}";
  if (vector_batch) {
    oso << gabor_header("gabor_vector_" + std::to_string(batch),
                        {albedo, f0,
                         "oparam\tcolor\temissionColor\t0 0 0\t\t"
                         "%read{2147483647,-1} %write{0,0}"});
  } else {
    oso << gabor_header("gabor_scalar_" + std::to_string(batch),
                        {albedo, f0});
  }
  const int count = vector_batch ? 3 : 6;
  for (int i = 0; i < count; ++i)
    oso << "temp\t" << (vector_batch ? "color" : "float") << "\t$"
        << (vector_batch ? "v" : "s") << i << "\t%read{0,0} %write{0,0}\n";
  if (!vector_batch) {
    oso << "temp\tcolor\t$c0\t%read{0,0} %write{0,0}\n";
    oso << "temp\tcolor\t$c1\t%read{0,0} %write{0,0}\n";
  }
  oso << "code ___main___\n";
  for (int i = 0; i < count; ++i)
    oso << gabor_call_line(cases[size_t(i)],
                           std::string("$") + (vector_batch ? "v" : "s") +
                               std::to_string(i));
  if (vector_batch) {
    oso << "\tassign\talbedo\t$v0\n";
    oso << "\tassign\tf0\t$v1\n";
    oso << "\tassign\temissionColor\t$v2\n";
  } else {
    oso << "\tcolor\t$c0\t$s0\t$s1\t$s2\n";
    oso << "\tcolor\t$c1\t$s3\t$s4\t$s5\n";
    oso << "\tassign\talbedo\t$c0\n";
    oso << "\tassign\tf0\t$c1\n";
  }
  oso << "\tend\n";

  Emitted emitted = emit_oso(oso.str(), tag.str());
  ok(emitted.error.empty(), tag.str() + " emits: " + emitted.error);
  ok(emitted.artifact.source.find(vector_batch ? "osl_gabor_v("
                                               : "osl_gabor_f(") !=
         std::string::npos,
     tag.str() + " emits the gabor runtime call");

  const auto samples = sample_corpus();
  DispatchResult result = dispatch(emitted.artifact, tag.str(), samples);
  if (!result.ran) {
    if (result.error.find("no Metal device") != std::string::npos) {
      note("no Metal device; gabor dispatch skipped (compile gate still ran)");
      return;
    }
    ok(false, tag.str() + " dispatch: " + result.error);
  }
  for (size_t i = 0; i < cases.size(); ++i) {
    const GaborCase& c = cases[i];
    for (size_t s = 0; s < samples.size(); ++s) {
      const OslSurfaceValues& v = result.values[s];
      const F3 p = gabor_sample_coords(c.dim, samples[s]);
      const F3 per = c.periodic ? gabor_periods_for(c.dim) : F3{};
      const F3 dPdx = gabor_dPdx(c.dim, samples[s]);
      const F3 dPdy = gabor_dPdy(c.dim, samples[s]);
      if (vector_batch) {
        const F3 want = ref_gabor_v(c.do_filter, dPdx, dPdy, c.anisotropic,
                                    c.direction, c.bandwidth, c.impulses,
                                    c.periodic, p, per);
        const F3 got =
            i == 0 ? F3{float(v.albedo.x), float(v.albedo.y), float(v.albedo.z)}
            : i == 1
                ? F3{float(v.f0.x), float(v.f0.y), float(v.f0.z)}
                : F3{float(v.emission_color.x), float(v.emission_color.y),
                     float(v.emission_color.z)};
        check_value(got.x, want.x, tag.str() + " case " + std::to_string(i) +
                                     " sample " + std::to_string(s) + " x");
        check_value(got.y, want.y, tag.str() + " case " + std::to_string(i) +
                                     " sample " + std::to_string(s) + " y");
        check_value(got.z, want.z, tag.str() + " case " + std::to_string(i) +
                                     " sample " + std::to_string(s) + " z");
      } else {
        const float want = ref_gabor_f(c.do_filter, dPdx, dPdy, c.anisotropic,
                                       c.direction, c.bandwidth, c.impulses,
                                       c.periodic, p, per);
        const double got =
            i < 3 ? (i == 0 ? v.albedo.x : i == 1 ? v.albedo.y : v.albedo.z)
                  : (i == 3 ? v.f0.x : i == 4 ? v.f0.y : v.f0.z);
        check_value(got, want, tag.str() + " case " + std::to_string(i) +
                                  " sample " + std::to_string(s));
      }
    }
  }
}



void check_gabor() {
  std::vector<GaborCase> scalar(6);
  scalar[0] = {1, false, false, 0, {1.0f, 0.0f, 0.0f}, 1.0f, 16.0f, 1};
  scalar[1] = {2, false, false, 0, {1.0f, 0.0f, 0.0f}, 1.0f, 16.0f, 1};
  scalar[2] = {3, false, false, 0, {1.0f, 0.0f, 0.0f}, 1.0f, 16.0f, 1};
  scalar[3] = {4, false, false, 0, {1.0f, 0.0f, 0.0f}, 1.0f, 16.0f, 1};
  scalar[4] = {3, false, false, 1, {1.0f, 0.0f, 0.0f}, 4.0f, 16.0f, 0};
  scalar[5] = {3, false, false, 2, {0.0f, 1.0f, 0.0f}, 2.0f, 8.0f, 1};
  run_gabor_batch(scalar, false, 0);

  std::vector<GaborCase> vector(3);
  vector[0] = {1, true, true, 0, {1.0f, 0.0f, 0.0f}, 1.0f, 16.0f, 1};
  vector[1] = {2, true, true, 2, {0.0f, 1.0f, 0.0f}, 2.0f, 8.0f, 1};
  vector[2] = {3, true, true, 1, {1.0f, 0.0f, 0.0f}, 4.0f, 16.0f, 0};
  run_gabor_batch(vector, true, 0);

  // Guard the parity comparisons above: on this corpus the filtered reference
  // must materially differ from the unfiltered one, so a runtime that ignored
  // the filter could not pass by accident.
  double max_delta = 0.0;
  for (const GpuOslSurfaceSample& s : sample_corpus()) {
    const F3 p = gabor_sample_coords(3, s);
    const float filtered =
        ref_gabor_f(1, gabor_dPdx(3, s), gabor_dPdy(3, s), 0,
                    {1.0f, 0.0f, 0.0f}, 1.0f, 16.0f, false, p, F3{});
    const float unfiltered =
        ref_gabor_f(0, F3{}, F3{}, 0, {1.0f, 0.0f, 0.0f}, 1.0f, 16.0f, false,
                    p, F3{});
    max_delta = std::max(max_delta, double(std::fabs(filtered - unfiltered)));
  }
  ok(max_delta > 1.0e-3,
     "filtered gabor differs from unfiltered (max delta " +
         fmt_float(float(max_delta)) + ")");
}

void check_gabor_statistics() {
  uint32_t state = 0x9e3779b9u;
  auto next = [&]() {
    state = state * 1664525u + 1013904223u;
    return float(state >> 8) / float(1u << 24);
  };
  double sum = 0.0;
  double min_value = 1e9;
  double max_value = -1e9;
  const int n = 384;
  for (int i = 0; i < n; ++i) {
    const F3 p{next() * 8.0f - 4.0f, next() * 8.0f - 4.0f,
               next() * 8.0f - 4.0f};
    const float value =
        ref_gabor_f(0, F3{}, F3{}, 0, {1.0f, 0.0f, 0.0f}, 1.0f, 16.0f, false,
                    p, F3{});
    sum += value;
    min_value = std::min(min_value, double(value));
    max_value = std::max(max_value, double(value));
  }
  const double mean = sum / n;
  ok(std::fabs(mean) < 0.12,
     "gabor mean is near 0 (got " + fmt_float(float(mean)) + ")");
  ok(min_value > -1.5 && max_value < 1.5,
     "gabor stays inside [-1.5, 1.5] for the sample corpus");
  ok(max_value - min_value > 0.2, "gabor is not constant");
}

// ── Committed fixture ───────────────────────────────────────────────────────

void check_fixture(const std::string& path) {
  Emitted emitted = emit_oso(read_text(path), "fixture");
  ok(emitted.error.empty(), "fixture emits: " + emitted.error);
  const std::string& src = emitted.artifact.source;
  ok(src.find("osl_noise_v(0, 3,") != std::string::npos,
     "albedo uses 3D vector perlin noise");
  ok(src.find("osl_noise_f(2, 3,") != std::string::npos,
     "roughness uses 3D cell noise");
  ok(src.find("osl_noise_f(0, 4,") != std::string::npos,
     "f0 uses 4D periodic perlin noise");
  ok(src.find("osl_noise_f(1, 1,") != std::string::npos,
     "f0 uses 1D snoise");
  ok(src.find("osl_noise_f(3, 3,") != std::string::npos,
     "f0 uses 3D hash noise");
  ok(src.find("osl_noise_f(0, 1,") != std::string::npos,
     "transmission uses 1D periodic noise");
  ok(src.find("osl_noise_f(1, 2,") != std::string::npos,
     "emission uses 2D periodic snoise");
  ok(src.find("osl_noise_f(2, 2,") != std::string::npos,
     "emission uses 2D periodic cell noise");
  ok(src.find("osl_noise_f(3, 3,") != std::string::npos,
     "emission uses 3D periodic hash noise");
  ok(src.find("osl_noise_f(0, 2,") != std::string::npos,
     "emission weight uses 2D noise");

  const auto samples = sample_corpus();
  DispatchResult result = dispatch(emitted.artifact, "fixture", samples);
  if (!result.ran) {
    if (result.error.find("no Metal device") != std::string::npos) {
      note("no Metal device; fixture parity skipped (compile gate still ran)");
      return;
    }
    ok(false, "fixture dispatch: " + result.error);
  }
  const F4 per{2.0f, 3.0f, 4.0f, 6.0f};
  for (size_t s = 0; s < samples.size(); ++s) {
    const GpuOslSurfaceSample& sample = samples[s];
    const F4 p3{sample.P[0], sample.P[1], sample.P[2], 0.0f};
    const F4 p4{sample.P[0], sample.P[1], sample.P[2], sample.time};
    const F4 p2{sample.u, sample.v, 0.0f, 0.0f};
    const F4 p1{sample.u, 0, 0, 0};
    const F4 zero{};
    const OslSurfaceValues& v = result.values[s];
    const F3 want_albedo = ref_noise_v(0, 3, p3, zero, false);
    check_value(v.albedo.x, want_albedo.x, "fixture albedo.x");
    check_value(v.albedo.y, want_albedo.y, "fixture albedo.y");
    check_value(v.albedo.z, want_albedo.z, "fixture albedo.z");
    check_value(v.roughness, ref_noise_f(2, 3, p3, zero, false),
                "fixture roughness");
    check_value(v.f0.x, ref_noise_f(0, 4, p4, per, true), "fixture f0.x");
    check_value(v.f0.y, ref_noise_f(1, 1, p1, zero, false), "fixture f0.y");
    check_value(v.f0.z, ref_noise_f(3, 3, p3, zero, false), "fixture f0.z");
    check_value(v.transmission, ref_noise_f(0, 1, p1, F4{4, 0, 0, 0}, true),
                "fixture transmission");
    check_value(v.emission_color.x,
                ref_noise_f(1, 2, p2, F4{4, 4, 0, 0}, true),
                "fixture emissionColor.x");
    check_value(v.emission_color.y,
                ref_noise_f(2, 2, p2, F4{4, 4, 0, 0}, true),
                "fixture emissionColor.y");
    check_value(v.emission_color.z, ref_noise_f(3, 3, p3, per, true),
                "fixture emissionColor.z");
    check_value(v.emission_weight, ref_noise_f(0, 2, p2, zero, false),
                "fixture emissionWeight");
  }
}

// ── Diagnostics ─────────────────────────────────────────────────────────────

std::string single_oso(const std::string& output_lines,
                       const std::string& extra_symbols,
                       const std::string& op_line) {
  std::ostringstream out;
  out << "OpenShadingLanguage 1.00\nshader noise_error\n";
  out << output_lines;
  out << "global\tpoint\tP\t%read{0,0} %write{2147483647,-1}\n";
  out << "global\tfloat\tu\t%read{0,0} %write{2147483647,-1}\n";
  out << extra_symbols;
  out << "code ___main___\n" << op_line << "\n\tend\n";
  return out.str();
}

void expect_error(const std::string& tag, const std::string& oso,
                  const std::string& needle) {
  Emitted emitted = emit_oso(oso, tag);
  ok(!emitted.error.empty(), tag + " is rejected");
  ok(emitted.error.find(needle) != std::string::npos,
     tag + " error names '" + needle + "' (got: " + emitted.error + ")");
}

void check_diagnostics() {
  const std::string float_out =
      "oparam\tfloat\troughness\t0\t\t%read{2147483647,-1} %write{0,0}\n";
  const std::string color_out =
      "oparam\tcolor\talbedo\t0 0 0\t\t%read{2147483647,-1} %write{0,0}\n";

  expect_error("simplex_op", single_oso(float_out, "", "\tsimplexnoise\troughness\tP"),
               "simplex");

  const std::string gabor_symbols =
      "const\tstring\t$g\t\"gabor\"\t\t%read{0,0} %write{2147483647,-1}\n"
      "const\tstring\t$df\t\"do_filter\"\t\t%read{0,0} %write{2147483647,-1}\n"
      "const\tint\t$zero\t0\t\t%read{0,0} %write{2147483647,-1}\n"
      "const\tint\t$one\t1\t\t%read{0,0} %write{2147483647,-1}\n"
      "const\tpoint\t$pp\t2 3 4\t\t%read{0,0} %write{2147483647,-1}\n";
  Emitted gabor_ok = emit_oso(
      single_oso(float_out, gabor_symbols,
                 "\tnoise\troughness\t$g\tP\t$df\t$zero"),
      "gabor_unfiltered");
  ok(gabor_ok.error.empty(), "unfiltered gabor emits: " + gabor_ok.error);
  ok(gabor_ok.artifact.source.find("osl_gabor_f(") != std::string::npos,
     "unfiltered gabor emits the scalar runtime call");
  ok(gabor_ok.artifact.source.find("hit.dPdx") == std::string::npos,
     "unfiltered gabor skips the derivative transport");

  Emitted gabor_color_ok = emit_oso(
      single_oso(color_out, gabor_symbols,
                 "\tnoise\talbedo\t$g\tP\t$df\t$zero"),
      "gabor_color");
  ok(gabor_color_ok.error.empty(),
     "unfiltered color gabor emits: " + gabor_color_ok.error);
  ok(gabor_color_ok.artifact.source.find("osl_gabor_v(") != std::string::npos,
     "unfiltered color gabor emits the triple runtime call");

  Emitted gabor_periodic_ok = emit_oso(
      single_oso(float_out, gabor_symbols,
                 "\tpnoise\troughness\t$g\tP\t$pp\t$df\t$zero"),
      "gabor_periodic");
  ok(gabor_periodic_ok.error.empty(),
     "periodic gabor emits: " + gabor_periodic_ok.error);
  ok(gabor_periodic_ok.artifact.source.find("osl_gabor_f(") !=
         std::string::npos,
     "periodic gabor emits the scalar runtime call");

  // The direct opcode form defaults to do_filter=1, matching OSL.
  Emitted gabor_default_filter = emit_oso(
      single_oso(float_out, "", "\tgabornoise\troughness\tP"),
      "gabor_default_filter");
  ok(gabor_default_filter.error.empty(),
     "default-filtered gabor emits: " + gabor_default_filter.error);
  ok(gabor_default_filter.artifact.source.find(", 1, hit.dPdx, hit.dPdy,") !=
         std::string::npos,
     "default gabor carries do_filter=1 and the screen derivatives");

  Emitted gabor_filter_on = emit_oso(
      single_oso(float_out, gabor_symbols,
                 "\tnoise\troughness\t$g\tP\t$df\t$one"),
      "gabor_filter_on");
  ok(gabor_filter_on.error.empty(),
     "filtered gabor emits: " + gabor_filter_on.error);
  ok(gabor_filter_on.artifact.source.find(", 1, hit.dPdx, hit.dPdy,") !=
         std::string::npos,
     "filtered gabor carries do_filter=1 and the screen derivatives");

  // A runtime do_filter value is passed through, not folded.
  Emitted gabor_filter_dynamic = emit_oso(
      single_oso(float_out,
                 gabor_symbols +
                     "temp\tint\t$dfv\t%read{0,0} %write{0,0}\n",
                 "\tassign\t$dfv\t$one\n\tnoise\troughness\t$g\tP\t$df\t$dfv"),
      "gabor_filter_dynamic");
  ok(gabor_filter_dynamic.error.empty(),
     "dynamic do_filter gabor emits: " + gabor_filter_dynamic.error);
  ok(gabor_filter_dynamic.artifact.source.find(", vdfv, hit.dPdx, hit.dPdy,") !=
         std::string::npos,
     "dynamic do_filter is passed through to the runtime");

  // Older OSL releases emit the direct opcode names. They carry the same
  // coordinate/option operands without the leading type string.
  Emitted gabor_opcode_ok = emit_oso(
      single_oso(float_out, gabor_symbols,
                 "\tgabornoise\troughness\tP\t$df\t$zero"),
      "gabor_opcode");
  ok(gabor_opcode_ok.error.empty(),
     "direct gabornoise opcode emits: " + gabor_opcode_ok.error);
  ok(gabor_opcode_ok.artifact.source.find("osl_gabor_f(") !=
         std::string::npos,
     "direct gabornoise emits the scalar runtime call");

  Emitted gabor_p_opcode_ok = emit_oso(
      single_oso(float_out, gabor_symbols,
                 "\tgaborpnoise\troughness\tP\t$pp\t$df\t$zero"),
      "gabor_p_opcode");
  ok(gabor_p_opcode_ok.error.empty(),
     "direct gaborpnoise opcode emits: " + gabor_p_opcode_ok.error);
  ok(gabor_p_opcode_ok.artifact.source.find("osl_gabor_f(") !=
         std::string::npos,
     "direct gaborpnoise emits the scalar runtime call");

  expect_error("gabor_unknown_option",
               single_oso(float_out,
                          gabor_symbols +
                              "const\tstring\t$bogus\t\"bogus\"\t\t"
                              "%read{0,0} %write{2147483647,-1}\n",
                          "\tnoise\troughness\t$g\tP\t$bogus\t$one"),
               "bogus");
  expect_error("gabor_missing_pairs",
               single_oso(float_out, gabor_symbols,
                          "\tnoise\troughness\t$g\tP\t$df"),
               "key/value pairs");
  expect_error("generic_op",
               single_oso(float_out, "", "\tgenericnoise\troughness\tP"),
               "generic");
  expect_error("simplex_name",
               single_oso(float_out,
                          "const\tstring\t$n\t\"simplex\"\t\t%read{0,0} %write{2147483647,-1}\n",
                          "\tnoise\troughness\t$n\tP"),
               "simplex");
  expect_error("unknown_name",
               single_oso(float_out,
                          "const\tstring\t$n\t\"bogus\"\t\t%read{0,0} %write{2147483647,-1}\n",
                          "\tnoise\troughness\t$n\tP"),
               "unknown noise type");
  expect_error("period_missing",
               single_oso(float_out, "", "\tpnoise\troughness\tP"),
               "periodic point noise");
  expect_error("cell_name_operand",
               single_oso(float_out,
                          "const\tstring\t$n\t\"cell\"\t\t%read{0,0} %write{2147483647,-1}\n",
                          "\tcellnoise\troughness\t$n\tP"),
               "does not take a noise-type name");
  expect_error("int_result",
               single_oso(float_out, "temp\tint\t$tmp\t%read{0,0} %write{0,0}\n",
                          "\tnoise\t$tmp\tP"),
               "result type");

  // Real-world source shape: noise("cell", Vector) resolves to cell noise.
  Emitted emitted = emit_oso(
      single_oso(color_out,
                 "const\tstring\t$n\t\"cell\"\t\t%read{0,0} %write{2147483647,-1}\n",
                 "\tnoise\talbedo\t$n\tP"),
      "cell_name_ok");
  ok(emitted.error.empty(), "noise(\"cell\", P) emits: " + emitted.error);
  ok(emitted.artifact.source.find("osl_noise_v(2, 3,") != std::string::npos,
     "noise(\"cell\", P) emits 3D vector cell noise");

  // The optional noise-type string follows liboslexec's mapping, where
  // "perlin" is the signed snoise and "uperlin" is the unsigned noise.
  struct Alias {
    const char* name;
    const char* call;
  };
  const Alias aliases[] = {
      {"perlin", "osl_noise_f(1, 3,"},  {"snoise", "osl_noise_f(1, 3,"},
      {"uperlin", "osl_noise_f(0, 3,"}, {"noise", "osl_noise_f(0, 3,"},
      {"cellnoise", "osl_noise_f(2, 3,"},
      {"hashnoise", "osl_noise_f(3, 3,"}};
  for (const Alias& alias : aliases) {
    Emitted alias_emit = emit_oso(
        single_oso(float_out,
                   "const\tstring\t$n\t\"" + std::string(alias.name) +
                       "\"\t\t%read{0,0} %write{2147483647,-1}\n",
                   "\tnoise\troughness\t$n\tP"),
        std::string("alias_") + alias.name);
    ok(alias_emit.error.empty(),
       std::string("noise(\"") + alias.name + "\", P) emits: " +
           alias_emit.error);
    ok(alias_emit.artifact.source.find(alias.call) != std::string::npos,
       std::string("noise(\"") + alias.name + "\", P) emits " + alias.call);
  }
}

// ── Statistical sanity, independent of the reference implementation ─────────

void check_statistics() {
  uint32_t state = 0x12345678u;
  auto next = [&]() {
    state = state * 1664525u + 1013904223u;
    return float(state >> 8) / float(1u << 24);
  };
  double sum_noise = 0, sum_snoise = 0, sum_cell = 0, sum_hash = 0;
  double min_noise = 1e9, max_noise = -1e9;
  const int n = 512;
  for (int i = 0; i < n; ++i) {
    F4 p{next() * 40.0f - 20.0f, next() * 40.0f - 20.0f,
         next() * 40.0f - 20.0f, 0.0f};
    const float a = ref_noise_f(0, 3, p, F4{}, false);
    const float b = ref_noise_f(1, 3, p, F4{}, false);
    const float c = ref_noise_f(2, 3, p, F4{}, false);
    const float d = ref_noise_f(3, 3, p, F4{}, false);
    sum_noise += a;
    sum_snoise += b;
    sum_cell += c;
    sum_hash += d;
    min_noise = std::min(min_noise, double(a));
    max_noise = std::max(max_noise, double(a));
  }
  const double mean_noise = sum_noise / n;
  const double mean_snoise = sum_snoise / n;
  const double mean_cell = sum_cell / n;
  const double mean_hash = sum_hash / n;
  ok(std::fabs(mean_noise - 0.5) < 0.08,
     "noise mean is near 0.5 (got " + fmt_float(float(mean_noise)) + ")");
  ok(std::fabs(mean_snoise) < 0.12,
     "snoise mean is near 0 (got " + fmt_float(float(mean_snoise)) + ")");
  ok(std::fabs(mean_cell - 0.5) < 0.08,
     "cellnoise mean is near 0.5 (got " + fmt_float(float(mean_cell)) + ")");
  ok(std::fabs(mean_hash - 0.5) < 0.08,
     "hashnoise mean is near 0.5 (got " + fmt_float(float(mean_hash)) + ")");
  ok(min_noise > 0.0 && max_noise < 1.0,
     "noise stays inside (0,1) for the sample corpus");

  // Periodic noise must be invariant under the period. Use a uniform period
  // and exactly representable coordinates: hash noise bitcasts the wrapped
  // float, so a rounded `wrap` would change the hash entirely rather than
  // exercise the periodicity itself.
  for (int kind = 0; kind < 4; ++kind) {
    for (int dim = 1; dim <= 4; ++dim) {
      F4 p{0.25f, -0.75f, 1.25f, -0.5f};
      F4 per{4.0f, 4.0f, 4.0f, 4.0f};
      F4 q = p;
      if (dim >= 1) q.x += per.x;
      if (dim >= 2) q.y += per.y;
      if (dim >= 3) q.z += per.z;
      if (dim >= 4) q.w += per.w;
      const float a = ref_noise_f(kind, dim, p, per, true);
      const float b = ref_noise_f(kind, dim, q, per, true);
      ok(std::fabs(a - b) < 1e-5,
         "periodic kind " + std::to_string(kind) + " dim " +
             std::to_string(dim) + " repeats after one period");
    }
  }
}

}  // namespace

int main() {
  check_statistics();
  check_gabor_statistics();
  check_diagnostics();
  check_fixture("tests/osl/fixtures/noise_stage_a.oso");
  check_gabor();

  const std::vector<Case> scalar = scalar_matrix();
  for (int batch = 0; batch * 12 < int(scalar.size()); ++batch) {
    const int begin = batch * 12;
    const int end = std::min(begin + 12, int(scalar.size()));
    run_scalar_batch(
        std::vector<Case>(scalar.begin() + begin, scalar.begin() + end), batch);
  }

  const std::vector<Case> vectors = vector_matrix();
  for (int batch = 0; batch * 3 < int(vectors.size()); ++batch) {
    const int begin = batch * 3;
    const int end = std::min(begin + 3, int(vectors.size()));
    run_vector_batch(
        std::vector<Case>(vectors.begin() + begin, vectors.begin() + end), batch);
  }

  std::printf("osl_noise_smoke: PASS (%d checks)\n", checks);
  return 0;
}
