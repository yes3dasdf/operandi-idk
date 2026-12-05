// kernels.metal — megakernel, wavefront, and hybrid path-tracing kernels.
// All three call the same stepPath() estimator; only scheduling differs.
#include "pt_kernels_common.h"

// ── shared path step ────────────────────────────────────────────────────────
struct PathStep {
  bool hit;
  bool alive;
  float3 radiance;   // environment or emission (NEE excluded unless inline)
  float3 direct;     // inline NEE contribution
  float3 throughput;
  float prevPdf;
  bool prevSpecular;
  float medium;
  float3 hitPos;
  float3 n;
  float3 nextO;
  float3 nextD;
  uint nextBounce;
  bool hasShadow;
  float3 shadowO;
  float3 shadowD;
  float3 shadowWeight;
  float shadowMaxT;
};

// `stepPathAtHit` is the estimator proper: it consumes an already-computed
// closest-hit record. A wavefront renderer uses the record from its intersect
// stage, avoiding a second traversal in shade. `inlineShadow` is a template
// parameter so the wavefront specialization does not even link shadow
// traversal into the shade stage.
template <bool inlineShadow>
inline PathStep stepPathAtHit(device const Tri *tris, device const TriMeta *metas,
                              device const Material *materials, device const BVHNode *nodes,
                              device const Light *lights, primitive_acceleration_structure accel,
                              constant Params &p, float3 rayO, float3 rayD, TraceHit h,
                              uint bounce, float3 beta, float3 prevPos, float3 prevN,
                              float prevPdf, bool prevSpecular, float medium,
                              thread RNG &rng) {
  PathStep st;
  st.hit = false;
  st.alive = false;
  st.radiance = float3(0.0f);
  st.direct = float3(0.0f);
  st.throughput = beta;
  st.prevPdf = prevPdf;
  st.prevSpecular = prevSpecular;
  st.medium = medium;
  st.hitPos = rayO;
  st.n = float3(0.0f, 1.0f, 0.0f);
  st.nextO = rayO;
  st.nextD = rayD;
  st.nextBounce = bounce;
  st.hasShadow = false;
  st.shadowO = rayO;
  st.shadowD = rayD;
  st.shadowWeight = float3(0.0f);
  st.shadowMaxT = 0.0f;

  if (!h.hit) {
    st.radiance = beta * envColor(rayD, p);
    return st;
  }

  float3 pos = rayO + rayD * h.t;
  TriMeta mt = metas[h.prim];
  float3 ng = normalize(mt.n.xyz);
  float3 wo = normalize(-rayD);
  int mi = int(mt.ids.x);
  Material mat = materials[mi];
  int type = int(mat.emission.w);
  float3 emit = mat.emission.xyz;
  bool emissive = lum(emit) > 0.0f;

  st.hit = true;
  st.hitPos = pos;
  st.n = ng;
  st.medium = medium;

  if (emissive) {
    if (bounce == 0) {
      st.radiance += beta * emit;
    } else {
      uint li = mt.ids.y;
      float w = 1.0f;
      if (!prevSpecular && li != 0xffffffffu && prevPdf > 0.0f) {
        float pl = lightPdfSA(lights, metas, p.path.z, li, prevPos, pos);
        w = prevPdf / (prevPdf + pl);
      }
      st.radiance += beta * emit * w;
    }
  }

  float3 n = ng;
  if (dot(n, wo) < 0.0f) n = -n;
  if (dot(n, wo) <= 0.0f) return st;
  st.n = n;

  // The last scheduled bounce only gathers emission/environment; sampling a
  // BSDF or a light there would add an extra estimator term. Must match the
  // CPU oracle's ordering exactly.
  if (bounce + 1 >= p.path.x) return st;

  // Next-event estimation for non-delta BSDFs.
  if (type != 2 && p.path.z > 0) {
    LightSample ls = sampleLight(lights, metas, p.path.z, pos, rng);
    if (ls.valid && dot(n, ls.wi) > 0.0f) {
      BsdfEval be = evalBsdf(mat, n, wo, ls.wi);
      if (be.pdf > 0.0f && lum(be.f) > 0.0f) {
        float cosS = dot(n, ls.wi);
        float mis = ls.pdfSA / (ls.pdfSA + be.pdf);
        float3 wgt = beta * be.f * (cosS * mis / ls.pdfSA) * ls.le;
        float3 so = pos + n * p.misc.x;
        float maxT = ls.dist - 2.0f * p.misc.x;
        if (maxT > p.misc.x) {
          if (inlineShadow) {
            if (!occluded(nodes, tris, accel, so, ls.wi, p.misc.x, maxT)) st.direct += wgt;
          } else {
            st.hasShadow = true;
            st.shadowO = so;
            st.shadowD = ls.wi;
            st.shadowWeight = wgt;
            st.shadowMaxT = maxT;
          }
        }
      }
    }
  }

  BsdfSample bs = sampleBsdf(mat, n, wo, medium, dot(rayD, ng) < 0.0f, rng);
  if (!bs.valid) return st;
  float3 nb = beta * bs.weight;
  if (max(nb.x, max(nb.y, nb.z)) <= 0.0f) return st;

  bool alive = true;
  if (bounce >= 3) {
    float q = clampf(max(nb.x, max(nb.y, nb.z)), 0.05f, 0.95f);
    if (rnd(rng) >= q) alive = false;
    else nb = nb / q;
  }
  st.throughput = nb;
  st.prevPdf = bs.pdf;
  st.prevSpecular = bs.specular;
  st.medium = bs.newMedium;
  st.nextBounce = bounce + 1;
  if (alive) {
    st.alive = true;
    st.nextO = pos + (dot(bs.wi, n) > 0.0f ? n : -n) * p.misc.x;
    st.nextD = bs.wi;
  }
  return st;
}

