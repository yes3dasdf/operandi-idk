// simbench — Metal backend for the GPU smoke lab (G0).
//
// The host side deliberately mirrors `CpuSim::Impl`: same stage order, same
// ping-pong buffers, same fixed-iteration red-black pressure solve. The only
// intended differences are fp32 storage and manual-trilinear sampling, which
// the `--validate` gate measures.
#import <Foundation/Foundation.h>
#import <Metal/Metal.h>

#include "sim_metal.h"

#include <algorithm>
#include <array>
#include <chrono>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <functional>
#include <string>
#include <utility>
#include <vector>

namespace simbench {
namespace {

using Clock = std::chrono::steady_clock;

double elapsedMs(Clock::time_point start) {
    return std::chrono::duration<double, std::milli>(Clock::now() - start).count();
}

/// Host mirror of `GridParams` in sim.metal. Keep the field order and types in
/// sync: both sides use the same struct layout for `setBytes:`.
struct GridParams {
    float origin[3];
    float voxel[3];
    float inverseVoxel[3];
    int dims[3];
};

struct CopyParams {
    int dims[3];
};

struct SimParams {
    float invHx2;
    float invHy2;
    float invHz2;
    float omega;
    int nx;
    int ny;
    int nz;
    int color;
    int openFaces[6];
};

struct SourceParams {
    float center[3];
    float radius;
    float falloff;
    float amount;
    float value[3];
};

struct DivParams {
    float invH[3];
};

struct BuoyancyParams {
    float dt;
    float buoyancy;
    float ambient;
    float direction;
    int axis;
    int last;
};

struct GradientParams {
    int axis;
    int cells;
    int pressureNx;
    int pressureNy;
    float inverseSpacing;
};

struct BoundaryParams {
    int axis;
    int last;
    int openLow;
    int openHigh;
};

struct BurnParams {
    float dt;
    float rate;
    float control;
    float smokeMin;
    float smokeMax;
    float smokeAmount;
    float tempMin;
    float tempMax;
    float tempAmount;
    float tempPull;
    float expMin;
    float expMax;
    float expAmount;
    float emissionScale;
    int consuming;
    int emitSmoke;
    int emitTemperature;
    int emitExpansion;
};

GridParams gridParams(const Grid& grid) {
    GridParams p{};
    p.origin[0] = static_cast<float>(grid.origin.x);
    p.origin[1] = static_cast<float>(grid.origin.y);
    p.origin[2] = static_cast<float>(grid.origin.z);
    p.voxel[0] = static_cast<float>(grid.voxelSize.x);
    p.voxel[1] = static_cast<float>(grid.voxelSize.y);
    p.voxel[2] = static_cast<float>(grid.voxelSize.z);
    p.inverseVoxel[0] = static_cast<float>(grid.inverseVoxelSize.x);
    p.inverseVoxel[1] = static_cast<float>(grid.inverseVoxelSize.y);
    p.inverseVoxel[2] = static_cast<float>(grid.inverseVoxelSize.z);
    p.dims[0] = grid.nx();
    p.dims[1] = grid.ny();
    p.dims[2] = grid.nz();
    return p;
}

std::size_t fieldBytes(const Field& field) {
    return std::max<std::size_t>(sizeof(float), field.values.size() * sizeof(float));
}

} // namespace

struct MetalSim::Impl {
    id<MTLDevice> device = nil;
    id<MTLCommandQueue> queue = nil;
    id<MTLLibrary> library = nil;
    NSMutableDictionary<NSString*, id<MTLComputePipelineState>>* pipelines = nil;

    SimSettings settings;
    BurnSettings burn;
    SourceSettings sources;
    SimState state;

    // Current (ping-pong) fields.
    id<MTLBuffer> density = nil;
    id<MTLBuffer> temperature = nil;
    id<MTLBuffer> goal = nil;
    id<MTLBuffer> flame = nil;
    id<MTLBuffer> pressure = nil;
    id<MTLBuffer> pressureScratch = nil;
    id<MTLBuffer> divergence = nil;
    id<MTLBuffer> rhs = nil;
    std::array<id<MTLBuffer>, 3> velocity{nil, nil, nil};

    id<MTLBuffer> densityScratch = nil;
    id<MTLBuffer> temperatureScratch = nil;
    id<MTLBuffer> goalScratch = nil;
    id<MTLBuffer> flameScratch = nil;
    std::array<id<MTLBuffer>, 3> velocityScratch{nil, nil, nil};

    // G1 texture sampling. Each sampled field has a read/write texture pair
    // that follows its buffer through the advection ping-pong.
    id<MTLSamplerState> linearSampler = nil;
    id<MTLTexture> texDensity = nil;
    id<MTLTexture> texDensityScratch = nil;
    id<MTLTexture> texTemperature = nil;
    id<MTLTexture> texTemperatureScratch = nil;
    id<MTLTexture> texGoal = nil;
    id<MTLTexture> texGoalScratch = nil;
    id<MTLTexture> texFlame = nil;
    id<MTLTexture> texFlameScratch = nil;
    std::array<id<MTLTexture>, 3> texVelocity{nil, nil, nil};
    std::array<id<MTLTexture>, 3> texVelocityScratch{nil, nil, nil};

    bool libraryLoaded = false;
    std::string lastError;

    Impl() {
        device = MTLCreateSystemDefaultDevice();
        if (device == nil) {
            lastError = "no Metal device";
            return;
        }
        queue = [device newCommandQueue];
        if (queue == nil) {
            lastError = "cannot create Metal command queue";
            return;
        }
        pipelines = [NSMutableDictionary dictionary];
    }

    bool available() const { return device != nil && queue != nil; }

    id<MTLComputePipelineState> pipeline(const char* name) {
        if (library == nil) {
            lastError = "Metal library is not loaded";
            return nil;
        }
        NSString* key = [NSString stringWithUTF8String:name];
        id<MTLComputePipelineState> cached = pipelines[key];
        if (cached != nil) {
            return cached;
        }
        id<MTLFunction> function = [library newFunctionWithName:key];
        if (function == nil) {
            lastError = std::string("missing kernel: ") + name;
            return nil;
        }
        NSError* error = nil;
        id<MTLComputePipelineState> pso =
            [device newComputePipelineStateWithFunction:function error:&error];
        if (pso == nil) {
            lastError = std::string("pipeline ") + name + ": " +
                        (error != nil ? error.localizedDescription.UTF8String
                                      : "unknown error");
            return nil;
        }
        pipelines[key] = pso;
        return pso;
    }

