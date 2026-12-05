// simbench — self-contained types for the GPU smoke lab (bench/simulation).
//
// This file is deliberately independent of tetosim and tetopath: the lab is a
// stand-alone reproduction of one plume substep so CPU and Metal numbers can be
// compared without dragging either product tree into the build. The layout and
// numerics mirror `tetosim/src/sim/{Grid,Field,SmokeSolver,PyroSolver}` so a
// port can be diffed against the product when needed.
#pragma once

#include <array>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <string>
#include <vector>

namespace simbench {

// ---------------------------------------------------------------------------
// Small vector type (double precision, like tetosim::Vec3).
// ---------------------------------------------------------------------------

struct Vec3 {
    double x = 0.0;
    double y = 0.0;
    double z = 0.0;

    Vec3() = default;
    Vec3(double xx, double yy, double zz) : x(xx), y(yy), z(zz) {}

    double& operator[](int axis) {
        return axis == 0 ? x : (axis == 1 ? y : z);
    }
    double operator[](int axis) const {
        return axis == 0 ? x : (axis == 1 ? y : z);
    }
};

inline Vec3 operator+(const Vec3& a, const Vec3& b) {
    return Vec3(a.x + b.x, a.y + b.y, a.z + b.z);
}
inline Vec3 operator-(const Vec3& a, const Vec3& b) {
    return Vec3(a.x - b.x, a.y - b.y, a.z - b.z);
}
inline Vec3 operator*(const Vec3& a, double s) {
    return Vec3(a.x * s, a.y * s, a.z * s);
}
inline Vec3 operator*(double s, const Vec3& a) { return a * s; }
inline Vec3 operator/(const Vec3& a, double s) {
    return Vec3(a.x / s, a.y / s, a.z / s);
}
inline Vec3& operator+=(Vec3& a, const Vec3& b) {
    a.x += b.x;
    a.y += b.y;
    a.z += b.z;
    return a;
}
inline double lengthSquared(const Vec3& a) {
    return a.x * a.x + a.y * a.y + a.z * a.z;
}
inline double length(const Vec3& a) { return std::sqrt(lengthSquared(a)); }
inline Vec3 normalized(const Vec3& a) {
    const double len = length(a);
    return len > 0.0 ? a / len : Vec3();
}

// ---------------------------------------------------------------------------
// Grid and fields.
// ---------------------------------------------------------------------------

enum class Sampling { Center, FaceX, FaceY, FaceZ };
enum class BorderMode { Constant, Repeat, Mirror, Clamp };
enum class Solver { Sor, Jacobi };
enum class SamplingMode { Buffer, Texture };

struct Grid {
    Sampling sampling = Sampling::Center;
    Vec3 origin;
    Vec3 voxelSize{1.0, 1.0, 1.0};
    Vec3 inverseVoxelSize{1.0, 1.0, 1.0};
    std::array<int, 3> dims{0, 0, 0};

    Grid() = default;
    Grid(Sampling s, const Vec3& o, const Vec3& v, int nx, int ny, int nz)
        : sampling(s),
          origin(o),
          voxelSize(v),
          inverseVoxelSize(1.0 / v.x, 1.0 / v.y, 1.0 / v.z),
          dims{nx, ny, nz} {}

    static Grid cells(int nx, int ny, int nz, double voxelSize = 1.0,
                      const Vec3& origin = Vec3()) {
        return Grid(Sampling::Center, origin, Vec3(voxelSize, voxelSize, voxelSize),
                    nx, ny, nz);
    }

    /// Face grid for one MAC velocity component (tetosim::Grid::macFace).
    static Grid macFace(const Grid& cells, int axis) {
        Vec3 o = cells.origin;
        o[axis] -= 0.5 * cells.voxelSize[axis];
        std::array<int, 3> d = cells.dims;
        d[static_cast<std::size_t>(axis)] += 1;
        const Sampling s = axis == 0 ? Sampling::FaceX
                                     : (axis == 1 ? Sampling::FaceY : Sampling::FaceZ);
        return Grid(s, o, cells.voxelSize, d[0], d[1], d[2]);
    }

    int dimsAt(int axis) const { return dims[static_cast<std::size_t>(axis)]; }
    int nx() const { return dims[0]; }
    int ny() const { return dims[1]; }
    int nz() const { return dims[2]; }

    std::size_t sampleCount() const {
        return static_cast<std::size_t>(nx()) * static_cast<std::size_t>(ny()) *
               static_cast<std::size_t>(nz());
    }
    bool valid() const { return sampleCount() > 0; }

