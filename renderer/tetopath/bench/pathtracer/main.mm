// main.mm — Apple Silicon path-tracer benchmark lab.
//
// Build:  ./run.sh
// Usage:  ./build/ptbench --scene cornell --arch mega --backend sw --bench
#import <Foundation/Foundation.h>
#import <Metal/Metal.h>

#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <fstream>
#include <iomanip>
#include <map>
#include <numeric>
#include <sstream>
#include <string>
#include <vector>

#include "pt_scene.h"
#include "pt_types.h"

using namespace pt;

namespace {

struct Options {
  std::string scene = "cornell";
  std::string arch = "mega";
  std::string backend = "sw";
  std::string shadow = "split";  // hybrid only: inline | split
  int width = 640;
  int height = 360;
  int spp = 8;
  int bounces = 5;
  int seed = 7;
  int runs = 5;
  int warmup = 2;
  int threads = 128;
  int tileX = 0;
  int tileY = 0;
  int spd = 1;
  int leaf = 4;
  int lightCount = 0;  // 0 = scene default (cornell 1, lights 8)
  float exposure = 1.0f;
  bool bench = false;
  bool stages = false;
  bool validate = false;
  bool checkBVH = false;
  bool save = true;
  std::string out = "";
  std::string jsonPath = "";
  std::string csvPath = "";
  std::string vcsvPath = "";
  std::string trace = "";
  std::string metallib = "pt.metallib";
  bool widthSet = false;
  bool heightSet = false;
  bool sppSet = false;
  bool shadowSet = false;
};

struct Buf {
  id<MTLBuffer> b = nil;
  size_t bytes = 0;
};

struct GPU {
  id<MTLDevice> dev = nil;
  id<MTLCommandQueue> queue = nil;
  id<MTLLibrary> lib = nil;
  id<MTLAccelerationStructure> accel = nil;
  Buf tris, metas, mats, nodes, lights, accum, hits, shadow, paths, counters, dead;
  Buf rays[2];
  Buf out;
  Buf hwVerts, hwIndices, hwScratch;
  NSMutableDictionary<NSString *, id<MTLComputePipelineState>> *psoCache = nil;
  Camera camera{};
  int W = 0, H = 0;
  int maxRays = 0;
  int triCount = 0, nodeCount = 0, matCount = 0, lightCount = 0;
  F4 envSky{}, envGround{};
};

struct RunStats {
  double gpuMs = 0;
  double submitMs = 0;
  double waitMs = 0;
  int samples = 0;
  std::vector<double> perSampleMs;
};

double nowMs() {
  using clock = std::chrono::steady_clock;
  static const auto t0 = clock::now();
  return std::chrono::duration<double, std::milli>(clock::now() - t0).count();
}

void die(const std::string &msg) {
  fprintf(stderr, "ptbench: %s\n", msg.c_str());
  exit(2);
}

// std::stoi/stof throw on garbage and silently accept trailing text. Either
// behavior is wrong for a CLI: a benchmark typo must fail loudly, not abort
// with an uncaught exception or quietly benchmark a different configuration.
int parseIntArg(const std::string &flag, const std::string &text) {
  try {
    size_t used = 0;
    long long v = std::stoll(text, &used);
    if (used != text.size())
      die(flag + " expects an integer, got '" + text + "'");
    if (v < std::numeric_limits<int>::min() || v > std::numeric_limits<int>::max())
      die(flag + " is out of range: '" + text + "'");
    return int(v);
  } catch (const std::exception &) {
    die(flag + " expects an integer, got '" + text + "'");
  }
  return 0;
}

float parseFloatArg(const std::string &flag, const std::string &text) {
  try {
    size_t used = 0;
    float v = std::stof(text, &used);
    if (used != text.size() || !std::isfinite(v))
      die(flag + " expects a finite number, got '" + text + "'");
    return v;
  } catch (const std::exception &) {
    die(flag + " expects a finite number, got '" + text + "'");
  }
  return 0.0f;
}

Options parse(int argc, char **argv) {
  Options o;
  for (int i = 1; i < argc; ++i) {
    std::string a = argv[i];
    auto next = [&]() -> std::string {
      if (i + 1 >= argc) die("missing value for " + a);
      return argv[++i];
    };
    if (a == "--scene") o.scene = next();
    else if (a == "--arch") o.arch = next();
    else if (a == "--backend") o.backend = next();
    else if (a == "--shadow") { o.shadow = next(); o.shadowSet = true; }
    else if (a == "--width") { o.width = parseIntArg(a, next()); o.widthSet = true; }
    else if (a == "--height") { o.height = parseIntArg(a, next()); o.heightSet = true; }
    else if (a == "--spp") { o.spp = parseIntArg(a, next()); o.sppSet = true; }
    else if (a == "--bounces") o.bounces = parseIntArg(a, next());
    else if (a == "--seed") o.seed = parseIntArg(a, next());
    else if (a == "--runs") o.runs = parseIntArg(a, next());
    else if (a == "--warmup") o.warmup = parseIntArg(a, next());
    else if (a == "--threads") o.threads = parseIntArg(a, next());
    else if (a == "--tilex") o.tileX = parseIntArg(a, next());
    else if (a == "--tiley") o.tileY = parseIntArg(a, next());
    else if (a == "--spd") o.spd = parseIntArg(a, next());
    else if (a == "--leaf") o.leaf = parseIntArg(a, next());
    else if (a == "--lights") o.lightCount = parseIntArg(a, next());
    else if (a == "--exposure") o.exposure = parseFloatArg(a, next());
    else if (a == "--out") { o.out = next(); o.save = true; }
    else if (a == "--json") o.jsonPath = next();
    else if (a == "--csv") o.csvPath = next();
    else if (a == "--vcsv") o.vcsvPath = next();
    else if (a == "--trace") o.trace = next();
    else if (a == "--metallib") o.metallib = next();
    else if (a == "--bench") o.bench = true;
    else if (a == "--stages") o.stages = true;
    else if (a == "--validate") o.validate = true;
    else if (a == "--check-bvh") o.checkBVH = true;
    else if (a == "--no-save") o.save = false;
    else if (a == "--help" || a == "-h") {
      printf("usage: ptbench [--scene cornell|simple|complex|lights] [--arch mega|wavefront|hybrid]\n"
             "  [--backend sw|hw] [--shadow inline|split] [--width N --height N]\n"
             "  [--spp N --bounces N --seed N] [--runs N --warmup N] [--threads N]\n"
             "  [--tilex N --tiley N]\n"
             "  [--spd N] [--leaf N] [--lights N] [--out file] [--json file] [--csv file]\n"
             "  [--vcsv file] [--trace x,y[,sample]] [--check-bvh] [--bench] [--stages]\n"
             "  [--validate] [--no-save] [--metallib path]\n"
             "  mega only: --spd N (>1 batches samples), --tilex/--tiley (threadgroup shape)\n"
             "  cornell/lights only: --lights N (0 = scene default: 1 / 8)\n");
      exit(0);
    } else {
      die("unknown option " + a);
    }
  }
  if (o.scene != "cornell" && o.scene != "simple" && o.scene != "complex" &&
      o.scene != "lights")
    die("scene must be cornell, simple, complex, or lights");
  if (o.arch != "mega" && o.arch != "wavefront" && o.arch != "hybrid")
    die("arch must be mega, wavefront, or hybrid");
  if (o.backend != "sw" && o.backend != "hw") die("backend must be sw or hw");
  if (o.shadow != "inline" && o.shadow != "split") die("shadow must be inline or split");
  // Record the shadow strategy that the selected architecture actually runs.
  // Otherwise the default `--arch mega` row would claim "split" in CSV/JSON
  // even though the megakernel always traces shadows inline.
  if (o.arch == "mega" && o.shadow != "inline") {
    if (o.shadowSet)
      die("mega always uses inline shadows; use --arch hybrid for --shadow split");
    o.shadow = "inline";
  }
  if (o.arch == "wavefront" && o.shadow != "split") {
    if (o.shadowSet) die("wavefront only supports --shadow split");
    o.shadow = "split";
  }

  if (o.width < 1 || o.width > 65536) die("width must be 1..65536");
  if (o.height < 1 || o.height > 65536) die("height must be 1..65536");
  // Keep every CPU-side index and Metal buffer length inside a signed 32-bit
  // pixel count; resolve/traverse use int/uint pixel ids.
  long long pixels = (long long)o.width * (long long)o.height;
  if (pixels > (1LL << 26)) die("width*height must be <= 67108864 pixels");
  if (o.spp < 1 || o.spp > 65536) die("spp must be 1..65536");
  if (o.bounces < 1 || o.bounces > 1024) die("bounces must be 1..1024");
  if (o.runs < 1 || o.runs > 1000) die("runs must be 1..1000");
  if (o.warmup < 0 || o.warmup > 1000) die("warmup must be 0..1000");
  if (o.threads < 1 || o.threads > 1024) die("threads must be 1..1024");
  if (o.leaf < 1 || o.leaf > 1024) die("leaf must be 1..1024");
  if (o.spd < 1 || o.spd > 1024) die("spd must be 1..1024");
  if (o.tileX < 0 || o.tileY < 0 || o.tileX > 1024 || o.tileY > 1024)
    die("tile dimensions must be 0..1024");
  if ((o.tileX > 0) != (o.tileY > 0)) die("--tilex and --tiley must be set together");
  // A threadgroup is tileX*tileY threads. Reject shapes that cannot fit, and
  // record the total in `threads` so the CSV/JSON does not imply that a
  // separate --threads value also applied.
  if (o.tileX > 0) {
    long long tg = (long long)o.tileX * (long long)o.tileY;
    if (tg > 1024) die("tilex*tiley must be <= 1024 threads per threadgroup");
    o.threads = int(tg);
  }
  if (o.lightCount < 0 || o.lightCount > 256) die("--lights must be 0..256");
  if (o.arch != "mega" && o.spd > 1)
    die("--spd > 1 is only supported by --arch mega");
  if (o.arch != "mega" && o.tileX > 0)
    die("--tilex/--tiley are only supported by --arch mega");
  if (o.lightCount > 1 && o.scene != "cornell" && o.scene != "lights")
    die("--lights > 1 is only supported for cornell and lights");
  return o;
}

Buf makeBuf(id<MTLDevice> dev, size_t bytes, MTLResourceOptions opts) {
  Buf b;
  b.bytes = std::max<size_t>(bytes, 16);
  b.b = [dev newBufferWithLength:b.bytes options:opts];
  if (!b.b) die("buffer allocation failed");
  return b;
}

Buf upload(id<MTLDevice> dev, const void *src, size_t bytes) {
  // Static read-only data (mesh, BVH, materials) lives in shared storage: on
  // Apple Silicon this is zero-copy unified memory, and Metal forbids
  // -newBufferWithBytes:length:options: with MTLResourceStorageModePrivate.
  Buf b;
  b.bytes = std::max<size_t>(bytes, 16);
  if (bytes == 0) {
    static const uint8_t zero[16] = {};
    b.b = [dev newBufferWithBytes:zero length:16 options:MTLResourceStorageModeShared];
  } else {
    b.b = [dev newBufferWithBytes:src length:bytes options:MTLResourceStorageModeShared];
  }
  if (!b.b) die("upload buffer failed");
  return b;
}

id<MTLComputePipelineState> getPSO(GPU &g, const std::string &name, bool useHW,
                                    bool inlineShadow) {
  std::string key = name + (useHW ? "|hw" : "|sw") + (inlineShadow ? "|inline" : "|split");
  NSString *nk = [NSString stringWithUTF8String:key.c_str()];
  id<MTLComputePipelineState> cached = [g.psoCache objectForKey:nk];
  if (cached) return cached;

  NSError *err = nil;
  MTLFunctionConstantValues *cv = [MTLFunctionConstantValues new];
  BOOL hw = useHW ? YES : NO;
  BOOL inl = inlineShadow ? YES : NO;
  [cv setConstantValue:&hw type:MTLDataTypeBool atIndex:0];
  [cv setConstantValue:&inl type:MTLDataTypeBool atIndex:1];
  id<MTLFunction> fn = [g.lib newFunctionWithName:[NSString stringWithUTF8String:name.c_str()]
                                   constantValues:cv error:&err];
  if (!fn) die("function " + name + ": " + [[err description] UTF8String]);
  id<MTLComputePipelineState> pso = [g.dev newComputePipelineStateWithFunction:fn error:&err];
  if (!pso) die("pipeline " + name + ": " + [[err description] UTF8String]);
  [g.psoCache setObject:pso forKey:nk];
  return pso;
}

void buildAccel(GPU &g, const SceneCPU &s) {
  if (![g.dev supportsRaytracing] || s.hwIndices.empty()) return;
  g.hwVerts = upload(g.dev, s.hwPositions.data(), s.hwPositions.size() * sizeof(float));
  g.hwIndices = upload(g.dev, s.hwIndices.data(), s.hwIndices.size() * sizeof(uint32_t));

  MTLAccelerationStructureTriangleGeometryDescriptor *geo =
      [MTLAccelerationStructureTriangleGeometryDescriptor descriptor];
  geo.vertexBuffer = g.hwVerts.b;
  geo.vertexStride = 3 * sizeof(float);
  geo.vertexFormat = MTLAttributeFormatFloat3;
  geo.indexBuffer = g.hwIndices.b;
  geo.indexType = MTLIndexTypeUInt32;
  geo.triangleCount = s.hwIndices.size() / 3;
  geo.opaque = YES;

  MTLPrimitiveAccelerationStructureDescriptor *desc =
      [MTLPrimitiveAccelerationStructureDescriptor descriptor];
  desc.geometryDescriptors = @[ geo ];
  desc.usage = MTLAccelerationStructureUsagePreferFastIntersection;

  MTLAccelerationStructureSizes sizes = [g.dev accelerationStructureSizesWithDescriptor:desc];
  g.hwScratch = makeBuf(g.dev, sizes.buildScratchBufferSize, MTLResourceStorageModePrivate);
  g.accel = [g.dev newAccelerationStructureWithSize:sizes.accelerationStructureSize];
  if (!g.accel) die("acceleration structure allocation failed");

  id<MTLCommandBuffer> cb = [g.queue commandBuffer];
  id<MTLAccelerationStructureCommandEncoder> enc = [cb accelerationStructureCommandEncoder];
  [enc buildAccelerationStructure:g.accel descriptor:desc
                     scratchBuffer:g.hwScratch.b scratchBufferOffset:0];
  [enc endEncoding];
  [cb commit];
  [cb waitUntilCompleted];
  if (cb.error) die(std::string("accel build: ") + [[cb.error description] UTF8String]);
}

void setupGPU(GPU &g, const Options &o, SceneCPU &s) {
  g.dev = MTLCreateSystemDefaultDevice();
  if (!g.dev) die("no Metal device");
  g.queue = [g.dev newCommandQueue];
  if (!g.queue) die("could not create a Metal command queue");
  g.queue.label = @"ptbench";
  g.psoCache = [NSMutableDictionary dictionary];

  NSError *err = nil;
  NSString *libPath = [NSString stringWithUTF8String:o.metallib.c_str()];
  g.lib = [g.dev newLibraryWithURL:[NSURL fileURLWithPath:libPath] error:&err];
  if (!g.lib) die("metallib " + o.metallib + ": " + [[err description] UTF8String]);

  g.W = o.width;
  g.H = o.height;
  g.maxRays = o.width * o.height;
  g.camera = s.camera;
  g.triCount = int(s.tris.size());
  g.nodeCount = int(s.nodes.size());
  g.matCount = int(s.materials.size());
  g.lightCount = int(s.lights.size());
  g.envSky = f4(s.envSky, s.envIntensity);
  g.envGround = f4(s.envGround, 0.0f);

  g.tris = upload(g.dev, s.tris.data(), s.tris.size() * sizeof(Tri));
  g.metas = upload(g.dev, s.meta.data(), s.meta.size() * sizeof(TriMeta));
  g.mats = upload(g.dev, s.materials.data(), s.materials.size() * sizeof(Material));
  g.nodes = upload(g.dev, s.nodes.data(), s.nodes.size() * sizeof(BVHNode));
  g.lights = upload(g.dev, s.lights.data(), s.lights.size() * sizeof(Light));

  g.accum = makeBuf(g.dev, size_t(g.maxRays) * sizeof(F4), MTLResourceStorageModePrivate);
  g.hits = makeBuf(g.dev, size_t(g.maxRays) * sizeof(Hit), MTLResourceStorageModePrivate);
  g.shadow = makeBuf(g.dev, size_t(g.maxRays) * sizeof(ShadowRay), MTLResourceStorageModePrivate);
  g.paths = makeBuf(g.dev, size_t(g.maxRays) * sizeof(PathState), MTLResourceStorageModePrivate);
  g.counters = makeBuf(g.dev, 64, MTLResourceStorageModePrivate);
  g.dead = makeBuf(g.dev, size_t(g.maxRays) * sizeof(uint32_t), MTLResourceStorageModePrivate);
  for (int i = 0; i < 2; ++i)
    g.rays[i] = makeBuf(g.dev, size_t(g.maxRays) * sizeof(Ray), MTLResourceStorageModePrivate);
  g.out = makeBuf(g.dev, size_t(g.maxRays) * sizeof(F4), MTLResourceStorageModeShared);

  buildAccel(g, s);
  if (o.backend == "hw" && !g.accel) die("hardware ray tracing unavailable on this device");
}

Params makeParams(const Options &o, const GPU &g, int sampleOffset, int spd, int totalSamples) {
  Params p{};
  p.dims = u4(uint32_t(o.width), uint32_t(o.height), uint32_t(spd), uint32_t(sampleOffset));
  p.path = u4(uint32_t(o.bounces), uint32_t(o.seed), uint32_t(g.lightCount), 0u);
  p.misc = f4(1e-4f, o.exposure, 0.0f, 0.0f);
  p.envSky = g.envSky;
  p.envGround = g.envGround;
  p.counts = u4(uint32_t(g.triCount), uint32_t(g.nodeCount), uint32_t(g.matCount),
                uint32_t(g.maxRays));
  p.extra = u4(uint32_t(g.maxRays), uint32_t(g.maxRays), uint32_t(g.maxRays),
               uint32_t(totalSamples));
  return p;
}

void bindCommon(id<MTLComputeCommandEncoder> enc, GPU &g, id<MTLComputePipelineState> pso,
                const Params &p, const Stage &st, Buf &raysIn, Buf &raysOut) {
  [enc setComputePipelineState:pso];
  [enc setBytes:&p length:sizeof(Params) atIndex:0];
  [enc setBuffer:g.tris.b offset:0 atIndex:1];
  [enc setBuffer:g.metas.b offset:0 atIndex:2];
  [enc setBuffer:g.mats.b offset:0 atIndex:3];
  [enc setBuffer:g.nodes.b offset:0 atIndex:4];
  [enc setBuffer:g.lights.b offset:0 atIndex:5];
  [enc setBuffer:g.accum.b offset:0 atIndex:6];
  [enc setBuffer:raysIn.b offset:0 atIndex:7];
  [enc setBuffer:raysOut.b offset:0 atIndex:8];
  [enc setBuffer:g.hits.b offset:0 atIndex:9];
  [enc setBuffer:g.shadow.b offset:0 atIndex:10];
  [enc setBuffer:g.paths.b offset:0 atIndex:11];
  [enc setBuffer:g.counters.b offset:0 atIndex:12];
  if (g.accel) [enc setAccelerationStructure:g.accel atBufferIndex:13];
  [enc setBytes:&st length:sizeof(Stage) atIndex:14];
  [enc setBytes:&g.camera length:sizeof(Camera) atIndex:15];
  [enc setBuffer:g.dead.b offset:0 atIndex:16];
  [enc setBuffer:g.out.b offset:0 atIndex:17];
}

void fillZero(id<MTLCommandBuffer> cb, Buf &b, size_t off, size_t len) {
  id<MTLBlitCommandEncoder> blit = [cb blitCommandEncoder];
  [blit fillBuffer:b.b range:NSMakeRange(off, len) value:0];
  [blit endEncoding];
}

void dispatch1D(id<MTLComputeCommandEncoder> enc, id<MTLComputePipelineState> pso,
                uint32_t count, int threads) {
  if (count == 0) return;
  NSUInteger tg = std::min<NSUInteger>(NSUInteger(threads), [pso maxTotalThreadsPerThreadgroup]);
  [enc dispatchThreads:MTLSizeMake(count, 1, 1)
      threadsPerThreadgroup:MTLSizeMake(tg, 1, 1)];
}

void dispatch2D(id<MTLComputeCommandEncoder> enc, id<MTLComputePipelineState> pso,
                int w, int h, int threads) {
  NSUInteger maxT = [pso maxTotalThreadsPerThreadgroup];
  NSUInteger tx = std::min<NSUInteger>(NSUInteger(threads), maxT);
  // Prefer square-ish groups for 2D camera rays; 16x8 is a common Apple shape.
  NSUInteger ty = 1;
  if (tx >= 64) { ty = 4; tx = std::min<NSUInteger>(tx / 4, maxT / 4); }
  if (tx < 1) tx = 1;
  if (ty < 1) ty = 1;
  [enc dispatchThreads:MTLSizeMake(NSUInteger(w), NSUInteger(h), 1)
      threadsPerThreadgroup:MTLSizeMake(tx, ty, 1)];
}

// ── GPU timestamp profiler ─────────────────────────────────────────────────
// Apple GPUs expose timestamp counters, but MTLComputeCommandEncoder's manual
// -sampleCountersInBuffer: is rejected on this device. The supported path is
// the compute-pass sample-buffer attachment: each pass records its own start
// and end timestamps. Profiling therefore encodes one pass per stage; the
// benchmark path (prof == nullptr) keeps the cheaper barrier-in-one-encoder
// encoding. Compare `--stages` GPU time with `--bench` at the same spp to see
// the encoder-boundary cost.
struct Profiler {
  id<MTLCounterSampleBuffer> sb = nil;
  struct Interval { std::string name; int a = 0, b = 0; };
  std::vector<Interval> intervals;
  int cursor = 0;
  int cap = 0;
  bool enabled = false;

