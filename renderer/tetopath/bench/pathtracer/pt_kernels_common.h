// pt_kernels_common.h — MSL layouts, RNG, traversal, and BSDFs shared by all
// three architectures. The C++ mirror is pt_types.h / pt_cpu.cpp.
#pragma once

#include <metal_stdlib>
#include <metal_raytracing>

using namespace metal;
using namespace raytracing;

constant bool kUseHW [[function_constant(0)]];
constant bool kInlineShadow [[function_constant(1)]];

// ── layouts (must match pt_types.h) ─────────────────────────────────────────
struct Tri {
  float4 v0;
  float4 e1;
  float4 e2;
};
struct TriMeta {
  float4 n;
  uint4 ids;
};
struct Material {
  float4 albedo_rough;
  float4 emission;
  float4 params;
};
struct Light {
  float4 v0;
  float4 e1;
  float4 e2;
  float4 le;
};
struct BVHNode {
  float4 bmin;
  float4 bmax;
};
struct Camera {
  float4 pos;
  float4 forward;
  float4 right;
  float4 up;
  float4 params;
};
struct Params {
  uint4 dims;
  uint4 path;
  float4 misc;
  float4 envSky;
  float4 envGround;
  uint4 counts;
  uint4 extra;
};
struct Stage {
  uint4 slots;  // x read queue slot, y write queue slot
};
struct Ray {
  float4 o;
  float4 d;
  uint4 info;
};
struct Hit {
  float4 tuv;
  uint4 info;
};
struct ShadowRay {
  float4 o;
  float4 d;
  float4 weight;
  uint4 info;
};
struct PathState {
  float4 throughput;
  float4 radiance;
  float4 prevPos;
  float4 prevN;
  uint4 meta;
};

static_assert(sizeof(Tri) == 48, "Tri drift");
static_assert(sizeof(TriMeta) == 32, "TriMeta drift");
static_assert(sizeof(Material) == 48, "Material drift");
static_assert(sizeof(Light) == 64, "Light drift");
static_assert(sizeof(BVHNode) == 32, "BVHNode drift");
static_assert(sizeof(Camera) == 80, "Camera drift");
static_assert(sizeof(Params) == 112, "Params drift");
static_assert(sizeof(Stage) == 16, "Stage drift");
static_assert(sizeof(Ray) == 48, "Ray drift");
static_assert(sizeof(Hit) == 32, "Hit drift");
static_assert(sizeof(ShadowRay) == 64, "ShadowRay drift");
static_assert(sizeof(PathState) == 80, "PathState drift");

// ── math ────────────────────────────────────────────────────────────────────
constant float kPi = 3.14159265358979323846f;
constant float kEps = 1e-4f;

inline float clampf(float x, float lo, float hi) { return clamp(x, lo, hi); }
inline float saturatef(float x) { return clamp(x, 0.0f, 1.0f); }
inline float lum(float3 c) { return dot(c, float3(0.2126f, 0.7152f, 0.0722f)); }
inline float3 max3(float3 a, float3 b) { return float3(max(a.x, b.x), max(a.y, b.y), max(a.z, b.z)); }

inline void basis(float3 n, thread float3 &t, thread float3 &b) {
  float s = n.z >= 0.0f ? 1.0f : -1.0f;
  float a = -1.0f / (s + n.z);
  float c = n.x * n.y * a;
  t = float3(1.0f + s * n.x * n.x * a, s * c, -s * n.x);
  b = float3(c, s + n.y * n.y * a, -n.y);
}

inline float3 envColor(float3 dir, constant Params &p) {
  float t = saturatef(dir.y * 0.5f + 0.5f);
  float3 c = mix(p.envGround.xyz, p.envSky.xyz, pow(t, 1.35f));
  return c * p.envSky.w;
}

// ── RNG (PCG32; identical to pt_cpu.cpp) ────────────────────────────────────
struct RNG {
  uint state;
  uint inc;
};

inline uint hash32(uint x) {
  x ^= x >> 16; x *= 0x7feb352du;
  x ^= x >> 15; x *= 0x846ca68bu;
  x ^= x >> 16; return x;
}

inline uint pcgNext(thread RNG &r) {
  uint old = r.state;
  r.state = old * 747796405u + r.inc;
  uint x = ((old >> ((old >> 28) + 4)) ^ old) * 277803737u;
  return (x >> 22) ^ x;
}

inline RNG rngSeed(uint pixel, uint sample, uint frame) {
  RNG r;
  r.state = hash32(pixel + hash32(sample * 0x9e3779b9u + frame * 0x85ebca6bu));
  r.inc = (hash32(pixel * 0x27d4eb2du + sample * 0x165667b1u + frame * 0x9e3779b9u) << 1) | 1u;
  pcgNext(r);
  return r;
}