    bool contains(int i, int j, int k) const {
        return i >= 0 && j >= 0 && k >= 0 && i < nx() && j < ny() && k < nz();
    }

    std::size_t index(int i, int j, int k) const {
        return static_cast<std::size_t>(i) +
               static_cast<std::size_t>(nx()) *
                   (static_cast<std::size_t>(j) +
                    static_cast<std::size_t>(ny()) * static_cast<std::size_t>(k));
    }

    Vec3 position(int i, int j, int k) const {
        return Vec3(origin.x + static_cast<double>(i) * voxelSize.x,
                    origin.y + static_cast<double>(j) * voxelSize.y,
                    origin.z + static_cast<double>(k) * voxelSize.z);
    }

    Vec3 continuousCoordinate(const Vec3& p) const {
        return Vec3((p.x - origin.x) * inverseVoxelSize.x,
                    (p.y - origin.y) * inverseVoxelSize.y,
                    (p.z - origin.z) * inverseVoxelSize.z);
    }
};

struct Field {
    Grid grid;
    std::vector<float> values;
    float background = 0.0f;
    BorderMode borderMode = BorderMode::Constant;
    float borderValue = 0.0f;

    Field() = default;
    explicit Field(Grid g, float bg = 0.0f)
        : grid(g), values(g.sampleCount(), bg), background(bg) {}

    int nx() const { return grid.nx(); }
    int ny() const { return grid.ny(); }
    int nz() const { return grid.nz(); }
    std::size_t size() const { return values.size(); }
    bool empty() const { return values.empty(); }
    const std::vector<float>& data() const { return values; }
    std::vector<float>& data() { return values; }

    float voxel(int i, int j, int k) const { return values[grid.index(i, j, k)]; }
    void setVoxel(int i, int j, int k, float v) { values[grid.index(i, j, k)] = v; }
    void addVoxel(int i, int j, int k, float v) { values[grid.index(i, j, k)] += v; }

    void fill(float value) {
        for (float& sample : values) {
            sample = value;
        }
    }

    float sampleIndex(int i, int j, int k) const {
        if (grid.contains(i, j, k)) {
            return values[grid.index(i, j, k)];
        }
        switch (borderMode) {
        case BorderMode::Constant:
            return borderValue;
        case BorderMode::Repeat: {
            const int ni = wrap(i, grid.nx());
            const int nj = wrap(j, grid.ny());
            const int nk = wrap(k, grid.nz());
            return values[grid.index(ni, nj, nk)];
        }
        case BorderMode::Mirror:
            return values[grid.index(mirror(i, grid.nx()), mirror(j, grid.ny()),
                                     mirror(k, grid.nz()))];
        case BorderMode::Clamp:
            return values[grid.index(clampIndex(i, grid.nx()), clampIndex(j, grid.ny()),
                                     clampIndex(k, grid.nz()))];
        }
        return borderValue;
    }