// Convenience wrapper for fused kernels (mega / hybrid): traverse, then shade.
template <bool inlineShadow>
inline PathStep stepPath(device const Tri *tris, device const TriMeta *metas,
                         device const Material *materials, device const BVHNode *nodes,
                         device const Light *lights, primitive_acceleration_structure accel,
                         constant Params &p, float3 rayO, float3 rayD, uint bounce,
                         float3 beta, float3 prevPos, float3 prevN, float prevPdf,
                         bool prevSpecular, float medium, thread RNG &rng) {
  TraceHit h = traceClosest(nodes, tris, accel, rayO, rayD, p.misc.x, INFINITY);
  return stepPathAtHit<inlineShadow>(tris, metas, materials, nodes, lights, accel, p, rayO,
                                     rayD, h, bounce, beta, prevPos, prevN, prevPdf,
                                     prevSpecular, medium, rng);
}

inline void cameraRay(constant Camera &cam, constant Params &p, uint px, uint py,
                      thread RNG &rng, thread float3 &o, thread float3 &d) {
  float jx = rnd(rng), jy = rnd(rng);
  float nx = 2.0f * (float(px) + jx) / float(p.dims.x) - 1.0f;
  float ny = 1.0f - 2.0f * (float(py) + jy) / float(p.dims.y);
  float3 dir = cam.forward.xyz +
               cam.right.xyz * (nx * cam.params.x * cam.params.y) +
               cam.up.xyz * (ny * cam.params.x);
  o = cam.pos.xyz;
  d = normalize(dir);
}

inline uint allocSlot(device uint *counters, uint slot) {
  device atomic_uint *a = (device atomic_uint *)counters;
  return atomic_fetch_add_explicit(&a[slot], 1u, memory_order_relaxed);
}

