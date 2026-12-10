// Metal capability probe for the path-tracer benchmark lab.
// Build: xcrun clang++ -fobjc-arc -framework Metal -framework Foundation probe.mm -o /tmp/metal_probe
#import <Foundation/Foundation.h>
#import <Metal/Metal.h>
#include <cstdio>

static const char *kSrc = R"(
#include <metal_stdlib>
using namespace metal;
kernel void probe(device float *out [[buffer(0)]],
                  uint3 gid [[thread_position_in_grid]]) {
  out[gid.x] = float(gid.x);
}
)";

int main() {
  @autoreleasepool {
    id<MTLDevice> dev = MTLCreateSystemDefaultDevice();
    if (!dev) { printf("no Metal device\n"); return 1; }
    printf("device: %s\n", [[dev name] UTF8String]);
    printf("registryID: %llu\n", (unsigned long long)[dev registryID]);
    printf("unified: %d  lowPower: %d  headless: %d\n",
           (int)[dev hasUnifiedMemory], (int)[dev isLowPower], (int)[dev isHeadless]);
    printf("maxBufferLength: %llu MiB\n", (unsigned long long)([dev maxBufferLength] >> 20));
    printf("recommendedMaxWorkingSetSize: %llu MiB\n",
           (unsigned long long)([dev recommendedMaxWorkingSetSize] >> 20));
    printf("maxThreadsPerThreadgroup: %lu x %lu x %lu\n",
           (unsigned long)[dev maxThreadsPerThreadgroup].width,
           (unsigned long)[dev maxThreadsPerThreadgroup].height,
           (unsigned long)[dev maxThreadsPerThreadgroup].depth);
    printf("supportsRaytracing: %d\n", (int)[dev supportsRaytracing]);
    for (int f = 7; f <= 10; ++f) {
      printf("supportsFamily(apple%d): %d\n", f,
             (int)[dev supportsFamily:(MTLGPUFamily)(1000 + f)]);
    }
    printf("supportsFamily(mac2): %d  metal3: %d  metal4: %d\n",
           (int)[dev supportsFamily:MTLGPUFamilyMac2],
           (int)[dev supportsFamily:MTLGPUFamilyMetal3],
           (int)[dev supportsFamily:(MTLGPUFamily)4001]);

    printf("counterSets:\n");
    for (id<MTLCounterSet> set in [dev counterSets]) {
      printf("  %s\n", [[set name] UTF8String]);
      for (id<MTLCounter> c in [set counters]) {
        printf("    %s\n", [[c name] UTF8String]);
      }
    }
    printf("supportsCounterSampling(atStageBoundary): %d\n",
           (int)[dev supportsCounterSampling:MTLCounterSamplingPointAtStageBoundary]);
    printf("supportsCounterSampling(atDrawBoundary): %d\n",
           (int)[dev supportsCounterSampling:MTLCounterSamplingPointAtDrawBoundary]);
    printf("supportsCounterSampling(atDispatchBoundary): %d\n",
           (int)[dev supportsCounterSampling:MTLCounterSamplingPointAtDispatchBoundary]);
    printf("supportsCounterSampling(atBlitBoundary): %d\n",
           (int)[dev supportsCounterSampling:MTLCounterSamplingPointAtBlitBoundary]);
    printf("supportsCounterSampling(atTileDispatchBoundary): %d\n",
           (int)[dev supportsCounterSampling:MTLCounterSamplingPointAtTileDispatchBoundary]);

    NSError *err = nil;
    id<MTLLibrary> lib = [dev newLibraryWithSource:[NSString stringWithUTF8String:kSrc]
                                           options:nil error:&err];
    if (!lib) { printf("compile failed: %s\n", [[err description] UTF8String]); return 1; }
    id<MTLFunction> fn = [lib newFunctionWithName:@"probe"];
    id<MTLComputePipelineState> pso = [dev newComputePipelineStateWithFunction:fn error:&err];
    if (!pso) { printf("pso failed: %s\n", [[err description] UTF8String]); return 1; }
    printf("pipeline: threadExecutionWidth=%lu maxTotalThreadsPerThreadgroup=%lu\n",
           (unsigned long)[pso threadExecutionWidth],
           (unsigned long)[pso maxTotalThreadsPerThreadgroup]);
#if defined(__MAC_26_0)
    printf("pipeline: statically/dynamically available? staticTGMem=%lu\n",
           (unsigned long)[pso staticThreadgroupMemoryLength]);
#endif
    printf("supportsFunctionPointers: %d\n", (int)[dev supportsFunctionPointers]);
    printf("argumentBuffersTier: %d\n", (int)[dev argumentBuffersSupport]);
    printf("maxArgumentBufferSamplerCount: %lu\n", (unsigned long)[dev maxArgumentBufferSamplerCount]);
    printf("suggestedMaxWorkingSetSize? %llu MiB\n",
           (unsigned long long)([dev recommendedMaxWorkingSetSize] >> 20));
  }
  return 0;
}