    id<MTLBuffer> makeBuffer(std::size_t bytes) {
        bytes = std::max<std::size_t>(bytes, 4);
        return [device newBufferWithLength:bytes options:MTLResourceStorageModeShared];
    }

    id<MTLSamplerState> makeLinearSampler() {
        MTLSamplerDescriptor* descriptor = [MTLSamplerDescriptor new];
        descriptor.minFilter = MTLSamplerMinMagFilterLinear;
        descriptor.magFilter = MTLSamplerMinMagFilterLinear;
        // Match the CPU's zero border, not clamp-to-edge: an advected sample
        // that leaves the grid must fade to zero on both paths.
        descriptor.sAddressMode = MTLSamplerAddressModeClampToBorderColor;
        descriptor.tAddressMode = MTLSamplerAddressModeClampToBorderColor;
        descriptor.rAddressMode = MTLSamplerAddressModeClampToBorderColor;
        descriptor.borderColor = MTLSamplerBorderColorTransparentBlack;
        descriptor.normalizedCoordinates = YES;
        return [device newSamplerStateWithDescriptor:descriptor];
    }

    id<MTLTexture> makeTexture(const Grid& grid) {
        MTLTextureDescriptor* descriptor = [MTLTextureDescriptor new];
        descriptor.textureType = MTLTextureType3D;
        descriptor.pixelFormat = MTLPixelFormatR32Float;
        descriptor.width = static_cast<NSUInteger>(grid.nx());
        descriptor.height = static_cast<NSUInteger>(grid.ny());
        descriptor.depth = static_cast<NSUInteger>(grid.nz());
        descriptor.usage = MTLTextureUsageShaderRead | MTLTextureUsageShaderWrite;
        descriptor.storageMode = MTLStorageModePrivate;
        return [device newTextureWithDescriptor:descriptor];
    }

    bool textureMode() const { return settings.sampling == SamplingMode::Texture; }

    id<MTLBuffer> upload(const Field& field) {
        id<MTLBuffer> buffer = makeBuffer(fieldBytes(field));
        if (buffer == nil) {
            return nil;
        }
        if (!field.values.empty()) {
            std::memcpy(buffer.contents, field.values.data(),
                        field.values.size() * sizeof(float));
        } else {
            std::memset(buffer.contents, 0, 4);
        }
        return buffer;
    }

    static void zero(id<MTLBuffer> buffer) {
        if (buffer != nil) {
            std::memset(buffer.contents, 0, buffer.length);
        }
    }

    void configure(const Grid& cellGrid, const SimSettings& inSettings,
                   const BurnSettings& inBurn) {
        settings = inSettings;
        burn = inBurn;
        state = SimState();
        state.cellGrid = cellGrid;
        state.velocity = VectorField::mac(cellGrid);
        state.density = Field(cellGrid, 0.0f);
        state.temperature = Field(cellGrid, 0.0f);
        state.goalDivergence = Field(cellGrid, 0.0f);
        state.pressure = Field(cellGrid, 0.0f);
        state.pressure.borderMode = BorderMode::Clamp;
        state.divergence = Field(cellGrid, 0.0f);
        state.flame = Field(cellGrid, 0.0f);
        state.flame.borderMode = BorderMode::Constant;
        state.flame.borderValue = 0.0f;

        density = upload(state.density);
        temperature = upload(state.temperature);
        goal = upload(state.goalDivergence);
        flame = upload(state.flame);
        pressure = upload(state.pressure);
        pressureScratch = makeBuffer(fieldBytes(state.pressure));
        zero(pressureScratch);
        divergence = upload(state.divergence);
        rhs = makeBuffer(state.cellGrid.sampleCount() * sizeof(float));
        if (rhs != nil) {
            zero(rhs);
        }

        for (int axis = 0; axis < 3; ++axis) {
            velocity[static_cast<std::size_t>(axis)] =
                upload(state.velocity.component(axis));
        }

        densityScratch = makeBuffer(fieldBytes(state.density));
        temperatureScratch = makeBuffer(fieldBytes(state.temperature));
        goalScratch = makeBuffer(fieldBytes(state.goalDivergence));
        flameScratch = makeBuffer(fieldBytes(state.flame));
        for (int axis = 0; axis < 3; ++axis) {
            velocityScratch[static_cast<std::size_t>(axis)] =
                makeBuffer(fieldBytes(state.velocity.component(axis)));
        }

        for (id<MTLBuffer> buffer :
             {densityScratch, temperatureScratch, goalScratch, flameScratch,
              velocityScratch[0], velocityScratch[1], velocityScratch[2]}) {
            zero(buffer);
        }

        if (textureMode()) {
            if (!device.supports32BitFloatFiltering) {
                lastError = "fp32 texture filtering is not supported on this device";
                return;
            }
            linearSampler = makeLinearSampler();
            texDensity = makeTexture(cellGrid);
            texDensityScratch = makeTexture(cellGrid);
            texTemperature = makeTexture(cellGrid);
            texTemperatureScratch = makeTexture(cellGrid);
            texGoal = makeTexture(cellGrid);
            texGoalScratch = makeTexture(cellGrid);
            texFlame = makeTexture(cellGrid);
            texFlameScratch = makeTexture(cellGrid);
            for (int axis = 0; axis < 3; ++axis) {
                texVelocity[static_cast<std::size_t>(axis)] =
                    makeTexture(state.velocity.component(axis).grid);
                texVelocityScratch[static_cast<std::size_t>(axis)] =
                    makeTexture(state.velocity.component(axis).grid);
            }
        } else {
            linearSampler = nil;
        }
    }

    void reset() {
        for (id<MTLBuffer> buffer :
             {density, temperature, goal, flame, pressure, pressureScratch,
              divergence, rhs, densityScratch, temperatureScratch, goalScratch, flameScratch,
              velocity[0], velocity[1], velocity[2], velocityScratch[0],
              velocityScratch[1], velocityScratch[2]}) {
            zero(buffer);
        }
        for (Field* field : {&state.density, &state.temperature, &state.goalDivergence,
                             &state.pressure, &state.divergence, &state.flame}) {
            field->fill(0.0f);
        }
        for (int axis = 0; axis < 3; ++axis) {
            state.velocity.component(axis).fill(0.0f);
        }
    }

    void copyToField(id<MTLBuffer> buffer, Field& field) const {
        if (buffer == nil || field.values.empty()) {
            return;
        }
        const std::size_t bytes =
            std::min<std::size_t>(field.values.size() * sizeof(float), buffer.length);
        std::memcpy(field.values.data(), buffer.contents, bytes);
    }