    /// Trilinear sample with the same in-bounds fast path as tetosim::Field.
    float sample(const Vec3& p) const {
        if (values.empty()) {
            return background;
        }
        const Vec3& origin = grid.origin;
        const Vec3& inverse = grid.inverseVoxelSize;
        const double cx = (p.x - origin.x) * inverse.x;
        const double cy = (p.y - origin.y) * inverse.y;
        const double cz = (p.z - origin.z) * inverse.z;
        const int i0 = static_cast<int>(std::floor(cx));
        const int j0 = static_cast<int>(std::floor(cy));
        const int k0 = static_cast<int>(std::floor(cz));
        const double fx = cx - static_cast<double>(i0);
        const double fy = cy - static_cast<double>(j0);
        const double fz = cz - static_cast<double>(k0);

        const double w000 = (1.0 - fx) * (1.0 - fy) * (1.0 - fz);
        const double w100 = fx * (1.0 - fy) * (1.0 - fz);
        const double w010 = (1.0 - fx) * fy * (1.0 - fz);
        const double w110 = fx * fy * (1.0 - fz);
        const double w001 = (1.0 - fx) * (1.0 - fy) * fz;
        const double w101 = fx * (1.0 - fy) * fz;
        const double w011 = (1.0 - fx) * fy * fz;
        const double w111 = fx * fy * fz;

        const int nx = grid.nx();
        const int ny = grid.ny();
        const int nz = grid.nz();
        if (i0 >= 0 && j0 >= 0 && k0 >= 0 && i0 + 1 < nx && j0 + 1 < ny &&
            k0 + 1 < nz) {
            const float* v = values.data();
            const std::size_t sx = 1;
            const std::size_t sy = static_cast<std::size_t>(nx);
            const std::size_t sz = sy * static_cast<std::size_t>(ny);
            const std::size_t base = static_cast<std::size_t>(i0) +
                                     sy * static_cast<std::size_t>(j0) +
                                     sz * static_cast<std::size_t>(k0);
            return static_cast<float>(
                w000 * v[base] + w100 * v[base + sx] + w010 * v[base + sy] +
                w110 * v[base + sy + sx] + w001 * v[base + sz] +
                w101 * v[base + sz + sx] + w011 * v[base + sz + sy] +
                w111 * v[base + sz + sy + sx]);
        }

        return static_cast<float>(
            w000 * sampleIndex(i0, j0, k0) + w100 * sampleIndex(i0 + 1, j0, k0) +
            w010 * sampleIndex(i0, j0 + 1, k0) + w110 * sampleIndex(i0 + 1, j0 + 1, k0) +
            w001 * sampleIndex(i0, j0, k0 + 1) + w101 * sampleIndex(i0 + 1, j0, k0 + 1) +
            w011 * sampleIndex(i0, j0 + 1, k0 + 1) +
            w111 * sampleIndex(i0 + 1, j0 + 1, k0 + 1));
    }

private:
    static int wrap(int i, int n) {
        int r = i % n;
        return r < 0 ? r + n : r;
    }
    static int mirror(int i, int n) {
        if (n <= 1) {
            return 0;
        }
        const int period = 2 * n;
        int r = i % period;
        if (r < 0) {
            r += period;
        }
        return r >= n ? period - 1 - r : r;
    }
    static int clampIndex(int i, int n) { return i < 0 ? 0 : (i >= n ? n - 1 : i); }
};

struct VectorField {
    Field x;
    Field y;
    Field z;

    Field& component(int axis) { return axis == 0 ? x : (axis == 1 ? y : z); }
    const Field& component(int axis) const {
        return axis == 0 ? x : (axis == 1 ? y : z);
    }

    static VectorField mac(const Grid& cellGrid, float background = 0.0f) {
        VectorField result;
        for (int axis = 0; axis < 3; ++axis) {
            Field& f = result.component(axis);
            f = Field(Grid::macFace(cellGrid, axis), background);
            f.borderMode = BorderMode::Constant;
            f.borderValue = background;
        }
        return result;
    }

    Vec3 sample(const Vec3& p) const {
        return Vec3(x.sample(p), y.sample(p), z.sample(p));
    }
    bool empty() const { return x.empty() || y.empty() || z.empty(); }
};

// ---------------------------------------------------------------------------
// Simulation configuration.
// ---------------------------------------------------------------------------

/// One face per line, matching tetosim::FaceBoundary ordering.
enum Face {
    kXMin = 0,
    kXMax = 1,
    kYMin = 2,
    kYMax = 3,
    kZMin = 4,
    kZMax = 5,
    kFaceCount = 6,
};

struct SimSettings {
    double densityDissipation = 0.1;
    double temperatureDissipation = 0.0;
    double temperatureCooling = 0.15;
    double ambientTemperature = 0.0;
    double buoyancy = 9.8;
    Vec3 buoyancyDirection{0.0, 1.0, 0.0};

    int projectionIterations = 60;
    double projectionTolerance = 1.0e-5;
    Solver solver = Solver::Sor;
    SamplingMode sampling = SamplingMode::Buffer;
    double sorOmega = 1.7;

    std::array<bool, kFaceCount> openFaces{};  // all closed by default

