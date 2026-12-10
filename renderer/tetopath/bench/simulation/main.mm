// main.mm — G0 smoke-simulation benchmark lab (CPU oracle vs Metal).
//
// Build:  ./run.sh
// Bench:  ./build/simbench --backend metal --dims 48,120,48 --runs 5
// Parity: ./build/simbench --backend metal --validate --frames 8
// Stages: ./build/simbench --backend metal --stages
//
// The scene is the flame plume from tetosim (`48x120x48`, 24 fps, open +Y):
// one continuous set-source for flame/temperature, one add-source for velocity,
// dissipation + cooling, advection, buoyancy, 60 red-black SOR sweeps, boundary,
// and the gasburn emission pass.
#import <Foundation/Foundation.h>

#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <fstream>
#include <limits>
#include <memory>
#include <numeric>
#include <sstream>
#include <string>
#include <vector>

#include "sim_cpu.h"
#include "sim_metal.h"
#include "sim_types.h"

using namespace simbench;

namespace {

using Clock = std::chrono::steady_clock;

double nowMs() {
    return std::chrono::duration<double, std::milli>(Clock::now().time_since_epoch())
        .count();
}

void die(const std::string& message) {
    std::fprintf(stderr, "simbench: %s\n", message.c_str());
    std::exit(2);
}

int parseInt(const std::string& flag, const std::string& text) {
    try {
        std::size_t used = 0;
        const long long value = std::stoll(text, &used);
        if (used != text.size()) {
            die(flag + " expects an integer, got '" + text + "'");
        }
        if (value < std::numeric_limits<int>::min() ||
            value > std::numeric_limits<int>::max()) {
            die(flag + " is out of range: '" + text + "'");
        }
        return static_cast<int>(value);
    } catch (const std::exception&) {
        die(flag + " expects an integer, got '" + text + "'");
    }
    return 0;
}

double parseDouble(const std::string& flag, const std::string& text) {
    try {
        std::size_t used = 0;
        const double value = std::stod(text, &used);
        if (used != text.size() || !std::isfinite(value)) {
            die(flag + " expects a finite number, got '" + text + "'");
        }
        return value;
    } catch (const std::exception&) {
        die(flag + " expects a number, got '" + text + "'");
    }
    return 0.0;
}

std::array<int, 3> parseDims(const std::string& text) {
    std::array<int, 3> dims{0, 0, 0};
    std::stringstream stream(text);
    std::string item;
    int axis = 0;
    while (std::getline(stream, item, ',')) {
        if (axis >= 3) {
            die("--dims expects NX,NY,NZ");
        }
        dims[static_cast<std::size_t>(axis++)] = parseInt("--dims", item);
    }
    if (axis != 3) {
        die("--dims expects NX,NY,NZ");
    }
    for (int dim : dims) {
        if (dim < 8) {
            die("--dims axes must be at least 8");
        }
    }
    return dims;
}

struct Options {
    std::string backend = "metal";
    std::string metallib = "build/sim.metallib";
    std::array<int, 3> dims{48, 120, 48};
    double voxel = 1.0;
    double fps = 24.0;
    int warmup = 2;
    int runs = 5;
    int frames = 8;          // validate / dump frames
    int threads = 0;
    int iterations = 60;     // projection sweeps (per color pair)
    std::string solver = "sor";
    std::string sample = "buffer";
    double omega = 1.7;
    bool omegaSet = false;
    double tolerance = 1.0e-4;
    double velocityTolerance = 1.0e-4;
    bool validate = false;
    bool stages = false;
    bool hash = false;
    bool closed = false;
    bool finiteCheck = true;
    std::string dump;
    std::string jsonPath;
    std::string csvPath;
    std::string validateCsvPath;
};

void printHelp() {
    std::printf(
        "simbench — G0 dense smoke step: CPU oracle vs Metal\n"
        "\n"
        "  --backend NAME     cpu | metal | both (default metal)\n"
        "  --metallib PATH    prebuilt Metal library (default build/sim.metallib)\n"
        "  --dims NX,NY,NZ    grid dimensions (default 48,120,48)\n"
        "  --voxel SIZE       cell size (default 1.0)\n"
        "  --fps RATE         frames per second; dt = 1/rate (default 24)\n"
        "  --runs N           measured frames in bench mode (default 5)\n"
        "  --warmup N         unmeasured frames before bench/stages (default 2)\n"
        "  --frames N         frames for --validate / --dump (default 8)\n"
        "  --threads N        CPU worker threads, 0 = hardware (default 0)\n"
        "  --iterations N     pressure sweeps (default 60)\n"
        "  --solver NAME      sor | jacobi (default sor; jacobi defaults to omega 0.8)\n"
        "  --sample NAME      buffer | texture (default buffer; texture needs fp32 filtering)\n"
        "  --omega X          relaxation factor (default 1.7 sor, 0.8 jacobi)\n"
        "  --closed           close all faces (default: open +Y like the plume)\n"
        "  --validate         run CPU and Metal from zero and compare fields\n"
        "  --tolerance X      scalar gate on relative L2 (default 1e-4)\n"
        "  --vel-tolerance X  velocity gate on absolute RMS (default 1e-4)\n"
        "  --stages           per-stage timing (Metal stages are serialized)\n"
        "  --hash             print the final state hash\n"
        "  --dump PATH        write the final state as a .tetov volume\n"
        "  --json PATH        append JSONL benchmark rows\n"
        "  --csv PATH         append benchmark CSV rows\n"
        "  --vcsv PATH        append validation CSV rows\n"
        "  --help\n");
}

std::string formatHash(std::uint64_t hash) {
    char buffer[32];
    std::snprintf(buffer, sizeof(buffer), "0x%016llx",
                  static_cast<unsigned long long>(hash));
    return buffer;
}

struct Stats {
    double mean = 0.0;
    double median = 0.0;
    double sd = 0.0;
    double min = 0.0;
    double max = 0.0;
};

Stats summarize(std::vector<double> samples) {
    Stats stats;
    if (samples.empty()) {
        return stats;
    }
    std::sort(samples.begin(), samples.end());
    stats.min = samples.front();
    stats.max = samples.back();
    stats.mean = std::accumulate(samples.begin(), samples.end(), 0.0) /
                 static_cast<double>(samples.size());
    const std::size_t middle = samples.size() / 2;
    stats.median = samples.size() % 2 == 0
                       ? 0.5 * (samples[middle - 1] + samples[middle])
                       : samples[middle];
    double variance = 0.0;
    for (double sample : samples) {
        const double delta = sample - stats.mean;
        variance += delta * delta;
    }
    stats.sd = samples.size() > 1
                   ? std::sqrt(variance / static_cast<double>(samples.size() - 1))
                   : 0.0;
    return stats;
}

struct FieldDiff {
    double relativeL2 = 0.0;
    double maxAbs = 0.0;
    double referenceL2 = 0.0;
    double rms = 0.0;
    bool finite = true;
};

FieldDiff compareFields(const Field& reference, const Field& candidate) {
    FieldDiff diff;
    if (reference.values.size() != candidate.values.size()) {
        diff.finite = false;
        return diff;
    }
    double diffSum = 0.0;
    double refSum = 0.0;
    for (std::size_t index = 0; index < reference.values.size(); ++index) {
        const double a = static_cast<double>(reference.values[index]);
        const double b = static_cast<double>(candidate.values[index]);
        if (!std::isfinite(a) || !std::isfinite(b)) {
            diff.finite = false;
            continue;
        }
        const double delta = b - a;
        diffSum += delta * delta;
        refSum += a * a;
        diff.maxAbs = std::max(diff.maxAbs, std::abs(delta));
    }
    diff.referenceL2 = std::sqrt(refSum);
    diff.rms = std::sqrt(diffSum / static_cast<double>(reference.values.size()));
    const double denominator = std::max(diff.referenceL2, 1.0e-6);
    diff.relativeL2 = std::sqrt(diffSum) / denominator;
    return diff;
}

std::string joinDims(const std::array<int, 3>& dims) {
    std::ostringstream stream;
    stream << dims[0] << "x" << dims[1] << "x" << dims[2];
    return stream.str();
}

BurnSettings plumeBurn() {
    BurnSettings burn;
    burn.consume = true;
    burn.lifespan = 2.0;
    burn.consumptionControl = 1.0f;
    burn.emitSmoke = true;
    burn.smokeSourceMin = 0.2f;
    burn.smokeSourceMax = 0.5f;
    burn.smokeAmount = 1.0f;
    burn.emitTemperature = true;
    burn.temperatureSourceMin = 0.0f;
    burn.temperatureSourceMax = 1.0f;
    burn.temperatureAmount = 1.0f;
    burn.temperaturePullStrength = 2.0;
    burn.emitExpansion = true;
    burn.expansionSourceMin = 0.0f;
    burn.expansionSourceMax = 1.0f;
    burn.expansionAmount = 0.7f;
    return burn;
}

SourceSettings plumeSource() {
    SourceSettings source;
    source.enabled = true;
    source.center = Vec3(23.5, 4.165, 23.5);
    source.radius = 2.82;
    source.falloff = 0.5;
    source.amount = 1.0f;
    source.velocity = Vec3(0.0, 2.0, 0.0);
    return source;
}

double effectiveOmega(const Options& options) {
    return options.omegaSet ? options.omega
                            : (options.solver == "jacobi" ? 0.8 : 1.7);
}

SimSettings plumeSettings(const Options& options) {
    SimSettings settings;
    settings.densityDissipation = 0.1;
    settings.temperatureDissipation = 0.0;
    settings.temperatureCooling = 0.15;
    settings.ambientTemperature = 0.0;
    settings.buoyancy = 9.8;
    settings.buoyancyDirection = Vec3(0.0, 1.0, 0.0);
    settings.projectionIterations = options.iterations;
    settings.projectionTolerance = 1.0e-5;
    settings.solver = options.solver == "jacobi" ? Solver::Jacobi : Solver::Sor;
    settings.sampling = options.sample == "texture" ? SamplingMode::Texture
                                                    : SamplingMode::Buffer;
    settings.sorOmega = effectiveOmega(options);
    settings.openFaces.fill(false);
    if (!options.closed) {
        settings.openFaces[kYMax] = true;
    }
    return settings;
}

Grid makeGrid(const Options& options) {
    return Grid::cells(options.dims[0], options.dims[1], options.dims[2],
                       options.voxel);
}

bool metalConfigured(MetalSim& metal, const Options& options, const Grid& grid,
                     const SimSettings& settings, const BurnSettings& burn,
                     const SourceSettings& source) {
    if (!metal.available()) {
        std::fprintf(stderr, "simbench: Metal is not available: %s\n",
                     metal.lastError().c_str());
        return false;
    }
    if (options.sample == "texture" && !metal.supportsTextureFiltering()) {
        std::fprintf(stderr,
                     "simbench: --sample texture needs fp32 texture filtering, "
                     "unavailable on %s\n", metal.deviceName().c_str());
        return false;
    }
    std::string error;
    if (!metal.loadLibrary(options.metallib, &error)) {
        std::fprintf(stderr, "simbench: %s\n", error.c_str());
        return false;
    }
    metal.configure(grid, settings, burn);
    metal.setSources(source);
    return true;
}

/// Append one CSV row, writing the header when the file is new/empty.
void appendCsv(const std::string& path, const std::vector<std::string>& fields,
               const std::vector<std::string>& values) {
    if (path.empty()) {
        return;
    }
    std::ifstream probe(path);
    const bool writeHeader = !probe.good() || probe.peek() == std::ifstream::traits_type::eof();
    probe.close();
    std::ofstream out(path, std::ios::app);
    if (!out) {
        std::fprintf(stderr, "simbench: cannot write %s\n", path.c_str());
        return;
    }
    if (writeHeader) {
        for (std::size_t i = 0; i < fields.size(); ++i) {
            out << (i == 0 ? "" : ",") << fields[i];
        }
        out << "\n";
    }
    for (std::size_t i = 0; i < values.size(); ++i) {
        out << (i == 0 ? "" : ",") << values[i];
    }
    out << "\n";
}

std::vector<std::string> csvEscape(const std::vector<std::string>& values) {
    return values;
}

void appendJson(const std::string& path, const std::string& row) {
    if (path.empty()) {
        return;
    }
    std::ofstream out(path, std::ios::app);
    if (!out) {
        std::fprintf(stderr, "simbench: cannot write %s\n", path.c_str());
        return;
    }
    out << row << "\n";
}

std::string jsonNumber(double value) {
    char buffer[64];
    std::snprintf(buffer, sizeof(buffer), "%.6g", value);
    return buffer;
}

struct BenchResult {
    std::string backend;
    std::string device;
    Stats stats;
    std::uint64_t hash = 0;
    double divergenceRms = 0.0;
    double pressureResidual = 0.0;
    int threads = 0;
};

BenchResult runBenchCpu(const Options& options, const Grid& grid,
                        const SimSettings& settings, const BurnSettings& burn,
                        const SourceSettings& source, double dt) {
    CpuSim sim(options.threads);
    sim.configure(grid, settings, burn);
    sim.setSources(source);
    for (int frame = 0; frame < options.warmup; ++frame) {
        sim.step(dt);
    }
    std::vector<double> samples;
    samples.reserve(static_cast<std::size_t>(std::max(1, options.runs)));
    for (int frame = 0; frame < std::max(1, options.runs); ++frame) {
        const double start = nowMs();
        sim.step(dt);
        samples.push_back(nowMs() - start);
    }
    BenchResult result;
    result.backend = "cpu";
    result.device = "cpu";
    result.threads = sim.threadCount();
    result.stats = summarize(samples);
    result.hash = sim.hash();
    result.divergenceRms = sim.divergenceRms();
    result.pressureResidual = sim.pressureResidual();
    return result;
}

BenchResult runBenchMetal(MetalSim& metal, const Options& options, const Grid& grid,
                          const SimSettings& settings, const BurnSettings& burn,
                          const SourceSettings& source, double dt) {
    if (!metalConfigured(metal, options, grid, settings, burn, source)) {
        die(metal.lastError());
    }
    for (int frame = 0; frame < options.warmup; ++frame) {
        metal.step(dt);
    }
    std::vector<double> samples;
    samples.reserve(static_cast<std::size_t>(std::max(1, options.runs)));
    for (int frame = 0; frame < std::max(1, options.runs); ++frame) {
        const double start = nowMs();
        metal.step(dt);
        samples.push_back(nowMs() - start);
    }
    metal.sync();
    BenchResult result;
    result.backend = "metal";
    result.device = metal.deviceName();
    result.stats = summarize(samples);
    result.hash = metal.hash();
    result.divergenceRms = metal.divergenceRms();
    result.pressureResidual = metal.pressureResidual();
    return result;
}

void printBenchRow(const Options& options, const BenchResult& result) {
    std::printf("%-5s %-28s %-12s  median=%8.3f ms  mean=%8.3f ms  "
                "sd=%7.3f  min=%8.3f  max=%8.3f  %7.2f fps\n",
                result.backend.c_str(), result.device.c_str(),
                joinDims(options.dims).c_str(), result.stats.median,
                result.stats.mean, result.stats.sd, result.stats.min, result.stats.max,
                result.stats.mean > 0.0 ? 1000.0 / result.stats.mean : 0.0);
}

std::vector<std::string> benchCsvRowFields(const Options& options,
                                           const BenchResult& result, double dt) {
    return {"g1",
            result.backend,
            "\"" + result.device + "\"",
            joinDims(options.dims),
            std::to_string(options.dims[0]),
            std::to_string(options.dims[1]),
            std::to_string(options.dims[2]),
            jsonNumber(options.voxel),
            jsonNumber(dt),
            std::to_string(result.threads),
            std::to_string(options.warmup),
            std::to_string(std::max(1, options.runs)),
            std::to_string(options.iterations),
            options.solver,
            options.sample,
            jsonNumber(effectiveOmega(options)),
            jsonNumber(result.stats.mean),
            jsonNumber(result.stats.median),
            jsonNumber(result.stats.sd),
            jsonNumber(result.stats.min),
            jsonNumber(result.stats.max),
            jsonNumber(result.stats.mean > 0.0 ? 1000.0 / result.stats.mean : 0.0),
            jsonNumber(result.divergenceRms),
            jsonNumber(result.pressureResidual),
            "\"" + formatHash(result.hash) + "\""};
}

std::string benchJsonRow(const Options& options, const BenchResult& result, double dt) {
    std::ostringstream out;
    out << "{\"lab\":\"simulation\",\"stage\":\"g1\",\"backend\":\""
        << result.backend << "\",\"device\":\"" << result.device << "\",\"dims\":["
        << options.dims[0] << "," << options.dims[1] << "," << options.dims[2]
        << "],\"voxel\":" << options.voxel << ",\"dt\":" << jsonNumber(dt)
        << ",\"threads\":" << result.threads << ",\"warmup\":" << options.warmup
        << ",\"runs\":" << std::max(1, options.runs)
        << ",\"iterations\":" << options.iterations
        << ",\"solver\":\"" << options.solver << "\""
        << ",\"sample\":\"" << options.sample << "\""
        << ",\"omega\":" << jsonNumber(effectiveOmega(options))
        << ",\"frame_ms_mean\":" << jsonNumber(result.stats.mean)
        << ",\"frame_ms_median\":" << jsonNumber(result.stats.median)
        << ",\"frame_ms_sd\":" << jsonNumber(result.stats.sd)
        << ",\"frame_ms_min\":" << jsonNumber(result.stats.min)
        << ",\"frame_ms_max\":" << jsonNumber(result.stats.max)
        << ",\"fps\":"
        << jsonNumber(result.stats.mean > 0.0 ? 1000.0 / result.stats.mean : 0.0)
        << ",\"divergence_rms\":" << jsonNumber(result.divergenceRms)
        << ",\"pressure_residual\":" << jsonNumber(result.pressureResidual)
        << ",\"hash\":\"" << formatHash(result.hash) << "\"}";
    return out.str();
}

void runStagesCpu(const Options& options, const Grid& grid,
                  const SimSettings& settings, const BurnSettings& burn,
                  const SourceSettings& source, double dt) {
    CpuSim sim(options.threads);
    sim.configure(grid, settings, burn);
    sim.setSources(source);
    for (int frame = 0; frame < options.warmup; ++frame) {
        sim.step(dt);
    }
    StageTimes stages;
    const int frames = std::max(1, options.runs);
    for (int frame = 0; frame < frames; ++frame) {
        sim.step(dt, &stages);
    }
    const double scale = 1.0 / static_cast<double>(frames);
    const auto print = [&](const char* name, double value) {
        std::printf("  %-14s %8.3f ms\n", name, value * scale);
    };
    std::printf("stage timing backend=cpu frames=%d (wall clock, fused stages)\n", frames);
    print("sources", stages.sources);
    print("dissipation", stages.dissipation);
    print("cooling", stages.cooling);
    print("advect_vel", stages.advectVelocity);
    print("advect_scalar", stages.advectScalars);
    print("advect_flame", stages.advectFlame);
    print("buoyancy", stages.buoyancy);
    print("divergence", stages.divergence);
    print("solve", stages.solve);
    print("gradient", stages.gradient);
    print("boundary", stages.boundary);
    print("burn", stages.burn);
    if (stages.textureSync > 0.0) {
        print("texture_sync", stages.textureSync);
    }
    std::printf("  %-14s %8.3f ms\n", "total",
                (stages.sources + stages.dissipation + stages.cooling +
                 stages.advectVelocity + stages.advectScalars + stages.advectFlame +
                 stages.buoyancy + stages.divergence + stages.solve +
                 stages.gradient + stages.boundary + stages.burn) * scale);
}

void runStagesMetal(const Options& options, const Grid& grid,
                    const SimSettings& settings, const BurnSettings& burn,
                    const SourceSettings& source, double dt) {
    MetalSim metal;
    if (!metalConfigured(metal, options, grid, settings, burn, source)) {
        die(metal.lastError());
    }
    for (int frame = 0; frame < options.warmup; ++frame) {
        metal.step(dt);
    }
    StageTimes stages;
    const int frames = std::max(1, options.runs);
    for (int frame = 0; frame < frames; ++frame) {
        metal.step(dt, &stages);
    }
    const double scale = 1.0 / static_cast<double>(frames);
    const auto print = [&](const char* name, double value) {
        std::printf("  %-14s %8.3f ms\n", name, value * scale);
    };
    std::printf("stage timing backend=metal device=%s frames=%d "
                "(serialized command buffers, GPU timestamps)\n",
                metal.deviceName().c_str(), frames);
    print("sources", stages.sources);
    print("dissipation", stages.dissipation);
    print("cooling", stages.cooling);
    print("advect_vel", stages.advectVelocity);
    print("advect_scalar", stages.advectScalars);
    print("advect_flame", stages.advectFlame);
    print("buoyancy", stages.buoyancy);
    print("divergence", stages.divergence);
    print("solve", stages.solve);
    print("gradient", stages.gradient);
    print("boundary", stages.boundary);
    print("burn", stages.burn);
    if (stages.textureSync > 0.0) {
        print("texture_sync", stages.textureSync);
    }
    std::printf("  %-14s %8.3f ms  (sum of serialized stages)\n", "total",
                (stages.sources + stages.dissipation + stages.cooling +
                 stages.advectVelocity + stages.advectScalars + stages.advectFlame +
                 stages.buoyancy + stages.divergence + stages.solve +
                 stages.gradient + stages.boundary + stages.burn) * scale);
}

int runValidate(const Options& options, const Grid& grid,
                const SimSettings& settings, const BurnSettings& burn,
                const SourceSettings& source, double dt) {
    CpuSim cpu(options.threads);
    cpu.configure(grid, settings, burn);
    cpu.setSources(source);

    MetalSim metal;
    if (!metalConfigured(metal, options, grid, settings, burn, source)) {
        return 2;
    }

    const int frames = std::max(1, options.frames);
    for (int frame = 0; frame < frames; ++frame) {
        cpu.step(dt);
        metal.step(dt);
    }
    metal.sync();

    const SimState& a = cpu.state();
    const SimState& b = metal.state();
    const FieldDiff density = compareFields(a.density, b.density);
    const FieldDiff temperature = compareFields(a.temperature, b.temperature);
    const FieldDiff flame = compareFields(a.flame, b.flame);
    const FieldDiff vx = compareFields(a.velocity.x, b.velocity.x);
    const FieldDiff vy = compareFields(a.velocity.y, b.velocity.y);
    const FieldDiff vz = compareFields(a.velocity.z, b.velocity.z);
    const double cpuDivergence = cpu.divergenceRms();
    const double metalDivergence = metal.divergenceRms();
    const double cpuResidual = cpu.pressureResidual();
    const double metalResidual = metal.pressureResidual();

    // Velocity is gated on absolute RMS rather than relative L2: at early
    // frames the projected field is nearly zero, so a sub-millimetre absolute
    // difference produces a large relative number that says nothing about the
    // physical error. Scalars keep the relative gate because they span zero.
    const double worstScalar = std::max({density.relativeL2, temperature.relativeL2,
                                         flame.relativeL2});
    const double worstVelocityRms = std::max({vx.rms, vy.rms, vz.rms});
    const bool finite = density.finite && temperature.finite && flame.finite &&
                        vx.finite && vy.finite && vz.finite;
    const bool ok = finite && worstScalar <= options.tolerance &&
                    worstVelocityRms <= options.velocityTolerance;

    std::printf("validate backend=metal frames=%d dims=%s solver=%s sample=%s "
                "iterations=%d omega=%.3g tolerance=%.3g vel_tolerance=%.3g\n",
                frames, joinDims(options.dims).c_str(), options.solver.c_str(),
                options.sample.c_str(), options.iterations,
                effectiveOmega(options), options.tolerance,
                options.velocityTolerance);
    const auto print = [](const char* name, const FieldDiff& diff) {
        std::printf("  %-12s relL2=%9.3e rms=%9.3e maxAbs=%9.3e refL2=%9.3e %s\n",
                    name, diff.relativeL2, diff.rms, diff.maxAbs, diff.referenceL2,
                    diff.finite ? "" : " NONFINITE");
    };
    print("density", density);
    print("temperature", temperature);
    print("flame", flame);
    print("vel.x", vx);
    print("vel.y", vy);
    print("vel.z", vz);
    std::printf("  divergence_rms cpu=%9.3e metal=%9.3e\n", cpuDivergence,
                metalDivergence);
    std::printf("  pressure_residual cpu=%9.3e metal=%9.3e\n", cpuResidual,
                metalResidual);
    std::printf("validate status=%s worst_scalar_relL2=%.3e "
                "worst_velocity_rms=%.3e (gates %.3g / %.3g)\n",
                ok ? "ok" : "FAIL", worstScalar, worstVelocityRms,
                options.tolerance, options.velocityTolerance);

    const std::vector<std::string> fields = {
        "stage", "backend", "device", "frames", "dims", "dt", "tolerance",
        "vel_tolerance", "iterations", "solver", "sample", "omega",
        "density_rel", "temperature_rel", "flame_rel", "velx_rel", "vely_rel",
        "velz_rel", "vel_rms", "density_abs", "temperature_abs", "flame_abs",
        "vel_abs", "cpu_div_rms", "metal_div_rms", "cpu_residual",
        "metal_residual", "status", "hash_cpu", "hash_metal"};
    const std::vector<std::string> values = {
        "g1",
        "metal",
        "\"" + metal.deviceName() + "\"",
        std::to_string(frames),
        joinDims(options.dims),
        jsonNumber(dt),
        jsonNumber(options.tolerance),
        jsonNumber(options.velocityTolerance),
        std::to_string(options.iterations),
        options.solver,
        options.sample,
        jsonNumber(effectiveOmega(options)),
        jsonNumber(density.relativeL2),
        jsonNumber(temperature.relativeL2),
        jsonNumber(flame.relativeL2),
        jsonNumber(vx.relativeL2),
        jsonNumber(vy.relativeL2),
        jsonNumber(vz.relativeL2),
        jsonNumber(worstVelocityRms),
        jsonNumber(density.maxAbs),
        jsonNumber(temperature.maxAbs),
        jsonNumber(flame.maxAbs),
        jsonNumber(std::max({vx.maxAbs, vy.maxAbs, vz.maxAbs})),
        jsonNumber(cpuDivergence),
        jsonNumber(metalDivergence),
        jsonNumber(cpuResidual),
        jsonNumber(metalResidual),
        ok ? "ok" : "FAIL",
        "\"" + formatHash(cpu.hash()) + "\"",
        "\"" + formatHash(metal.hash()) + "\""};
    appendCsv(options.validateCsvPath, fields, csvEscape(values));
    return ok ? 0 : 1;
}

int runBench(const Options& options, const Grid& grid, const SimSettings& settings,
             const BurnSettings& burn, const SourceSettings& source, double dt) {
    const std::vector<std::string> backends =
        options.backend == "both" ? std::vector<std::string>{"cpu", "metal"}
                                  : std::vector<std::string>{options.backend};
    const std::vector<std::string> fields = {
        "stage", "backend", "device", "dims", "nx", "ny", "nz", "voxel", "dt",
        "threads", "warmup", "runs", "iterations", "solver", "sample", "omega",
        "frame_ms_mean", "frame_ms_median", "frame_ms_sd", "frame_ms_min",
        "frame_ms_max", "fps", "divergence_rms", "pressure_residual", "hash"};

    int exitCode = 0;
    for (const std::string& backend : backends) {
        BenchResult result;
        if (backend == "cpu") {
            result = runBenchCpu(options, grid, settings, burn, source, dt);
        } else if (backend == "metal") {
            MetalSim metal;
            result = runBenchMetal(metal, options, grid, settings, burn, source, dt);
        } else {
            die("--backend expects cpu, metal, or both, got '" + backend + "'");
        }

        printBenchRow(options, result);
        if (options.hash) {
            std::printf("  hash %s %s\n", result.backend.c_str(),
                        formatHash(result.hash).c_str());
        }
        appendCsv(options.csvPath, fields,
                  benchCsvRowFields(options, result, dt));
        appendJson(options.jsonPath, benchJsonRow(options, result, dt));

        if (options.dump.empty()) {
            continue;
        }
        // Dumping needs the live backend, so re-run only when a request was
        // made (keeps the timed loop free of readback).
        if (backend == "cpu") {
            CpuSim sim(options.threads);
            sim.configure(grid, settings, burn);
            sim.setSources(source);
            for (int frame = 0; frame < options.frames; ++frame) {
                sim.step(dt);
            }
            std::string error;
            if (!writeTetov(options.dump, sim.state(), &error)) {
                std::fprintf(stderr, "simbench: %s\n", error.c_str());
                exitCode = 2;
            }
        } else {
            MetalSim metal;
            if (!metalConfigured(metal, options, grid, settings, burn, source)) {
                return 2;
            }
            for (int frame = 0; frame < options.frames; ++frame) {
                metal.step(dt);
            }
            metal.sync();
            std::string error;
            if (!writeTetov(options.dump, metal.state(), &error)) {
                std::fprintf(stderr, "simbench: %s\n", error.c_str());
                exitCode = 2;
            }
        }
    }
    return exitCode;
}

} // namespace

