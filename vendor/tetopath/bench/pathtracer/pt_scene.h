// pt_scene.h — deterministic scene construction + CPU oracle declarations.
#pragma once

#include <string>
#include <vector>

#include "pt_types.h"

namespace pt {

// CPU-side scene. `tris`, `meta`, `nodes`, and `lights` are uploaded verbatim.
struct SceneCPU {
  std::vector<Tri> tris;
  std::vector<TriMeta> meta;
  std::vector<Material> materials;
  std::vector<Light> lights;
  std::vector<BVHNode> nodes;

  // Hardware-ray-tracing geometry (ordered to match `tris`).
  std::vector<float> hwPositions;     // 3 floats/vertex
  std::vector<uint32_t> hwIndices;    // 3 indices/triangle

  Camera camera{};
  V3 envSky{0.55f, 0.68f, 0.92f};
  V3 envGround{0.18f, 0.15f, 0.12f};
  float envIntensity = 1.0f;
  int leafSize = 4;

  int width = 640;
  int height = 360;

  void buildBVH(int leafSizeIn);
  V3 env(V3 dir) const;
};

// BVH structural invariants (coverage, child indices, bounds containment).
struct BVHReport {
  int tris = 0;
  int nodes = 0;
  int leaves = 0;
  int leafTris = 0;
  int maxLeaf = 0;
  int maxDepth = 0;
  int missingTris = 0;
  int dupTris = 0;
  int badChild = 0;
  int badBounds = 0;
  int badRange = 0;
  int boundsEscape = 0;
  int exampleFirst = -1;
  int exampleSecond = -1;
};

BVHReport validateBVH(const SceneCPU &scene);

// scene: "cornell" | "simple" | "complex" | "lights"
SceneCPU makeScene(const std::string &scene, int width, int height, int leafSize, int lightCount);

// Scalar oracle. Renders `spp` samples/pixel with the same estimator, RNG,
// and traversal as the GPU kernels. Returns linear RGB (3 floats/pixel).
void renderCPU(const SceneCPU &scene, int width, int height, int spp, int bounces,
               uint32_t frameSeed, std::vector<float> &outRGB);

// Debug: print the full path taken by one camera sample, using the same RNG,
// estimator, and traversal as renderCPU. Used to diff leaf sizes / backends.
void tracePixel(const SceneCPU &scene, int width, int height, int x, int y, int sample,
                uint32_t frameSeed, int bounces);

}  // namespace pt
