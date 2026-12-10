// pt_cpu.cpp — scalar oracle. Mirrors kernels.metal's estimator, RNG, and BVH.
#include "pt_scene.h"

#include <algorithm>
#include <cstring>

namespace pt {
namespace {

struct RNG {
  uint32_t state = 0, inc = 0;
};

inline uint32_t hash32(uint32_t x) {
  x ^= x >> 16; x *= 0x7feb352du;
  x ^= x >> 15; x *= 0x846ca68bu;
  x ^= x >> 16; return x;
}

inline uint32_t pcgNext(RNG &r) {
  uint32_t old = r.state;
  r.state = old * 747796405u + r.inc;
  uint32_t x = ((old >> ((old >> 28) + 4)) ^ old) * 277803737u;
  return (x >> 22) ^ x;
}

inline RNG rngSeed(uint32_t pixel, uint32_t sample, uint32_t frame) {
  RNG r;
  r.state = hash32(pixel + hash32(sample * 0x9e3779b9u + frame * 0x85ebca6bu));
  r.inc = (hash32(pixel * 0x27d4eb2du + sample * 0x165667b1u + frame * 0x9e3779b9u) << 1) | 1u;
  pcgNext(r);
  return r;
}

inline float rnd(RNG &r) { return float(pcgNext(r) >> 8) * 0x1.0p-24f; }

struct Hit {
  bool hit = false;
  float t = kInf;
  uint32_t prim = 0xffffffffu;
};

inline bool slab(V3 lo, V3 hi, V3 o, V3 inv, float tmin, float tmax) {
  float tx1 = (lo.x - o.x) * inv.x, tx2 = (hi.x - o.x) * inv.x;
  float ty1 = (lo.y - o.y) * inv.y, ty2 = (hi.y - o.y) * inv.y;
  float tz1 = (lo.z - o.z) * inv.z, tz2 = (hi.z - o.z) * inv.z;
  float tn = std::fmax(std::fmax(std::fmin(tx1, tx2), std::fmin(ty1, ty2)),
                       std::fmin(tz1, tz2));
  float tf = std::fmin(std::fmin(std::fmax(tx1, tx2), std::fmax(ty1, ty2)),
                       std::fmax(tz1, tz2));
  return std::fmax(tn, tmin) <= std::fmin(tf, tmax);
}

Hit traceClosest(const SceneCPU &s, V3 o, V3 d, float tmin, float tmax) {
  Hit h;
  h.t = tmax;
  V3 inv{1.0f / d.x, 1.0f / d.y, 1.0f / d.z};
  int stack[64];
  int sp = 0;
  stack[sp++] = 0;
  while (sp) {
    int ni = stack[--sp];
    const BVHNode &nd = s.nodes[size_t(ni)];
    V3 lo = xyz(nd.bmin), hi = xyz(nd.bmax);
    uint32_t left = __builtin_bit_cast(uint32_t, nd.bmin.w);
    uint32_t count = __builtin_bit_cast(uint32_t, nd.bmax.w);
    if (!slab(lo, hi, o, inv, tmin, h.t)) continue;
    if (count) {
      for (uint32_t i = 0; i < count; ++i) {
        uint32_t ti = left + i;
        const Tri &tr = s.tris[size_t(ti)];
        V3 v0 = xyz(tr.v0), e1 = xyz(tr.e1), e2 = xyz(tr.e2);
        V3 p = cross(d, e2);
        float det = dot(e1, p);
        if (std::fabs(det) < 1e-12f) continue;
        float invDet = 1.0f / det;
        V3 tv = o - v0;
        float u = dot(tv, p) * invDet;
        if (u < 0.0f || u > 1.0f) continue;
        V3 q = cross(tv, e1);
        float v = dot(d, q) * invDet;
        if (v < 0.0f || u + v > 1.0f) continue;
        float t = dot(e2, q) * invDet;
        if (t >= tmin && t <= h.t) {
          h.hit = true; h.t = t; h.prim = ti;
        }
      }
    } else {
      if (sp + 1 < 64) {
        stack[sp++] = int(left + 1);
        stack[sp++] = int(left);
      }
    }
  }
  return h;
}

bool occluded(const SceneCPU &s, V3 o, V3 d, float tmin, float tmax) {
  V3 inv{1.0f / d.x, 1.0f / d.y, 1.0f / d.z};
  int stack[64];
  int sp = 0;
  stack[sp++] = 0;
  while (sp) {
    int ni = stack[--sp];
    const BVHNode &nd = s.nodes[size_t(ni)];
    V3 lo = xyz(nd.bmin), hi = xyz(nd.bmax);
    uint32_t left = __builtin_bit_cast(uint32_t, nd.bmin.w);
    uint32_t count = __builtin_bit_cast(uint32_t, nd.bmax.w);
    if (!slab(lo, hi, o, inv, tmin, tmax)) continue;
    if (count) {
      for (uint32_t i = 0; i < count; ++i) {
        uint32_t ti = left + i;
        const Tri &tr = s.tris[size_t(ti)];
        V3 v0 = xyz(tr.v0), e1 = xyz(tr.e1), e2 = xyz(tr.e2);
        V3 p = cross(d, e2);
        float det = dot(e1, p);
        if (std::fabs(det) < 1e-12f) continue;
        float invDet = 1.0f / det;
        V3 tv = o - v0;
        float u = dot(tv, p) * invDet;
        if (u < 0.0f || u > 1.0f) continue;
        V3 q = cross(tv, e1);
        float v = dot(d, q) * invDet;
        if (v < 0.0f || u + v > 1.0f) continue;
        float t = dot(e2, q) * invDet;
        if (t >= tmin && t <= tmax) return true;
      }
    } else {
      if (sp + 1 < 64) {
        stack[sp++] = int(left + 1);
        stack[sp++] = int(left);
      }
    }
  }
  return false;
}

float fresnelDielectric(float cosI, float etaI, float etaT) {
  float sinT2 = (etaI / etaT) * (etaI / etaT) * std::fmax(0.0f, 1.0f - cosI * cosI);
  if (sinT2 >= 1.0f) return 1.0f;
  float cosT = std::sqrt(std::fmax(0.0f, 1.0f - sinT2));
  float rs = (etaI * cosI - etaT * cosT) / (etaI * cosI + etaT * cosT);
  float rp = (etaT * cosI - etaI * cosT) / (etaT * cosI + etaI * cosT);
  return 0.5f * (rs * rs + rp * rp);
}

float D_GGX(float cosH, float alpha) {
  float a2 = alpha * alpha;
  float d = cosH * cosH * (a2 - 1.0f) + 1.0f;
  return a2 / (kPi * d * d);
}

float G1(float cosX, float alpha) {
  float a2 = alpha * alpha;
  return 2.0f * cosX / (cosX + std::sqrt(a2 + (1.0f - a2) * cosX * cosX));
}

V3 sampleGGXVNDF(V3 wo, float alpha, float u1, float u2) {
  V3 vh = normalize(V3(alpha * wo.x, alpha * wo.y, wo.z));
  float lensq = vh.x * vh.x + vh.y * vh.y;
  V3 t1 = lensq > 0 ? V3(-vh.y, vh.x, 0) / std::sqrt(lensq) : V3(1, 0, 0);
  V3 t2 = cross(vh, t1);
  float r = std::sqrt(u1);
  float phi = 2.0f * kPi * u2;
  float p1 = r * std::cos(phi);
  float p2 = r * std::sin(phi);
  float s = 0.5f * (1.0f + vh.z);
  p2 = (1.0f - s) * std::sqrt(std::fmax(0.0f, 1.0f - p1 * p1)) + s * p2;
  V3 nh = t1 * p1 + t2 * p2 + vh * std::sqrt(std::fmax(0.0f, 1.0f - p1 * p1 - p2 * p2));
  return normalize(V3(alpha * nh.x, alpha * nh.y, std::fmax(0.0f, nh.z)));
}

V3 cosineHemisphere(V3 n, float u1, float u2) {
  float r = std::sqrt(u1);
  float phi = 2.0f * kPi * u2;
  V3 t, b;
  basis(n, t, b);
  float z = std::sqrt(std::fmax(0.0f, 1.0f - u1));
  return normalize(t * (r * std::cos(phi)) + b * (r * std::sin(phi)) + n * z);
}

struct BsdfEval {
  V3 f{0, 0, 0};
  float pdf = 0.0f;
  bool specular = false;
};

BsdfEval evalBsdf(const Material &m, V3 n, V3 wo, V3 wi) {
  BsdfEval e;
  int type = int(m.emission.w);
  V3 albedo = xyz(m.albedo_rough);
  float rough = m.albedo_rough.w;
  float cosI = std::fmax(0.0f, dot(n, wi));
  float cosO = std::fmax(0.0f, dot(n, wo));
  if (type == 0) {
    if (cosI <= 0.0f) return e;
    e.f = albedo / kPi;
    e.pdf = cosI / kPi;
  } else if (type == 1 && cosI > 0.0f && cosO > 0.0f) {
    float alpha = std::fmax(rough * rough, 1e-3f);
    V3 hsum = wo + wi;
    if (length(hsum) < 1e-6f) return e;
    V3 h = normalize(hsum);
    float cosH = std::fmax(0.0f, dot(n, h));
    // Matches MSL: F0 = albedo, F -> 1 at grazing.
    float f5 = std::pow(1.0f - std::fmax(0.0f, dot(wo, h)), 5.0f);
    V3 Fv = albedo + (V3(1.0f) - albedo) * f5;
    float D = D_GGX(cosH, alpha);
    float g1o = G1(cosO, alpha), g1i = G1(cosI, alpha);
    e.f = Fv * (D * g1o * g1i / (4.0f * cosO * cosI));
    e.pdf = D * g1o / (4.0f * cosO);
  } else if (type == 2) {
    e.specular = true;
    e.pdf = 0.0f;
  }
  return e;
}

struct BsdfSample {
  bool valid = false;
  V3 wi{0, 0, 0};
  V3 weight{0, 0, 0};  // f * cos / pdf
  float pdf = 0.0f;
  bool specular = false;
  float newMedium = 1.0f;
};

BsdfSample sampleBsdf(const Material &m, V3 n, V3 wo, float mediumIor, bool entering, RNG &rng) {
  BsdfSample s;
  int type = int(m.emission.w);
  V3 albedo = xyz(m.albedo_rough);
  float rough = m.albedo_rough.w;
  if (type == 0) {
    V3 wi = cosineHemisphere(n, rnd(rng), rnd(rng));
    float cosI = dot(n, wi);
    if (cosI <= 0.0f) return s;
    s.valid = true;
    s.wi = wi;
    s.weight = albedo;
    s.pdf = cosI / kPi;
    s.newMedium = mediumIor;
    return s;
  }
  if (type == 1) {
    float alpha = std::fmax(rough * rough, 1e-3f);
    V3 t, b;
    basis(n, t, b);
    V3 woL(dot(wo, t), dot(wo, b), dot(wo, n));
    V3 hL = sampleGGXVNDF(woL, alpha, rnd(rng), rnd(rng));
    V3 h = normalize(t * hL.x + b * hL.y + n * hL.z);
    V3 wi = normalize(2.0f * dot(wo, h) * h - wo);
    float cosI = dot(n, wi), cosO = dot(n, wo);
    if (cosI <= 0.0f || cosO <= 0.0f) return s;
    float f5 = std::pow(1.0f - std::fmax(0.0f, dot(wo, h)), 5.0f);
    V3 Fv = albedo + (V3(1.0f) - albedo) * f5;
    s.valid = true;
    s.wi = wi;
    s.weight = Fv * G1(cosI, alpha);  // VNDF: F * G2/G1(wo)
    s.pdf = D_GGX(std::fmax(0.0f, dot(n, h)), alpha) * G1(cosO, alpha) / (4.0f * cosO);
    s.newMedium = mediumIor;
    return s;
  }
  // Smooth dielectric. `entering` is determined from the geometric normal and
  // the original ray direction, not the shading normal (which faces wo).
  float cosO = dot(n, wo);
  float etaI = entering ? 1.0f : mediumIor;
  float etaT = entering ? m.params.x : 1.0f;
  float F = fresnelDielectric(std::fabs(cosO), etaI, etaT);
  s.specular = true;
  s.pdf = 1.0f;
  if (rnd(rng) < F) {
    s.wi = normalize(2.0f * cosO * n - wo);
    s.weight = V3(1.0f);
    s.newMedium = mediumIor;
  } else {
    V3 rd = normalize(-wo);
    float eta = etaI / etaT;
    float sinT2 = eta * eta * std::fmax(0.0f, 1.0f - cosO * cosO);
    if (sinT2 >= 1.0f) {
      s.wi = normalize(2.0f * cosO * n - wo);
      s.weight = V3(1.0f);
      s.newMedium = mediumIor;
    } else {
      float cosT = std::sqrt(1.0f - sinT2);
      V3 wt = rd * eta + n * (eta * cosO - cosT);
      s.wi = normalize(wt);
      float er = etaI / etaT;
      s.weight = V3(er * er);
      s.newMedium = entering ? m.params.x : 1.0f;
    }
  }
  s.valid = true;
  return s;
}

struct LightSample {
  bool valid = false;
  V3 p{0, 0, 0};
  V3 n{0, 0, 1};
  V3 le{0, 0, 0};
  V3 wi{0, 0, 0};
  float dist = 0.0f;
  float pdfSA = 0.0f;
  uint32_t index = 0;
};

LightSample sampleLight(const SceneCPU &s, V3 ref, RNG &rng) {
  LightSample ls;
  if (s.lights.empty()) return ls;
  float u = rnd(rng);
  uint32_t i = 0;
  while (i + 1 < s.lights.size() && u >= s.lights[i].e2.w) ++i;
  const Light &L = s.lights[i];
  float cdf = L.e2.w;
  float prev = i ? s.lights[i - 1].e2.w : 0.0f;
  float pSel = std::fmax(1e-8f, cdf - prev);
  float u1 = rnd(rng), u2 = rnd(rng);
  if (u1 + u2 > 1.0f) { u1 = 1.0f - u1; u2 = 1.0f - u2; }
  V3 v0 = xyz(L.v0), e1 = xyz(L.e1), e2 = xyz(L.e2);
  V3 p = v0 + e1 * u1 + e2 * u2;
  uint32_t ti = __builtin_bit_cast(uint32_t, L.e1.w);
  V3 nl = xyz(s.meta[size_t(ti)].n);
  V3 d = p - ref;
  float dist2 = dot(d, d);
  float dist = std::sqrt(dist2);
  if (dist < 1e-6f) return ls;
  V3 wi = d / dist;
  float cosL = std::fabs(dot(nl, -wi));
  if (cosL < 1e-6f) return ls;
  ls.valid = true;
  ls.p = p;
  ls.n = nl;
  ls.le = xyz(L.le);
  ls.wi = wi;
  ls.dist = dist;
  ls.pdfSA = pSel * (1.0f / L.v0.w) * dist2 / cosL;
  ls.index = i;
  return ls;
}

float lightPdfSA(const SceneCPU &s, uint32_t light, V3 ref, V3 hit) {
  if (light >= s.lights.size()) return 0.0f;
  const Light &L = s.lights[light];
  float prev = light ? s.lights[light - 1].e2.w : 0.0f;
  float pSel = std::fmax(1e-8f, L.e2.w - prev);
  V3 nl = xyz(s.meta[size_t(__builtin_bit_cast(uint32_t, L.e1.w))].n);
  V3 d = hit - ref;
  float dist2 = dot(d, d);
  float dist = std::sqrt(dist2);
  if (dist < 1e-6f) return 0.0f;
  V3 wi = d / dist;
  float cosL = std::fabs(dot(nl, -wi));
  if (cosL < 1e-6f) return 0.0f;
  return pSel * (1.0f / L.v0.w) * dist2 / cosL;
}

V3 tracePath(const SceneCPU &s, V3 rayO, V3 rayD, RNG &rng, int maxBounces) {
  V3 L(0, 0, 0), beta(1, 1, 1);
  V3 prevPos = rayO;
  V3 prevN(0, 0, 1);
  float prevPdf = 0.0f;
  bool prevSpecular = true;
  float mediumIor = 1.0f;
  float eps = 1e-4f;

  for (int bounce = 0; bounce < maxBounces; ++bounce) {
    Hit h = traceClosest(s, rayO, rayD, eps, kInf);
    if (!h.hit) {
      L += beta * s.env(rayD);
      break;
    }
    V3 pos = rayO + rayD * h.t;
    const TriMeta &mt = s.meta[size_t(h.prim)];
    V3 ng = normalize(xyz(mt.n));
    V3 wo = normalize(-rayD);
    int mi = int(mt.ids.x);
    const Material &mat = s.materials[size_t(mi)];
    V3 le = xyz(mat.emission);
    bool emissive = luminance(le.x, le.y, le.z) > 0.0f;

    if (emissive) {
      if (bounce == 0) {
        L += beta * le;
      } else {
        uint32_t li = mt.ids.y;
        float w = 1.0f;
        if (!prevSpecular && li != 0xffffffffu && prevPdf > 0.0f) {
          float pl = lightPdfSA(s, li, prevPos, pos);
          w = prevPdf / (prevPdf + pl);
        }
        L += beta * le * w;
      }
    }

    V3 n = ng;
    if (dot(n, wo) < 0.0f) n = -n;
    if (dot(n, wo) <= 0.0f) break;

    if (bounce + 1 >= maxBounces) break;

    // Next-event estimation (non-delta BSDFs).
    if (int(mat.emission.w) != 2 && !s.lights.empty()) {
      LightSample ls = sampleLight(s, pos, rng);
      if (ls.valid && dot(n, ls.wi) > 0.0f) {
        BsdfEval be = evalBsdf(mat, n, wo, ls.wi);
        if (be.pdf > 0.0f && luminance(be.f.x, be.f.y, be.f.z) > 0.0f) {
          float cosS = dot(n, ls.wi);
          float mis = ls.pdfSA / (ls.pdfSA + be.pdf);
          V3 contrib = beta * be.f * (cosS * mis / ls.pdfSA) * ls.le;
          V3 so = pos + n * eps;
          float maxT = ls.dist - 2.0f * eps;
          if (maxT > eps && !occluded(s, so, ls.wi, eps, maxT)) L += contrib;
        }
      }
    }

    BsdfSample bs = sampleBsdf(mat, n, wo, mediumIor, dot(rayD, ng) < 0.0f, rng);
    if (!bs.valid) break;
    beta = beta * bs.weight;
    if (std::fmax(beta.x, std::fmax(beta.y, beta.z)) <= 0.0f) break;
    prevPos = pos;
    prevN = n;
    prevPdf = bs.pdf;
    prevSpecular = bs.specular;
    mediumIor = bs.newMedium;
    rayO = pos + (dot(bs.wi, n) > 0.0f ? n : -n) * eps;
    rayD = bs.wi;

    if (bounce >= 3) {
      float q = clampf(std::fmax(beta.x, std::fmax(beta.y, beta.z)), 0.05f, 0.95f);
      if (rnd(rng) >= q) break;
      beta = beta / q;
    }
  }
  return L;
}

}  // namespace

void renderCPU(const SceneCPU &s, int w, int h, int spp, int bounces,
               uint32_t frameSeed, std::vector<float> &out) {
  out.assign(size_t(w) * size_t(h) * 3, 0.0f);
  V3 camPos = xyz(s.camera.pos);
  V3 fwd = xyz(s.camera.forward);
  V3 right = xyz(s.camera.right);
  V3 up = xyz(s.camera.up);
  float tanHalf = s.camera.params.x;
  float aspect = s.camera.params.y;
  for (int y = 0; y < h; ++y) {
    for (int x = 0; x < w; ++x) {
      uint32_t pixel = uint32_t(y * w + x);
      V3 sum(0, 0, 0);
      for (int sample = 0; sample < spp; ++sample) {
        RNG rng = rngSeed(pixel, uint32_t(sample), frameSeed);
        float jx = rnd(rng), jy = rnd(rng);
        float nx = (2.0f * (float(x) + jx) / float(w) - 1.0f);
        float ny = (1.0f - 2.0f * (float(y) + jy) / float(h));
        V3 dir = normalize(fwd + right * (nx * tanHalf * aspect) + up * (ny * tanHalf));
        sum += tracePath(s, camPos, dir, rng, bounces);
      }
      size_t o = (size_t(pixel) * 3);
      out[o + 0] = sum.x / float(spp);
      out[o + 1] = sum.y / float(spp);
      out[o + 2] = sum.z / float(spp);
    }
  }
}

namespace {
// Brute-force scan of the same ray: prints every triangle whose t lands within
// `tol` of the closest hit. Used to distinguish true geometric ties (shared
// edges, coincident geometry) from BVH traversal misses.
void reportTies(const SceneCPU &s, V3 o, V3 d, float tmin, float tBest) {
  float tol = 1e-5f * std::fmax(1.0f, tBest);
  int n = 0;
  for (size_t ti = 0; ti < s.tris.size(); ++ti) {
    const Tri &tr = s.tris[ti];
    V3 v0 = xyz(tr.v0), e1 = xyz(tr.e1), e2 = xyz(tr.e2);
    V3 p = cross(d, e2);
    float det = dot(e1, p);
    if (std::fabs(det) < 1e-12f) continue;
    float invDet = 1.0f / det;
    V3 tv = o - v0;
    float u = dot(tv, p) * invDet;
    if (u < 0.0f || u > 1.0f) continue;
    V3 q = cross(tv, e1);
    float v = dot(d, q) * invDet;
    if (v < 0.0f || u + v > 1.0f) continue;
    float t = dot(e2, q) * invDet;
    if (t >= tmin && t <= tBest + tol) {
      printf("    tie[%d] prim=%zu orig=%u t=%.9g u=%.6f v=%.6f geom=%d\n", n, ti,
             s.meta[ti].ids.z, t, u, v, int(s.meta[ti].ids.w));
      ++n;
    }
  }
  printf("    ties within %.3g of t=%.9g: %d\n", tol, tBest, n);
}

void dumpPath(const SceneCPU &s, V3 rayO, V3 rayD, RNG &rng, int maxBounces) {
  V3 beta(1, 1, 1);
  float mediumIor = 1.0f;
  float eps = 1e-4f;
  for (int bounce = 0; bounce < maxBounces; ++bounce) {
    Hit h = traceClosest(s, rayO, rayD, eps, kInf);
    printf("  b%d o=(%.7f,%.7f,%.7f) d=(%.7f,%.7f,%.7f)\n", bounce, rayO.x, rayO.y,
           rayO.z, rayD.x, rayD.y, rayD.z);
    if (!h.hit) { printf("    miss -> env\n"); break; }
    V3 pos = rayO + rayD * h.t;
    const TriMeta &mt = s.meta[size_t(h.prim)];
    const Material &mat = s.materials[size_t(mt.ids.x)];
    V3 ng = normalize(xyz(mt.n));
    V3 wo = normalize(-rayD);
    printf("    hit t=%.9g prim=%u orig=%u mat=%d type=%d ids=(%u,%u,%u)\n", h.t, h.prim,
           mt.ids.z, int(mt.ids.x), int(mat.emission.w), mt.ids.x, mt.ids.y, mt.ids.z);
    printf("    v0=(%.7f,%.7f,%.7f) e1=(%.7f,%.7f,%.7f) e2=(%.7f,%.7f,%.7f)\n",
           xyz(s.tris[size_t(h.prim)].v0).x, xyz(s.tris[size_t(h.prim)].v0).y,
           xyz(s.tris[size_t(h.prim)].v0).z, xyz(s.tris[size_t(h.prim)].e1).x,
           xyz(s.tris[size_t(h.prim)].e1).y, xyz(s.tris[size_t(h.prim)].e1).z,
           xyz(s.tris[size_t(h.prim)].e2).x, xyz(s.tris[size_t(h.prim)].e2).y,
           xyz(s.tris[size_t(h.prim)].e2).z);
    reportTies(s, rayO, rayD, eps, h.t);
    printf("    pos=(%.7f,%.7f,%.7f) ng=(%.7f,%.7f,%.7f)\n", pos.x, pos.y, pos.z,
           ng.x, ng.y, ng.z);
    V3 n = ng;
    if (dot(n, wo) < 0.0f) n = -n;
    if (dot(n, wo) <= 0.0f) { printf("    backface -> break\n"); break; }
    if (bounce + 1 >= maxBounces) break;
    BsdfSample bs = sampleBsdf(mat, n, wo, mediumIor, dot(rayD, ng) < 0.0f, rng);
    printf("    bsdf valid=%d wi=(%.7f,%.7f,%.7f) pdf=%.7g spec=%d med=%.4g\n",
           int(bs.valid), bs.wi.x, bs.wi.y, bs.wi.z, bs.pdf, int(bs.specular),
           bs.newMedium);
    if (!bs.valid) break;
    beta = beta * bs.weight;
    mediumIor = bs.newMedium;
    rayO = pos + (dot(bs.wi, n) > 0.0f ? n : -n) * eps;
    rayD = bs.wi;
    if (bounce >= 3) {
      float q = clampf(std::fmax(beta.x, std::fmax(beta.y, beta.z)), 0.05f, 0.95f);
      if (rnd(rng) >= q) { printf("    rr dead\n"); break; }
      beta = beta / q;
    }
  }
}
}  // namespace

void tracePixel(const SceneCPU &s, int w, int h, int x, int y, int sample,
                uint32_t frameSeed, int bounces) {
  uint32_t pixel = uint32_t(y * w + x);
  RNG rng = rngSeed(pixel, uint32_t(sample), frameSeed);
  float jx = rnd(rng), jy = rnd(rng);
  V3 camPos = xyz(s.camera.pos);
  V3 fwd = xyz(s.camera.forward), right = xyz(s.camera.right), up = xyz(s.camera.up);
  float tanHalf = s.camera.params.x;
  float aspect = s.camera.params.y;
  float nx = (2.0f * (float(x) + jx) / float(w) - 1.0f);
  float ny = (1.0f - 2.0f * (float(y) + jy) / float(h));
  V3 dir = normalize(fwd + right * (nx * tanHalf * aspect) + up * (ny * tanHalf));
  printf("trace pixel=%d (%d,%d) sample=%d rng=(%u,%u)\n", pixel, x, y, sample,
         rng.state, rng.inc);
  dumpPath(s, camPos, dir, rng, bounces);
}


}  // namespace pt