    void sync() {
        if (!state.cellGrid.valid()) {
            return;
        }
        copyToField(density, state.density);
        copyToField(temperature, state.temperature);
        copyToField(flame, state.flame);
        for (int axis = 0; axis < 3; ++axis) {
            copyToField(velocity[static_cast<std::size_t>(axis)],
                        state.velocity.component(axis));
        }
        copyToField(pressure, state.pressure);
        copyToField(divergence, state.divergence);
    }

    void dispatchGrid(id<MTLComputeCommandEncoder> encoder, NSUInteger nx,
                      NSUInteger ny, NSUInteger nz) {
        [encoder dispatchThreads:MTLSizeMake(nx, ny, nz)
            threadsPerThreadgroup:MTLSizeMake(8, 8, 4)];
    }

    void dispatchLinear(id<MTLComputeCommandEncoder> encoder, NSUInteger count) {
        [encoder dispatchThreads:MTLSizeMake(count, 1, 1)
            threadsPerThreadgroup:MTLSizeMake(64, 1, 1)];
    }

    void barrier(id<MTLComputeCommandEncoder> encoder) {
        [encoder memoryBarrierWithScope:MTLBarrierScopeBuffers];
    }

    /// Encode a scalar source over one field.
    void encodeScalarSource(id<MTLComputeCommandEncoder> encoder, id<MTLBuffer> field,
                            const Grid& grid, const SourceParams& params) {
        id<MTLComputePipelineState> pso = pipeline("source_scalar");
        if (pso == nil) {
            return;
        }
        [encoder setComputePipelineState:pso];
        [encoder setBuffer:field offset:0 atIndex:0];
        GridParams gp = gridParams(grid);
        [encoder setBytes:&gp length:sizeof(gp) atIndex:1];
        [encoder setBytes:&params length:sizeof(params) atIndex:2];
        dispatchGrid(encoder, static_cast<NSUInteger>(grid.nx()),
                     static_cast<NSUInteger>(grid.ny()),
                     static_cast<NSUInteger>(grid.nz()));
    }

    void encodeVelocitySource(id<MTLComputeCommandEncoder> encoder, id<MTLBuffer> field,
                              const Grid& grid, const SourceParams& params) {
        id<MTLComputePipelineState> pso = pipeline("source_velocity");
        if (pso == nil) {
            return;
        }
        [encoder setComputePipelineState:pso];
        [encoder setBuffer:field offset:0 atIndex:0];
        GridParams gp = gridParams(grid);
        [encoder setBytes:&gp length:sizeof(gp) atIndex:1];
        [encoder setBytes:&params length:sizeof(params) atIndex:2];
        dispatchGrid(encoder, static_cast<NSUInteger>(grid.nx()),
                     static_cast<NSUInteger>(grid.ny()),
                     static_cast<NSUInteger>(grid.nz()));
    }

    void encodeScale(id<MTLComputeCommandEncoder> encoder, id<MTLBuffer> field,
                     std::size_t count, float factor) {
        id<MTLComputePipelineState> pso = pipeline("scale_field");
        if (pso == nil) {
            return;
        }
        const std::uint32_t samples = static_cast<std::uint32_t>(count);
        [encoder setComputePipelineState:pso];
        [encoder setBuffer:field offset:0 atIndex:0];
        [encoder setBytes:&factor length:sizeof(factor) atIndex:1];
        [encoder setBytes:&samples length:sizeof(samples) atIndex:2];
        dispatchLinear(encoder, static_cast<NSUInteger>(count));
    }

    void encodeFill(id<MTLComputeCommandEncoder> encoder, id<MTLBuffer> field,
                    std::size_t count, float value) {
        id<MTLComputePipelineState> pso = pipeline("fill_field");
        if (pso == nil) {
            return;
        }
        const std::uint32_t samples = static_cast<std::uint32_t>(count);
        [encoder setComputePipelineState:pso];
        [encoder setBuffer:field offset:0 atIndex:0];
        [encoder setBytes:&value length:sizeof(value) atIndex:1];
        [encoder setBytes:&samples length:sizeof(samples) atIndex:2];
        dispatchLinear(encoder, static_cast<NSUInteger>(count));
    }

    void encodeCopyTexture(id<MTLComputeCommandEncoder> encoder, id<MTLBuffer> buffer,
                           id<MTLTexture> texture, const Grid& grid) {
        id<MTLComputePipelineState> pso = pipeline("copy_buffer_to_texture");
        if (pso == nil || texture == nil) {
            return;
        }
        CopyParams cp{};
        cp.dims[0] = grid.nx();
        cp.dims[1] = grid.ny();
        cp.dims[2] = grid.nz();
        [encoder setComputePipelineState:pso];
        [encoder setBuffer:buffer offset:0 atIndex:0];
        [encoder setTexture:texture atIndex:0];
        [encoder setBytes:&cp length:sizeof(cp) atIndex:1];
        dispatchGrid(encoder, static_cast<NSUInteger>(grid.nx()),
                     static_cast<NSUInteger>(grid.ny()),
                     static_cast<NSUInteger>(grid.nz()));
    }

    void encodeMeanSubtract(id<MTLComputeCommandEncoder> encoder, id<MTLBuffer> field,
                            std::size_t count) {
        id<MTLComputePipelineState> pso = pipeline("mean_subtract");
        if (pso == nil) {
            return;
        }
        const std::uint32_t samples = static_cast<std::uint32_t>(count);
        [encoder setComputePipelineState:pso];
        [encoder setBuffer:field offset:0 atIndex:0];
        [encoder setBytes:&samples length:sizeof(samples) atIndex:1];
        [encoder dispatchThreads:MTLSizeMake(1, 1, 1)
            threadsPerThreadgroup:MTLSizeMake(256, 1, 1)];
    }

    SimParams simParams(int color) const {
        const Grid& g = state.cellGrid;
        SimParams p{};
        p.invHx2 = static_cast<float>(1.0 / (g.voxelSize.x * g.voxelSize.x));
        p.invHy2 = static_cast<float>(1.0 / (g.voxelSize.y * g.voxelSize.y));
        p.invHz2 = static_cast<float>(1.0 / (g.voxelSize.z * g.voxelSize.z));
        p.omega = static_cast<float>(std::clamp(settings.sorOmega, 0.01, 1.99));
        p.nx = g.nx();
        p.ny = g.ny();
        p.nz = g.nz();
        p.color = color;
        for (int face = 0; face < 6; ++face) {
            p.openFaces[face] = settings.faceOpen(face) ? 1 : 0;
        }
        return p;
    }