  id<MTLComputeCommandEncoder> encoder(id<MTLCommandBuffer> cb, const std::string &name) {
    if (!enabled || cursor + 2 > cap) return [cb computeCommandEncoder];
    MTLComputePassDescriptor *d = [MTLComputePassDescriptor computePassDescriptor];
    MTLComputePassSampleBufferAttachmentDescriptor *att = d.sampleBufferAttachments[0];
    att.sampleBuffer = sb;
    att.startOfEncoderSampleIndex = NSUInteger(cursor);
    att.endOfEncoderSampleIndex = NSUInteger(cursor + 1);
    intervals.push_back(Interval{name, cursor, cursor + 1});
    cursor += 2;
    return [cb computeCommandEncoderWithDescriptor:d];
  }

  void report(double gpuMs) {
    if (!enabled || cursor < 2) return;
    NSData *data = [sb resolveCounterRange:NSMakeRange(0, NSUInteger(cursor))];
    if (!data) { printf("stage: counter resolve failed\n"); return; }
    const MTLCounterResultTimestamp *ts = (const MTLCounterResultTimestamp *)data.bytes;
    uint64_t first = ts[0].timestamp, last = ts[cursor - 1].timestamp;
    uint64_t total = last > first ? last - first : 0;
    double scale = total ? gpuMs / double(total) : 0.0;
    std::map<std::string, std::pair<double, int>> agg;
    for (const auto &iv : intervals) {
      if (iv.b <= iv.a || iv.b >= cursor) continue;
      uint64_t a = ts[iv.a].timestamp, b = ts[iv.b].timestamp;
      double ms = b > a ? double(b - a) * scale : 0.0;
      agg[iv.name].first += ms;
      agg[iv.name].second++;
    }
    printf("stage timing (calibrated to %.3f ms GPU):\n", gpuMs);
    double sum = 0;
    for (auto &kv : agg) {
      printf("  %-14s %9.3f ms  (%6.1f%%)  n=%d\n", kv.first.c_str(), kv.second.first,
             100.0 * kv.second.first / std::max(1e-9, gpuMs), kv.second.second);
      sum += kv.second.first;
    }
    printf("  %-14s %9.3f ms  (%6.1f%%)\n", "interval sum", sum,
           100.0 * sum / std::max(1e-9, gpuMs));
  }
};

Profiler *makeProfiler(GPU &g, int capacity) {
  if (![g.dev supportsCounterSampling:MTLCounterSamplingPointAtStageBoundary])
    return nullptr;
  id<MTLCounterSet> tsSet = nil;
  for (id<MTLCounterSet> set in [g.dev counterSets]) {
    if ([[set name] isEqualToString:@"timestamp"]) { tsSet = set; break; }
  }
  if (!tsSet) return nullptr;
  MTLCounterSampleBufferDescriptor *desc = [MTLCounterSampleBufferDescriptor new];
  desc.counterSet = tsSet;
  desc.sampleCount = NSUInteger(capacity);
  desc.storageMode = MTLStorageModeShared;
  NSError *err = nil;
  id<MTLCounterSampleBuffer> sb = [g.dev newCounterSampleBufferWithDescriptor:desc error:&err];
  if (!sb) {
    printf("stage: counter sample buffer unavailable: %s\n", [[err description] UTF8String]);
    return nullptr;
  }
  Profiler *p = new Profiler();
  p->sb = sb;
  p->cap = capacity;
  p->enabled = true;
  return p;
}

void encodeMega(id<MTLCommandBuffer> cb, GPU &g, const Options &o, const Params &p,
                Profiler *prof) {
  id<MTLComputePipelineState> pso = getPSO(g, "pt_mega", o.backend == "hw", true);
  id<MTLComputeCommandEncoder> enc = prof ? prof->encoder(cb, "path")
                                          : [cb computeCommandEncoder];
  Stage st{u4(0, 0, 0, 0)};
  bindCommon(enc, g, pso, p, st, g.rays[0], g.rays[0]);
  NSUInteger maxT = [pso maxTotalThreadsPerThreadgroup];
  NSUInteger tx, ty;
  if (o.tileX > 0 && o.tileY > 0) {
    tx = std::min<NSUInteger>(NSUInteger(o.tileX), maxT);
    ty = std::max<NSUInteger>(1, std::min<NSUInteger>(NSUInteger(o.tileY), maxT / tx));
    // The CLI caps tileX*tileY at 1024, but another device may expose a lower
    // maxTotalThreadsPerThreadgroup. Never let the recorded tile shape differ
    // from the dispatched one.
    if (tx != NSUInteger(o.tileX) || ty != NSUInteger(o.tileY))
      die("tile shape cannot be dispatched at full size on this GPU");
  } else {
    tx = std::min<NSUInteger>(NSUInteger(o.threads), maxT);
    ty = 1;
    if (tx >= 64) { ty = 4; tx = std::min<NSUInteger>(tx / 4, maxT / 4); }
  }
  [enc dispatchThreads:MTLSizeMake(NSUInteger(o.width), NSUInteger(o.height), 1)
      threadsPerThreadgroup:MTLSizeMake(tx, ty, 1)];
  [enc endEncoding];
}

void encodeGenerate(id<MTLCommandBuffer> cb, GPU &g, const Options &o, const Params &p,
                    int readSlot, Profiler *prof) {
  id<MTLComputePipelineState> pso = getPSO(g, "pt_generate", false, false);
  id<MTLComputeCommandEncoder> enc = prof ? prof->encoder(cb, "generate")
                                          : [cb computeCommandEncoder];
  Stage st{u4(uint32_t(readSlot), 0, 0, 0)};
  bindCommon(enc, g, pso, p, st, g.rays[0], g.rays[0]);
  dispatch1D(enc, pso, uint32_t(g.maxRays), o.threads);
  [enc endEncoding];
}

void encodeResolve(id<MTLCommandBuffer> cb, GPU &g, const Options &o, const Params &p) {
  id<MTLComputePipelineState> pso = getPSO(g, "pt_resolve", false, false);
  id<MTLComputeCommandEncoder> enc = [cb computeCommandEncoder];
  Stage st{u4(0, 0, 0, 0)};
  bindCommon(enc, g, pso, p, st, g.rays[0], g.rays[0]);
  dispatch1D(enc, pso, uint32_t(g.maxRays), o.threads);
  [enc endEncoding];
}

// ── per-architecture encoders ───────────────────────────────────────────────
void encodeWavefront(id<MTLCommandBuffer> cb, GPU &g, const Options &o, const Params &p,
                     Profiler *prof) {
  bool hw = o.backend == "hw";
  fillZero(cb, g.counters, 0, 64);
  encodeGenerate(cb, g, o, p, 0, prof);

  id<MTLComputePipelineState> pIsect = getPSO(g, "pt_wf_intersect", hw, false);
  id<MTLComputePipelineState> pShade = getPSO(g, "pt_wf_shade", hw, false);
  id<MTLComputePipelineState> pShadow = getPSO(g, "pt_shadow", hw, false);
  id<MTLComputePipelineState> pFinal = getPSO(g, "pt_finalize", false, false);

  for (int b = 0; b < o.bounces; ++b) {
    int cur = b & 1, nxt = (b + 1) & 1;
    fillZero(cb, g.counters, size_t(nxt) * 4, 4);
    fillZero(cb, g.counters, 8, 8);
    Stage st{u4(uint32_t(cur), uint32_t(nxt), 0, 0)};

    if (!prof) {
      id<MTLComputeCommandEncoder> enc = [cb computeCommandEncoder];
      bindCommon(enc, g, pIsect, p, st, g.rays[cur], g.rays[nxt]);
      dispatch1D(enc, pIsect, uint32_t(g.maxRays), o.threads);
      [enc memoryBarrierWithScope:MTLBarrierScopeBuffers];
      bindCommon(enc, g, pShade, p, st, g.rays[cur], g.rays[nxt]);
      dispatch1D(enc, pShade, uint32_t(g.maxRays), o.threads);
      [enc memoryBarrierWithScope:MTLBarrierScopeBuffers];
      bindCommon(enc, g, pShadow, p, st, g.rays[cur], g.rays[nxt]);
      dispatch1D(enc, pShadow, uint32_t(g.maxRays), o.threads);
      [enc memoryBarrierWithScope:MTLBarrierScopeBuffers];
      bindCommon(enc, g, pFinal, p, st, g.rays[cur], g.rays[nxt]);
      dispatch1D(enc, pFinal, uint32_t(g.maxRays), o.threads);
      [enc endEncoding];
    } else {
      id<MTLComputeCommandEncoder> e1 = prof->encoder(cb, "intersect");
      bindCommon(e1, g, pIsect, p, st, g.rays[cur], g.rays[nxt]);
      dispatch1D(e1, pIsect, uint32_t(g.maxRays), o.threads);
      [e1 endEncoding];

      id<MTLComputeCommandEncoder> e2 = prof->encoder(cb, "shade");
      bindCommon(e2, g, pShade, p, st, g.rays[cur], g.rays[nxt]);
      dispatch1D(e2, pShade, uint32_t(g.maxRays), o.threads);
      [e2 endEncoding];

      id<MTLComputeCommandEncoder> e3 = prof->encoder(cb, "shadow");
      bindCommon(e3, g, pShadow, p, st, g.rays[cur], g.rays[nxt]);
      dispatch1D(e3, pShadow, uint32_t(g.maxRays), o.threads);
      [e3 endEncoding];

      id<MTLComputeCommandEncoder> e4 = prof->encoder(cb, "finalize");
      bindCommon(e4, g, pFinal, p, st, g.rays[cur], g.rays[nxt]);
      dispatch1D(e4, pFinal, uint32_t(g.maxRays), o.threads);
      [e4 endEncoding];
    }
  }
}

void encodeHybridInline(id<MTLCommandBuffer> cb, GPU &g, const Options &o, const Params &p,
                        Profiler *prof) {
  fillZero(cb, g.counters, 0, 64);
  encodeGenerate(cb, g, o, p, 0, prof);
  id<MTLComputePipelineState> pBounce = getPSO(g, "pt_hy_bounce", o.backend == "hw", true);
  for (int b = 0; b < o.bounces; ++b) {
    int cur = b & 1, nxt = (b + 1) & 1;
    fillZero(cb, g.counters, size_t(nxt) * 4, 4);
    Stage st{u4(uint32_t(cur), uint32_t(nxt), 0, 0)};
    id<MTLComputeCommandEncoder> enc = prof ? prof->encoder(cb, "bounce")
                                            : [cb computeCommandEncoder];
    bindCommon(enc, g, pBounce, p, st, g.rays[cur], g.rays[nxt]);
    dispatch1D(enc, pBounce, uint32_t(g.maxRays), o.threads);
    [enc endEncoding];
  }
}

void encodeHybridSplit(id<MTLCommandBuffer> cb, GPU &g, const Options &o, const Params &p,
                       Profiler *prof) {
  bool hw = o.backend == "hw";
  fillZero(cb, g.counters, 0, 64);
  encodeGenerate(cb, g, o, p, 0, prof);
  id<MTLComputePipelineState> pBounce = getPSO(g, "pt_hy_bounce", hw, false);
  id<MTLComputePipelineState> pShadow = getPSO(g, "pt_shadow", hw, false);
  id<MTLComputePipelineState> pFinal = getPSO(g, "pt_finalize", false, false);
  for (int b = 0; b < o.bounces; ++b) {
    int cur = b & 1, nxt = (b + 1) & 1;
    fillZero(cb, g.counters, size_t(nxt) * 4, 4);
    fillZero(cb, g.counters, 8, 8);
    Stage st{u4(uint32_t(cur), uint32_t(nxt), 0, 0)};
    if (!prof) {
      id<MTLComputeCommandEncoder> enc = [cb computeCommandEncoder];
      bindCommon(enc, g, pBounce, p, st, g.rays[cur], g.rays[nxt]);
      dispatch1D(enc, pBounce, uint32_t(g.maxRays), o.threads);
      [enc memoryBarrierWithScope:MTLBarrierScopeBuffers];
      bindCommon(enc, g, pShadow, p, st, g.rays[cur], g.rays[nxt]);
      dispatch1D(enc, pShadow, uint32_t(g.maxRays), o.threads);
      [enc memoryBarrierWithScope:MTLBarrierScopeBuffers];
      bindCommon(enc, g, pFinal, p, st, g.rays[cur], g.rays[nxt]);
      dispatch1D(enc, pFinal, uint32_t(g.maxRays), o.threads);
      [enc endEncoding];
    } else {
      id<MTLComputeCommandEncoder> e1 = prof->encoder(cb, "bounce");
      bindCommon(e1, g, pBounce, p, st, g.rays[cur], g.rays[nxt]);
      dispatch1D(e1, pBounce, uint32_t(g.maxRays), o.threads);
      [e1 endEncoding];

      id<MTLComputeCommandEncoder> e2 = prof->encoder(cb, "shadow");
      bindCommon(e2, g, pShadow, p, st, g.rays[cur], g.rays[nxt]);
      dispatch1D(e2, pShadow, uint32_t(g.maxRays), o.threads);
      [e2 endEncoding];

      id<MTLComputeCommandEncoder> e3 = prof->encoder(cb, "finalize");
      bindCommon(e3, g, pFinal, p, st, g.rays[cur], g.rays[nxt]);
      dispatch1D(e3, pFinal, uint32_t(g.maxRays), o.threads);
      [e3 endEncoding];
    }
  }
}

void encodeSample(id<MTLCommandBuffer> cb, GPU &g, const Options &o, int sample,
                  int spd, int totalSamples, Profiler *prof) {
  Params p = makeParams(o, g, sample, spd, totalSamples);
  if (o.arch == "mega") {
    encodeMega(cb, g, o, p, prof);
  } else if (o.arch == "wavefront") {
    encodeWavefront(cb, g, o, p, prof);
  } else if (o.shadow == "inline") {
    encodeHybridInline(cb, g, o, p, prof);
  } else {
    encodeHybridSplit(cb, g, o, p, prof);
  }
}

RunStats renderRun(GPU &g, const Options &o, int totalSamples, Profiler *prof = nullptr) {
  // Reset accumulation outside the measured region.
  {
    id<MTLCommandBuffer> cb = [g.queue commandBuffer];
    id<MTLBlitCommandEncoder> blit = [cb blitCommandEncoder];
    [blit fillBuffer:g.accum.b range:NSMakeRange(0, g.accum.bytes) value:0];
    [blit endEncoding];
    [cb commit];
    [cb waitUntilCompleted];
  }
  RunStats stats;
  stats.samples = totalSamples;
  int s = 0;
  while (s < totalSamples) {
    int spd = (o.arch == "mega") ? std::min(o.spd, totalSamples - s) : 1;
    id<MTLCommandBuffer> cb = [g.queue commandBuffer];
    cb.label = @"pt sample";
    double t0 = nowMs();
    encodeSample(cb, g, o, s, spd, totalSamples, prof);
    [cb commit];
    double t1 = nowMs();
    [cb waitUntilCompleted];
    double t2 = nowMs();
    if (cb.error) die(std::string("GPU: ") + [[cb.error description] UTF8String]);
    double gpuMs = ([cb GPUEndTime] - [cb GPUStartTime]) * 1000.0;
    if (!(gpuMs > 0.0)) gpuMs = t1 - t0;
    stats.gpuMs += gpuMs;
    stats.submitMs += t1 - t0;
    stats.waitMs += t2 - t1;
    stats.perSampleMs.push_back(gpuMs);
    s += spd;
  }
  return stats;
}

void resolveToHost(GPU &g, const Options &o, int totalSamples, std::vector<float> &rgb) {
  Params p = makeParams(o, g, 0, 1, totalSamples);
  id<MTLCommandBuffer> cb = [g.queue commandBuffer];
  encodeResolve(cb, g, o, p);
  [cb commit];
  [cb waitUntilCompleted];
  if (cb.error) die(std::string("resolve: ") + [[cb.error description] UTF8String]);
  const F4 *src = (const F4 *)g.out.b.contents;
  rgb.assign(size_t(g.W) * size_t(g.H) * 3, 0.0f);
  for (int i = 0; i < g.W * g.H; ++i) {
    rgb[size_t(i) * 3 + 0] = src[i].x;
    rgb[size_t(i) * 3 + 1] = src[i].y;
    rgb[size_t(i) * 3 + 2] = src[i].z;
  }
}

void savePFM(const std::string &path, const std::vector<float> &rgb, int w, int h) {
  std::ofstream f(path, std::ios::binary);
  if (!f) die("cannot write " + path);
  f << "PF\n" << w << " " << h << "\n-1.0\n";
  for (int y = h - 1; y >= 0; --y) {
    for (int x = 0; x < w; ++x) {
      size_t i = (size_t(y) * size_t(w) + size_t(x)) * 3;
      float v[3] = {rgb[i], rgb[i + 1], rgb[i + 2]};
      f.write((const char *)v, sizeof(v));
    }
  }
}

void saveTGA(const std::string &path, const std::vector<float> &rgb, int w, int h,
             float exposure) {
  std::ofstream f(path, std::ios::binary);
  if (!f) die("cannot write " + path);
  uint8_t hdr[18] = {};
  hdr[2] = 2;
  hdr[12] = uint8_t(w & 255); hdr[13] = uint8_t((w >> 8) & 255);
  hdr[14] = uint8_t(h & 255); hdr[15] = uint8_t((h >> 8) & 255);
  hdr[16] = 24;
  f.write((const char *)hdr, 18);
  for (int y = h - 1; y >= 0; --y) {
    for (int x = 0; x < w; ++x) {
      size_t i = (size_t(y) * size_t(w) + size_t(x)) * 3;
      float c[3] = {rgb[i], rgb[i + 1], rgb[i + 2]};
      uint8_t bgr[3];
      for (int k = 0; k < 3; ++k) {
        float v = c[k] * exposure;
        v = v / (1.0f + v);  // display-only Reinhard
        v = std::pow(std::max(0.0f, v), 1.0f / 2.2f);
        bgr[2 - k] = uint8_t(std::min(255.0f, std::max(0.0f, v * 255.0f + 0.5f)));
      }
      f.write((const char *)bgr, 3);
    }
  }
}

struct CompareStats {
  double mse = 0, mae = 0, maxAbs = 0, psnr = 0, meanA = 0, meanB = 0;
};
CompareStats compareRGB(const std::vector<float> &a, const std::vector<float> &b) {
  CompareStats s;
  double se = 0, ae = 0, ma = 0, sa = 0, sb = 0;
  size_t n = std::min(a.size(), b.size());
  for (size_t i = 0; i < n; ++i) {
    double d = double(a[i]) - double(b[i]);
    se += d * d;
    ae += std::fabs(d);
    ma = std::max(ma, std::fabs(d));
    sa += a[i];
    sb += b[i];
  }
  s.mse = n ? se / double(n) : 0;
  s.mae = n ? ae / double(n) : 0;
  s.maxAbs = ma;
  s.meanA = n ? sa / double(n) : 0;
  s.meanB = n ? sb / double(n) : 0;
  double peak = 1.0;
  for (float v : a) peak = std::max(peak, double(std::fabs(v)));
  for (float v : b) peak = std::max(peak, double(std::fabs(v)));
  s.psnr = s.mse > 0 ? 10.0 * std::log10(peak * peak / s.mse) : 999.0;
  return s;
}

double median(std::vector<double> v) {
  if (v.empty()) return 0;
  std::sort(v.begin(), v.end());
  size_t n = v.size();
  return n & 1 ? v[n / 2] : 0.5 * (v[n / 2 - 1] + v[n / 2]);
}

// Content hash of the linear image: lets a benchmark row prove it rendered the
// same picture as another row without shipping the pixels.
struct ImageStats {
  double mean = 0;
  double maxv = 0;
  uint64_t hash = 1469598103934665603ull;
};
ImageStats imageStats(const std::vector<float> &rgb) {
  ImageStats s;
  double sum = 0;
  for (float v : rgb) {
    sum += v;
    s.maxv = std::max(s.maxv, double(std::fabs(v)));
    uint32_t bits;
    std::memcpy(&bits, &v, 4);
    s.hash = (s.hash ^ bits) * 1099511628211ull;
  }
  s.mean = rgb.empty() ? 0 : sum / double(rgb.size());
  return s;
}

void printPSOInfo(GPU &g, const Options &o) {
  bool hw = o.backend == "hw";
  std::vector<std::pair<std::string, id<MTLComputePipelineState>>> list;
  if (o.arch == "mega") {
    list.push_back({"pt_mega", getPSO(g, "pt_mega", hw, true)});
  } else if (o.arch == "wavefront") {
    list.push_back({"pt_wf_intersect", getPSO(g, "pt_wf_intersect", hw, false)});
    list.push_back({"pt_wf_shade", getPSO(g, "pt_wf_shade", hw, false)});
    list.push_back({"pt_shadow", getPSO(g, "pt_shadow", hw, false)});
  } else {
    bool inl = o.shadow == "inline";
    list.push_back({"pt_hy_bounce", getPSO(g, "pt_hy_bounce", hw, inl)});
    if (!inl) list.push_back({"pt_shadow", getPSO(g, "pt_shadow", hw, false)});
  }
  printf("pipelines:\n");
  for (auto &kv : list) {
    printf("  %-18s simd=%lu maxThreads=%lu\n", kv.first.c_str(),
           (unsigned long)[kv.second threadExecutionWidth],
           (unsigned long)[kv.second maxTotalThreadsPerThreadgroup]);
  }
}

}  // namespace

