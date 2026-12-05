// pt_scene.cpp — deterministic scenes + binned-SAH BVH construction.
#include "pt_scene.h"

#include <algorithm>
#include <cstring>
#include <numeric>

namespace pt {
namespace {

struct Bounds {
  V3 lo{ kInf, kInf, kInf };
  V3 hi{ -kInf, -kInf, -kInf };
  void add(V3 p) { lo = vmin(lo, p); hi = vmax(hi, p); }
  void add(const Bounds &b) { lo = vmin(lo, b.lo); hi = vmax(hi, b.hi); }
  V3 centroid() const { return (lo + hi) * 0.5f; }
  float area() const {
    V3 d = hi - lo;
    if (d.x < 0 || d.y < 0 || d.z < 0) return 0.0f;
    return 2.0f * (d.x * d.y + d.y * d.z + d.z * d.x);
  }
};

struct Builder {
  SceneCPU &s;

  int addMaterial(V3 albedo, float rough, V3 emission, int type, float ior,
                  float transmission, float specular) {
    Material m{};
    m.albedo_rough = f4(albedo, rough);
    m.emission = f4(emission, float(type));
    m.params = f4(ior, transmission, specular, 0.0f);
    s.materials.push_back(m);
    return int(s.materials.size()) - 1;
  }

  void addTri(V3 a, V3 b, V3 c, int mat) {
    V3 e1 = b - a, e2 = c - a;
    V3 cr = cross(e1, e2);
    float len = length(cr);
    if (len < 1e-10f) return;
    Tri t{};
    t.v0 = f4(a, 0.0f);
    t.e1 = f4(e1, 0.0f);
    t.e2 = f4(e2, 0.0f);
    TriMeta mt{};
    mt.n = f4(cr / len, 0.5f * len);
    mt.ids = u4(uint32_t(mat), 0xffffffffu, uint32_t(s.tris.size()), 0);
    s.tris.push_back(t);
    s.meta.push_back(mt);
  }

  void addQuad(V3 a, V3 b, V3 c, V3 d, int mat) {
    addTri(a, b, c, mat);
    addTri(a, c, d, mat);
  }

  void addBox(V3 c, V3 half, int mat) {
    V3 p000{c.x - half.x, c.y - half.y, c.z - half.z};
    V3 p100{c.x + half.x, c.y - half.y, c.z - half.z};
    V3 p110{c.x + half.x, c.y + half.y, c.z - half.z};
    V3 p010{c.x - half.x, c.y + half.y, c.z - half.z};
    V3 p001{c.x - half.x, c.y - half.y, c.z + half.z};
    V3 p101{c.x + half.x, c.y - half.y, c.z + half.z};
    V3 p111{c.x + half.x, c.y + half.y, c.z + half.z};
    V3 p011{c.x - half.x, c.y + half.y, c.z + half.z};
    addQuad(p000, p010, p110, p100, mat);  // -z
    addQuad(p001, p101, p111, p011, mat);  // +z
    addQuad(p000, p100, p101, p001, mat);  // -y
    addQuad(p010, p011, p111, p110, mat);  // +y
    addQuad(p000, p001, p011, p010, mat);  // -x
    addQuad(p100, p110, p111, p101, mat);  // +x
  }

  void addSphere(V3 c, float r, int mat, int segments = 32, int rings = 16) {
    for (int y = 0; y < rings; ++y) {
      float v0 = float(y) / float(rings);
      float v1 = float(y + 1) / float(rings);
      float th0 = kPi * v0, th1 = kPi * v1;
      for (int x = 0; x < segments; ++x) {
        float u0 = 2.0f * kPi * float(x) / float(segments);
        float u1 = 2.0f * kPi * float(x + 1) / float(segments);
        auto p = [&](float th, float ph) {
          float st = std::sin(th), ct = std::cos(th);
          return V3(c.x + r * st * std::cos(ph), c.y + r * ct,
                    c.z + r * st * std::sin(ph));
        };
        V3 a = p(th0, u0), b = p(th1, u0), d = p(th0, u1), e = p(th1, u1);
        addTri(a, b, d, mat);
        addTri(d, b, e, mat);
      }
    }
  }