inline float rnd(thread RNG &r) { return float(pcgNext(r) >> 8) * 0x1.0p-24f; }

// ── traversal ───────────────────────────────────────────────────────────────
struct TraceHit {
  bool hit;
  float t;
  uint prim;
  float u;
  float v;
};

inline bool slab(float3 lo, float3 hi, float3 o, float3 inv, float tmin, float tmax) {
  float3 t0 = (lo - o) * inv;
  float3 t1 = (hi - o) * inv;
  float3 tn = min(t0, t1);
  float3 tf = max(t0, t1);
  float n = max(max(tn.x, tn.y), max(tn.z, tmin));
  float f = min(min(tf.x, tf.y), min(tf.z, tmax));
  return f >= n;
}

inline bool hitTri(float3 o, float3 d, device const Tri &tr, float tmin, thread float &tOut) {
  float3 p = cross(d, tr.e2.xyz);
  float det = dot(tr.e1.xyz, p);
  if (fabs(det) < 1e-12f) return false;
  float invDet = 1.0f / det;
  float3 tv = o - tr.v0.xyz;
  float u = dot(tv, p) * invDet;
  if (u < 0.0f || u > 1.0f) return false;
  float3 q = cross(tv, tr.e1.xyz);
  float v = dot(d, q) * invDet;
  if (v < 0.0f || u + v > 1.0f) return false;
  float t = dot(tr.e2.xyz, q) * invDet;
  if (t < tmin || t > tOut) return false;
  tOut = t;
  return true;
}

inline TraceHit traceClosest(device const BVHNode *nodes, device const Tri *tris,
                             primitive_acceleration_structure accel, float3 o, float3 d,
                             float tmin, float tmax) {
  TraceHit h;
  h.hit = false;
  h.t = tmax;
  h.prim = 0xffffffffu;
  h.u = 0.0f;
  h.v = 0.0f;

  if (kUseHW) {
    ray r(o, d, tmin, tmax);
    intersector<triangle_data> isect;
    isect.assume_geometry_type(geometry_type::triangle);
    isect.accept_any_intersection(false);
    auto res = isect.intersect(r, accel);
    if (res.type == intersection_type::triangle) {
      h.hit = true;
      h.t = res.distance;
      h.prim = res.primitive_id;
      h.u = res.triangle_barycentric_coord.x;
      h.v = res.triangle_barycentric_coord.y;
    }
    return h;
  }

  float3 inv = 1.0f / d;
  int stack[64];
  int sp = 0;
  stack[sp++] = 0;
  while (sp > 0) {
    int ni = stack[--sp];
    BVHNode nd = nodes[ni];
    uint left = as_type<uint>(nd.bmin.w);
    uint count = as_type<uint>(nd.bmax.w);
    if (!slab(nd.bmin.xyz, nd.bmax.xyz, o, inv, tmin, h.t)) continue;
    if (count > 0) {
      for (uint i = 0; i < count; ++i) {
        uint ti = left + i;
        float t = h.t;
        if (hitTri(o, d, tris[ti], tmin, t)) {
          h.hit = true;
          h.t = t;
          h.prim = ti;
        }
      }
    } else if (sp + 1 < 64) {
      stack[sp++] = int(left + 1);
      stack[sp++] = int(left);
    }
  }
  return h;
}

inline bool occluded(device const BVHNode *nodes, device const Tri *tris,
                     primitive_acceleration_structure accel, float3 o, float3 d,
                     float tmin, float tmax) {
  if (kUseHW) {
    ray r(o, d, tmin, tmax);
    intersector<triangle_data> isect;
    isect.assume_geometry_type(geometry_type::triangle);
    isect.accept_any_intersection(true);
    auto res = isect.intersect(r, accel);
    return res.type != intersection_type::none;
  }

  float3 inv = 1.0f / d;
  int stack[64];
  int sp = 0;
  stack[sp++] = 0;
  while (sp > 0) {
    int ni = stack[--sp];
    BVHNode nd = nodes[ni];
    uint left = as_type<uint>(nd.bmin.w);
    uint count = as_type<uint>(nd.bmax.w);
    if (!slab(nd.bmin.xyz, nd.bmax.xyz, o, inv, tmin, tmax)) continue;
    if (count > 0) {
      for (uint i = 0; i < count; ++i) {
        float t = tmax;
        if (hitTri(o, d, tris[left + i], tmin, t)) return true;
      }
    } else if (sp + 1 < 64) {
      stack[sp++] = int(left + 1);
      stack[sp++] = int(left);
    }
  }
  return false;
}

