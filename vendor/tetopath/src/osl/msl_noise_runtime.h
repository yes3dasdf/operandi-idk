// tetopath — MSL noise runtime for OSL programs (docs/design/29-osl-gpu-compiler.md O2,
// docs/design/29 §3/§9).
//
// This header is a string, not compiled C++: it is prepended to the generated
// MSL artifact only when the shader calls the noise family. The algorithm is a
// direct transcription of OSL 1.15.3.0 `src/include/OSL/oslnoise.h` (the
// non-SIMD reference path) so the CPU and Metal results can agree to float
// precision. See `the external reference archive (openshadinglanguage-1.15.3.0)/` for the
// vendored reference.
//
// Supported in O2: noise, snoise, cellnoise, hashnoise and the periodic
// pnoise, psnoise, pcellnoise, phashnoise, in 1D..4D, scalar and triple
// results; plus gabor (`noise("gabor", ...)`) in 1D..4D, scalar and triple
// results, both unfiltered (`do_filter=0`) and filtered (the OSL default
// `do_filter=1`, which uses the coordinate's screen derivatives).
// Simplex/generic noise are rejected by name in the emitter.
//
// The emitter folds the noise kind, dimension and periodicity to integer
// literals, so this runtime only needs one entry point per result shape:
//
//   osl_noise_f(kind, dim, coords, periods, periodic) -> float
//   osl_noise_v(kind, dim, coords, periods, periodic) -> float3
//   osl_gabor_f(coords, periods, periodic, anisotropic, direction,
//               bandwidth, impulses) -> float
//   osl_gabor_v(...) -> float3
//
// kind: 0 = perlin (noise), 1 = snoise, 2 = cell, 3 = hash.
#pragma once