    bool anyOpen() const {
        for (bool open : openFaces) {
            if (open) {
                return true;
            }
        }
        return false;
    }
    bool faceOpen(int face) const { return openFaces[static_cast<std::size_t>(face)]; }
};

/// Relative L2 residual of the seven-point pressure operator, using the same
/// boundary handling as the solver. Shared by the CPU oracle and the Metal
/// readback so a solver comparison is measured against one definition.
template <typename Rhs>
inline double relativePressureResidual(const Grid& g, const SimSettings& settings,
                                       const float* pressure, const Rhs* rhs) {
    const std::size_t count = g.sampleCount();
    if (count == 0 || pressure == nullptr || rhs == nullptr) {
        return -1.0;
    }
    const double invHx2 = 1.0 / (g.voxelSize.x * g.voxelSize.x);
    const double invHy2 = 1.0 / (g.voxelSize.y * g.voxelSize.y);
    const double invHz2 = 1.0 / (g.voxelSize.z * g.voxelSize.z);
    const int nx = g.nx();
    const int ny = g.ny();
    const int nz = g.nz();
    const std::size_t rowStride = static_cast<std::size_t>(nx);
    const std::size_t sliceStride = rowStride * static_cast<std::size_t>(ny);
    const bool openBox = settings.anyOpen();
    double residualSquared = 0.0;
    double rhsSquared = 0.0;
    for (int k = 0; k < nz; ++k) {
        for (int j = 0; j < ny; ++j) {
            for (int i = 0; i < nx; ++i) {
                const std::size_t index = g.index(i, j, k);
                double neighborSum = 0.0;
                double diagonal = 0.0;
                if (i > 0) {
                    neighborSum += pressure[index - 1] * invHx2;
                    diagonal += invHx2;
                } else if (openBox && settings.faceOpen(kXMin)) {
                    diagonal += invHx2;
                }
                if (i + 1 < nx) {
                    neighborSum += pressure[index + 1] * invHx2;
                    diagonal += invHx2;
                } else if (openBox && settings.faceOpen(kXMax)) {
                    diagonal += invHx2;
                }
                if (j > 0) {
                    neighborSum += pressure[index - rowStride] * invHy2;
                    diagonal += invHy2;
                } else if (openBox && settings.faceOpen(kYMin)) {
                    diagonal += invHy2;
                }
                if (j + 1 < ny) {
                    neighborSum += pressure[index + rowStride] * invHy2;
                    diagonal += invHy2;
                } else if (openBox && settings.faceOpen(kYMax)) {
                    diagonal += invHy2;
                }
                if (k > 0) {
                    neighborSum += pressure[index - sliceStride] * invHz2;
                    diagonal += invHz2;
                } else if (openBox && settings.faceOpen(kZMin)) {
                    diagonal += invHz2;
                }
                if (k + 1 < nz) {
                    neighborSum += pressure[index + sliceStride] * invHz2;
                    diagonal += invHz2;
                } else if (openBox && settings.faceOpen(kZMax)) {
                    diagonal += invHz2;
                }
                const double value = static_cast<double>(rhs[index]);
                const double residual =
                    neighborSum - value - diagonal * pressure[index];
                residualSquared += residual * residual;
                rhsSquared += value * value;
            }
        }
    }
    return rhsSquared > 0.0 ? std::sqrt(residualSquared / rhsSquared) : 0.0;
}

/// Analytic emitter, mirroring a `source`/`vector_source` graph node in set/add
/// mode with a linear falloff.
struct SourceSettings {
    bool enabled = true;
    Vec3 center;
    double radius = 1.0;
    double falloff = 0.5;
    float amount = 1.0f;             // scalar set value (flame/temperature)
    Vec3 velocity{0.0, 2.0, 0.0};    // per-second velocity add
};

/// Burn tunables, mirroring the plume's `configureFlame` + node defaults.
struct BurnSettings {
    bool consume = true;
    double lifespan = 2.0;          // Lifespan mode
    float consumptionControl = 1.0f;

    bool emitSmoke = true;
    float smokeSourceMin = 0.2f;
    float smokeSourceMax = 0.5f;
    float smokeAmount = 1.0f;

    bool emitTemperature = true;
    float temperatureSourceMin = 0.0f;
    float temperatureSourceMax = 1.0f;
    float temperatureAmount = 1.0f;
    double temperaturePullStrength = 2.0;

    bool emitExpansion = true;
    float expansionSourceMin = 0.0f;
    float expansionSourceMax = 1.0f;
    float expansionAmount = 0.7f;

    double emissionScale = 24.0;
};

struct SimState {
    Grid cellGrid;
    VectorField velocity;
    Field density;
    Field temperature;
    Field goalDivergence;
    Field pressure;
    Field divergence;
    Field flame;