// ── BSDF ────────────────────────────────────────────────────────────────────
inline float fresnelDielectric(float cosI, float etaI, float etaT) {
  float eta = etaI / etaT;
  float sinT2 = eta * eta * max(0.0f, 1.0f - cosI * cosI);
  if (sinT2 >= 1.0f) return 1.0f;
  float cosT = sqrt(max(0.0f, 1.0f - sinT2));
  float rs = (etaI * cosI - etaT * cosT) / (etaI * cosI + etaT * cosT);
  float rp = (etaT * cosI - etaI * cosT) / (etaT * cosI + etaI * cosT);
  return 0.5f * (rs * rs + rp * rp);
}

inline float D_GGX(float cosH, float alpha) {
  float a2 = alpha * alpha;
  float d = cosH * cosH * (a2 - 1.0f) + 1.0f;
  return a2 / (kPi * d * d);
}

inline float G1(float cosX, float alpha) {
  float a2 = alpha * alpha;
  return 2.0f * cosX / (cosX + sqrt(a2 + (1.0f - a2) * cosX * cosX));
}

inline float3 sampleGGXVNDF(float3 wo, float alpha, float u1, float u2) {
  float3 vh = normalize(float3(alpha * wo.x, alpha * wo.y, wo.z));
  float lensq = vh.x * vh.x + vh.y * vh.y;
  float3 t1 = lensq > 0.0f ? float3(-vh.y, vh.x, 0.0f) / sqrt(lensq) : float3(1.0f, 0.0f, 0.0f);
  float3 t2 = cross(vh, t1);
  float r = sqrt(u1);
  float phi = 2.0f * kPi * u2;
  float p1 = r * cos(phi);
  float p2 = r * sin(phi);
  float s = 0.5f * (1.0f + vh.z);
  p2 = (1.0f - s) * sqrt(max(0.0f, 1.0f - p1 * p1)) + s * p2;
  float3 nh = t1 * p1 + t2 * p2 + vh * sqrt(max(0.0f, 1.0f - p1 * p1 - p2 * p2));
  return normalize(float3(alpha * nh.x, alpha * nh.y, max(0.0f, nh.z)));
}

inline float3 cosineHemisphere(float3 n, float u1, float u2) {
  float r = sqrt(u1);
  float phi = 2.0f * kPi * u2;
  float3 t, b;
  basis(n, t, b);
  float z = sqrt(max(0.0f, 1.0f - u1));
  return normalize(t * (r * cos(phi)) + b * (r * sin(phi)) + n * z);
}

struct BsdfEval {
  float3 f;
  float pdf;
  bool specular;
};