// ── megakernel ──────────────────────────────────────────────────────────────
kernel void pt_mega(constant Params &p [[buffer(0)]],
                    device const Tri *tris [[buffer(1)]],
                    device const TriMeta *metas [[buffer(2)]],
                    device const Material *materials [[buffer(3)]],
                    device const BVHNode *nodes [[buffer(4)]],
                    device const Light *lights [[buffer(5)]],
                    device float4 *accum [[buffer(6)]],
                    primitive_acceleration_structure accel [[buffer(13)]],
                    constant Stage &stg [[buffer(14)]],
                    constant Camera &cam [[buffer(15)]],
                    uint2 gid [[thread_position_in_grid]]) {
  if (gid.x >= p.dims.x || gid.y >= p.dims.y) return;
  uint pixel = gid.y * p.dims.x + gid.x;
  float3 sum = float3(0.0f);
  for (uint s = 0; s < p.dims.z; ++s) {
    uint sample = p.dims.w + s;
    RNG rng = rngSeed(pixel, sample, p.path.y);
    float3 o, d;
    cameraRay(cam, p, gid.x, gid.y, rng, o, d);
    float3 beta = float3(1.0f);
    float3 prevPos = o;
    float3 prevN = float3(0.0f, 1.0f, 0.0f);
    float prevPdf = 0.0f;
    bool prevSpecular = true;
    float medium = 1.0f;
    float3 L = float3(0.0f);
    for (uint bounce = 0; bounce < p.path.x; ++bounce) {
      PathStep st = stepPath<true>(tris, metas, materials, nodes, lights, accel, p, o, d, bounce,
                                   beta, prevPos, prevN, prevPdf, prevSpecular, medium, rng);
      L += st.radiance + st.direct;
      if (!st.alive) break;
      beta = st.throughput;
      prevPos = st.hitPos;
      prevN = st.n;
      prevPdf = st.prevPdf;
      prevSpecular = st.prevSpecular;
      medium = st.medium;
      o = st.nextO;
      d = st.nextD;
    }
    sum += L;
  }
  accum[pixel] += float4(sum, 0.0f);
}

// ── shared generation ───────────────────────────────────────────────────────
kernel void pt_generate(constant Params &p [[buffer(0)]],
                        device float4 *accum [[buffer(6)]],
                        device Ray *raysOut [[buffer(8)]],
                        device PathState *paths [[buffer(11)]],
                        device uint *counters [[buffer(12)]],
                        constant Stage &stg [[buffer(14)]],
                        constant Camera &cam [[buffer(15)]],
                        uint gid [[thread_position_in_grid]]) {
  if (gid >= p.counts.w) return;
  uint pixel = gid;
  RNG rng = rngSeed(pixel, p.dims.w, p.path.y);
  float3 o, d;
  cameraRay(cam, p, pixel % p.dims.x, pixel / p.dims.x, rng, o, d);

  PathState ps;
  ps.throughput = float4(1.0f);
  ps.radiance = float4(0.0f, 0.0f, 0.0f, 1.0f);
  ps.prevPos = float4(cam.pos.xyz, 1.0f);
  ps.prevN = float4(0.0f, 1.0f, 0.0f, 0.0f);
  ps.meta = uint4(pixel, rng.state, rng.inc, 0u);
  paths[pixel] = ps;

  Ray r;
  r.o = float4(o, 0.0f);
  r.d = float4(d, 0.0f);
  r.info = uint4(pixel, 1u, 0u, 0u);
  raysOut[gid] = r;
  if (gid == 0) counters[stg.slots.x] = p.counts.w;
}

// ── wavefront ───────────────────────────────────────────────────────────────
kernel void pt_wf_intersect(constant Params &p [[buffer(0)]],
                            device const Tri *tris [[buffer(1)]],
                            device const BVHNode *nodes [[buffer(4)]],
                            device Ray *raysIn [[buffer(7)]],
                            device Hit *hits [[buffer(9)]],
                            device uint *counters [[buffer(12)]],
                            primitive_acceleration_structure accel [[buffer(13)]],
                            constant Stage &stg [[buffer(14)]],
                            uint gid [[thread_position_in_grid]]) {
  uint count = counters[stg.slots.x];
  if (gid >= count) return;
  Ray r = raysIn[gid];
  TraceHit h = traceClosest(nodes, tris, accel, r.o.xyz, r.d.xyz, p.misc.x, INFINITY);
  Hit out;
  out.tuv = float4(h.hit ? h.t : INFINITY, h.u, h.v, h.hit ? float(h.prim) : -1.0f);
  out.info = uint4(r.info.x, r.info.z, h.hit ? 1u : 0u, 0u);
  hits[gid] = out;
}