int main(int argc, char** argv) {
    Options options;
    for (int index = 1; index < argc; ++index) {
        const std::string arg = argv[index];
        const auto next = [&]() -> std::string {
            if (index + 1 >= argc) {
                die(arg + " needs a value");
            }
            return argv[++index];
        };
        if (arg == "--help" || arg == "-h") {
            printHelp();
            return 0;
        } else if (arg == "--backend") {
            options.backend = next();
        } else if (arg == "--metallib") {
            options.metallib = next();
        } else if (arg == "--dims") {
            options.dims = parseDims(next());
        } else if (arg == "--voxel") {
            options.voxel = parseDouble(arg, next());
        } else if (arg == "--fps") {
            options.fps = parseDouble(arg, next());
        } else if (arg == "--warmup") {
            options.warmup = parseInt(arg, next());
        } else if (arg == "--runs") {
            options.runs = parseInt(arg, next());
        } else if (arg == "--frames") {
            options.frames = parseInt(arg, next());
        } else if (arg == "--threads") {
            options.threads = parseInt(arg, next());
        } else if (arg == "--iterations") {
            options.iterations = parseInt(arg, next());
        } else if (arg == "--solver") {
            options.solver = next();
            if (options.solver != "sor" && options.solver != "jacobi") {
                die("--solver expects sor or jacobi, got '" + options.solver + "'");
            }
        } else if (arg == "--sample") {
            options.sample = next();
            if (options.sample != "buffer" && options.sample != "texture") {
                die("--sample expects buffer or texture, got '" + options.sample + "'");
            }
        } else if (arg == "--omega") {
            options.omega = parseDouble(arg, next());
            options.omegaSet = true;
        } else if (arg == "--tolerance") {
            options.tolerance = parseDouble(arg, next());
        } else if (arg == "--vel-tolerance") {
            options.velocityTolerance = parseDouble(arg, next());
        } else if (arg == "--closed") {
            options.closed = true;
        } else if (arg == "--validate") {
            options.validate = true;
        } else if (arg == "--stages") {
            options.stages = true;
        } else if (arg == "--hash") {
            options.hash = true;
        } else if (arg == "--dump") {
            options.dump = next();
        } else if (arg == "--json") {
            options.jsonPath = next();
        } else if (arg == "--csv") {
            options.csvPath = next();
        } else if (arg == "--vcsv") {
            options.validateCsvPath = next();
        } else {
            die("unknown argument '" + arg + "' (try --help)");
        }
    }

    if (!(options.fps > 0.0)) {
        die("--fps must be positive");
    }
    if (options.warmup < 0 || options.runs < 1 || options.frames < 1) {
        die("--warmup must be >= 0, --runs/--frames >= 1");
    }
    if (options.backend != "cpu" && options.backend != "metal" &&
        options.backend != "both") {
        die("--backend expects cpu, metal, or both");
    }

    const Grid grid = makeGrid(options);
    const SimSettings settings = plumeSettings(options);
    const BurnSettings burn = plumeBurn();
    const SourceSettings source = plumeSource();
    const double dt = 1.0 / options.fps;

    if (options.validate) {
        return runValidate(options, grid, settings, burn, source, dt);
    }
    if (options.stages) {
        if (options.backend == "cpu" || options.backend == "both") {
            runStagesCpu(options, grid, settings, burn, source, dt);
        }
        if (options.backend == "metal" || options.backend == "both") {
            runStagesMetal(options, grid, settings, burn, source, dt);
        }
        return 0;
    }
    return runBench(options, grid, settings, burn, source, dt);
}