inline BsdfEval evalBsdf(Material m, float3 n, float3 wo, float3 wi) {
  BsdfEval e;
  e.f = float3(0.0f);
  e.pdf = 0.0f;
  e.specular = false;
  int type = int(m.emission.w);
  float3 albedo = m.albedo_rough.xyz;
  float rough = m.albedo_rough.w;
  float cosI = max(0.0f, dot(n, wi));
  float cosO = max(0.0f, dot(n, wo));
  if (type == 0) {
    if (cosI <= 0.0f) return e;
    e.f = albedo / kPi;
    e.pdf = cosI / kPi;
  } else if (type == 1 && cosI > 0.0f && cosO > 0.0f) {
    float alpha = max(rough * rough, 1e-3f);
    float3 hsum = wo + wi;
    if (length(hsum) < 1e-6f) return e;
    float3 h = normalize(hsum);
    float cosH = max(0.0f, dot(n, h));
    // Metallic Fresnel: F0 = albedo, F -> 1 at grazing. (The old expression
    // inverted this, making conductors white at normal incidence.)
    float f5 = pow(1.0f - max(0.0f, dot(wo, h)), 5.0f);
    float3 Fv = albedo + (float3(1.0f) - albedo) * f5;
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
  bool valid;
  float3 wi;
  float3 weight;
  float pdf;
  bool specular;
  float newMedium;
};

inline BsdfSample sampleBsdf(Material m, float3 n, float3 wo,
                             float mediumIor, bool entering, thread RNG &rng) {
  BsdfSample s;
  s.valid = false;
  s.wi = float3(0.0f);
  s.weight = float3(0.0f);
  s.pdf = 0.0f;
  s.specular = false;
  s.newMedium = mediumIor;
  int type = int(m.emission.w);
  float3 albedo = m.albedo_rough.xyz;
  float rough = m.albedo_rough.w;
  if (type == 0) {
    float3 wi = cosineHemisphere(n, rnd(rng), rnd(rng));
    float cosI = dot(n, wi);
    if (cosI <= 0.0f) return s;
    s.valid = true;
    s.wi = wi;
    s.weight = albedo;
    s.pdf = cosI / kPi;
    return s;
  }
  if (type == 1) {
    float alpha = max(rough * rough, 1e-3f);
    float3 t, b;
    basis(n, t, b);
    float3 woL = float3(dot(wo, t), dot(wo, b), dot(wo, n));
    float3 hL = sampleGGXVNDF(woL, alpha, rnd(rng), rnd(rng));
    float3 h = normalize(t * hL.x + b * hL.y + n * hL.z);
    float3 wi = normalize(2.0f * dot(wo, h) * h - wo);
    float cosI = dot(n, wi), cosO = dot(n, wo);
    if (cosI <= 0.0f || cosO <= 0.0f) return s;
    float f5 = pow(1.0f - max(0.0f, dot(wo, h)), 5.0f);
    float3 Fv = albedo + (float3(1.0f) - albedo) * f5;
    s.valid = true;
    s.wi = wi;
    s.weight = Fv * G1(cosI, alpha);
    s.pdf = D_GGX(max(0.0f, dot(n, h)), alpha) * G1(cosO, alpha) / (4.0f * cosO);
    return s;
  }

  float cosO = dot(n, wo);
  float etaI = entering ? 1.0f : mediumIor;
  float etaT = entering ? m.params.x : 1.0f;
  float F = fresnelDielectric(fabs(cosO), etaI, etaT);
  s.specular = true;
  s.pdf = 1.0f;
  s.valid = true;
  if (rnd(rng) < F) {
    s.wi = normalize(2.0f * cosO * n - wo);
    s.weight = float3(1.0f);
    s.newMedium = mediumIor;
  } else {
    float3 rd = normalize(-wo);
    float eta = etaI / etaT;
    float sinT2 = eta * eta * max(0.0f, 1.0f - cosO * cosO);
    if (sinT2 >= 1.0f) {
      s.wi = normalize(2.0f * cosO * n - wo);
      s.weight = float3(1.0f);
      s.newMedium = mediumIor;
    } else {
      float cosT = sqrt(1.0f - sinT2);
      s.wi = normalize(rd * eta + n * (eta * cosO - cosT));
      float er = etaI / etaT;
      s.weight = float3(er * er);
      s.newMedium = entering ? m.params.x : 1.0f;
    }
  }
  return s;
}

// ── lights / MIS ────────────────────────────────────────────────────────────
struct LightSample {
  bool valid;
  float3 p;
  float3 n;
  float3 le;
  float3 wi;
  float dist;
  float pdfSA;
  uint index;
};

inline LightSample sampleLight(device const Light *lights, device const TriMeta *meta,
                               uint lightCount, float3 ref, thread RNG &rng) {
  LightSample ls;
  ls.valid = false;
  if (lightCount == 0) return ls;
  float u = rnd(rng);
  uint i = 0;
  while (i + 1 < lightCount && u >= lights[i].e2.w) ++i;
  Light L = lights[i];
  float prev = i > 0 ? lights[i - 1].e2.w : 0.0f;
  float pSel = max(1e-8f, L.e2.w - prev);
  float u1 = rnd(rng), u2 = rnd(rng);
  if (u1 + u2 > 1.0f) { u1 = 1.0f - u1; u2 = 1.0f - u2; }
  float3 p = L.v0.xyz + L.e1.xyz * u1 + L.e2.xyz * u2;
  uint ti = as_type<uint>(L.e1.w);
  float3 nl = meta[ti].n.xyz;
  float3 d = p - ref;
  float dist2 = dot(d, d);
  float dist = sqrt(dist2);
  if (dist < 1e-6f) return ls;
  float3 wi = d / dist;
  float cosL = fabs(dot(nl, -wi));
  if (cosL < 1e-6f) return ls;
  ls.valid = true;
  ls.p = p;
  ls.n = nl;
  ls.le = L.le.xyz;
  ls.wi = wi;
  ls.dist = dist;
  ls.pdfSA = pSel * (1.0f / L.v0.w) * dist2 / cosL;
  ls.index = i;
  return ls;
}

inline float lightPdfSA(device const Light *lights, device const TriMeta *meta,
                        uint lightCount, uint light, float3 ref, float3 hit) {
  if (light >= lightCount) return 0.0f;
  Light L = lights[light];
  float prev = light > 0 ? lights[light - 1].e2.w : 0.0f;
  float pSel = max(1e-8f, L.e2.w - prev);
  float3 nl = meta[as_type<uint>(L.e1.w)].n.xyz;
  float3 d = hit - ref;
  float dist2 = dot(d, d);
  float dist = sqrt(dist2);
  if (dist < 1e-6f) return 0.0f;
  float3 wi = d / dist;
  float cosL = fabs(dot(nl, -wi));
  if (cosL < 1e-6f) return 0.0f;
  return pSel * (1.0f / L.v0.w) * dist2 / cosL;
}