kernel void pt_wf_shade(constant Params &p [[buffer(0)]],
                        device const Tri *tris [[buffer(1)]],
                        device const TriMeta *metas [[buffer(2)]],
                        device const Material *materials [[buffer(3)]],
                        device const BVHNode *nodes [[buffer(4)]],
                        device const Light *lights [[buffer(5)]],
                        device Ray *raysIn [[buffer(7)]],
                        device Ray *raysOut [[buffer(8)]],
                        device Hit *hits [[buffer(9)]],
                        device ShadowRay *shadow [[buffer(10)]],
                        device PathState *paths [[buffer(11)]],
                        device uint *counters [[buffer(12)]],
                        primitive_acceleration_structure accel [[buffer(13)]],
                        constant Stage &stg [[buffer(14)]],
                        device uint *dead [[buffer(16)]],
                        uint gid [[thread_position_in_grid]]) {
  uint count = counters[stg.slots.x];
  if (gid >= count) return;
  Ray r = raysIn[gid];
  Hit hit = hits[gid];
  uint path = r.info.x;
  PathState ps = paths[path];
  RNG rng;
  rng.state = ps.meta.y;
  rng.inc = ps.meta.z;
  uint bounce = ps.meta.w;

  TraceHit h;
  h.hit = hit.info.z != 0u;
  h.t = hit.tuv.x;
  h.prim = uint(hit.tuv.w);
  h.u = hit.tuv.y;
  h.v = hit.tuv.z;

  PathStep st = stepPathAtHit<false>(tris, metas, materials, nodes, lights, accel, p, r.o.xyz,
                                     r.d.xyz, h, bounce, ps.throughput.xyz, ps.prevPos.xyz,
                                     ps.prevN.xyz, ps.throughput.w, ps.radiance.w > 0.5f,
                                     ps.prevPos.w, rng);
  ps.radiance.xyz += st.radiance;
  if (st.hasShadow) {
    uint si = allocSlot(counters, 2u);
    ShadowRay sr;
    sr.o = float4(st.shadowO, 0.0f);
    sr.d = float4(st.shadowD, st.shadowMaxT);
    sr.weight = float4(st.shadowWeight, 0.0f);
    sr.info = uint4(path, bounce, 0u, 0u);
    shadow[si] = sr;
  }
  ps.throughput = float4(st.throughput, st.prevPdf);
  ps.radiance.w = st.prevSpecular ? 1.0f : 0.0f;
  ps.prevPos = float4(st.hitPos, st.medium);
  ps.prevN = float4(st.n, 0.0f);
  ps.meta = uint4(path, rng.state, rng.inc, st.nextBounce);
  if (st.alive) {
    uint ni = allocSlot(counters, stg.slots.y);
    Ray nr;
    nr.o = float4(st.nextO, 0.0f);
    nr.d = float4(st.nextD, 0.0f);
    nr.info = uint4(path, 0u, st.nextBounce, 0u);
    raysOut[ni] = nr;
  } else {
    uint di = allocSlot(counters, 3u);
    dead[di] = path;
  }
  paths[path] = ps;
}

kernel void pt_shadow(constant Params &p [[buffer(0)]],
                      device const Tri *tris [[buffer(1)]],
                      device const BVHNode *nodes [[buffer(4)]],
                      device ShadowRay *shadow [[buffer(10)]],
                      device PathState *paths [[buffer(11)]],
                      device uint *counters [[buffer(12)]],
                      primitive_acceleration_structure accel [[buffer(13)]],
                      uint gid [[thread_position_in_grid]]) {
  uint count = counters[2];
  if (gid >= count) return;
  ShadowRay sr = shadow[gid];
  if (!occluded(nodes, tris, accel, sr.o.xyz, sr.d.xyz, p.misc.x, sr.d.w)) {
    paths[sr.info.x].radiance.xyz += sr.weight.xyz;
  }
}

kernel void pt_finalize(constant Params &p [[buffer(0)]],
                        device float4 *accum [[buffer(6)]],
                        device PathState *paths [[buffer(11)]],
                        device uint *counters [[buffer(12)]],
                        device uint *dead [[buffer(16)]],
                        uint gid [[thread_position_in_grid]]) {
  uint count = counters[3];
  if (gid >= count) return;
  uint path = dead[gid];
  PathState ps = paths[path];
  accum[ps.meta.x] += float4(ps.radiance.xyz, 0.0f);
}

