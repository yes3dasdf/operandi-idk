// tetopath — basic numeric types (no third-party deps).
#pragma once
#include <cmath>
#include <cstdint>
#include <algorithm>

namespace tetopath {

struct Vec3 {
  double x = 0, y = 0, z = 0;
  Vec3() = default;
  Vec3(double a, double b, double c) : x(a), y(b), z(c) {}
  Vec3 operator+(const Vec3& o) const { return {x + o.x, y + o.y, z + o.z}; }
  Vec3 operator-(const Vec3& o) const { return {x - o.x, y - o.y, z - o.z}; }
  Vec3 operator*(double s) const { return {x * s, y * s, z * s}; }
  Vec3 operator*(const Vec3& o) const { return {x * o.x, y * o.y, z * o.z}; }
  double dot(const Vec3& o) const { return x * o.x + y * o.y + z * o.z; }
  double len() const { return std::sqrt(dot(*this)); }
  Vec3 normalize() const { double l = len(); return l > 0 ? *this * (1.0 / l) : *this; }
};

inline Vec3 cross(const Vec3& a, const Vec3& b) {
  return {a.y * b.z - a.z * b.y, a.z * b.x - a.x * b.z, a.x * b.y - a.y * b.x};
}

// 2-D texture coordinate. tetopath's convention is (0,0) at the image's top-left;
// loaders convert formats whose origin is bottom-left (OBJ `vt`).
struct Vec2 {
  double x = 0, y = 0;
  Vec2() = default;
  Vec2(double a, double b) : x(a), y(b) {}
  Vec2 operator+(const Vec2& o) const { return {x + o.x, y + o.y}; }
  Vec2 operator-(const Vec2& o) const { return {x - o.x, y - o.y}; }
  Vec2 operator*(double s) const { return {x * s, y * s}; }
};

// Four-component carrier used by the Procedural noise parameter blocks. It is a plain
// value type: neither backend interprets the components until a family's slot
// semantics are fitted (the external procedural-noise research notes).
struct Vec4 {
  double x = 0, y = 0, z = 0, w = 0;
  Vec4() = default;
  Vec4(double a, double b, double c, double d) : x(a), y(b), z(c), w(d) {}
};

// Affine 3×4 transform, row-major: rows (r00 r01 r02 tx), (r10 r11 r12 ty),
// (r20 r21 r22 tz). Used for mesh placement and the inverse used by
// object-space texture projection. Kept as a value type so both backends can
// flatten it without hidden state.
struct Mat3x4 {
  double m[12] = {1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1, 0};

  Vec3 point(const Vec3& p) const {
    return {m[0] * p.x + m[1] * p.y + m[2] * p.z + m[3],
            m[4] * p.x + m[5] * p.y + m[6] * p.z + m[7],
            m[8] * p.x + m[9] * p.y + m[10] * p.z + m[11]};
  }
  Vec3 vector(const Vec3& v) const {
    return {m[0] * v.x + m[1] * v.y + m[2] * v.z,
            m[4] * v.x + m[5] * v.y + m[6] * v.z,
            m[8] * v.x + m[9] * v.y + m[10] * v.z};
  }
  double determinant3() const {
    return m[0] * (m[5] * m[10] - m[6] * m[9]) -
           m[1] * (m[4] * m[10] - m[6] * m[8]) +
           m[2] * (m[4] * m[9] - m[5] * m[8]);
  }
  bool invertible() const { return std::fabs(determinant3()) > 1e-12; }
  bool is_identity() const {
    static const double kIdentity[12] = {1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1, 0};
    for (int i = 0; i < 12; ++i)
      if (m[i] != kIdentity[i]) return false;
    return true;
  }

  // Euler XYZ radians applied as Rz * Ry * Rx, then non-uniform scale, then
  // translation — the same rotation order as texture transforms.
  static Mat3x4 from_trs(const Vec3& translation, const Vec3& rotation_rad,
                         const Vec3& scale) {
    const double cx = std::cos(rotation_rad.x), sx = std::sin(rotation_rad.x);
    const double cy = std::cos(rotation_rad.y), sy = std::sin(rotation_rad.y);
    const double cz = std::cos(rotation_rad.z), sz = std::sin(rotation_rad.z);
    const double r00 = cy * cz;
    const double r01 = cz * sx * sy - cx * sz;
    const double r02 = cx * cz * sy + sx * sz;
    const double r10 = cy * sz;
    const double r11 = cx * cz + sx * sy * sz;
    const double r12 = -cz * sx + cx * sy * sz;
    const double r20 = -sy;
    const double r21 = cy * sx;
    const double r22 = cx * cy;
    Mat3x4 out;
    out.m[0] = r00 * scale.x;
    out.m[1] = r01 * scale.y;
    out.m[2] = r02 * scale.z;
    out.m[3] = translation.x;
    out.m[4] = r10 * scale.x;
    out.m[5] = r11 * scale.y;
    out.m[6] = r12 * scale.z;
    out.m[7] = translation.y;
    out.m[8] = r20 * scale.x;
    out.m[9] = r21 * scale.y;
    out.m[10] = r22 * scale.z;
    out.m[11] = translation.z;
    return out;
  }

  Mat3x4 inverse() const {
    Mat3x4 out;
    const double det = determinant3();
    if (std::fabs(det) <= 1e-12) return out;  // identity; callers gate first
    const double inv = 1.0 / det;
    out.m[0] = (m[5] * m[10] - m[6] * m[9]) * inv;
    out.m[1] = (m[2] * m[9] - m[1] * m[10]) * inv;
    out.m[2] = (m[1] * m[6] - m[2] * m[5]) * inv;
    out.m[4] = (m[6] * m[8] - m[4] * m[10]) * inv;
    out.m[5] = (m[0] * m[10] - m[2] * m[8]) * inv;
    out.m[6] = (m[2] * m[4] - m[0] * m[6]) * inv;
    out.m[8] = (m[4] * m[9] - m[5] * m[8]) * inv;
    out.m[9] = (m[1] * m[8] - m[0] * m[9]) * inv;
    out.m[10] = (m[0] * m[5] - m[1] * m[4]) * inv;
    const Vec3 t{m[3], m[7], m[11]};
    const Vec3 it = out.vector(t);
    out.m[3] = -it.x;
    out.m[7] = -it.y;
    out.m[11] = -it.z;
    return out;
  }
};

struct Ray {
  Vec3 o, d;  // d normalized
};

// xoroshiro128+ — small deterministic 64-bit generator (public algorithm).
struct Rng {
  uint64_t s[2];
  explicit Rng(uint64_t seed) { s[0] = seed; s[1] = 0x9E3779B97F4A7C15ull; }
  static inline uint64_t rotl(uint64_t x, int k) { return (x << k) | (x >> (64 - k)); }
  uint64_t next() {
    uint64_t r = rotl(s[0] + s[1], 31) + s[1];
    s[1] ^= s[0];
    s[0] = rotl(s[0], 24) ^ s[1] ^ (s[1] << 27);
    s[1] = rotl(s[1], 45);
    return r;
  }
  double unit() { return (next() >> 11) * (1.0 / 9007199254740992.0); }  // [0,1)
};

}  // namespace tetopath