int main(int argc, char **argv) {
  @autoreleasepool {
    setvbuf(stdout, nullptr, _IOLBF, 0);
    Options o = parse(argc, argv);
    // Validation is CPU-oracle work. Only shrink the implicit 640x360 default;
    // an explicit --width/--height/--spp always means exactly that.
    if (o.validate && !o.widthSet && !o.heightSet) {
      o.width = 64;
      o.height = 36;
      if (!o.sppSet && o.spp > 32) o.spp = 32;
    }

    id<MTLDevice> probe = MTLCreateSystemDefaultDevice();
    if (!probe) die("no Metal device");
    printf("ptbench: %s | unified=%d raytracing=%d maxThreads=%lux%lux%lu\n",
           [[probe name] UTF8String], (int)[probe hasUnifiedMemory],
           (int)[probe supportsRaytracing],
           (unsigned long)[probe maxThreadsPerThreadgroup].width,
           (unsigned long)[probe maxThreadsPerThreadgroup].height,
           (unsigned long)[probe maxThreadsPerThreadgroup].depth);

    double sceneT0 = nowMs();
    SceneCPU scene = makeScene(o.scene, o.width, o.height, o.leaf, o.lightCount);
    if (o.checkBVH) {
      BVHReport r = validateBVH(scene);
      printf("bvh: nodes=%d leaves=%d leafTris=%d maxLeaf=%d maxDepth=%d\n", r.nodes,
             r.leaves, r.leafTris, r.maxLeaf, r.maxDepth);
      printf("bvh: missing=%d dup=%d badChild=%d badBounds=%d badRange=%d escape=%d\n",
             r.missingTris, r.dupTris, r.badChild, r.badBounds, r.badRange,
             r.boundsEscape);
      if (r.exampleFirst >= 0) printf("bvh: first missing tri=%d\n", r.exampleFirst);
      if (r.exampleSecond >= 0) printf("bvh: first duplicate tri=%d\n", r.exampleSecond);
    }
    if (!o.trace.empty()) {
      int tx = 0, ty = 0, ts = -1;
      int got = sscanf(o.trace.c_str(), "%d,%d,%d", &tx, &ty, &ts);
      if (got < 2) die("--trace expects x,y[,sample]");
      if (tx < 0 || ty < 0 || tx >= o.width || ty >= o.height)
        die("--trace pixel out of range");
      if (ts >= 0) {
        tracePixel(scene, o.width, o.height, tx, ty, ts, uint32_t(o.seed), o.bounces);
      } else {
        for (int sm = 0; sm < o.spp; ++sm)
          tracePixel(scene, o.width, o.height, tx, ty, sm, uint32_t(o.seed), o.bounces);
      }
      return 0;
    }
    double sceneMs = nowMs() - sceneT0;
    printf("scene: %s  %dx%d  tris=%zu  nodes=%zu  materials=%zu  lights=%zu  BVH=%.2f ms\n",
           o.scene.c_str(), o.width, o.height, scene.tris.size(), scene.nodes.size(),
           scene.materials.size(), scene.lights.size(), sceneMs);

    GPU g;
    double setupT0 = nowMs();
    setupGPU(g, o, scene);
    double setupMs = nowMs() - setupT0;
    printf("setup: %.2f ms  accel=%s\n", setupMs, g.accel ? "yes" : "no");
    printPSOInfo(g, o);

    if (o.validate) {
      std::vector<float> gpuRGB;
      RunStats gs = renderRun(g, o, o.spp);
      resolveToHost(g, o, o.spp, gpuRGB);

      std::vector<float> cpuRGB;
      double c0 = nowMs();
      renderCPU(scene, o.width, o.height, o.spp, o.bounces, uint32_t(o.seed), cpuRGB);
      double cpuMs = nowMs() - c0;
      CompareStats c = compareRGB(gpuRGB, cpuRGB);
      ImageStats gi = imageStats(gpuRGB);
      printf("validate CPU: GPU=%.3f ms (%.2f Msamples/s) CPU=%.1f ms  mean GPU=%.5f CPU=%.5f\n",
             gs.gpuMs, double(o.width) * o.height * o.spp / (gs.gpuMs * 1000.0), cpuMs,
             c.meanA, c.meanB);
      printf("validate CPU: PSNR=%.2f dB  MAE=%.5f  max=%.5f\n", c.psnr, c.mae, c.maxAbs);

      bool haveMega = false;
      CompareStats p;
      ImageStats mi{};
      if (o.arch != "mega") {
        Options m = o;
        m.arch = "mega";
        m.backend = "sw";
        GPU gm;
        setupGPU(gm, m, scene);
        std::vector<float> megaRGB;
        renderRun(gm, m, o.spp);
        resolveToHost(gm, m, o.spp, megaRGB);
        p = compareRGB(gpuRGB, megaRGB);
        mi = imageStats(megaRGB);
        haveMega = true;
        printf("validate arch parity vs mega-sw: PSNR=%.2f dB  MAE=%.6f  max=%.5f\n",
               p.psnr, p.mae, p.maxAbs);
      }

      if (!o.vcsvPath.empty()) {
        bool needHeader = true;
        {
          std::ifstream in(o.vcsvPath);
          if (in.good()) {
            in.seekg(0, std::ios::end);
            needHeader = in.tellg() == std::streampos(0);
          }
        }
        std::ofstream cf(o.vcsvPath, std::ios::app);
        if (!cf) die("cannot write " + o.vcsvPath);
        if (needHeader) {
          cf << "scene,arch,backend,shadow,width,height,spp,bounces,gpu_ms,cpu_ms,"
                "psnr_cpu,mae_cpu,max_cpu,mean_gpu,mean_cpu,psnr_vs_mega,mae_vs_mega,"
                "max_vs_mega,hash_gpu,hash_mega\n";
        }
        cf << o.scene << ',' << o.arch << ',' << o.backend << ',' << o.shadow << ','
           << o.width << ',' << o.height << ',' << o.spp << ',' << o.bounces << ','
           << std::fixed << std::setprecision(4) << gs.gpuMs << ','
           << std::setprecision(2) << cpuMs << ',' << std::setprecision(2) << c.psnr
           << ',' << std::setprecision(6) << c.mae << ',' << c.maxAbs << ','
           << c.meanA << ',' << c.meanB << ',';
        if (haveMega)
          cf << std::setprecision(2) << p.psnr << ',' << std::setprecision(6) << p.mae
             << ',' << p.maxAbs;
        else
          cf << ",,";
        cf << ',' << gi.hash << ',' << (haveMega ? std::to_string(mi.hash) : "") << '\n';
      }

      if (o.save) {
        std::string base = o.out.empty() ? ("ptbench_validate_" + o.arch + "_" + o.backend)
                                         : o.out;
        savePFM(base + ".pfm", gpuRGB, o.width, o.height);
        saveTGA(base + ".tga", gpuRGB, o.width, o.height, o.exposure);
        savePFM(base + "_cpu.pfm", cpuRGB, o.width, o.height);
        printf("wrote %s.pfm, %s.tga, %s_cpu.pfm\n", base.c_str(), base.c_str(), base.c_str());
      }
      return 0;
    }

    if (o.stages) {
      Profiler *prof = makeProfiler(g, 4096);
      if (!prof) { printf("stage timing unavailable\n"); return 0; }
      RunStats ss = renderRun(g, o, 1, prof);
      prof->report(ss.gpuMs);
      std::vector<float> rgb;
      resolveToHost(g, o, 1, rgb);
      if (o.save) {
        std::string base = o.out.empty() ? ("ptbench_stage_" + o.arch + "_" + o.backend)
                                         : o.out;
        saveTGA(base + ".tga", rgb, o.width, o.height, o.exposure);
      }
      return 0;
    }

    if (o.bench) {
      for (int i = 0; i < o.warmup; ++i) renderRun(g, o, o.spp);
      std::vector<double> gpuMs, submitMs, wallMs;
      for (int i = 0; i < o.runs; ++i) {
        RunStats r = renderRun(g, o, o.spp);
        gpuMs.push_back(r.gpuMs);
        submitMs.push_back(r.submitMs);
        wallMs.push_back(r.submitMs + r.waitMs);
      }
      if (gpuMs.empty()) die("benchmark produced no timing samples");
      double med = median(gpuMs);
      double hmed = median(submitMs);
      double wmed = median(wallMs);
      double mean = std::accumulate(gpuMs.begin(), gpuMs.end(), 0.0) / double(gpuMs.size());
      double var = 0;
      for (double v : gpuMs) var += (v - mean) * (v - mean);
      var = gpuMs.size() > 1 ? var / double(gpuMs.size() - 1) : 0;
      double sd = std::sqrt(var);
      double mn = *std::min_element(gpuMs.begin(), gpuMs.end());
      double mx = *std::max_element(gpuMs.begin(), gpuMs.end());
      double samplesPerSec = double(o.width) * double(o.height) * double(o.spp) /
                             std::max(1e-9, med) * 1000.0;

      std::vector<float> rgb;
      resolveToHost(g, o, o.spp, rgb);
      ImageStats im = imageStats(rgb);

      std::ostringstream js;
      js << "{\"scene\":\"" << o.scene << "\",\"arch\":\"" << o.arch
         << "\",\"backend\":\"" << o.backend << "\",\"shadow\":\"" << o.shadow
         << "\",\"device\":\"" << [[probe name] UTF8String] << "\""
         << ",\"width\":" << o.width << ",\"height\":" << o.height
         << ",\"spp\":" << o.spp << ",\"bounces\":" << o.bounces
         << ",\"seed\":" << o.seed << ",\"runs\":" << o.runs
         << ",\"warmup\":" << o.warmup << ",\"threads\":" << o.threads
         << ",\"tilex\":" << o.tileX << ",\"tiley\":" << o.tileY
         << ",\"spd\":" << o.spd << ",\"leaf\":" << o.leaf
         << ",\"tris\":" << scene.tris.size() << ",\"nodes\":" << scene.nodes.size()
         << ",\"materials\":" << scene.materials.size()
         << ",\"lights\":" << scene.lights.size()
         << ",\"accel\":" << (g.accel ? "true" : "false")
         << ",\"scene_ms\":" << std::fixed << std::setprecision(3) << sceneMs
         << ",\"setup_ms\":" << setupMs
         << ",\"gpu_ms_median\":" << std::setprecision(4) << med
         << ",\"gpu_ms_min\":" << mn << ",\"gpu_ms_max\":" << mx
         << ",\"gpu_ms_sd\":" << sd
         << ",\"submit_ms_median\":" << std::setprecision(4) << hmed
         << ",\"wall_ms_median\":" << wmed
         << ",\"samples_per_s\":" << std::setprecision(1) << samplesPerSec
         << ",\"ms_per_sample\":" << std::setprecision(4) << med / double(o.spp)
         << ",\"image_mean\":" << std::setprecision(6) << im.mean
         << ",\"image_max\":" << im.maxv
         << ",\"image_hash\":" << im.hash
         << ",\"gpu_ms\":[";
      for (size_t i = 0; i < gpuMs.size(); ++i)
        js << (i ? "," : "") << std::setprecision(4) << gpuMs[i];
      js << "]}";
      printf("BENCH %s\n", js.str().c_str());
      if (!o.jsonPath.empty()) {
        std::ofstream jf(o.jsonPath, std::ios::app);
        if (!jf) die("cannot write " + o.jsonPath);
        jf << js.str() << "\n";
      }

      if (!o.csvPath.empty()) {
        bool needHeader = true;
        {
          std::ifstream in(o.csvPath);
          if (in.good()) {
            in.seekg(0, std::ios::end);
            needHeader = in.tellg() == std::streampos(0);
          }
        }
        std::ofstream cf(o.csvPath, std::ios::app);
        if (!cf) die("cannot write " + o.csvPath);
        if (needHeader) {
          cf << "scene,arch,backend,shadow,device,width,height,spp,bounces,seed,runs,"
                "warmup,threads,tilex,tiley,spd,leaf,tris,nodes,materials,lights,accel,scene_ms,"
                "setup_ms,gpu_ms_median,gpu_ms_min,gpu_ms_max,gpu_ms_sd,"
                "submit_ms_median,wall_ms_median,samples_per_s,ms_per_sample,"
                "image_mean,image_max,image_hash,gpu_ms_runs\n";
        }
        cf << o.scene << ',' << o.arch << ',' << o.backend << ',' << o.shadow << ','
           << [[probe name] UTF8String] << ',' << o.width << ',' << o.height << ','
           << o.spp << ',' << o.bounces << ',' << o.seed << ',' << o.runs << ','
           << o.warmup << ',' << o.threads << ',' << o.tileX << ',' << o.tileY << ','
           << o.spd << ',' << o.leaf << ','
           << scene.tris.size() << ',' << scene.nodes.size() << ','
           << scene.materials.size() << ',' << scene.lights.size() << ','
           << (g.accel ? 1 : 0) << ',' << std::fixed << std::setprecision(3)
           << sceneMs << ',' << setupMs << ',' << std::setprecision(4) << med << ','
           << mn << ',' << mx << ',' << sd << ',' << hmed << ',' << wmed << ','
           << std::setprecision(1) << samplesPerSec << ',' << std::setprecision(4)
           << med / double(o.spp) << ',' << std::setprecision(6) << im.mean << ','
           << im.maxv << ',' << im.hash << ',';
        for (size_t i = 0; i < gpuMs.size(); ++i)
          cf << (i ? "|" : "") << std::setprecision(4) << gpuMs[i];
        cf << '\n';
      }

      if (o.save) {
        std::string base = o.out.empty()
            ? ("ptbench_" + o.scene + "_" + o.arch + "_" + o.backend + "_" + o.shadow)
            : o.out;
        savePFM(base + ".pfm", rgb, o.width, o.height);
        saveTGA(base + ".tga", rgb, o.width, o.height, o.exposure);
        printf("wrote %s.pfm and %s.tga\n", base.c_str(), base.c_str());
      }
      return 0;
    }

    RunStats r = renderRun(g, o, o.spp);
    std::vector<float> rgb;
    resolveToHost(g, o, o.spp, rgb);
    double samplesPerSec = double(o.width) * double(o.height) * double(o.spp) /
                           std::max(1e-9, r.gpuMs) * 1000.0;
    printf("render: GPU=%.3f ms  submit=%.3f ms  wait=%.3f ms  %.2f Msamples/s\n",
           r.gpuMs, r.submitMs, r.waitMs, samplesPerSec / 1e6);
    if (o.save) {
      std::string base = o.out.empty()
          ? ("ptbench_" + o.scene + "_" + o.arch + "_" + o.backend + "_" + o.shadow)
          : o.out;
      savePFM(base + ".pfm", rgb, o.width, o.height);
      saveTGA(base + ".tga", rgb, o.width, o.height, o.exposure);
      printf("wrote %s.pfm and %s.tga\n", base.c_str(), base.c_str());
    }
    return 0;
  }
}