// ── hybrid: fused traversal+shading, optional deferred shadows ──────────────
kernel void pt_hy_bounce(constant Params &p [[buffer(0)]],
                         device const Tri *tris [[buffer(1)]],
                         device const TriMeta *metas [[buffer(2)]],
                         device const Material *materials [[buffer(3)]],
                         device const BVHNode *nodes [[buffer(4)]],
                         device const Light *lights [[buffer(5)]],
                         device float4 *accum [[buffer(6)]],
                         device Ray *raysIn [[buffer(7)]],
                         device Ray *raysOut [[buffer(8)]],
                         device ShadowRay *shadow [[buffer(10)]],
                         device PathState *paths [[buffer(11)]],
                         device uint *counters [[buffer(12)]],
                         primitive_acceleration_structure accel [[buffer(13)]],
                         constant Stage &stg [[buffer(14)]],
                         device uint *dead [[buffer(16)]],
                         uint gid [[thread_position_in_grid]]) {
  uint count = counters[stg.slots.x];
  if (gid >= count) return;
  Ray r = raysIn[gid];
  uint path = r.info.x;
  PathState ps = paths[path];
  RNG rng;
  rng.state = ps.meta.y;
  rng.inc = ps.meta.z;
  uint bounce = ps.meta.w;

  PathStep st;
  if (kInlineShadow) {
    st = stepPath<true>(tris, metas, materials, nodes, lights, accel, p, r.o.xyz, r.d.xyz,
                        bounce, ps.throughput.xyz, ps.prevPos.xyz, ps.prevN.xyz,
                        ps.throughput.w, ps.radiance.w > 0.5f, ps.prevPos.w, rng);
  } else {
    st = stepPath<false>(tris, metas, materials, nodes, lights, accel, p, r.o.xyz, r.d.xyz,
                         bounce, ps.throughput.xyz, ps.prevPos.xyz, ps.prevN.xyz,
                         ps.throughput.w, ps.radiance.w > 0.5f, ps.prevPos.w, rng);
  }
  ps.radiance.xyz += st.radiance + st.direct;
  if (!kInlineShadow && st.hasShadow) {
    uint si = allocSlot(counters, 2u);
    ShadowRay sr;
    sr.o = float4(st.shadowO, 0.0f);
    sr.d = float4(st.shadowD, st.shadowMaxT);
    sr.weight = float4(st.shadowWeight, 0.0f);
    sr.info = uint4(path, bounce, 0u, 0u);
    shadow[si] = sr;
  }
  ps.throughput = float4(st.throughput, st.prevPdf);
  ps.radiance.w = st.prevSpecular ? 1.0f : 0.0f;
  ps.prevPos = float4(st.hitPos, st.medium);
  ps.prevN = float4(st.n, 0.0f);
  ps.meta = uint4(path, rng.state, rng.inc, st.nextBounce);
  if (st.alive) {
    uint ni = allocSlot(counters, stg.slots.y);
    Ray nr;
    nr.o = float4(st.nextO, 0.0f);
    nr.d = float4(st.nextD, 0.0f);
    nr.info = uint4(path, 0u, st.nextBounce, 0u);
    raysOut[ni] = nr;
  } else if (kInlineShadow) {
    accum[ps.meta.x] += float4(ps.radiance.xyz, 0.0f);
  } else {
    uint di = allocSlot(counters, 3u);
    dead[di] = path;
  }
  paths[path] = ps;
}

// ── resolve ─────────────────────────────────────────────────────────────────
kernel void pt_resolve(constant Params &p [[buffer(0)]],
                       device const float4 *accum [[buffer(6)]],
                       device float4 *out [[buffer(17)]],
                       uint gid [[thread_position_in_grid]]) {
  uint n = p.dims.x * p.dims.y;
  if (gid >= n) return;
  float inv = 1.0f / max(1.0f, float(p.extra.w));
  out[gid] = accum[gid] * inv;
}