  void addAreaLight(V3 a, V3 b, V3 c, V3 d, V3 le, int type = 0) {
    int m = addMaterial(V3(0.75f, 0.75f, 0.75f), 0.8f, le, type, 1.0f, 0.0f, 0.0f);
    addQuad(a, b, c, d, m);
  }
};

void lookAt(SceneCPU &s, V3 pos, V3 target, float fovDeg, float aspect) {
  V3 f = normalize(target - pos);
  V3 r = normalize(cross(f, V3(0, 1, 0)));
  V3 u = cross(r, f);
  s.camera.pos = f4(pos, 0);
  s.camera.forward = f4(f, 0);
  s.camera.right = f4(r, 0);
  s.camera.up = f4(u, 0);
  s.camera.params = f4(std::tan(0.5f * fovDeg * kPi / 180.0f), aspect, 1.0f, 0.0f);
}

SceneCPU buildCornell(int w, int h, int leaf, int lightCount) {
  SceneCPU s;
  s.width = w;
  s.height = h;
  s.leafSize = leaf;
  Builder b{s};

  int white = b.addMaterial(V3(0.72f, 0.72f, 0.72f), 0.65f, V3(0), 0, 1.0f, 0.0f, 0.0f);
  int red = b.addMaterial(V3(0.68f, 0.10f, 0.07f), 0.8f, V3(0), 0, 1.0f, 0.0f, 0.0f);
  int green = b.addMaterial(V3(0.08f, 0.55f, 0.12f), 0.8f, V3(0), 0, 1.0f, 0.0f, 0.0f);
  int metal = b.addMaterial(V3(0.98f, 0.72f, 0.30f), 0.06f, V3(0), 1, 1.0f, 0.0f, 0.0f);
  int glass = b.addMaterial(V3(0.95f, 0.98f, 1.00f), 0.0f, V3(0), 2, 1.5f, 1.0f, 0.0f);
  int blue = b.addMaterial(V3(0.12f, 0.20f, 0.72f), 0.7f, V3(0), 0, 1.0f, 0.0f, 0.0f);
  int roughMetal = b.addMaterial(V3(0.75f, 0.78f, 0.82f), 0.28f, V3(0), 1, 1.0f, 0.0f, 0.0f);

  // Room: x,z in [0,1], y in [0,1], open at z=0.
  b.addQuad({0, 0, 0}, {0, 1, 0}, {0, 1, 1}, {0, 0, 1}, red);
  b.addQuad({1, 0, 1}, {1, 1, 1}, {1, 1, 0}, {1, 0, 0}, green);
  b.addQuad({0, 0, 0}, {0, 0, 1}, {1, 0, 1}, {1, 0, 0}, white);
  b.addQuad({0, 1, 0}, {1, 1, 0}, {1, 1, 1}, {0, 1, 1}, white);
  b.addQuad({0, 0, 1}, {0, 1, 1}, {1, 1, 1}, {1, 0, 1}, white);

  const int nLights = std::max(1, lightCount);
  if (nLights == 1) {
    b.addAreaLight({0.28f, 0.996f, 0.28f}, {0.28f, 0.996f, 0.72f},
                   {0.72f, 0.996f, 0.72f}, {0.72f, 0.996f, 0.28f}, V3(20.0f, 17.0f, 12.0f));
  } else {
    // Keep the total emitted power roughly constant as the light count grows:
    // this fixture is for shadow-ray/MIS stress, not for a brighter room.
    const float scale = 8.0f / float(nLights);
    const int cols = std::max(1, int(std::ceil(std::sqrt(float(nLights)))));
    const int rows = (nLights + cols - 1) / cols;
    for (int i = 0; i < nLights; ++i) {
      int ix = i % cols, iz = i / cols;
      float cx = 0.10f + 0.80f * (float(ix) + 0.5f) / float(cols);
      float cz = 0.16f + 0.78f * (float(iz) + 0.5f) / float(rows);
      float hx = 0.18f * 0.80f / float(cols);
      float hz = 0.18f * 0.78f / float(rows);
      float warm = ((ix + iz) & 1) ? 1.0f : 0.55f;
      b.addAreaLight({cx - hx, 0.996f, cz - hz}, {cx - hx, 0.996f, cz + hz},
                     {cx + hx, 0.996f, cz + hz}, {cx + hx, 0.996f, cz - hz},
                     V3(26.0f * scale * warm, 22.0f * scale, 15.0f * scale));
    }
  }

  b.addSphere({0.30f, 0.23f, 0.62f}, 0.23f, metal, 48, 24);
  b.addSphere({0.73f, 0.19f, 0.46f}, 0.19f, glass, 48, 24);
  b.addBox({0.47f, 0.10f, 0.30f}, {0.11f, 0.10f, 0.11f}, blue);
  b.addBox({0.72f, 0.075f, 0.80f}, {0.07f, 0.075f, 0.07f}, roughMetal);

  lookAt(s, V3(0.5f, 0.50f, -1.12f), V3(0.5f, 0.46f, 0.6f), 42.0f,
         float(w) / float(h));
  s.envSky = V3(0.30f, 0.38f, 0.55f);
  s.envGround = V3(0.10f, 0.09f, 0.075f);
  s.envIntensity = 0.35f;
  return s;
}

SceneCPU buildSimple(int w, int h, int leaf) {
  SceneCPU s;
  s.width = w;
  s.height = h;
  s.leafSize = leaf;
  Builder b{s};

  int floor = b.addMaterial(V3(0.62f, 0.62f, 0.62f), 0.7f, V3(0), 0, 1.0f, 0.0f, 0.0f);
  int wall = b.addMaterial(V3(0.48f, 0.16f, 0.12f), 0.8f, V3(0), 0, 1.0f, 0.0f, 0.0f);
  int ball = b.addMaterial(V3(0.85f, 0.82f, 0.72f), 0.12f, V3(0), 1, 1.0f, 0.0f, 0.0f);

  b.addQuad({-3, 0, -3}, {-3, 0, 4}, {3, 0, 4}, {3, 0, -3}, floor);
  b.addQuad({-3, 0, 4}, {-3, 3, 4}, {3, 3, 4}, {3, 0, 4}, wall);
  b.addAreaLight({-0.8f, 2.9f, 2.2f}, {-0.8f, 2.9f, 3.2f}, {0.8f, 2.9f, 3.2f},
                 {0.8f, 2.9f, 2.2f}, V3(30.0f, 28.0f, 24.0f));
  b.addSphere({0.0f, 0.55f, 1.6f}, 0.55f, ball, 32, 16);

  lookAt(s, V3(0.0f, 1.05f, -2.2f), V3(0.0f, 0.55f, 1.2f), 48.0f,
         float(w) / float(h));
  s.envSky = V3(0.42f, 0.52f, 0.72f);
  s.envGround = V3(0.12f, 0.11f, 0.10f);
  s.envIntensity = 0.6f;
  return s;
}

SceneCPU buildComplex(int w, int h, int leaf) {
  SceneCPU s;
  s.width = w;
  s.height = h;
  s.leafSize = leaf;
  Builder b{s};

  int stoneA = b.addMaterial(V3(0.58f, 0.55f, 0.50f), 0.75f, V3(0), 0, 1.0f, 0.0f, 0.0f);
  int stoneB = b.addMaterial(V3(0.22f, 0.30f, 0.38f), 0.55f, V3(0), 0, 1.0f, 0.0f, 0.0f);
  int gold = b.addMaterial(V3(0.95f, 0.68f, 0.25f), 0.14f, V3(0), 1, 1.0f, 0.0f, 0.0f);
  int chrome = b.addMaterial(V3(0.82f, 0.86f, 0.90f), 0.04f, V3(0), 1, 1.0f, 0.0f, 0.0f);
  int glass = b.addMaterial(V3(0.95f, 0.98f, 1.00f), 0.0f, V3(0), 2, 1.48f, 1.0f, 0.0f);
  int warm = b.addMaterial(V3(0.90f, 0.35f, 0.18f), 0.6f, V3(0), 0, 1.0f, 0.0f, 0.0f);

  constexpr int N = 220;
  const float extent = 2.6f;
  auto height = [](float x, float z) {
    return 0.16f * std::sin(x * 3.1f) * std::cos(z * 2.4f) +
           0.07f * std::sin(x * 7.3f + z * 3.7f) + 0.04f * std::cos(z * 11.0f);
  };
  auto pos = [&](int i, int j) {
    float x = -extent + 2.0f * extent * float(i) / float(N - 1);
    float z = -extent + 2.0f * extent * float(j) / float(N - 1);
    return V3(x, height(x, z), z);
  };
  for (int j = 0; j < N - 1; ++j) {
    for (int i = 0; i < N - 1; ++i) {
      int mat = ((i * 3 + j * 5) % 11 == 0) ? warm : (((i + j) & 1) ? stoneA : stoneB);
      V3 a = pos(i, j), b0 = pos(i + 1, j), c = pos(i + 1, j + 1), d = pos(i, j + 1);
      b.addTri(a, d, c, mat);
      b.addTri(a, c, b0, mat);
    }
  }

  const int sx = 6, sz = 6;
  for (int j = 0; j < sz; ++j) {
    for (int i = 0; i < sx; ++i) {
      float x = -2.0f + 4.0f * (float(i) + 0.5f) / float(sx);
      float z = -1.7f + 3.4f * (float(j) + 0.5f) / float(sz);
      float r = 0.075f + 0.035f * float((i * 7 + j * 3) % 5);
      V3 c{x, height(x, z) + r + 0.01f, z};
      int m = ((i + j) % 5 == 0) ? glass : (((i * 3 + j) % 4 == 0) ? gold : chrome);
      b.addSphere(c, r, m, 20, 10);
    }
  }

  b.addAreaLight({-1.1f, 3.5f, -0.5f}, {-1.1f, 3.5f, 0.9f}, {1.1f, 3.5f, 0.9f},
                 {1.1f, 3.5f, -0.5f}, V3(30.0f, 27.0f, 22.0f));
  b.addAreaLight({-0.5f, 3.2f, -2.2f}, {-0.5f, 3.2f, -1.4f}, {0.5f, 3.2f, -1.4f},
                 {0.5f, 3.2f, -2.2f}, V3(8.0f, 12.0f, 22.0f));

  lookAt(s, V3(0.0f, 2.15f, -5.2f), V3(0.0f, 0.45f, 0.0f), 46.0f,
         float(w) / float(h));
  s.envSky = V3(0.38f, 0.50f, 0.72f);
  s.envGround = V3(0.10f, 0.10f, 0.10f);
  s.envIntensity = 0.8f;
  return s;
}

}  // namespace

V3 SceneCPU::env(V3 dir) const {
  float t = saturate(dir.y * 0.5f + 0.5f);
  V3 c = lerp(envGround, envSky, std::pow(t, 1.35f));
  return c * envIntensity;
}

void SceneCPU::buildBVH(int leafSizeIn) {
  leafSize = std::max(1, leafSizeIn);
  const int n = int(tris.size());
  if (n == 0) {
    nodes.clear();
    return;
  }

  std::vector<int> order(n);
  std::iota(order.begin(), order.end(), 0);
  std::vector<Bounds> tb(n);
  for (int i = 0; i < n; ++i) {
    V3 a = xyz(tris[i].v0);
    V3 b = a + xyz(tris[i].e1);
    V3 c = a + xyz(tris[i].e2);
    tb[i].add(a);
    tb[i].add(b);
    tb[i].add(c);
  }

  nodes.clear();
  nodes.resize(size_t(2) * size_t(n) + 1);
  int nextNode = 1;

  {
    std::vector<Tri> ordered(size_t(n), Tri{});
    std::vector<TriMeta> orderedMeta(size_t(n), TriMeta{});
    // The recursive builder needs the adapter, so run a local version.
    struct Local {
      SceneCPU &s;
      std::vector<int> &order;
      std::vector<Bounds> &tb;
      std::vector<BVHNode> &nodes;
      int &nextNode;
      int leafSize;
      void leaf(int ni, int start, int count, const Bounds &b) {
        BVHNode &nd = nodes[size_t(ni)];
        nd.bmin = f4(b.lo, __builtin_bit_cast(float, uint32_t(start)));
        nd.bmax = f4(b.hi, __builtin_bit_cast(float, uint32_t(count)));
      }
      void build(int ni, int start, int count, int depth) {
        Bounds b, cb;
        for (int i = start; i < start + count; ++i) {
          b.add(tb[size_t(order[size_t(i)])]);
          cb.add(tb[size_t(order[size_t(i)])].centroid());
        }
        if (count <= leafSize || depth >= 48) { leaf(ni, start, count, b); return; }
        constexpr int kBins = 12;
        float bestCost = kInf;
        int bestAxis = -1, bestSplit = -1;
        float parentArea = b.area();
        for (int axis = 0; axis < 3; ++axis) {
          float lo = cb.lo[axis], hi = cb.hi[axis];
          float ext = hi - lo;
          if (ext < 1e-9f) continue;
          Bounds bins[kBins];
          int counts[kBins] = {};
          for (int i = start; i < start + count; ++i) {
            int ti = order[size_t(i)];
            float c = tb[size_t(ti)].centroid()[axis];
            int bi = std::min(kBins - 1, std::max(0, int((c - lo) / ext * float(kBins))));
            bins[bi].add(tb[size_t(ti)]);
            counts[bi]++;
          }
          float leftArea[kBins] = {}, rightArea[kBins] = {};
          int leftCount[kBins] = {}, rightCount[kBins] = {};
          Bounds acc;
          int accCount = 0;
          for (int i = 0; i < kBins; ++i) {
            acc.add(bins[i]); accCount += counts[i];
            leftArea[i] = acc.area(); leftCount[i] = accCount;
          }
          acc = Bounds{}; accCount = 0;
          for (int i = kBins - 1; i >= 0; --i) {
            acc.add(bins[i]); accCount += counts[i];
            rightArea[i] = acc.area(); rightCount[i] = accCount;
          }
          for (int i = 0; i < kBins - 1; ++i) {
            if (leftCount[i] == 0 || rightCount[i + 1] == 0) continue;
            float cost = leftArea[i] * float(leftCount[i]) +
                         rightArea[i + 1] * float(rightCount[i + 1]);
            if (cost < bestCost) { bestCost = cost; bestAxis = axis; bestSplit = i; }
          }
        }
        if (bestAxis < 0 || bestCost >= parentArea * float(count)) {
          leaf(ni, start, count, b); return;
        }
        float lo = cb.lo[bestAxis], hi = cb.hi[bestAxis];
        float ext = hi - lo;
        auto binOf = [&](int ti) {
          float c = tb[size_t(ti)].centroid()[bestAxis];
          return std::min(kBins - 1, std::max(0, int((c - lo) / ext * float(kBins))));
        };
        auto midIt = std::partition(order.begin() + start, order.begin() + start + count,
                                    [&](int ti) { return binOf(ti) <= bestSplit; });
        int mid = int(midIt - order.begin());
        if (mid == start || mid == start + count) {
          mid = start + count / 2;
          std::nth_element(order.begin() + start, order.begin() + mid,
                           order.begin() + start + count, [&](int a, int c) {
                             return tb[size_t(a)].centroid()[bestAxis] <
                                    tb[size_t(c)].centroid()[bestAxis];
                           });
        }
        int left = nextNode;
        nextNode += 2;
        nodes[size_t(ni)].bmin = f4(b.lo, __builtin_bit_cast(float, uint32_t(left)));
        nodes[size_t(ni)].bmax = f4(b.hi, __builtin_bit_cast(float, uint32_t(0)));
        build(left, start, mid - start, depth + 1);
        build(left + 1, mid, start + count - mid, depth + 1);
      }
    };
    Local local{*this, order, tb, nodes, nextNode, leafSize};
    local.build(0, 0, n, 0);
    nodes.resize(size_t(nextNode));

    for (int i = 0; i < n; ++i) {
      ordered[size_t(i)] = tris[size_t(order[size_t(i)])];
      orderedMeta[size_t(i)] = meta[size_t(order[size_t(i)])];
    }
    tris.swap(ordered);
    meta.swap(orderedMeta);

    // Rebuild lights against the ordered triangles and annotate meta.
    lights.clear();
    std::vector<float> weights;
    for (int i = 0; i < n; ++i) {
      int mi = int(meta[size_t(i)].ids.x);
      V3 le = mi >= 0 ? xyz(materials[size_t(mi)].emission) : V3(0);
      float power = luminance(le.x, le.y, le.z);
      if (power > 0.0f) {
        Light L{};
        L.v0 = f4(xyz(tris[size_t(i)].v0), meta[size_t(i)].n.w);
        L.e1 = f4(xyz(tris[size_t(i)].e1),
                  __builtin_bit_cast(float, uint32_t(i)));
        L.e2 = f4(xyz(tris[size_t(i)].e2), 0.0f);
        L.le = f4(le, 0.0f);
        lights.push_back(L);
        meta[size_t(i)].ids.y = uint32_t(lights.size() - 1);
        weights.push_back(power * meta[size_t(i)].n.w);
      } else {
        meta[size_t(i)].ids.y = 0xffffffffu;
      }
      meta[size_t(i)].ids.z = uint32_t(order[size_t(i)]);
    }
    float total = 0;
    for (float wgt : weights) total += wgt;
    float accum = 0;
    for (size_t i = 0; i < lights.size(); ++i) {
      accum += weights[i];
      lights[i].le.w = weights[i];
      lights[i].e2.w = total > 0 ? accum / total : 0.0f;
    }

    hwPositions.clear();
    hwIndices.clear();
    hwPositions.reserve(size_t(n) * 9);
    hwIndices.reserve(size_t(n) * 3);
    for (int i = 0; i < n; ++i) {
      V3 a = xyz(tris[size_t(i)].v0);
      V3 b0 = a + xyz(tris[size_t(i)].e1);
      V3 c = a + xyz(tris[size_t(i)].e2);
      hwPositions.insert(hwPositions.end(), {a.x, a.y, a.z, b0.x, b0.y, b0.z, c.x, c.y, c.z});
      hwIndices.insert(hwIndices.end(), {uint32_t(3 * i), uint32_t(3 * i + 1), uint32_t(3 * i + 2)});
    }
  }
}

BVHReport validateBVH(const SceneCPU &s) {
  BVHReport r{};
  const int n = int(s.tris.size());
  r.nodes = int(s.nodes.size());
  r.tris = n;
  std::vector<int> cover(size_t(n), 0);
  std::vector<int> depth(size_t(s.nodes.size()), 0);
  std::vector<int> stack{0};
  while (!stack.empty()) {
    int ni = stack.back();
    stack.pop_back();
    if (ni < 0 || ni >= int(s.nodes.size())) {
      ++r.badChild;
      continue;
    }
    const BVHNode &nd = s.nodes[size_t(ni)];
    uint32_t left = __builtin_bit_cast(uint32_t, nd.bmin.w);
    uint32_t count = __builtin_bit_cast(uint32_t, nd.bmax.w);
    V3 lo = xyz(nd.bmin), hi = xyz(nd.bmax);
    if (!(lo.x <= hi.x && lo.y <= hi.y && lo.z <= hi.z)) ++r.badBounds;
    size_t d = size_t(depth[size_t(ni)]);
    r.maxDepth = std::max(r.maxDepth, int(d));
    if (count == 0) {
      if (int(left) + 1 >= int(s.nodes.size())) { ++r.badChild; continue; }
      for (int k = 0; k < 2; ++k) {
        const BVHNode &ch = s.nodes[size_t(left) + size_t(k)];
        V3 clo = xyz(ch.bmin), chi = xyz(ch.bmax);
        const float pad = 1e-6f;
        if (clo.x < lo.x - pad || clo.y < lo.y - pad || clo.z < lo.z - pad ||
            chi.x > hi.x + pad || chi.y > hi.y + pad || chi.z > hi.z + pad)
          ++r.boundsEscape;
        depth[size_t(left) + size_t(k)] = int(d) + 1;
        stack.push_back(int(left) + k);
      }
    } else {
      if (left + count > uint32_t(n)) { ++r.badRange; continue; }
      ++r.leaves;
      r.leafTris += int(count);
      r.maxLeaf = std::max(r.maxLeaf, int(count));
      for (uint32_t i = 0; i < count; ++i) ++cover[size_t(left) + i];
    }
  }
  for (int i = 0; i < n; ++i) {
    if (cover[size_t(i)] == 0) {
      ++r.missingTris;
      if (r.exampleFirst < 0) r.exampleFirst = i;
    } else if (cover[size_t(i)] > 1) {
      ++r.dupTris;
      if (r.exampleSecond < 0) r.exampleSecond = i;
    }
  }
  return r;
}

SceneCPU makeScene(const std::string &scene, int width, int height, int leafSize,
                   int lightCount) {
  SceneCPU s;
  if (scene == "simple") {
    s = buildSimple(width, height, leafSize);
  } else if (scene == "complex") {
    s = buildComplex(width, height, leafSize);
  } else {
    // cornell defaults to one light; the lights fixture defaults to eight.
    int n = lightCount > 0 ? lightCount : (scene == "lights" ? 8 : 1);
    s = buildCornell(width, height, leafSize, n);
  }
  s.buildBVH(leafSize);
  return s;
}

}  // namespace pt