namespace tetopath::osl {

inline const char* msl_noise_runtime() {
  return R"MSL(
// ── OSL noise runtime (OSL 1.15.3.0 oslnoise.h, non-SIMD reference path) ──

inline uint osl_noise_rotl(uint x, uint n) {
  return (x << n) | (x >> (32u - n));
}

inline uint3 osl_noise_bjmix(uint3 v) {
  uint a = v.x, b = v.y, c = v.z;
  a -= c; a ^= osl_noise_rotl(c, 4);  c += b;
  b -= a; b ^= osl_noise_rotl(a, 6);  a += c;
  c -= b; c ^= osl_noise_rotl(b, 8);  b += a;
  a -= c; a ^= osl_noise_rotl(c, 16); c += b;
  b -= a; b ^= osl_noise_rotl(a, 19); a += c;
  c -= b; c ^= osl_noise_rotl(b, 4);  b += a;
  return uint3(a, b, c);
}

inline uint osl_noise_bjfinal(uint3 v) {
  uint a = v.x, b = v.y, c = v.z;
  c ^= b; c -= osl_noise_rotl(b, 14);
  a ^= c; a -= osl_noise_rotl(c, 11);
  b ^= a; b -= osl_noise_rotl(a, 25);
  c ^= b; c -= osl_noise_rotl(b, 16);
  a ^= c; a -= osl_noise_rotl(c, 4);
  b ^= a; b -= osl_noise_rotl(a, 14);
  c ^= b; c -= osl_noise_rotl(b, 24);
  return c;
}

inline uint osl_noise_inthash1(uint k0) {
  uint start = 0xdeadbeefu + (1u << 2) + 13u;
  uint a = start + k0;
  return osl_noise_bjfinal(uint3(a, start, start));
}

inline uint osl_noise_inthash2(uint k0, uint k1) {
  uint start = 0xdeadbeefu + (2u << 2) + 13u;
  uint a = start + k0;
  uint b = start + k1;
  return osl_noise_bjfinal(uint3(a, b, start));
}

inline uint osl_noise_inthash3(uint k0, uint k1, uint k2) {
  uint start = 0xdeadbeefu + (3u << 2) + 13u;
  uint a = start + k0;
  uint b = start + k1;
  uint c = start + k2;
  return osl_noise_bjfinal(uint3(a, b, c));
}

inline uint osl_noise_inthash4(uint k0, uint k1, uint k2, uint k3) {
  uint start = 0xdeadbeefu + (4u << 2) + 13u;
  uint a = start + k0;
  uint b = start + k1;
  uint c = start + k2;
  uint3 m = osl_noise_bjmix(uint3(a, b, c));
  return osl_noise_bjfinal(uint3(m.x + k3, m.y, m.z));
}

inline uint osl_noise_inthash5(uint k0, uint k1, uint k2, uint k3, uint k4) {
  uint start = 0xdeadbeefu + (5u << 2) + 13u;
  uint a = start + k0;
  uint b = start + k1;
  uint c = start + k2;
  uint3 m = osl_noise_bjmix(uint3(a, b, c));
  return osl_noise_bjfinal(uint3(m.x + k3, m.y + k4, m.z));
}

inline float osl_noise_bits_to_01(uint bits) {
  // OSL divides by 2^32-1, computed in double precision then rounded to float.
  const float convert = float(1.0 / 4294967295.0);
  return float(bits) * convert;
}

inline float osl_noise_fade(float t) {
  return t * t * t * (t * (t * 6.0f - 15.0f) + 10.0f);
}

inline int osl_noise_ifloor(float x) { return int(floor(x)); }

inline int osl_noise_imod(int a, int b) {
  int remainder = a % b;
  if (remainder < 0) remainder += b;
  return remainder;
}

inline int osl_noise_period(float p) {
  int v = int(floor(p));
  return v < 1 ? 1 : v;
}

inline int4 osl_noise_period4(float4 period) {
  return int4(osl_noise_period(period.x), osl_noise_period(period.y),
              osl_noise_period(period.z), osl_noise_period(period.w));
}

inline float osl_noise_wrap(float s, float period) {
  period = floor(period);
  if (period < 1.0f) period = 1.0f;
  return s - period * floor(s / period);
}

// Select a vector component's eight-bit hash slice, or the whole scalar hash
// when shift < 0 (the scalar perlin path).
inline int osl_noise_sel(int h, int shift) {
  return shift < 0 ? h : ((h >> shift) & 0xFF);
}

inline int osl_noise_lattice(int dim, int4 key, int4 period, int periodic) {
  uint kx = uint(key.x), ky = uint(key.y), kz = uint(key.z), kw = uint(key.w);
  if (periodic != 0) {
    kx = uint(osl_noise_imod(key.x, period.x));
    ky = uint(osl_noise_imod(key.y, period.y));
    kz = uint(osl_noise_imod(key.z, period.z));
    kw = uint(osl_noise_imod(key.w, period.w));
  }
  uint h;
  if (dim == 1) h = osl_noise_inthash1(kx);
  else if (dim == 2) h = osl_noise_inthash2(kx, ky);
  else if (dim == 3) h = osl_noise_inthash3(kx, ky, kz);
  else h = osl_noise_inthash4(kx, ky, kz, kw);
  return as_type<int>(h);
}

inline float osl_noise_grad1(int hash, float x) {
  int h = hash & 15;
  float g = 1.0f + float(h & 7);
  if ((h & 8) != 0) g = -g;
  return g * x;
}

inline float osl_noise_grad2(int hash, float x, float y) {
  int h = hash & 7;
  float u = (h < 4) ? x : y;
  float v = 2.0f * ((h < 4) ? y : x);
  if ((h & 1) != 0) u = -u;
  if ((h & 2) != 0) v = -v;
  return u + v;
}

inline float osl_noise_grad3(int hash, float x, float y, float z) {
  int h = hash & 15;
  float u = (h < 8) ? x : y;
  float v;
  if (h < 4) v = y;
  else if (h == 12 || h == 14) v = x;
  else v = z;
  if ((h & 1) != 0) u = -u;
  if ((h & 2) != 0) v = -v;
  return u + v;
}

inline float osl_noise_grad4(int hash, float x, float y, float z, float w) {
  int h = hash & 31;
  float u = (h < 24) ? x : y;
  float v = (h < 16) ? y : z;
  float s = (h < 8) ? z : w;
  if ((h & 1) != 0) u = -u;
  if ((h & 2) != 0) v = -v;
  if ((h & 4) != 0) s = -s;
  return u + v + s;
}

// OIIO lerp/bilerp/trilerp: v0*(1-x) + v1*x, not a + x*(b-a).
inline float osl_noise_lerp(float v0, float v1, float x) {
  return v0 * (1.0f - x) + v1 * x;
}

inline float osl_noise_bilerp(float v0, float v1, float v2, float v3,
                              float s, float t) {
  float s1 = 1.0f - s;
  return (1.0f - t) * (v0 * s1 + v1 * s) + t * (v2 * s1 + v3 * s);
}

inline float osl_noise_trilerp(float v0, float v1, float v2, float v3,
                               float v4, float v5, float v6, float v7,
                               float s, float t, float r) {
  float s1 = 1.0f - s;
  float t1 = 1.0f - t;
  float r1 = 1.0f - r;
  return r1 * (t1 * (v0 * s1 + v1 * s) + t * (v2 * s1 + v3 * s)) +
         r * (t1 * (v4 * s1 + v5 * s) + t * (v6 * s1 + v7 * s));
}

// One perlin component. `shift` selects the byte slice for a triple result;
// -1 keeps the whole scalar hash (the float result path).
inline float osl_noise_perlin_comp(int dim, float4 p, int4 period,
                                   int periodic, int shift) {
  if (dim == 1) {
    float x = p.x;
    int X = osl_noise_ifloor(x);
    float fx = x - float(X);
    float u = osl_noise_fade(fx);
    int h0 = osl_noise_lattice(1, int4(X, 0, 0, 0), period, periodic);
    int h1 = osl_noise_lattice(1, int4(X + 1, 0, 0, 0), period, periodic);
    float g0 = osl_noise_grad1(osl_noise_sel(h0, shift), fx);
    float g1 = osl_noise_grad1(osl_noise_sel(h1, shift), fx - 1.0f);
    return 0.2500f * osl_noise_lerp(g0, g1, u);
  }
  if (dim == 2) {
    float x = p.x, y = p.y;
    int X = osl_noise_ifloor(x), Y = osl_noise_ifloor(y);
    float fx = x - float(X), fy = y - float(Y);
    float u = osl_noise_fade(fx), v = osl_noise_fade(fy);
    int h00 = osl_noise_lattice(2, int4(X, Y, 0, 0), period, periodic);
    int h10 = osl_noise_lattice(2, int4(X + 1, Y, 0, 0), period, periodic);
    int h01 = osl_noise_lattice(2, int4(X, Y + 1, 0, 0), period, periodic);
    int h11 = osl_noise_lattice(2, int4(X + 1, Y + 1, 0, 0), period, periodic);
    float g00 = osl_noise_grad2(osl_noise_sel(h00, shift), fx, fy);
    float g10 = osl_noise_grad2(osl_noise_sel(h10, shift), fx - 1.0f, fy);
    float g01 = osl_noise_grad2(osl_noise_sel(h01, shift), fx, fy - 1.0f);
    float g11 = osl_noise_grad2(osl_noise_sel(h11, shift), fx - 1.0f, fy - 1.0f);
    return 0.6616f * osl_noise_bilerp(g00, g10, g01, g11, u, v);
  }
  if (dim == 3) {
    float x = p.x, y = p.y, z = p.z;
    int X = osl_noise_ifloor(x), Y = osl_noise_ifloor(y), Z = osl_noise_ifloor(z);
    float fx = x - float(X), fy = y - float(Y), fz = z - float(Z);
    float u = osl_noise_fade(fx), v = osl_noise_fade(fy), w = osl_noise_fade(fz);
    int h000 = osl_noise_lattice(3, int4(X, Y, Z, 0), period, periodic);
    int h100 = osl_noise_lattice(3, int4(X + 1, Y, Z, 0), period, periodic);
    int h010 = osl_noise_lattice(3, int4(X, Y + 1, Z, 0), period, periodic);
    int h110 = osl_noise_lattice(3, int4(X + 1, Y + 1, Z, 0), period, periodic);
    int h001 = osl_noise_lattice(3, int4(X, Y, Z + 1, 0), period, periodic);
    int h101 = osl_noise_lattice(3, int4(X + 1, Y, Z + 1, 0), period, periodic);
    int h011 = osl_noise_lattice(3, int4(X, Y + 1, Z + 1, 0), period, periodic);
    int h111 = osl_noise_lattice(3, int4(X + 1, Y + 1, Z + 1, 0), period, periodic);
    float g000 = osl_noise_grad3(osl_noise_sel(h000, shift), fx, fy, fz);
    float g100 = osl_noise_grad3(osl_noise_sel(h100, shift), fx - 1.0f, fy, fz);
    float g010 = osl_noise_grad3(osl_noise_sel(h010, shift), fx, fy - 1.0f, fz);
    float g110 = osl_noise_grad3(osl_noise_sel(h110, shift), fx - 1.0f, fy - 1.0f, fz);
    float g001 = osl_noise_grad3(osl_noise_sel(h001, shift), fx, fy, fz - 1.0f);
    float g101 = osl_noise_grad3(osl_noise_sel(h101, shift), fx - 1.0f, fy, fz - 1.0f);
    float g011 = osl_noise_grad3(osl_noise_sel(h011, shift), fx, fy - 1.0f, fz - 1.0f);
    float g111 = osl_noise_grad3(osl_noise_sel(h111, shift), fx - 1.0f, fy - 1.0f, fz - 1.0f);
    return 0.9820f * osl_noise_trilerp(g000, g100, g010, g110,
                                       g001, g101, g011, g111, u, v, w);
  }
  // dim == 4
  float x = p.x, y = p.y, z = p.z, w = p.w;
  int X = osl_noise_ifloor(x), Y = osl_noise_ifloor(y);
  int Z = osl_noise_ifloor(z), W = osl_noise_ifloor(w);
  float fx = x - float(X), fy = y - float(Y);
  float fz = z - float(Z), fw = w - float(W);
  float u = osl_noise_fade(fx), v = osl_noise_fade(fy);
  float t = osl_noise_fade(fz), s = osl_noise_fade(fw);
  int h000 = osl_noise_lattice(4, int4(X, Y, Z, W), period, periodic);
  int h100 = osl_noise_lattice(4, int4(X + 1, Y, Z, W), period, periodic);
  int h010 = osl_noise_lattice(4, int4(X, Y + 1, Z, W), period, periodic);
  int h110 = osl_noise_lattice(4, int4(X + 1, Y + 1, Z, W), period, periodic);
  int h001 = osl_noise_lattice(4, int4(X, Y, Z + 1, W), period, periodic);
  int h101 = osl_noise_lattice(4, int4(X + 1, Y, Z + 1, W), period, periodic);
  int h011 = osl_noise_lattice(4, int4(X, Y + 1, Z + 1, W), period, periodic);
  int h111 = osl_noise_lattice(4, int4(X + 1, Y + 1, Z + 1, W), period, periodic);
  int h000w = osl_noise_lattice(4, int4(X, Y, Z, W + 1), period, periodic);
  int h100w = osl_noise_lattice(4, int4(X + 1, Y, Z, W + 1), period, periodic);
  int h010w = osl_noise_lattice(4, int4(X, Y + 1, Z, W + 1), period, periodic);
  int h110w = osl_noise_lattice(4, int4(X + 1, Y + 1, Z, W + 1), period, periodic);
  int h001w = osl_noise_lattice(4, int4(X, Y, Z + 1, W + 1), period, periodic);
  int h101w = osl_noise_lattice(4, int4(X + 1, Y, Z + 1, W + 1), period, periodic);
  int h011w = osl_noise_lattice(4, int4(X, Y + 1, Z + 1, W + 1), period, periodic);
  int h111w = osl_noise_lattice(4, int4(X + 1, Y + 1, Z + 1, W + 1), period, periodic);
  float q000 = osl_noise_grad4(osl_noise_sel(h000, shift), fx, fy, fz, fw);
  float q100 = osl_noise_grad4(osl_noise_sel(h100, shift), fx - 1.0f, fy, fz, fw);
  float q010 = osl_noise_grad4(osl_noise_sel(h010, shift), fx, fy - 1.0f, fz, fw);
  float q110 = osl_noise_grad4(osl_noise_sel(h110, shift), fx - 1.0f, fy - 1.0f, fz, fw);
  float q001 = osl_noise_grad4(osl_noise_sel(h001, shift), fx, fy, fz - 1.0f, fw);
  float q101 = osl_noise_grad4(osl_noise_sel(h101, shift), fx - 1.0f, fy, fz - 1.0f, fw);
  float q011 = osl_noise_grad4(osl_noise_sel(h011, shift), fx, fy - 1.0f, fz - 1.0f, fw);
  float q111 = osl_noise_grad4(osl_noise_sel(h111, shift), fx - 1.0f, fy - 1.0f, fz - 1.0f, fw);
  float q000w = osl_noise_grad4(osl_noise_sel(h000w, shift), fx, fy, fz, fw - 1.0f);
  float q100w = osl_noise_grad4(osl_noise_sel(h100w, shift), fx - 1.0f, fy, fz, fw - 1.0f);
  float q010w = osl_noise_grad4(osl_noise_sel(h010w, shift), fx, fy - 1.0f, fz, fw - 1.0f);
  float q110w = osl_noise_grad4(osl_noise_sel(h110w, shift), fx - 1.0f, fy - 1.0f, fz, fw - 1.0f);
  float q001w = osl_noise_grad4(osl_noise_sel(h001w, shift), fx, fy, fz - 1.0f, fw - 1.0f);
  float q101w = osl_noise_grad4(osl_noise_sel(h101w, shift), fx - 1.0f, fy, fz - 1.0f, fw - 1.0f);
  float q011w = osl_noise_grad4(osl_noise_sel(h011w, shift), fx, fy - 1.0f, fz - 1.0f, fw - 1.0f);
  float q111w = osl_noise_grad4(osl_noise_sel(h111w, shift), fx - 1.0f, fy - 1.0f, fz - 1.0f, fw - 1.0f);
  float lo = osl_noise_trilerp(q000, q100, q010, q110,
                               q001, q101, q011, q111, u, v, t);
  float hi = osl_noise_trilerp(q000w, q100w, q010w, q110w,
                               q001w, q101w, q011w, q111w, u, v, t);
  return 0.8344f * osl_noise_lerp(lo, hi, s);
}

inline uint osl_noise_coord_bits(int kind, float v, float period, int periodic) {
  float q = (periodic != 0) ? osl_noise_wrap(v, period) : v;
  // CellNoise floors; HashNoise bitcasts.
  return (kind == 2) ? uint(int(floor(q))) : as_type<uint>(q);
}

inline uint osl_noise_hash_coords(int dim, uint4 k, int seed, int has_seed) {
  if (has_seed != 0) {
    uint s = uint(seed);
    if (dim == 1) return osl_noise_inthash2(k.x, s);
    if (dim == 2) return osl_noise_inthash3(k.x, k.y, s);
    if (dim == 3) return osl_noise_inthash4(k.x, k.y, k.z, s);
    return osl_noise_inthash5(k.x, k.y, k.z, k.w, s);
  }
  if (dim == 1) return osl_noise_inthash1(k.x);
  if (dim == 2) return osl_noise_inthash2(k.x, k.y);
  if (dim == 3) return osl_noise_inthash3(k.x, k.y, k.z);
  return osl_noise_inthash4(k.x, k.y, k.z, k.w);
}

inline uint4 osl_noise_cell_key(int kind, int dim, float4 p, float4 period,
                                int periodic) {
  uint4 k = uint4(osl_noise_coord_bits(kind, p.x, period.x, periodic),
                  osl_noise_coord_bits(kind, p.y, period.y, periodic),
                  osl_noise_coord_bits(kind, p.z, period.z, periodic),
                  osl_noise_coord_bits(kind, p.w, period.w, periodic));
  // Only the first `dim` lanes are consumed by the hash.
  if (dim < 4) k.w = 0u;
  if (dim < 3) k.z = 0u;
  if (dim < 2) k.y = 0u;
  return k;
}

inline float osl_noise_f(int kind, int dim, float4 p, float4 period,
                         int periodic) {
  if (kind == 2 || kind == 3) {
    uint4 k = osl_noise_cell_key(kind, dim, p, period, periodic);
    return osl_noise_bits_to_01(osl_noise_hash_coords(dim, k, 0, 0));
  }
  float r = osl_noise_perlin_comp(dim, p, osl_noise_period4(period), periodic, -1);
  return (kind == 0) ? 0.5f * (r + 1.0f) : r;
}

inline float3 osl_noise_v(int kind, int dim, float4 p, float4 period,
                          int periodic) {
  if (kind == 2 || kind == 3) {
    uint4 k = osl_noise_cell_key(kind, dim, p, period, periodic);
    return float3(osl_noise_bits_to_01(osl_noise_hash_coords(dim, k, 0, 1)),
                  osl_noise_bits_to_01(osl_noise_hash_coords(dim, k, 1, 1)),
                  osl_noise_bits_to_01(osl_noise_hash_coords(dim, k, 2, 1)));
  }
  float3 r = float3(
      osl_noise_perlin_comp(dim, p, osl_noise_period4(period), periodic, 0),
      osl_noise_perlin_comp(dim, p, osl_noise_period4(period), periodic, 8),
      osl_noise_perlin_comp(dim, p, osl_noise_period4(period), periodic, 16));
  return (kind == 0) ? 0.5f * (r + float3(1.0f)) : r;
}

// ── Gabor noise (OSL 1.15.3.0 gabornoise.cpp/h) ────────────────────────────
//
// Transcribed from the non-SIMD reference `gabor`/`gabor3` path. The reference
// always evaluates gabor in 3D: the 1D and 2D overloads map to Vec3(x) and
// Vec3(x, y), and the 4D overload deliberately ignores t. The emitter does the
// same mapping before calling this runtime.
//
// `do_filter=1` (the OSL default) additionally projects the kernel into the
// screen-aligned tangent plane derived from the coordinate's screen
// derivatives and filters the sliced 2D kernel. The emitter supplies the
// derivative expressions and the runtime mirrors `gabor_setup_filter`,
// `slice_gabor_kernel_3d` and `filter_gabor_kernel_2d`. As in the reference,
// filtering turns itself off when the derivative frame is degenerate or the
// filter determinant is tiny.

// Imath's Matrix22/Matrix33 store x[row][col]. These helpers keep the same raw
// index arithmetic as the reference so the filter math is bit-comparable with
// the CPU transcription (the Imath operators mix row- and column-vector
// conventions, so guessing matrix semantics is not safe).
struct OslGaborM22 {
  float x00, x01, x10, x11;
};

struct OslGaborM33 {
  float x00, x01, x02;
  float x10, x11, x12;
  float x20, x21, x22;
};

inline OslGaborM33 osl_gabor_m33_cols(float3 a, float3 b, float3 c) {
  OslGaborM33 m;
  m.x00 = a.x; m.x01 = b.x; m.x02 = c.x;
  m.x10 = a.y; m.x11 = b.y; m.x12 = c.y;
  m.x20 = a.z; m.x21 = b.z; m.x22 = c.z;
  return m;
}

inline OslGaborM33 osl_gabor_m33_mul(OslGaborM33 a, OslGaborM33 b) {
  OslGaborM33 m;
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

// Imathx `multMatrix`: the result is the vector of dot(column_j, src).
inline float3 osl_gabor_m33_mulv(OslGaborM33 m, float3 v) {
  return float3(v.x * m.x00 + v.y * m.x10 + v.z * m.x20,
                v.x * m.x01 + v.y * m.x11 + v.z * m.x21,
                v.x * m.x02 + v.y * m.x12 + v.z * m.x22);
}

inline OslGaborM22 osl_gabor_m22_add(OslGaborM22 a, OslGaborM22 b) {
  OslGaborM22 m;
  m.x00 = a.x00 + b.x00; m.x01 = a.x01 + b.x01;
  m.x10 = a.x10 + b.x10; m.x11 = a.x11 + b.x11;
  return m;
}

inline OslGaborM22 osl_gabor_m22_scale(OslGaborM22 a, float s) {
  OslGaborM22 m;
  m.x00 = a.x00 * s; m.x01 = a.x01 * s;
  m.x10 = a.x10 * s; m.x11 = a.x11 * s;
  return m;
}

inline OslGaborM22 osl_gabor_m22_mul(OslGaborM22 a, OslGaborM22 b) {
  OslGaborM22 m;
  m.x00 = a.x00 * b.x00 + a.x01 * b.x10;
  m.x01 = a.x00 * b.x01 + a.x01 * b.x11;
  m.x10 = a.x10 * b.x00 + a.x11 * b.x10;
  m.x11 = a.x10 * b.x01 + a.x11 * b.x11;
  return m;
}

// Imath `gabor_mul_m22_v2` / `multDirMatrix`: column-vector multiply.
inline float2 osl_gabor_m22_mulv(OslGaborM22 m, float2 v) {
  return float2(m.x00 * v.x + m.x10 * v.y,
                m.x01 * v.x + m.x11 * v.y);
}

inline OslGaborM22 osl_gabor_m22_transpose(OslGaborM22 m) {
  OslGaborM22 t;
  t.x00 = m.x00; t.x01 = m.x10;
  t.x10 = m.x01; t.x11 = m.x11;
  return t;
}

inline float osl_gabor_m22_det(OslGaborM22 m) {
  return m.x00 * m.x11 - m.x01 * m.x10;
}

// Imath `Matrix22::inverse`.
inline OslGaborM22 osl_gabor_m22_inverse(OslGaborM22 m) {
  const float r = m.x00 * m.x11 - m.x10 * m.x01;
  OslGaborM22 s;
  s.x00 = m.x11 / r; s.x01 = -m.x01 / r;
  s.x10 = -m.x10 / r; s.x11 = m.x00 / r;
  return s;
}

struct OslGaborParams {
  float3 omega;
  int anisotropic;
  int do_filter;
  float a;
  float weight;
  float lambda;
  float sqrt_lambda_inv;
  float radius;
  float radius2;
  float radius3;
  float radius_inv;
  int periodic;
  float3 period;
  // Filter state from gabor_setup_filter.
  float3 N;
  OslGaborM22 filter;
  OslGaborM33 local;
  float det_filter;
};

inline float osl_gabor_clamp(float x, float lo, float hi) {
  return (x < lo) ? lo : ((x > hi) ? hi : x);
}

inline float3 osl_gabor_wrap3(float3 s, float3 period) {
  return float3(osl_noise_wrap(s.x, period.x),
                osl_noise_wrap(s.y, period.y),
                osl_noise_wrap(s.z, period.z));
}

inline void osl_gabor_orthonormals(thread float3 &v, thread float3 &a,
                                  thread float3 &b) {
  v = normalize(v);
  if (fabs(v.x) < 0.9f)
    a = float3(0.0f, v.z, -v.y);  // v X (1,0,0)
  else
    a = float3(-v.z, 0.0f, v.x);  // v X (0,1,0)
  a = normalize(a);
  b = cross(v, a);
}

inline void osl_gabor_setup_filter(thread OslGaborParams &gp, float3 dPdx,
                                   float3 dPdy) {
  float3 n = cross(dPdx, dPdy);
  if (dot(n, n) < 1.0e-6f) {
    // No way to filter with no (or a tiny) derivative frame.
    gp.do_filter = 0;
    return;
  }
  float3 t, b;
  osl_gabor_orthonormals(n, t, b);

  const OslGaborM33 mtex_to_tan = osl_gabor_m33_cols(t, b, n);
  const OslGaborM33 mscreen_to_tex =
      osl_gabor_m33_cols(dPdx, dPdy, float3(0.0f));
  const OslGaborM33 mscreen_to_tan =
      osl_gabor_m33_mul(mscreen_to_tex, mtex_to_tan);
  OslGaborM22 m_scr_tan;
  m_scr_tan.x00 = mscreen_to_tan.x00;
  m_scr_tan.x01 = mscreen_to_tan.x01;
  m_scr_tan.x10 = mscreen_to_tan.x10;
  m_scr_tan.x11 = mscreen_to_tan.x11;

  const float sigma_f_scr = 0.5f;
  OslGaborM22 sigma_f_scr_m;
  sigma_f_scr_m.x00 = sigma_f_scr * sigma_f_scr;
  sigma_f_scr_m.x01 = 0.0f;
  sigma_f_scr_m.x10 = 0.0f;
  sigma_f_scr_m.x11 = sigma_f_scr * sigma_f_scr;
  const OslGaborM22 sigma_f_tan =
      osl_gabor_m22_mul(osl_gabor_m22_mul(
                            osl_gabor_m22_transpose(m_scr_tan),
                            sigma_f_scr_m),
                        m_scr_tan);

  gp.N = n;
  gp.filter = sigma_f_tan;
  gp.det_filter = osl_gabor_m22_det(sigma_f_tan);
  gp.local = mtex_to_tan;
  if (gp.det_filter < 1.0e-18f) gp.do_filter = 0;
}

inline void osl_gabor_params_init(thread OslGaborParams &gp, int do_filter,
                                  float3 dPdx, float3 dPdy, int anisotropic,
                                  float3 direction, float bandwidth,
                                  float impulses, int periodic,
                                  float3 period) {
  constexpr float pi = 3.14159265358979323846f;
  gp.omega = direction;
  gp.anisotropic = anisotropic;
  gp.do_filter = do_filter;
  gp.weight = 1.0f;
  gp.periodic = periodic;
  gp.period = period;
  gp.N = float3(0.0f);
  gp.filter = OslGaborM22{1.0f, 0.0f, 0.0f, 1.0f};
  gp.local = osl_gabor_m33_cols(float3(1.0f, 0.0f, 0.0f),
                                float3(0.0f, 1.0f, 0.0f),
                                float3(0.0f, 0.0f, 1.0f));
  gp.det_filter = 0.0f;
  const float bw = osl_gabor_clamp(bandwidth, 0.01f, 100.0f);
  // The non-CUDA reference spells this as 2.128934e+00f; the longer literal
  // is the same float and avoids any platform parser difference.
  constexpr float sqrt_pi_over_ln2 = 2.12893403886245235863f;
  const float two_to_bandwidth = exp2(bw);
  gp.a = 2.0f * ((two_to_bandwidth - 1.0f) / (two_to_bandwidth + 1.0f)) *
         sqrt_pi_over_ln2;
  gp.radius = sqrt(-log(0.02f) / pi) / gp.a;
  gp.radius2 = gp.radius * gp.radius;
  gp.radius3 = gp.radius2 * gp.radius;
  gp.radius_inv = 1.0f / gp.radius;
  const float imp = osl_gabor_clamp(impulses, 1.0f, 32.0f);
  gp.lambda = imp / (1.33333f * pi * gp.radius3);
  gp.sqrt_lambda_inv = 1.0f / sqrt(gp.lambda);
  if (gp.do_filter != 0) osl_gabor_setup_filter(gp, dPdx, dPdy);
}

// OSL's fast_rng: a linear congruential generator seeded by the cell.
inline float osl_gabor_rng_next(thread uint &seed) {
  seed = seed * 3039177861u;
  return float(seed) / 4294967296.0f;
}

inline int osl_gabor_poisson(thread uint &seed, float mean) {
  const float g = exp(-mean);
  int em = 0;
  float t = osl_gabor_rng_next(seed);
  while (t > g) {
    ++em;
    t *= osl_gabor_rng_next(seed);
  }
  return em;
}

inline void osl_gabor_rng_init(thread uint &seed, float3 p, int s) {
  seed = osl_noise_inthash4(uint(int(floor(p.x))), uint(int(floor(p.y))),
                            uint(int(floor(p.z))), uint(s));
  if (seed == 0u) seed = 1u;
}

inline void osl_gabor_sample(thread const OslGaborParams &gp,
                             thread uint &seed, thread float3 &omega,
                             thread float &phi) {
  constexpr float two_pi = 6.28318530717958647692f;
  if (gp.anisotropic == 1) {
    // solid anisotropic
    omega = gp.omega;
  } else if (gp.anisotropic == 0) {
    // solid isotropic: uniform direction on the sphere
    const float omega_t = two_pi * osl_gabor_rng_next(seed);
    const float r = osl_gabor_rng_next(seed);
    const float cos_omega_p = -1.0f * (1.0f - r) + 1.0f * r;
    const float sin_omega_p = sqrt(max(0.0f, 1.0f - cos_omega_p * cos_omega_p));
    const float3 v = float3(cos(omega_t) * sin_omega_p,
                            sin(omega_t) * sin_omega_p, cos_omega_p);
    const float l = sqrt(v.x * v.x + v.y * v.y + v.z * v.z);
    omega = float3(v.x / l, v.y / l, v.z / l);
  } else {
    // hybrid: random direction in the plane orthogonal to gp.omega
    const float omega_r = sqrt(gp.omega.x * gp.omega.x +
                               gp.omega.y * gp.omega.y +
                               gp.omega.z * gp.omega.z);
    const float omega_t = two_pi * osl_gabor_rng_next(seed);
    omega = omega_r * float3(cos(omega_t), sin(omega_t), 0.0f);
  }
  phi = two_pi * osl_gabor_rng_next(seed);
}

inline float osl_gabor_kernel(float weight, float3 omega, float phi,
                              float bandwidth, float3 x) {
  constexpr float pi = 3.14159265358979323846f;
  constexpr float two_pi = 6.28318530717958647692f;
  const float g = exp(-pi * (bandwidth * bandwidth) * dot(x, x));
  const float h = cos(two_pi * dot(omega, x) + phi);
  return weight * g * h;
}

inline float osl_gabor_kernel2(float weight, float2 omega, float phi,
                               float bandwidth, float2 x) {
  constexpr float pi = 3.14159265358979323846f;
  constexpr float two_pi = 6.28318530717958647692f;
  const float g = exp(-pi * (bandwidth * bandwidth) * dot(x, x));
  const float h = cos(two_pi * dot(omega, x) + phi);
  return weight * g * h;
}

// Equation 10 of the gabor paper, as in the reference `filter_gabor_kernel_2d`.
inline void osl_gabor_filter2d(OslGaborM22 filter, float w, float a,
                               float2 omega, float phi, thread float &w_f,
                               thread float &a_f, thread float2 &omega_f,
                               thread float &phi_f) {
  constexpr float pi = 3.14159265358979323846f;
  constexpr float two_pi = 6.28318530717958647692f;
  const OslGaborM22 sigma_f = filter;
  const float c_G = w;
  const float2 mu_G = omega;
  OslGaborM22 sigma_G;
  sigma_G.x00 = a * a / two_pi;
  sigma_G.x01 = 0.0f;
  sigma_G.x10 = 0.0f;
  sigma_G.x11 = a * a / two_pi;
  const float c_F =
      1.0f / (two_pi * sqrt(osl_gabor_m22_det(sigma_f)));
  const OslGaborM22 sigma_F = osl_gabor_m22_scale(
      osl_gabor_m22_inverse(sigma_f), 1.0f / (4.0f * pi * pi));
  const OslGaborM22 sigma_G_sigma_F = osl_gabor_m22_add(sigma_G, sigma_F);
  const float c_GF =
      c_F * c_G * (1.0f / (two_pi * sqrt(osl_gabor_m22_det(sigma_G_sigma_F)))) *
      exp(-0.5f *
          dot(osl_gabor_m22_mulv(osl_gabor_m22_inverse(sigma_G_sigma_F),
                                 mu_G),
              mu_G));
  const OslGaborM22 sigma_G_i = osl_gabor_m22_inverse(sigma_G);
  const OslGaborM22 sigma_GF = osl_gabor_m22_inverse(
      osl_gabor_m22_add(osl_gabor_m22_inverse(sigma_F), sigma_G_i));
  const OslGaborM22 sigma_GF_Gi = osl_gabor_m22_mul(sigma_GF, sigma_G_i);
  const float2 mu_GF = osl_gabor_m22_mulv(sigma_GF_Gi, mu_G);
  w_f = c_GF;
  a_f = sqrt(two_pi * sqrt(osl_gabor_m22_det(sigma_GF)));
  omega_f = mu_GF;
  phi_f = phi;
}

inline float osl_gabor_cell(thread const OslGaborParams &gp, float3 c_i,
                            float3 x_c_i, int seed_index) {
  uint seed;
  const float3 rng_p = (gp.periodic != 0) ? osl_gabor_wrap3(c_i, gp.period)
                                          : c_i;
  osl_gabor_rng_init(seed, rng_p, seed_index);
  const int n_impulses = osl_gabor_poisson(seed, gp.lambda * gp.radius3);
  float sum = 0.0f;
  for (int i = 0; i < n_impulses; ++i) {
    // The reference asks for z, y, x in that order to lock down the stream.
    const float z_rng = osl_gabor_rng_next(seed);
    const float y_rng = osl_gabor_rng_next(seed);
    const float x_rng = osl_gabor_rng_next(seed);
    const float3 x_i_c = float3(x_rng, y_rng, z_rng);
    const float3 x_k_i = gp.radius * (x_c_i - x_i_c);
    float phi_i;
    float3 omega_i;
    osl_gabor_sample(gp, seed, omega_i, phi_i);
    if (dot(x_k_i, x_k_i) < gp.radius2) {
      if (gp.do_filter == 0) {
        sum += osl_gabor_kernel(gp.weight, omega_i, phi_i, gp.a, x_k_i);
      } else {
        constexpr float pi = 3.14159265358979323846f;
        constexpr float two_pi = 6.28318530717958647692f;
        // Transform the impulse's anisotropy into tangent space.
        const float3 omega_i_t = osl_gabor_m33_mulv(gp.local, omega_i);
        // Slice to get a 2D kernel.
        const float d_i = -dot(gp.N, x_k_i);
        const float w_i_t_s =
            gp.weight * exp(-pi * (gp.a * gp.a) * (d_i * d_i));
        const float2 omega_i_t_s = float2(omega_i_t.x, omega_i_t.y);
        const float phi_i_t_s = phi_i - two_pi * d_i * omega_i_t.z;

        float w_i_t_s_f;
        float a_i_t_s_f;
        float2 omega_i_t_s_f;
        float phi_i_t_s_f;
        osl_gabor_filter2d(gp.filter, w_i_t_s, gp.a, omega_i_t_s, phi_i_t_s,
                           w_i_t_s_f, a_i_t_s_f, omega_i_t_s_f, phi_i_t_s_f);

        const float3 xkit = osl_gabor_m33_mulv(gp.local, x_k_i);
        const float2 x_k_i_t = float2(xkit.x, xkit.y);
        float gk = osl_gabor_kernel2(w_i_t_s_f, omega_i_t_s_f, phi_i_t_s_f,
                                     a_i_t_s_f, x_k_i_t);
        if (!isfinite(gk)) {
          // Numeric failure of the filtered version; fall back, as OSL does.
          gk = osl_gabor_kernel(gp.weight, omega_i, phi_i, gp.a, x_k_i);
        }
        sum += gk;
      }
    }
  }
  return sum;
}

inline float osl_gabor_grid(thread const OslGaborParams &gp, float3 x_g,
                            int seed) {
  const float3 floor_x_g = floor(x_g);
  const float3 x_c = x_g - floor_x_g;
  float sum = 0.0f;
  for (int k = -1; k <= 1; ++k) {
    for (int j = -1; j <= 1; ++j) {
      for (int i = -1; i <= 1; ++i) {
        const float3 c = float3(float(i), float(j), float(k));
        sum += osl_gabor_cell(gp, floor_x_g + c, x_c - c, seed);
      }
    }
  }
  return sum * gp.sqrt_lambda_inv;
}

inline float osl_gabor_evaluate(thread const OslGaborParams &gp, float3 p,
                                int seed) {
  return osl_gabor_grid(gp, p * gp.radius_inv, seed);
}

inline float osl_gabor_scale(thread const OslGaborParams &gp) {
  const float gabor_variance =
      1.0f / (4.0f * sqrt(2.0f) * (gp.a * gp.a * gp.a));
  float scale = 1.0f / (3.0f * sqrt(gabor_variance));
  scale *= 0.5f;
  return scale;
}

inline float osl_gabor_f(float3 p, float3 period, int periodic, int do_filter,
                         float3 dPdx, float3 dPdy, int anisotropic,
                         float3 direction, float bandwidth, float impulses) {
  OslGaborParams gp;
  osl_gabor_params_init(gp, do_filter, dPdx, dPdy, anisotropic, direction,
                        bandwidth, impulses, periodic, period);
  return osl_gabor_evaluate(gp, p, 0) * osl_gabor_scale(gp);
}

inline float3 osl_gabor_v(float3 p, float3 period, int periodic, int do_filter,
                          float3 dPdx, float3 dPdy, int anisotropic,
                          float3 direction, float bandwidth, float impulses) {
  OslGaborParams gp;
  osl_gabor_params_init(gp, do_filter, dPdx, dPdy, anisotropic, direction,
                        bandwidth, impulses, periodic, period);
  const float3 result = float3(osl_gabor_evaluate(gp, p, 0),
                               osl_gabor_evaluate(gp, p, 1),
                               osl_gabor_evaluate(gp, p, 2));
  return result * osl_gabor_scale(gp);
}
)MSL";
}

}  // namespace tetopath::osl
