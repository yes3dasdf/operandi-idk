// simbench — Metal dense smoke kernels (G0).
//
// One kernel per stage. All arrays are fp32, x-fastest, and the MAC velocity
// components keep their own staggered grids, exactly like the CPU oracle in
// sim_cpu.cpp. Sampling is manual trilinear with zero outside the grid so the
// result is comparable to the CPU within float tolerance; the hardware-texture
// path is measured separately in G1.
#include <metal_stdlib>
using namespace metal;

struct GridParams {
    float origin[3];
    float voxel[3];
    float inverseVoxel[3];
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
    int openFaces[6];  // 0 closed, 1 open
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

struct CopyParams {
    int dims[3];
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

// ---------------------------------------------------------------------------
// Helpers
// ---------------------------------------------------------------------------

inline size_t index3(int i, int j, int k, int nx, int ny) {
    return static_cast<size_t>(i) +
           static_cast<size_t>(nx) *
               (static_cast<size_t>(j) + static_cast<size_t>(ny) * static_cast<size_t>(k));
}

inline float3 position_of(constant GridParams& g, int i, int j, int k) {
    return float3(g.origin[0] + static_cast<float>(i) * g.voxel[0],
                  g.origin[1] + static_cast<float>(j) * g.voxel[1],
                  g.origin[2] + static_cast<float>(k) * g.voxel[2]);
}

inline float corner(device const float* field, int i, int j, int k, int nx, int ny,
                    int nz) {
    if (i < 0 || j < 0 || k < 0 || i >= nx || j >= ny || k >= nz) {
        return 0.0f;
    }
    return field[index3(i, j, k, nx, ny)];
}

/// Manual trilinear sample; zero outside the grid (BorderMode::Constant with a
/// zero border, which is the only mode the bench samples with).
inline float sample_field(device const float* field, constant GridParams& g,
                          float3 p) {
    const float3 c = float3((p.x - g.origin[0]) * g.inverseVoxel[0],
                            (p.y - g.origin[1]) * g.inverseVoxel[1],
                            (p.z - g.origin[2]) * g.inverseVoxel[2]);
    const int i0 = static_cast<int>(floor(c.x));
    const int j0 = static_cast<int>(floor(c.y));
    const int k0 = static_cast<int>(floor(c.z));
    const float fx = c.x - static_cast<float>(i0);
    const float fy = c.y - static_cast<float>(j0);
    const float fz = c.z - static_cast<float>(k0);

    const int nx = g.dims[0];
    const int ny = g.dims[1];
    const int nz = g.dims[2];

    if (i0 >= 0 && j0 >= 0 && k0 >= 0 && i0 + 1 < nx && j0 + 1 < ny && k0 + 1 < nz) {
        const size_t sx = 1;
        const size_t sy = static_cast<size_t>(nx);
        const size_t sz = sy * static_cast<size_t>(ny);
        const size_t base = static_cast<size_t>(i0) +
                            sy * static_cast<size_t>(j0) +
                            sz * static_cast<size_t>(k0);
        const float v000 = field[base];
        const float v100 = field[base + sx];
        const float v010 = field[base + sy];
        const float v110 = field[base + sy + sx];
        const float v001 = field[base + sz];
        const float v101 = field[base + sz + sx];
        const float v011 = field[base + sz + sy];
        const float v111 = field[base + sz + sy + sx];
        const float w000 = (1.0f - fx) * (1.0f - fy) * (1.0f - fz);
        const float w100 = fx * (1.0f - fy) * (1.0f - fz);
        const float w010 = (1.0f - fx) * fy * (1.0f - fz);
        const float w110 = fx * fy * (1.0f - fz);
        const float w001 = (1.0f - fx) * (1.0f - fy) * fz;
        const float w101 = fx * (1.0f - fy) * fz;
        const float w011 = (1.0f - fx) * fy * fz;
        const float w111 = fx * fy * fz;
        return w000 * v000 + w100 * v100 + w010 * v010 + w110 * v110 +
               w001 * v001 + w101 * v101 + w011 * v011 + w111 * v111;
    }

    const float w000 = (1.0f - fx) * (1.0f - fy) * (1.0f - fz);
    const float w100 = fx * (1.0f - fy) * (1.0f - fz);
    const float w010 = (1.0f - fx) * fy * (1.0f - fz);
    const float w110 = fx * fy * (1.0f - fz);
    const float w001 = (1.0f - fx) * (1.0f - fy) * fz;
    const float w101 = fx * (1.0f - fy) * fz;
    const float w011 = (1.0f - fx) * fy * fz;
    const float w111 = fx * fy * fz;
    return w000 * corner(field, i0, j0, k0, nx, ny, nz) +
           w100 * corner(field, i0 + 1, j0, k0, nx, ny, nz) +
           w010 * corner(field, i0, j0 + 1, k0, nx, ny, nz) +
           w110 * corner(field, i0 + 1, j0 + 1, k0, nx, ny, nz) +
           w001 * corner(field, i0, j0, k0 + 1, nx, ny, nz) +
           w101 * corner(field, i0 + 1, j0, k0 + 1, nx, ny, nz) +
           w011 * corner(field, i0, j0 + 1, k0 + 1, nx, ny, nz) +
           w111 * corner(field, i0 + 1, j0 + 1, k0 + 1, nx, ny, nz);
}

inline float3 sample_velocity(device const float* vx, device const float* vy,
                              device const float* vz, constant GridParams& gx,
                              constant GridParams& gy, constant GridParams& gz,
                              float3 p) {
    return float3(sample_field(vx, gx, p), sample_field(vy, gy, p),
                  sample_field(vz, gz, p));
}

/// Hardware trilinear sample. Texture coordinates are voxel centres
/// ((i+0.5)/n), with clamp-to-edge addressing; the manual buffer path uses a
/// zero border instead, so only samples near a face can differ.
inline float sample_texture(texture3d<float> tex, sampler s,
                            constant GridParams& g, float3 p) {
    const float3 c = float3((p.x - g.origin[0]) * g.inverseVoxel[0],
                            (p.y - g.origin[1]) * g.inverseVoxel[1],
                            (p.z - g.origin[2]) * g.inverseVoxel[2]);
    const float3 dims = float3(static_cast<float>(g.dims[0]),
                               static_cast<float>(g.dims[1]),
                               static_cast<float>(g.dims[2]));
    return tex.sample(s, (c + 0.5f) / dims).x;
}

inline float3 sample_velocity_texture(texture3d<float> vx, texture3d<float> vy,
                                      texture3d<float> vz, sampler s,
                                      constant GridParams& gx,
                                      constant GridParams& gy,
                                      constant GridParams& gz, float3 p) {
    return float3(sample_texture(vx, s, gx, p), sample_texture(vy, s, gy, p),
                  sample_texture(vz, s, gz, p));
}

inline bool inside(constant GridParams& g, uint3 gid) {
    return gid.x < static_cast<uint>(g.dims[0]) &&
           gid.y < static_cast<uint>(g.dims[1]) &&
           gid.z < static_cast<uint>(g.dims[2]);
}

// ---------------------------------------------------------------------------
// Sources
// ---------------------------------------------------------------------------

kernel void source_scalar(device float* field [[buffer(0)]],
                          constant GridParams& g [[buffer(1)]],
                          constant SourceParams& sp [[buffer(2)]],
                          uint3 gid [[thread_position_in_grid]]) {
    if (!inside(g, gid)) {
        return;
    }
    const int i = static_cast<int>(gid.x);
    const int j = static_cast<int>(gid.y);
    const int k = static_cast<int>(gid.z);
    const float3 p = position_of(g, i, j, k);
    const float3 d = p - float3(sp.center[0], sp.center[1], sp.center[2]);
    const float d2 = dot(d, d);
    if (d2 > sp.radius * sp.radius) {
        return;
    }
    float weight = 1.0f;
    if (sp.falloff > 0.0f) {
        weight = 1.0f - clamp(sqrt(d2) / sp.radius, 0.0f, 1.0f) *
                             clamp(sp.falloff, 0.0f, 1.0f);
    }
    field[index3(i, j, k, g.dims[0], g.dims[1])] = sp.amount * weight;
}

kernel void source_velocity(device float* field [[buffer(0)]],
                            constant GridParams& g [[buffer(1)]],
                            constant SourceParams& sp [[buffer(2)]],
                            uint3 gid [[thread_position_in_grid]]) {
    if (!inside(g, gid)) {
        return;
    }
    const int i = static_cast<int>(gid.x);
    const int j = static_cast<int>(gid.y);
    const int k = static_cast<int>(gid.z);
    const float3 p = position_of(g, i, j, k);
    const float3 d = p - float3(sp.center[0], sp.center[1], sp.center[2]);
    const float d2 = dot(d, d);
    if (d2 > sp.radius * sp.radius) {
        return;
    }
    float weight = 1.0f;
    if (sp.falloff > 0.0f) {
        weight = 1.0f - clamp(sqrt(d2) / sp.radius, 0.0f, 1.0f) *
                             clamp(sp.falloff, 0.0f, 1.0f);
    }
    const size_t index = index3(i, j, k, g.dims[0], g.dims[1]);
    field[index] += sp.value[0] * weight;
}

// ---------------------------------------------------------------------------
// Simple per-field operations
// ---------------------------------------------------------------------------

kernel void scale_field(device float* field [[buffer(0)]],
                        constant float& factor [[buffer(1)]],
                        constant uint& count [[buffer(2)]],
                        uint gid [[thread_position_in_grid]]) {
    if (gid < count) {
        field[gid] = field[gid] * factor;
    }
}

kernel void fill_field(device float* field [[buffer(0)]],
                       constant float& value [[buffer(1)]],
                       constant uint& count [[buffer(2)]],
                       uint gid [[thread_position_in_grid]]) {
    if (gid < count) {
        field[gid] = value;
    }
}

kernel void rhs_kernel(device const float* divergence [[buffer(0)]],
                       device const float* goal [[buffer(1)]],
                       device float* out [[buffer(2)]],
                       constant uint& count [[buffer(3)]],
                       uint gid [[thread_position_in_grid]]) {
    if (gid < count) {
        out[gid] = divergence[gid] - goal[gid];
    }
}

// Closed boxes need a mean-free RHS. One threadgroup reduces the sum, then
// subtracts the mean in place. Only used when every face is closed.
kernel void mean_subtract(device float* rhs [[buffer(0)]],
                          constant uint& count [[buffer(1)]],
                          uint tid [[thread_position_in_threadgroup]],
                          uint groupSize [[threads_per_threadgroup]]) {
    threadgroup float partial[256];
    float sum = 0.0f;
    for (uint i = tid; i < count; i += groupSize) {
        sum += rhs[i];
    }
    partial[tid] = sum;
    threadgroup_barrier(mem_flags::mem_threadgroup);
    for (uint stride = groupSize / 2; stride > 0; stride >>= 1) {
        if (tid < stride) {
            partial[tid] += partial[tid + stride];
        }
        threadgroup_barrier(mem_flags::mem_threadgroup);
    }
    if (tid == 0) {
        const float mean = partial[0] / static_cast<float>(count);
        for (uint i = 0; i < count; ++i) {
            rhs[i] -= mean;
        }
    }
}

// ---------------------------------------------------------------------------
// Advection
// ---------------------------------------------------------------------------

kernel void advect_velocity(device const float* src [[buffer(0)]],
                            device float* dst [[buffer(1)]],
                            device const float* vx [[buffer(2)]],
                            device const float* vy [[buffer(3)]],
                            device const float* vz [[buffer(4)]],
                            constant GridParams& cg [[buffer(5)]],
                            constant GridParams& vgx [[buffer(6)]],
                            constant GridParams& vgy [[buffer(7)]],
                            constant GridParams& vgz [[buffer(8)]],
                            constant float& dt [[buffer(9)]],
                            uint3 gid [[thread_position_in_grid]]) {
    if (!inside(cg, gid)) {
        return;
    }
    const int i = static_cast<int>(gid.x);
    const int j = static_cast<int>(gid.y);
    const int k = static_cast<int>(gid.z);
    const float3 p = position_of(cg, i, j, k);
    const float3 v = sample_velocity(vx, vy, vz, vgx, vgy, vgz, p);
    const float3 traced = p - v * dt;
    dst[index3(i, j, k, cg.dims[0], cg.dims[1])] = sample_field(src, cg, traced);
}

kernel void advect_scalars(device const float* densitySrc [[buffer(0)]],
                           device float* densityDst [[buffer(1)]],
                           device const float* tempSrc [[buffer(2)]],
                           device float* tempDst [[buffer(3)]],
                           device const float* goalSrc [[buffer(4)]],
                           device float* goalDst [[buffer(5)]],
                           device const float* vx [[buffer(6)]],
                           device const float* vy [[buffer(7)]],
                           device const float* vz [[buffer(8)]],
                           constant GridParams& cg [[buffer(9)]],
                           constant GridParams& vgx [[buffer(10)]],
                           constant GridParams& vgy [[buffer(11)]],
                           constant GridParams& vgz [[buffer(12)]],
                           constant float& dt [[buffer(13)]],
                           uint3 gid [[thread_position_in_grid]]) {
    if (!inside(cg, gid)) {
        return;
    }
    const int i = static_cast<int>(gid.x);
    const int j = static_cast<int>(gid.y);
    const int k = static_cast<int>(gid.z);
    const float3 p = position_of(cg, i, j, k);
    const float3 v = sample_velocity(vx, vy, vz, vgx, vgy, vgz, p);
    const float3 traced = p - v * dt;
    const size_t index = index3(i, j, k, cg.dims[0], cg.dims[1]);
    densityDst[index] = sample_field(densitySrc, cg, traced);
    tempDst[index] = sample_field(tempSrc, cg, traced);
    goalDst[index] = sample_field(goalSrc, cg, traced);
}

kernel void advect_one(device const float* src [[buffer(0)]],
                       device float* dst [[buffer(1)]],
                       device const float* vx [[buffer(2)]],
                       device const float* vy [[buffer(3)]],
                       device const float* vz [[buffer(4)]],
                       constant GridParams& cg [[buffer(5)]],
                       constant GridParams& vgx [[buffer(6)]],
                       constant GridParams& vgy [[buffer(7)]],
                       constant GridParams& vgz [[buffer(8)]],
                       constant float& dt [[buffer(9)]],
                       uint3 gid [[thread_position_in_grid]]) {
    if (!inside(cg, gid)) {
        return;
    }
    const int i = static_cast<int>(gid.x);
    const int j = static_cast<int>(gid.y);
    const int k = static_cast<int>(gid.z);
    const float3 p = position_of(cg, i, j, k);
    const float3 v = sample_velocity(vx, vy, vz, vgx, vgy, vgz, p);
    const float3 traced = p - v * dt;
    dst[index3(i, j, k, cg.dims[0], cg.dims[1])] = sample_field(src, cg, traced);
}

// ---------------------------------------------------------------------------
// Forces and projection
// ---------------------------------------------------------------------------

kernel void buoyancy(device float* component [[buffer(0)]],
                     device const float* temperature [[buffer(1)]],
                     constant GridParams& cg [[buffer(2)]],
                     constant GridParams& tg [[buffer(3)]],
                     constant BuoyancyParams& bp [[buffer(4)]],
                     uint3 gid [[thread_position_in_grid]]) {
    if (!inside(cg, gid)) {
        return;
    }
    const int i = static_cast<int>(gid.x);
    const int j = static_cast<int>(gid.y);
    const int k = static_cast<int>(gid.z);
    const int coordinate = bp.axis == 0 ? i : (bp.axis == 1 ? j : k);
    if (coordinate <= 0 || coordinate >= bp.last) {
        return;
    }
    const float3 p = position_of(cg, i, j, k);
    const float excess = sample_field(temperature, tg, p) - bp.ambient;
    const size_t index = index3(i, j, k, cg.dims[0], cg.dims[1]);
    component[index] += excess * bp.buoyancy * bp.dt * bp.direction;
}

kernel void divergence(device float* out [[buffer(0)]],
                       device const float* vx [[buffer(1)]],
                       device const float* vy [[buffer(2)]],
                       device const float* vz [[buffer(3)]],
                       constant GridParams& cg [[buffer(4)]],
                       constant GridParams& gx [[buffer(5)]],
                       constant GridParams& gy [[buffer(6)]],
                       constant GridParams& gz [[buffer(7)]],
                       constant DivParams& dp [[buffer(8)]],
                       uint3 gid [[thread_position_in_grid]]) {
    if (!inside(cg, gid)) {
        return;
    }
    const int i = static_cast<int>(gid.x);
    const int j = static_cast<int>(gid.y);
    const int k = static_cast<int>(gid.z);
    const size_t ix = index3(i, j, k, gx.dims[0], gx.dims[1]);
    const size_t iy = index3(i, j, k, gy.dims[0], gy.dims[1]);
    const size_t iz = index3(i, j, k, gz.dims[0], gz.dims[1]);
    const float dvx = (vx[ix + 1] - vx[ix]) * dp.invH[0];
    const float dvy = (vy[iy + static_cast<size_t>(gy.dims[0])] - vy[iy]) * dp.invH[1];
    const float dvz = (vz[iz + static_cast<size_t>(gz.dims[0]) *
                                  static_cast<size_t>(gz.dims[1])] -
                       vz[iz]) *
                      dp.invH[2];
    out[index3(i, j, k, cg.dims[0], cg.dims[1])] = dvx + dvy + dvz;
}

kernel void project_rb(device float* pressure [[buffer(0)]],
                       device const float* rhs [[buffer(1)]],
                       constant SimParams& sp [[buffer(2)]],
                       uint3 gid [[thread_position_in_grid]]) {
    const int i = static_cast<int>(gid.x);
    const int j = static_cast<int>(gid.y);
    const int k = static_cast<int>(gid.z);
    if (i >= sp.nx || j >= sp.ny || k >= sp.nz) {
        return;
    }
    if (((i + j + k) & 1) != sp.color) {
        return;
    }
    const int nx = sp.nx;
    const int ny = sp.ny;
    const size_t rowStride = static_cast<size_t>(nx);
    const size_t sliceStride = rowStride * static_cast<size_t>(ny);
    const size_t index = index3(i, j, k, nx, ny);

    float neighborSum = 0.0f;
    float diagonal = 0.0f;
    if (i > 0) {
        neighborSum += pressure[index - 1] * sp.invHx2;
        diagonal += sp.invHx2;
    } else if (sp.openFaces[0] != 0) {
        diagonal += sp.invHx2;
    }
    if (i + 1 < nx) {
        neighborSum += pressure[index + 1] * sp.invHx2;
        diagonal += sp.invHx2;
    } else if (sp.openFaces[1] != 0) {
        diagonal += sp.invHx2;
    }
    if (j > 0) {
        neighborSum += pressure[index - rowStride] * sp.invHy2;
        diagonal += sp.invHy2;
    } else if (sp.openFaces[2] != 0) {
        diagonal += sp.invHy2;
    }
    if (j + 1 < ny) {
        neighborSum += pressure[index + rowStride] * sp.invHy2;
        diagonal += sp.invHy2;
    } else if (sp.openFaces[3] != 0) {
        diagonal += sp.invHy2;
    }
    if (k > 0) {
        neighborSum += pressure[index - sliceStride] * sp.invHz2;
        diagonal += sp.invHz2;
    } else if (sp.openFaces[4] != 0) {
        diagonal += sp.invHz2;
    }
    if (k + 1 < sp.nz) {
        neighborSum += pressure[index + sliceStride] * sp.invHz2;
        diagonal += sp.invHz2;
    } else if (sp.openFaces[5] != 0) {
        diagonal += sp.invHz2;
    }

    const float target = diagonal > 0.0f ? (neighborSum - rhs[index]) / diagonal : 0.0f;
    pressure[index] += sp.omega * (target - pressure[index]);
}

// Weighted Jacobi: every cell reads only the previous iteration, so it needs a
// second pressure buffer and more sweeps than red-black SOR, but each sweep is
// one dispatch instead of two and has no colour branch.
kernel void project_jacobi(device const float* pressure [[buffer(0)]],
                           device float* out [[buffer(1)]],
                           device const float* rhs [[buffer(2)]],
                           constant SimParams& sp [[buffer(3)]],
                           uint3 gid [[thread_position_in_grid]]) {
    const int i = static_cast<int>(gid.x);
    const int j = static_cast<int>(gid.y);
    const int k = static_cast<int>(gid.z);
    if (i >= sp.nx || j >= sp.ny || k >= sp.nz) {
        return;
    }
    const int nx = sp.nx;
    const int ny = sp.ny;
    const size_t rowStride = static_cast<size_t>(nx);
    const size_t sliceStride = rowStride * static_cast<size_t>(ny);
    const size_t index = index3(i, j, k, nx, ny);

    float neighborSum = 0.0f;
    float diagonal = 0.0f;
    if (i > 0) {
        neighborSum += pressure[index - 1] * sp.invHx2;
        diagonal += sp.invHx2;
    } else if (sp.openFaces[0] != 0) {
        diagonal += sp.invHx2;
    }
    if (i + 1 < nx) {
        neighborSum += pressure[index + 1] * sp.invHx2;
        diagonal += sp.invHx2;
    } else if (sp.openFaces[1] != 0) {
        diagonal += sp.invHx2;
    }
    if (j > 0) {
        neighborSum += pressure[index - rowStride] * sp.invHy2;
        diagonal += sp.invHy2;
    } else if (sp.openFaces[2] != 0) {
        diagonal += sp.invHy2;
    }
    if (j + 1 < ny) {
        neighborSum += pressure[index + rowStride] * sp.invHy2;
        diagonal += sp.invHy2;
    } else if (sp.openFaces[3] != 0) {
        diagonal += sp.invHy2;
    }
    if (k > 0) {
        neighborSum += pressure[index - sliceStride] * sp.invHz2;
        diagonal += sp.invHz2;
    } else if (sp.openFaces[4] != 0) {
        diagonal += sp.invHz2;
    }
    if (k + 1 < sp.nz) {
        neighborSum += pressure[index + sliceStride] * sp.invHz2;
        diagonal += sp.invHz2;
    } else if (sp.openFaces[5] != 0) {
        diagonal += sp.invHz2;
    }
    const float target = diagonal > 0.0f ? (neighborSum - rhs[index]) / diagonal : 0.0f;
    const float previous = pressure[index];
    out[index] = previous + sp.omega * (target - previous);
}

kernel void subtract_gradient(device float* component [[buffer(0)]],
                              device const float* pressure [[buffer(1)]],
                              constant GridParams& cg [[buffer(2)]],
                              constant GradientParams& gp [[buffer(3)]],
                              uint3 gid [[thread_position_in_grid]]) {
    if (!inside(cg, gid)) {
        return;
    }
    const int i = static_cast<int>(gid.x);
    const int j = static_cast<int>(gid.y);
    const int k = static_cast<int>(gid.z);
    const int face = gp.axis == 0 ? i : (gp.axis == 1 ? j : k);
    if (face <= 0 || face >= gp.cells) {
        return;
    }
    int li = i;
    int lj = j;
    int lk = k;
    int ri = i;
    int rj = j;
    int rk = k;
    if (gp.axis == 0) {
        li = face - 1;
        ri = face;
    } else if (gp.axis == 1) {
        lj = face - 1;
        rj = face;
    } else {
        lk = face - 1;
        rk = face;
    }
    const size_t left = index3(li, lj, lk, gp.pressureNx, gp.pressureNy);
    const size_t right = index3(ri, rj, rk, gp.pressureNx, gp.pressureNy);
    const size_t index = index3(i, j, k, cg.dims[0], cg.dims[1]);
    component[index] -= (pressure[right] - pressure[left]) * gp.inverseSpacing;
}

kernel void enforce_boundary(device float* component [[buffer(0)]],
                             constant GridParams& cg [[buffer(1)]],
                             constant BoundaryParams& bp [[buffer(2)]],
                             uint3 gid [[thread_position_in_grid]]) {
    if (!inside(cg, gid)) {
        return;
    }
    const int i = static_cast<int>(gid.x);
    const int j = static_cast<int>(gid.y);
    const int k = static_cast<int>(gid.z);
    const int coordinate = bp.axis == 0 ? i : (bp.axis == 1 ? j : k);
    if (coordinate != 0 && coordinate != bp.last) {
        return;
    }
    const bool open = coordinate == 0 ? bp.openLow != 0 : bp.openHigh != 0;
    const int neighbour = coordinate == 0 ? 1 : bp.last - 1;
    const int ni = bp.axis == 0 ? neighbour : i;
    const int nj = bp.axis == 1 ? neighbour : j;
    const int nk = bp.axis == 2 ? neighbour : k;
    const size_t index = index3(i, j, k, cg.dims[0], cg.dims[1]);
    const size_t neighbourIndex = index3(ni, nj, nk, cg.dims[0], cg.dims[1]);
    component[index] = open ? component[neighbourIndex] : 0.0f;
}

// ---------------------------------------------------------------------------
// Burn (pyro wrapper)
// ---------------------------------------------------------------------------

inline float fit_range(float value, float low, float high) {
    if (high == low) {
        return value < high ? 0.0f : 1.0f;
    }
    return clamp((value - low) / (high - low), 0.0f, 1.0f);
}

kernel void burn(device float* flame [[buffer(0)]],
                 device float* density [[buffer(1)]],
                 device float* temperature [[buffer(2)]],
                 device float* goal [[buffer(3)]],
                 constant BurnParams& bp [[buffer(4)]],
                 constant GridParams& cg [[buffer(5)]],
                 uint3 gid [[thread_position_in_grid]]) {
    if (!inside(cg, gid)) {
        return;
    }
    const int i = static_cast<int>(gid.x);
    const int j = static_cast<int>(gid.y);
    const int k = static_cast<int>(gid.z);
    const size_t index = index3(i, j, k, cg.dims[0], cg.dims[1]);

    const float source = flame[index];
    float remaining = source;
    float timeModifier = 1.0f;
    if (bp.consuming != 0) {
        const float decay = min(source, bp.rate * bp.dt);
        remaining = max(0.0f, source - decay);
        timeModifier = bp.rate > 0.0f ? decay / (bp.rate * bp.dt) : 0.0f;
    }
    flame[index] = remaining;

    if (bp.emitSmoke != 0) {
        float smokeRate = fit_range(remaining, bp.smokeMin, bp.smokeMax) * bp.smokeAmount;
        if (bp.consuming != 0) {
            smokeRate *= timeModifier;
        }
        density[index] = max(density[index], smokeRate);
    }

    if (bp.emitTemperature != 0) {
        const float target =
            fit_range(remaining, bp.tempMin, bp.tempMax) * bp.tempAmount;
        if (temperature[index] < target) {
            const float blend = exp(-bp.tempPull * bp.dt);
            temperature[index] =
                max(0.0f, target + (temperature[index] - target) * blend);
        }
    }

    if (bp.emitExpansion != 0) {
        float expansion =
            fit_range(remaining, bp.expMin, bp.expMax) * bp.expAmount;
        if (bp.consuming != 0) {
            expansion *= timeModifier;
        }
        goal[index] += expansion;
    }
}


// ---------------------------------------------------------------------------
// G1 — hardware texture sampling
// ---------------------------------------------------------------------------

/// Refresh the sampled textures from their authoritative buffers once per
/// frame (after sources/dissipation/cooling). Advection then writes both the
/// buffer and its texture, so later stages in the same frame see fresh data.
kernel void copy_buffer_to_texture(device const float* src [[buffer(0)]],
                                   texture3d<float, access::write> dst [[texture(0)]],
                                   constant CopyParams& cp [[buffer(1)]],
                                   uint3 gid [[thread_position_in_grid]]) {
    if (gid.x >= static_cast<uint>(cp.dims[0]) ||
        gid.y >= static_cast<uint>(cp.dims[1]) ||
        gid.z >= static_cast<uint>(cp.dims[2])) {
        return;
    }
    dst.write(src[index3(static_cast<int>(gid.x), static_cast<int>(gid.y),
                         static_cast<int>(gid.z), cp.dims[0], cp.dims[1])], gid);
}

kernel void advect_velocity_tex(device const float* src [[buffer(0)]],
                                device float* dst [[buffer(1)]],
                                device const float* vx [[buffer(2)]],
                                device const float* vy [[buffer(3)]],
                                device const float* vz [[buffer(4)]],
                                constant GridParams& cg [[buffer(5)]],
                                constant GridParams& vgx [[buffer(6)]],
                                constant GridParams& vgy [[buffer(7)]],
                                constant GridParams& vgz [[buffer(8)]],
                                constant float& dt [[buffer(9)]],
                                texture3d<float> srcTex [[texture(0)]],
                                texture3d<float, access::write> dstTex [[texture(1)]],
                                texture3d<float> vxTex [[texture(2)]],
                                texture3d<float> vyTex [[texture(3)]],
                                texture3d<float> vzTex [[texture(4)]],
                                sampler s [[sampler(0)]],
                                uint3 gid [[thread_position_in_grid]]) {
    if (!inside(cg, gid)) {
        return;
    }
    const int i = static_cast<int>(gid.x);
    const int j = static_cast<int>(gid.y);
    const int k = static_cast<int>(gid.z);
    const float3 p = position_of(cg, i, j, k);
    const float3 v = sample_velocity_texture(vxTex, vyTex, vzTex, s, vgx, vgy, vgz, p);
    const float value = sample_texture(srcTex, s, cg, p - v * dt);
    dst[index3(i, j, k, cg.dims[0], cg.dims[1])] = value;
    dstTex.write(value, gid);
}

kernel void advect_scalars_tex(device const float* densitySrc [[buffer(0)]],
                               device float* densityDst [[buffer(1)]],
                               device const float* tempSrc [[buffer(2)]],
                               device float* tempDst [[buffer(3)]],
                               device const float* goalSrc [[buffer(4)]],
                               device float* goalDst [[buffer(5)]],
                               device const float* vx [[buffer(6)]],
                               device const float* vy [[buffer(7)]],
                               device const float* vz [[buffer(8)]],
                               constant GridParams& cg [[buffer(9)]],
                               constant GridParams& vgx [[buffer(10)]],
                               constant GridParams& vgy [[buffer(11)]],
                               constant GridParams& vgz [[buffer(12)]],
                               constant float& dt [[buffer(13)]],
                               texture3d<float> densitySrcTex [[texture(0)]],
                               texture3d<float, access::write> densityDstTex [[texture(1)]],
                               texture3d<float> tempSrcTex [[texture(2)]],
                               texture3d<float, access::write> tempDstTex [[texture(3)]],
                               texture3d<float> goalSrcTex [[texture(4)]],
                               texture3d<float, access::write> goalDstTex [[texture(5)]],
                               texture3d<float> vxTex [[texture(6)]],
                               texture3d<float> vyTex [[texture(7)]],
                               texture3d<float> vzTex [[texture(8)]],
                               sampler s [[sampler(0)]],
                               uint3 gid [[thread_position_in_grid]]) {
    if (!inside(cg, gid)) {
        return;
    }
    const int i = static_cast<int>(gid.x);
    const int j = static_cast<int>(gid.y);
    const int k = static_cast<int>(gid.z);
    const float3 p = position_of(cg, i, j, k);
    const float3 v = sample_velocity_texture(vxTex, vyTex, vzTex, s, vgx, vgy, vgz, p);
    const float3 traced = p - v * dt;
    const size_t index = index3(i, j, k, cg.dims[0], cg.dims[1]);
    const float d = sample_texture(densitySrcTex, s, cg, traced);
    const float t = sample_texture(tempSrcTex, s, cg, traced);
    const float g = sample_texture(goalSrcTex, s, cg, traced);
    densityDst[index] = d; densityDstTex.write(d, gid);
    tempDst[index] = t; tempDstTex.write(t, gid);
    goalDst[index] = g; goalDstTex.write(g, gid);
}

kernel void advect_one_tex(device const float* src [[buffer(0)]],
                           device float* dst [[buffer(1)]],
                           device const float* vx [[buffer(2)]],
                           device const float* vy [[buffer(3)]],
                           device const float* vz [[buffer(4)]],
                           constant GridParams& cg [[buffer(5)]],
                           constant GridParams& vgx [[buffer(6)]],
                           constant GridParams& vgy [[buffer(7)]],
                           constant GridParams& vgz [[buffer(8)]],
                           constant float& dt [[buffer(9)]],
                           texture3d<float> srcTex [[texture(0)]],
                           texture3d<float, access::write> dstTex [[texture(1)]],
                           texture3d<float> vxTex [[texture(2)]],
                           texture3d<float> vyTex [[texture(3)]],
                           texture3d<float> vzTex [[texture(4)]],
                           sampler s [[sampler(0)]],
                           uint3 gid [[thread_position_in_grid]]) {
    if (!inside(cg, gid)) {
        return;
    }
    const int i = static_cast<int>(gid.x);
    const int j = static_cast<int>(gid.y);
    const int k = static_cast<int>(gid.z);
    const float3 p = position_of(cg, i, j, k);
    const float3 v = sample_velocity_texture(vxTex, vyTex, vzTex, s, vgx, vgy, vgz, p);
    const float value = sample_texture(srcTex, s, cg, p - v * dt);
    dst[index3(i, j, k, cg.dims[0], cg.dims[1])] = value;
    dstTex.write(value, gid);
}

kernel void buoyancy_tex(device float* component [[buffer(0)]],
                         device const float* temperature [[buffer(1)]],
                         constant GridParams& cg [[buffer(2)]],
                         constant GridParams& tg [[buffer(3)]],
                         constant BuoyancyParams& bp [[buffer(4)]],
                         texture3d<float> temperatureTex [[texture(0)]],
                         texture3d<float, access::write> componentTex [[texture(1)]],
                         sampler s [[sampler(0)]],
                         uint3 gid [[thread_position_in_grid]]) {
    if (!inside(cg, gid)) {
        return;
    }
    const int i = static_cast<int>(gid.x);
    const int j = static_cast<int>(gid.y);
    const int k = static_cast<int>(gid.z);
    const int coordinate = bp.axis == 0 ? i : (bp.axis == 1 ? j : k);
    if (coordinate <= 0 || coordinate >= bp.last) {
        return;
    }
    const float3 p = position_of(cg, i, j, k);
    const float excess = sample_texture(temperatureTex, s, tg, p) - bp.ambient;
    const float value = component[index3(i, j, k, cg.dims[0], cg.dims[1])] +
                        excess * bp.buoyancy * bp.dt * bp.direction;
    component[index3(i, j, k, cg.dims[0], cg.dims[1])] = value;
    componentTex.write(value, gid);
}