    bool valid() const { return cellGrid.valid() && !velocity.empty(); }
};

/// Per-stage wall-clock milliseconds for one step (CPU); filled when `--stages`
/// is requested. The Metal backend fills the same struct with serialized stage
/// timings and marks `serializedStages` true.
struct StageTimes {
    double sources = 0.0;
    double dissipation = 0.0;
    double cooling = 0.0;
    double advectVelocity = 0.0;
    double advectScalars = 0.0;
    double advectFlame = 0.0;
    double buoyancy = 0.0;
    double divergence = 0.0;
    double solve = 0.0;
    double gradient = 0.0;
    double boundary = 0.0;
    double burn = 0.0;
    double textureSync = 0.0;
    bool serializedStages = false;
    bool gpuTimestamps = false;
};

// ---------------------------------------------------------------------------
// Field checksums and `.tetov` output.
// ---------------------------------------------------------------------------

inline std::uint64_t hashField(std::uint64_t seed, const Field& field) {
    // FNV-1a over the raw little-endian floats. Values are compared only within
    // one backend; cross-backend parity uses physical tolerances.
    const unsigned char* bytes =
        reinterpret_cast<const unsigned char*>(field.values.data());
    const std::size_t count = field.values.size() * sizeof(float);
    std::uint64_t h = seed;
    for (std::size_t i = 0; i < count; ++i) {
        h ^= bytes[i];
        h *= 1099511628211ull;
    }
    return h;
}

inline std::uint64_t hashState(const SimState& state) {
    std::uint64_t h = 1469598103934665603ull;
    h = hashField(h, state.density);
    h = hashField(h, state.temperature);
    h = hashField(h, state.flame);
    h = hashField(h, state.velocity.x);
    h = hashField(h, state.velocity.y);
    h = hashField(h, state.velocity.z);
    return h;
}

namespace detail {

inline void appendU32(std::vector<unsigned char>& out, std::uint32_t v) {
    out.push_back(static_cast<unsigned char>(v & 0xffu));
    out.push_back(static_cast<unsigned char>((v >> 8) & 0xffu));
    out.push_back(static_cast<unsigned char>((v >> 16) & 0xffu));
    out.push_back(static_cast<unsigned char>((v >> 24) & 0xffu));
}

inline void appendF64(std::vector<unsigned char>& out, double v) {
    const unsigned char* bytes = reinterpret_cast<const unsigned char*>(&v);
    out.insert(out.end(), bytes, bytes + sizeof(double));
}

inline void appendField(std::vector<unsigned char>& out, const std::string& name,
                        int sampling, const Field& field) {
    appendU32(out, static_cast<std::uint32_t>(name.size()));
    out.insert(out.end(), name.begin(), name.end());
    out.push_back(static_cast<unsigned char>(sampling));
    appendF64(out, field.grid.origin.x);
    appendF64(out, field.grid.origin.y);
    appendF64(out, field.grid.origin.z);
    appendF64(out, field.grid.voxelSize.x);
    appendF64(out, field.grid.voxelSize.y);
    appendF64(out, field.grid.voxelSize.z);
    appendU32(out, static_cast<std::uint32_t>(field.grid.nx()));
    appendU32(out, static_cast<std::uint32_t>(field.grid.ny()));
    appendU32(out, static_cast<std::uint32_t>(field.grid.nz()));
    const unsigned char* bytes =
        reinterpret_cast<const unsigned char*>(field.values.data());
    out.insert(out.end(), bytes, bytes + field.values.size() * sizeof(float));
}

} // namespace detail

inline int samplingCode(Sampling sampling) {
    switch (sampling) {
    case Sampling::Center:
        return 0;
    case Sampling::FaceX:
        return 1;
    case Sampling::FaceY:
        return 2;
    case Sampling::FaceZ:
        return 3;
    }
    return 0;
}

/// Write a `.tetov` (TETOVOL1) frame carrying density, temperature, flame and
/// the three MAC velocity components. Same wire format as tetosim's cache, so
/// the bench frame can be opened by tetopath's volume reader.
inline bool writeTetov(const std::string& path, const SimState& state,
                       std::string* error = nullptr) {
    std::vector<unsigned char> out;
    const char magic[8] = {'T', 'E', 'T', 'O', 'V', 'O', 'L', '1'};
    out.insert(out.end(), magic, magic + 8);
    detail::appendU32(out, 1);  // version
    detail::appendU32(out, 6);  // field count

    detail::appendField(out, "density", samplingCode(Sampling::Center), state.density);
    detail::appendField(out, "temperature", samplingCode(Sampling::Center),
                        state.temperature);
    detail::appendField(out, "flame", samplingCode(Sampling::Center), state.flame);
    detail::appendField(out, "vel.x", samplingCode(Sampling::FaceX), state.velocity.x);
    detail::appendField(out, "vel.y", samplingCode(Sampling::FaceY), state.velocity.y);
    detail::appendField(out, "vel.z", samplingCode(Sampling::FaceZ), state.velocity.z);

    std::FILE* file = std::fopen(path.c_str(), "wb");
    if (file == nullptr) {
        if (error != nullptr) {
            *error = "cannot open " + path;
        }
        return false;
    }
    const bool ok = std::fwrite(out.data(), 1, out.size(), file) == out.size();
    std::fclose(file);
    if (!ok && error != nullptr) {
        *error = "short write to " + path;
    }
    return ok;
}

} // namespace simbench