    void step(double dt, StageTimes* stageTimes) {
        if (!available() || library == nil || !state.cellGrid.valid()) {
            return;
        }

        struct Job {
            double* target = nullptr;
            std::function<void(id<MTLCommandBuffer>)> encode;
        };
        std::vector<Job> jobs;
        jobs.reserve(12);

        const Grid& cells = state.cellGrid;
        const std::size_t cellCount = cells.sampleCount();
        const GridParams cellParams = gridParams(cells);
        const GridParams flameParams = gridParams(state.flame.grid);
        const DivParams divParams = [] (const Grid& g) {
            DivParams p{};
            p.invH[0] = static_cast<float>(1.0 / g.voxelSize.x);
            p.invH[1] = static_cast<float>(1.0 / g.voxelSize.y);
            p.invH[2] = static_cast<float>(1.0 / g.voxelSize.z);
            return p;
        }(cells);

        // -- sources -------------------------------------------------------
        if (sources.enabled && sources.radius > 0.0) {
            jobs.push_back({stageTimes != nullptr ? &stageTimes->sources : nullptr,
                            [this, cellParams, flameParams, dt](id<MTLCommandBuffer> cb) {
                SourceParams sp{};
                sp.center[0] = static_cast<float>(sources.center.x);
                sp.center[1] = static_cast<float>(sources.center.y);
                sp.center[2] = static_cast<float>(sources.center.z);
                sp.radius = static_cast<float>(sources.radius);
                sp.falloff = static_cast<float>(sources.falloff);
                sp.amount = sources.amount;
                sp.value[0] = static_cast<float>(sources.velocity.x * dt);
                sp.value[1] = static_cast<float>(sources.velocity.y * dt);
                sp.value[2] = static_cast<float>(sources.velocity.z * dt);

                id<MTLComputeCommandEncoder> enc = [cb computeCommandEncoder];
                // Flame and temperature only: density comes from burn(), as in
                // the plume graph.
                encodeScalarSource(enc, temperature, state.cellGrid, sp);
                barrier(enc);
                encodeScalarSource(enc, flame, state.flame.grid, sp);
                for (int axis = 0; axis < 3; ++axis) {
                    if (sp.value[axis] == 0.0f) {
                        continue;
                    }
                    // The kernel applies a scalar amount to its component; the
                    // axis is selected by the grid it writes, so move this
                    // axis's value into slot 0.
                    SourceParams axisParams = sp;
                    axisParams.value[0] = sp.value[axis];
                    barrier(enc);
                    encodeVelocitySource(
                        enc, velocity[static_cast<std::size_t>(axis)],
                        state.velocity.component(axis).grid, axisParams);
                }
                [enc endEncoding];
            }});
        }

        // -- dissipation / cooling ----------------------------------------
        jobs.push_back({stageTimes != nullptr ? &stageTimes->dissipation : nullptr,
                        [this, cellCount, cellParams, dt](id<MTLCommandBuffer> cb) {
            id<MTLComputeCommandEncoder> enc = [cb computeCommandEncoder];
            if (settings.densityDissipation > 0.0) {
                encodeScale(enc, density, cellCount,
                            static_cast<float>(
                                std::pow(std::max(0.0, 1.0 - settings.densityDissipation),
                                         dt)));
            }
            if (settings.temperatureDissipation > 0.0) {
                barrier(enc);
                encodeScale(enc, temperature, cellCount,
                            static_cast<float>(std::pow(
                                std::max(0.0, 1.0 - settings.temperatureDissipation),
                                dt)));
            }
            [enc endEncoding];
        }});

        jobs.push_back({stageTimes != nullptr ? &stageTimes->cooling : nullptr,
                        [this, cellCount, dt](id<MTLCommandBuffer> cb) {
            id<MTLComputeCommandEncoder> enc = [cb computeCommandEncoder];
            if (settings.temperatureCooling > 0.0) {
                encodeScale(enc, temperature, cellCount,
                            static_cast<float>(
                                std::pow(std::max(0.0, 1.0 - settings.temperatureCooling),
                                         dt)));
            }
            [enc endEncoding];
        }});

        // -- texture refresh ------------------------------------------------
        // Sources and dissipation write buffers directly, so refresh the sampled
        // textures once before the first sampling stage. Advection then keeps
        // its texture pairs in step with the buffer ping-pong.
        if (textureMode()) {
            jobs.push_back({stageTimes != nullptr ? &stageTimes->textureSync : nullptr,
                            [this](id<MTLCommandBuffer> cb) {
                id<MTLComputeCommandEncoder> enc = [cb computeCommandEncoder];
                encodeCopyTexture(enc, density, texDensity, state.density.grid);
                barrier(enc);
                encodeCopyTexture(enc, temperature, texTemperature,
                                  state.temperature.grid);
                barrier(enc);
                encodeCopyTexture(enc, goal, texGoal, state.goalDivergence.grid);
                barrier(enc);
                encodeCopyTexture(enc, flame, texFlame, state.flame.grid);
                for (int axis = 0; axis < 3; ++axis) {
                    barrier(enc);
                    encodeCopyTexture(
                        enc, velocity[static_cast<std::size_t>(axis)],
                        texVelocity[static_cast<std::size_t>(axis)],
                        state.velocity.component(axis).grid);
                }
                [enc endEncoding];
            }});
        }

        // -- advection -----------------------------------------------------
        jobs.push_back({stageTimes != nullptr ? &stageTimes->advectVelocity : nullptr,
                        [this, dt](id<MTLCommandBuffer> cb) {
            id<MTLComputePipelineState> pso =
                pipeline(textureMode() ? "advect_velocity_tex" : "advect_velocity");
            if (pso == nil) {
                return;
            }
            id<MTLComputeCommandEncoder> enc = [cb computeCommandEncoder];
            for (int axis = 0; axis < 3; ++axis) {
                const Grid& grid = state.velocity.component(axis).grid;
                GridParams cg = gridParams(grid);
                GridParams vgx = gridParams(state.velocity.x.grid);
                GridParams vgy = gridParams(state.velocity.y.grid);
                GridParams vgz = gridParams(state.velocity.z.grid);
                const float fdt = static_cast<float>(dt);
                [enc setComputePipelineState:pso];
                [enc setBuffer:velocity[static_cast<std::size_t>(axis)] offset:0 atIndex:0];
                [enc setBuffer:velocityScratch[static_cast<std::size_t>(axis)]
                       offset:0 atIndex:1];
                [enc setBuffer:velocity[0] offset:0 atIndex:2];
                [enc setBuffer:velocity[1] offset:0 atIndex:3];
                [enc setBuffer:velocity[2] offset:0 atIndex:4];
                [enc setBytes:&cg length:sizeof(cg) atIndex:5];
                [enc setBytes:&vgx length:sizeof(vgx) atIndex:6];
                [enc setBytes:&vgy length:sizeof(vgy) atIndex:7];
                [enc setBytes:&vgz length:sizeof(vgz) atIndex:8];
                [enc setBytes:&fdt length:sizeof(fdt) atIndex:9];
                if (textureMode()) {
                    [enc setTexture:texVelocity[static_cast<std::size_t>(axis)] atIndex:0];
                    [enc setTexture:texVelocityScratch[static_cast<std::size_t>(axis)] atIndex:1];
                    [enc setTexture:texVelocity[0] atIndex:2];
                    [enc setTexture:texVelocity[1] atIndex:3];
                    [enc setTexture:texVelocity[2] atIndex:4];
                    [enc setSamplerState:linearSampler atIndex:0];
                }
                dispatchGrid(enc, static_cast<NSUInteger>(grid.nx()),
                             static_cast<NSUInteger>(grid.ny()),
                             static_cast<NSUInteger>(grid.nz()));
                if (axis < 2) {
                    barrier(enc);
                }
            }
            [enc endEncoding];
            velocity.swap(velocityScratch);
            if (textureMode()) {
                texVelocity.swap(texVelocityScratch);
            }
        }});

        jobs.push_back({stageTimes != nullptr ? &stageTimes->advectScalars : nullptr,
                        [this, &cells, cellParams, dt](id<MTLCommandBuffer> cb) {
            id<MTLComputePipelineState> pso =
                pipeline(textureMode() ? "advect_scalars_tex" : "advect_scalars");
            if (pso == nil) {
                return;
            }
            GridParams vgx = gridParams(state.velocity.x.grid);
            GridParams vgy = gridParams(state.velocity.y.grid);
            GridParams vgz = gridParams(state.velocity.z.grid);
            const float fdt = static_cast<float>(dt);
            id<MTLComputeCommandEncoder> enc = [cb computeCommandEncoder];
            [enc setComputePipelineState:pso];
            [enc setBuffer:density offset:0 atIndex:0];
            [enc setBuffer:densityScratch offset:0 atIndex:1];
            [enc setBuffer:temperature offset:0 atIndex:2];
            [enc setBuffer:temperatureScratch offset:0 atIndex:3];
            [enc setBuffer:goal offset:0 atIndex:4];
            [enc setBuffer:goalScratch offset:0 atIndex:5];
            [enc setBuffer:velocity[0] offset:0 atIndex:6];
            [enc setBuffer:velocity[1] offset:0 atIndex:7];
            [enc setBuffer:velocity[2] offset:0 atIndex:8];
            [enc setBytes:&cellParams length:sizeof(cellParams) atIndex:9];
            [enc setBytes:&vgx length:sizeof(vgx) atIndex:10];
            [enc setBytes:&vgy length:sizeof(vgy) atIndex:11];
            [enc setBytes:&vgz length:sizeof(vgz) atIndex:12];
            [enc setBytes:&fdt length:sizeof(fdt) atIndex:13];
            if (textureMode()) {
                [enc setTexture:texDensity atIndex:0];
                [enc setTexture:texDensityScratch atIndex:1];
                [enc setTexture:texTemperature atIndex:2];
                [enc setTexture:texTemperatureScratch atIndex:3];
                [enc setTexture:texGoal atIndex:4];
                [enc setTexture:texGoalScratch atIndex:5];
                [enc setTexture:texVelocity[0] atIndex:6];
                [enc setTexture:texVelocity[1] atIndex:7];
                [enc setTexture:texVelocity[2] atIndex:8];
                [enc setSamplerState:linearSampler atIndex:0];
            }
            dispatchGrid(enc, static_cast<NSUInteger>(cells.nx()),
                         static_cast<NSUInteger>(cells.ny()),
                         static_cast<NSUInteger>(cells.nz()));
            [enc endEncoding];
            std::swap(density, densityScratch);
            std::swap(temperature, temperatureScratch);
            std::swap(goal, goalScratch);
            if (textureMode()) {
                std::swap(texDensity, texDensityScratch);
                std::swap(texTemperature, texTemperatureScratch);
                std::swap(texGoal, texGoalScratch);
            }
        }});

        jobs.push_back({stageTimes != nullptr ? &stageTimes->advectFlame : nullptr,
                        [this, &cells, flameParams, dt](id<MTLCommandBuffer> cb) {
            id<MTLComputePipelineState> pso =
                pipeline(textureMode() ? "advect_one_tex" : "advect_one");
            if (pso == nil) {
                return;
            }
            const Grid& grid = state.flame.grid;
            GridParams cg = gridParams(grid);
            GridParams vgx = gridParams(state.velocity.x.grid);
            GridParams vgy = gridParams(state.velocity.y.grid);
            GridParams vgz = gridParams(state.velocity.z.grid);
            const float fdt = static_cast<float>(dt);
            id<MTLComputeCommandEncoder> enc = [cb computeCommandEncoder];
            [enc setComputePipelineState:pso];
            [enc setBuffer:flame offset:0 atIndex:0];
            [enc setBuffer:flameScratch offset:0 atIndex:1];
            [enc setBuffer:velocity[0] offset:0 atIndex:2];
            [enc setBuffer:velocity[1] offset:0 atIndex:3];
            [enc setBuffer:velocity[2] offset:0 atIndex:4];
            [enc setBytes:&cg length:sizeof(cg) atIndex:5];
            [enc setBytes:&vgx length:sizeof(vgx) atIndex:6];
            [enc setBytes:&vgy length:sizeof(vgy) atIndex:7];
            [enc setBytes:&vgz length:sizeof(vgz) atIndex:8];
            [enc setBytes:&fdt length:sizeof(fdt) atIndex:9];
            if (textureMode()) {
                [enc setTexture:texFlame atIndex:0];
                [enc setTexture:texFlameScratch atIndex:1];
                [enc setTexture:texVelocity[0] atIndex:2];
                [enc setTexture:texVelocity[1] atIndex:3];
                [enc setTexture:texVelocity[2] atIndex:4];
                [enc setSamplerState:linearSampler atIndex:0];
            }
            dispatchGrid(enc, static_cast<NSUInteger>(grid.nx()),
                         static_cast<NSUInteger>(grid.ny()),
                         static_cast<NSUInteger>(grid.nz()));
            [enc endEncoding];
            std::swap(flame, flameScratch);
            if (textureMode()) {
                std::swap(texFlame, texFlameScratch);
            }
        }});

        // -- forces --------------------------------------------------------
        jobs.push_back({stageTimes != nullptr ? &stageTimes->buoyancy : nullptr,
                        [this, dt](id<MTLCommandBuffer> cb) {
            const Vec3 direction = normalized(settings.buoyancyDirection);
            if (lengthSquared(direction) <= 0.0 || settings.buoyancy == 0.0) {
                return;
            }
            id<MTLComputePipelineState> pso =
                pipeline(textureMode() ? "buoyancy_tex" : "buoyancy");
            if (pso == nil) {
                return;
            }
            const GridParams tg = gridParams(state.temperature.grid);
            id<MTLComputeCommandEncoder> enc = [cb computeCommandEncoder];
            for (int axis = 0; axis < 3; ++axis) {
                if (direction[axis] == 0.0) {
                    continue;
                }
                const Grid& grid = state.velocity.component(axis).grid;
                GridParams cg = gridParams(grid);
                BuoyancyParams bp{};
                bp.dt = static_cast<float>(dt);
                bp.buoyancy = static_cast<float>(settings.buoyancy);
                bp.ambient = static_cast<float>(settings.ambientTemperature);
                bp.direction = static_cast<float>(direction[axis]);
                bp.axis = axis;
                bp.last = grid.dimsAt(axis) - 1;
                [enc setComputePipelineState:pso];
                [enc setBuffer:velocity[static_cast<std::size_t>(axis)] offset:0 atIndex:0];
                [enc setBuffer:temperature offset:0 atIndex:1];
                [enc setBytes:&cg length:sizeof(cg) atIndex:2];
                [enc setBytes:&tg length:sizeof(tg) atIndex:3];
                [enc setBytes:&bp length:sizeof(bp) atIndex:4];
                if (textureMode()) {
                    [enc setTexture:texTemperature atIndex:0];
                    [enc setTexture:texVelocity[static_cast<std::size_t>(axis)] atIndex:1];
                    [enc setSamplerState:linearSampler atIndex:0];
                }
                dispatchGrid(enc, static_cast<NSUInteger>(grid.nx()),
                             static_cast<NSUInteger>(grid.ny()),
                             static_cast<NSUInteger>(grid.nz()));
                if (axis < 2) {
                    barrier(enc);
                }
            }
            [enc endEncoding];
        }});

        // -- projection ----------------------------------------------------
        jobs.push_back({stageTimes != nullptr ? &stageTimes->divergence : nullptr,
                        [this, &cells, cellParams, divParams](id<MTLCommandBuffer> cb) {
            id<MTLComputePipelineState> pso = pipeline("divergence");
            if (pso == nil) {
                return;
            }
            GridParams gx = gridParams(state.velocity.x.grid);
            GridParams gy = gridParams(state.velocity.y.grid);
            GridParams gz = gridParams(state.velocity.z.grid);
            id<MTLComputeCommandEncoder> enc = [cb computeCommandEncoder];
            [enc setComputePipelineState:pso];
            [enc setBuffer:divergence offset:0 atIndex:0];
            [enc setBuffer:velocity[0] offset:0 atIndex:1];
            [enc setBuffer:velocity[1] offset:0 atIndex:2];
            [enc setBuffer:velocity[2] offset:0 atIndex:3];
            [enc setBytes:&cellParams length:sizeof(cellParams) atIndex:4];
            [enc setBytes:&gx length:sizeof(gx) atIndex:5];
            [enc setBytes:&gy length:sizeof(gy) atIndex:6];
            [enc setBytes:&gz length:sizeof(gz) atIndex:7];
            [enc setBytes:&divParams length:sizeof(divParams) atIndex:8];
            dispatchGrid(enc, static_cast<NSUInteger>(cells.nx()),
                         static_cast<NSUInteger>(cells.ny()),
                         static_cast<NSUInteger>(cells.nz()));
            [enc endEncoding];
        }});

        jobs.push_back({stageTimes != nullptr ? &stageTimes->solve : nullptr,
                        [this, cellCount](id<MTLCommandBuffer> cb) {
            id<MTLComputePipelineState> rhsPso = pipeline("rhs_kernel");
            id<MTLComputePipelineState> projectPso = pipeline("project_rb");
            if (rhsPso == nil || projectPso == nil) {
                return;
            }
            const std::uint32_t samples = static_cast<std::uint32_t>(cellCount);
            id<MTLComputeCommandEncoder> enc = [cb computeCommandEncoder];
            [enc setComputePipelineState:rhsPso];
            [enc setBuffer:divergence offset:0 atIndex:0];
            [enc setBuffer:goal offset:0 atIndex:1];
            [enc setBuffer:rhs offset:0 atIndex:2];
            [enc setBytes:&samples length:sizeof(samples) atIndex:3];
            dispatchLinear(enc, static_cast<NSUInteger>(cellCount));

            if (!settings.anyOpen()) {
                barrier(enc);
                encodeMeanSubtract(enc, rhs, cellCount);
                barrier(enc);
                encodeMeanSubtract(enc, pressure, cellCount);
            }

            const int iterations = std::max(0, settings.projectionIterations);
            if (settings.solver == Solver::Jacobi) {
                id<MTLComputePipelineState> jacobiPso = pipeline("project_jacobi");
                if (jacobiPso != nil) {
                    for (int iteration = 0; iteration < iterations; ++iteration) {
                        barrier(enc);
                        SimParams sp = simParams(0);
                        [enc setComputePipelineState:jacobiPso];
                        [enc setBuffer:pressure offset:0 atIndex:0];
                        [enc setBuffer:pressureScratch offset:0 atIndex:1];
                        [enc setBuffer:rhs offset:0 atIndex:2];
                        [enc setBytes:&sp length:sizeof(sp) atIndex:3];
                        dispatchGrid(enc, static_cast<NSUInteger>(sp.nx),
                                     static_cast<NSUInteger>(sp.ny),
                                     static_cast<NSUInteger>(sp.nz));
                        std::swap(pressure, pressureScratch);
                    }
                }
            } else {
                for (int iteration = 0; iteration < iterations; ++iteration) {
                    for (int color = 0; color < 2; ++color) {
                        barrier(enc);
                        SimParams sp = simParams(color);
                        [enc setComputePipelineState:projectPso];
                        [enc setBuffer:pressure offset:0 atIndex:0];
                        [enc setBuffer:rhs offset:0 atIndex:1];
                        [enc setBytes:&sp length:sizeof(sp) atIndex:2];
                        dispatchGrid(enc, static_cast<NSUInteger>(sp.nx),
                                     static_cast<NSUInteger>(sp.ny),
                                     static_cast<NSUInteger>(sp.nz));
                    }
                }
            }
            [enc endEncoding];
        }});

        jobs.push_back({stageTimes != nullptr ? &stageTimes->gradient : nullptr,
                        [this](id<MTLCommandBuffer> cb) {
            id<MTLComputePipelineState> pso = pipeline("subtract_gradient");
            if (pso == nil) {
                return;
            }
            id<MTLComputeCommandEncoder> enc = [cb computeCommandEncoder];
            const Grid& pressureGrid = state.pressure.grid;
            for (int axis = 0; axis < 3; ++axis) {
                const Grid& grid = state.velocity.component(axis).grid;
                GridParams cg = gridParams(grid);
                GradientParams gp{};
                gp.axis = axis;
                gp.cells = state.cellGrid.dimsAt(axis);
                gp.pressureNx = pressureGrid.nx();
                gp.pressureNy = pressureGrid.ny();
                gp.inverseSpacing =
                    static_cast<float>(1.0 / state.cellGrid.voxelSize[axis]);
                [enc setComputePipelineState:pso];
                [enc setBuffer:velocity[static_cast<std::size_t>(axis)] offset:0 atIndex:0];
                [enc setBuffer:pressure offset:0 atIndex:1];
                [enc setBytes:&cg length:sizeof(cg) atIndex:2];
                [enc setBytes:&gp length:sizeof(gp) atIndex:3];
                dispatchGrid(enc, static_cast<NSUInteger>(grid.nx()),
                             static_cast<NSUInteger>(grid.ny()),
                             static_cast<NSUInteger>(grid.nz()));
                if (axis < 2) {
                    barrier(enc);
                }
            }
            [enc endEncoding];
        }});

        jobs.push_back({stageTimes != nullptr ? &stageTimes->boundary : nullptr,
                        [this, &cells, cellCount, cellParams, divParams](id<MTLCommandBuffer> cb) {
            id<MTLComputePipelineState> boundaryPso = pipeline("enforce_boundary");
            id<MTLComputePipelineState> divPso = pipeline("divergence");
            if (boundaryPso == nil || divPso == nil) {
                return;
            }
            id<MTLComputeCommandEncoder> enc = [cb computeCommandEncoder];
            for (int axis = 0; axis < 3; ++axis) {
                const Grid& grid = state.velocity.component(axis).grid;
                GridParams cg = gridParams(grid);
                BoundaryParams bp{};
                bp.axis = axis;
                bp.last = grid.dimsAt(axis) - 1;
                bp.openLow = settings.faceOpen(axis * 2) ? 1 : 0;
                bp.openHigh = settings.faceOpen(axis * 2 + 1) ? 1 : 0;
                [enc setComputePipelineState:boundaryPso];
                [enc setBuffer:velocity[static_cast<std::size_t>(axis)] offset:0 atIndex:0];
                [enc setBytes:&cg length:sizeof(cg) atIndex:1];
                [enc setBytes:&bp length:sizeof(bp) atIndex:2];
                dispatchGrid(enc, static_cast<NSUInteger>(grid.nx()),
                             static_cast<NSUInteger>(grid.ny()),
                             static_cast<NSUInteger>(grid.nz()));
                barrier(enc);
            }

            encodeFill(enc, goal, cellCount, 0.0f);
            barrier(enc);

            GridParams gx = gridParams(state.velocity.x.grid);
            GridParams gy = gridParams(state.velocity.y.grid);
            GridParams gz = gridParams(state.velocity.z.grid);
            [enc setComputePipelineState:divPso];
            [enc setBuffer:divergence offset:0 atIndex:0];
            [enc setBuffer:velocity[0] offset:0 atIndex:1];
            [enc setBuffer:velocity[1] offset:0 atIndex:2];
            [enc setBuffer:velocity[2] offset:0 atIndex:3];
            [enc setBytes:&cellParams length:sizeof(cellParams) atIndex:4];
            [enc setBytes:&gx length:sizeof(gx) atIndex:5];
            [enc setBytes:&gy length:sizeof(gy) atIndex:6];
            [enc setBytes:&gz length:sizeof(gz) atIndex:7];
            [enc setBytes:&divParams length:sizeof(divParams) atIndex:8];
            dispatchGrid(enc, static_cast<NSUInteger>(cells.nx()),
                         static_cast<NSUInteger>(cells.ny()),
                         static_cast<NSUInteger>(cells.nz()));
            [enc endEncoding];
        }});

        // -- burn ----------------------------------------------------------
        jobs.push_back({stageTimes != nullptr ? &stageTimes->burn : nullptr,
                        [this, &cells, flameParams, dt](id<MTLCommandBuffer> cb) {
            id<MTLComputePipelineState> pso = pipeline("burn");
            if (pso == nil) {
                return;
            }
            const double rate = burn.lifespan > 0.0 ? 1.0 / burn.lifespan : 0.0;
            const double control =
                std::max(0.0, static_cast<double>(burn.consumptionControl));
            const double effectiveRate = rate * control;
            BurnParams bp{};
            bp.dt = static_cast<float>(dt);
            bp.rate = static_cast<float>(effectiveRate);
            bp.control = static_cast<float>(control);
            bp.smokeMin = burn.smokeSourceMin;
            bp.smokeMax = burn.smokeSourceMax;
            bp.smokeAmount = burn.smokeAmount;
            bp.tempMin = burn.temperatureSourceMin;
            bp.tempMax = burn.temperatureSourceMax;
            bp.tempAmount = burn.temperatureAmount;
            bp.tempPull = static_cast<float>(burn.temperaturePullStrength);
            bp.expMin = burn.expansionSourceMin;
            bp.expMax = burn.expansionSourceMax;
            bp.expAmount = burn.expansionAmount;
            bp.emissionScale = static_cast<float>(burn.emissionScale);
            bp.consuming = (burn.consume && effectiveRate > 0.0) ? 1 : 0;
            bp.emitSmoke = burn.emitSmoke ? 1 : 0;
            bp.emitTemperature = burn.emitTemperature ? 1 : 0;
            bp.emitExpansion = burn.emitExpansion ? 1 : 0;

            id<MTLComputeCommandEncoder> enc = [cb computeCommandEncoder];
            [enc setComputePipelineState:pso];
            [enc setBuffer:flame offset:0 atIndex:0];
            [enc setBuffer:density offset:0 atIndex:1];
            [enc setBuffer:temperature offset:0 atIndex:2];
            [enc setBuffer:goal offset:0 atIndex:3];
            [enc setBytes:&bp length:sizeof(bp) atIndex:4];
            [enc setBytes:&flameParams length:sizeof(flameParams) atIndex:5];
            dispatchGrid(enc, static_cast<NSUInteger>(cells.nx()),
                         static_cast<NSUInteger>(cells.ny()),
                         static_cast<NSUInteger>(cells.nz()));
            [enc endEncoding];
        }});

        if (stageTimes == nullptr) {
            id<MTLCommandBuffer> cb = [queue commandBuffer];
            for (Job& job : jobs) {
                job.encode(cb);
            }
            [cb commit];
            [cb waitUntilCompleted];
            if (cb.status == MTLCommandBufferStatusError) {
                lastError = cb.error != nil ? cb.error.localizedDescription.UTF8String
                                            : "command buffer failed";
            }
            return;
        }

        stageTimes->serializedStages = true;
        stageTimes->gpuTimestamps = true;
        for (Job& job : jobs) {
            id<MTLCommandBuffer> cb = [queue commandBuffer];
            const auto start = Clock::now();
            job.encode(cb);
            [cb commit];
            [cb waitUntilCompleted];
            // Prefer the command buffer's own GPU timestamps: host elapsed time
            // here includes encoding, scheduling and the wait, which can be
            // several times the GPU work for a short stage. Fall back to host
            // time only if the timestamps are unavailable.
            double ms = elapsedMs(start);
            if (cb.GPUStartTime > 0.0 && cb.GPUEndTime > cb.GPUStartTime) {
                ms = (cb.GPUEndTime - cb.GPUStartTime) * 1000.0;
            }
            if (job.target != nullptr) {
                *job.target += ms;
            }
            if (cb.status == MTLCommandBufferStatusError) {
                lastError = cb.error != nil ? cb.error.localizedDescription.UTF8String
                                            : "command buffer failed";
            }
        }
    }
};

MetalSim::MetalSim() : m_impl(new Impl()) {}
MetalSim::~MetalSim() = default;

bool MetalSim::loadLibrary(const std::string& path, std::string* error) {
    NSError* nsError = nil;
    NSString* location = [NSString stringWithUTF8String:path.c_str()];
    NSURL* url = [NSURL fileURLWithPath:location];
    m_impl->library = [m_impl->device newLibraryWithURL:url error:&nsError];
    if (m_impl->library == nil) {
        m_impl->libraryLoaded = false;
        m_impl->lastError =
            std::string("cannot load ") + path + ": " +
            (nsError != nil ? nsError.localizedDescription.UTF8String : "unknown error");
        if (error != nullptr) {
            *error = m_impl->lastError;
        }
        return false;
    }
    m_impl->libraryLoaded = true;
    return true;
}

bool MetalSim::available() const { return m_impl->available(); }

bool MetalSim::supportsTextureFiltering() const {
    return m_impl->device != nil && m_impl->device.supports32BitFloatFiltering;
}

std::string MetalSim::deviceName() const {
    if (m_impl->device == nil) {
        return "none";
    }
    return m_impl->device.name.UTF8String;
}

std::string MetalSim::lastError() const { return m_impl->lastError; }

void MetalSim::configure(const Grid& cellGrid, const SimSettings& settings,
                         const BurnSettings& burn) {
    if (!m_impl->libraryLoaded) {
        m_impl->lastError = "MetalSim::configure before loadLibrary";
        return;
    }
    m_impl->configure(cellGrid, settings, burn);
}

void MetalSim::reset() { m_impl->reset(); }

void MetalSim::setSources(const SourceSettings& sources) { m_impl->sources = sources; }

void MetalSim::step(double dt, StageTimes* stages) { m_impl->step(dt, stages); }

void MetalSim::sync() { m_impl->sync(); }

SimState& MetalSim::state() { return m_impl->state; }

const SimState& MetalSim::state() const { return m_impl->state; }

double MetalSim::divergenceRms() {
    m_impl->sync();
    const SimState& state = m_impl->state;
    if (!state.cellGrid.valid()) {
        return 0.0;
    }
    const Grid& g = state.cellGrid;
    const VectorField& v = state.velocity;
    const double invHx = 1.0 / g.voxelSize.x;
    const double invHy = 1.0 / g.voxelSize.y;
    const double invHz = 1.0 / g.voxelSize.z;
    double sum = 0.0;
    for (int k = 0; k < g.nz(); ++k) {
        for (int j = 0; j < g.ny(); ++j) {
            for (int i = 0; i < g.nx(); ++i) {
                const double dvx = (v.x.voxel(i + 1, j, k) - v.x.voxel(i, j, k)) * invHx;
                const double dvy = (v.y.voxel(i, j + 1, k) - v.y.voxel(i, j, k)) * invHy;
                const double dvz = (v.z.voxel(i, j, k + 1) - v.z.voxel(i, j, k)) * invHz;
                const double d = dvx + dvy + dvz;
                sum += d * d;
            }
        }
    }
    return std::sqrt(sum / static_cast<double>(g.sampleCount()));
}

double MetalSim::pressureResidual() {
    m_impl->sync();
    const SimState& state = m_impl->state;
    const std::size_t count = state.cellGrid.sampleCount();
    if (count == 0 || m_impl->rhs == nil) {
        return -1.0;
    }
    std::vector<float> rhs(count, 0.0f);
    const std::size_t bytes =
        std::min<std::size_t>(count * sizeof(float), m_impl->rhs.length);
    std::memcpy(rhs.data(), m_impl->rhs.contents, bytes);
    return relativePressureResidual(state.cellGrid, m_impl->settings,
                                    state.pressure.values.data(), rhs.data());
}

std::uint64_t MetalSim::hash() {
    m_impl->sync();
    return hashState(m_impl->state);
}

} // namespace simbench
