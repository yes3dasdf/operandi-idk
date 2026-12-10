#include "sim_cpu.h"

#include <algorithm>
#include <atomic>
#include <chrono>
#include <cmath>
#include <condition_variable>
#include <cstddef>
#include <functional>
#include <mutex>
#include <thread>
#include <utility>
#include <vector>

namespace simbench {
namespace {

using Clock = std::chrono::steady_clock;

double elapsedMs(Clock::time_point start) {
    return std::chrono::duration<double, std::milli>(Clock::now() - start).count();
}

/// Accumulates a stage duration when `enabled`.
class StageTimer {
public:
    StageTimer(double* target, bool enabled)
        : m_target(target), m_enabled(enabled), m_start(Clock::now()) {}
    ~StageTimer() {
        if (m_enabled && m_target != nullptr) {
            *m_target += elapsedMs(m_start);
        }
    }

private:
    double* m_target;
    bool m_enabled;
    Clock::time_point m_start;
};

double fitRange(double value, double low, double high) {
    if (high == low) {
        return value < high ? 0.0 : 1.0;
    }
    return std::clamp((value - low) / (high - low), 0.0, 1.0);
}

template <typename Visitor>
void forSphereVoxels(const Grid& grid, const Vec3& center, double radius,
                     double falloff, Visitor&& visit) {
    if (!(radius > 0.0)) {
        return;
    }
    const double radiusSquared = radius * radius;
    const Vec3 lower = grid.continuousCoordinate(center - Vec3(radius, radius, radius));
    const Vec3 upper = grid.continuousCoordinate(center + Vec3(radius, radius, radius));
    const int i0 = std::max(0, static_cast<int>(std::floor(lower.x)));
    const int j0 = std::max(0, static_cast<int>(std::floor(lower.y)));
    const int k0 = std::max(0, static_cast<int>(std::floor(lower.z)));
    const int i1 = std::min(grid.nx() - 1, static_cast<int>(std::ceil(upper.x)));
    const int j1 = std::min(grid.ny() - 1, static_cast<int>(std::ceil(upper.y)));
    const int k1 = std::min(grid.nz() - 1, static_cast<int>(std::ceil(upper.z)));

    for (int k = k0; k <= k1; ++k) {
        for (int j = j0; j <= j1; ++j) {
            for (int i = i0; i <= i1; ++i) {
                const double distanceSquared =
                    lengthSquared(grid.position(i, j, k) - center);
                if (distanceSquared > radiusSquared) {
                    continue;
                }
                const double weight =
                    falloff > 0.0
                        ? 1.0 - std::clamp(std::sqrt(distanceSquared) / radius, 0.0,
                                           1.0) *
                                    std::clamp(falloff, 0.0, 1.0)
                        : 1.0;
                visit(i, j, k, static_cast<float>(weight));
            }
        }
    }
}

// ---------------------------------------------------------------------------
// Minimal persistent worker pool. One job owns the pool at a time; a second
// caller (or a nested call) runs its chunks serially instead of blocking.
// ---------------------------------------------------------------------------

thread_local bool t_inPool = false;

class Pool {
public:
    explicit Pool(int threads) {
        int total = threads;
        if (total <= 0) {
            total = static_cast<int>(std::thread::hardware_concurrency());
        }
        total = std::max(1, std::min(total, 32));
        m_threadCount = total;
        m_threads.reserve(static_cast<std::size_t>(total - 1));
        for (int index = 1; index < total; ++index) {
            m_threads.emplace_back([this] { workerLoop(); });
        }
    }

    ~Pool() {
        {
            std::lock_guard<std::mutex> lock(m_mutex);
            m_stop.store(true);
        }
        m_wake.notify_all();
        for (std::thread& thread : m_threads) {
            thread.join();
        }
    }

    int threadCount() const { return m_threadCount; }

    void run(int taskCount, const std::function<void(int)>& body) {
        if (taskCount <= 0) {
            return;
        }
        if (m_threads.empty() || t_inPool) {
            for (int task = 0; task < taskCount; ++task) {
                body(task);
            }
            return;
        }

        std::unique_lock<std::mutex> jobLock(m_jobMutex, std::try_to_lock);
        if (!jobLock.owns_lock()) {
            for (int task = 0; task < taskCount; ++task) {
                body(task);
            }
            return;
        }

        {
            std::lock_guard<std::mutex> lock(m_mutex);
            m_job = &body;
            m_taskCount = taskCount;
            m_nextTask.store(0, std::memory_order_relaxed);
            m_remaining.store(taskCount, std::memory_order_relaxed);
            // Every worker must acknowledge this generation before `run`
            // returns. The pointer stored in `m_job` points at a temporary the
            // caller owns, so returning while a worker is still about to start
            // (or still inside) drain would let the next job overwrite the
            // pointer while a straggler dereferences the destroyed function.
            m_ack.store(static_cast<int>(m_threads.size()), std::memory_order_relaxed);
            m_generation.fetch_add(1, std::memory_order_release);
        }
        m_wake.notify_all();

        t_inPool = true;
        drain(body, taskCount);
        t_inPool = false;

        std::unique_lock<std::mutex> lock(m_mutex);
        m_done.wait(lock, [this] { return m_remaining.load() == 0; });
        m_acksDone.wait(lock, [this] { return m_ack.load() == 0; });
        m_job = nullptr;
        m_taskCount = 0;
    }

private:
    void drain(const std::function<void(int)>& body, int taskCount) {
        int task = m_nextTask.fetch_add(1, std::memory_order_relaxed);
        while (task < taskCount) {
            body(task);
            if (m_remaining.fetch_sub(1, std::memory_order_acq_rel) == 1) {
                std::lock_guard<std::mutex> lock(m_mutex);
                m_done.notify_all();
            }
            task = m_nextTask.fetch_add(1, std::memory_order_relaxed);
        }
    }

    void workerLoop() {
        std::uint64_t seen = 0;
        while (true) {
            const std::function<void(int)>* job = nullptr;
            int taskCount = 0;
            {
                std::unique_lock<std::mutex> lock(m_mutex);
                m_wake.wait(lock, [this, &seen] {
                    return m_stop.load() || m_generation.load() != seen;
                });
                if (m_stop.load()) {
                    return;
                }
                seen = m_generation.load();
                job = m_job;
                taskCount = m_taskCount;
            }
            if (job != nullptr) {
                t_inPool = true;
                drain(*job, taskCount);
                t_inPool = false;
            }
            if (m_ack.fetch_sub(1, std::memory_order_acq_rel) == 1) {
                std::lock_guard<std::mutex> lock(m_mutex);
                m_acksDone.notify_all();
            }
        }
    }

    int m_threadCount = 1;
    std::vector<std::thread> m_threads;
    std::mutex m_mutex;
    std::mutex m_jobMutex;
    std::condition_variable m_wake;
    std::condition_variable m_done;
    std::condition_variable m_acksDone;
    const std::function<void(int)>* m_job = nullptr;
    int m_taskCount = 0;
    std::atomic<int> m_nextTask{0};
    std::atomic<int> m_remaining{0};
    std::atomic<int> m_ack{0};
    std::atomic<std::uint64_t> m_generation{0};
    std::atomic<bool> m_stop{false};

};

} // namespace

// ---------------------------------------------------------------------------
// CPU solver.
// ---------------------------------------------------------------------------

struct CpuSim::Impl {
    explicit Impl(int threads) : pool(threads) {}

    mutable Pool pool;
    SimSettings settings;
    BurnSettings burnSettings;
    SourceSettings sources;
    SimState state;
    std::vector<double> rhs;

    int threads() const { return pool.threadCount(); }

    template <typename Fn> void parallelZSlices(int nz, Fn&& body) const {
        if (nz <= 0) {
            return;
        }
        const int chunks = std::min(nz, std::max(1, threads()) * 2);
        if (chunks <= 1) {
            body(0, nz);
            return;
        }
        pool.run(chunks, [&](int chunk) {
            const int begin =
                static_cast<int>(static_cast<long long>(nz) * chunk / chunks);
            const int end =
                static_cast<int>(static_cast<long long>(nz) * (chunk + 1) / chunks);
            body(begin, end);
        });
    }

    void configure(const Grid& cellGrid, const SimSettings& inSettings,
                   const BurnSettings& inBurn) {
        settings = inSettings;
        burnSettings = inBurn;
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
        rhs.assign(state.cellGrid.sampleCount(), 0.0);
    }

    void reset() {
        const Grid& g = state.cellGrid;
        state.velocity = VectorField::mac(g);
        state.density = Field(g, 0.0f);
        state.temperature = Field(g, 0.0f);
        state.goalDivergence = Field(g, 0.0f);
        state.pressure = Field(g, 0.0f);
        state.pressure.borderMode = BorderMode::Clamp;
        state.divergence = Field(g, 0.0f);
        state.flame = Field(g, 0.0f);
        state.flame.borderMode = BorderMode::Constant;
        state.flame.borderValue = 0.0f;
        rhs.assign(g.sampleCount(), 0.0);
    }

    void applySources(double dt) {
        if (!sources.enabled || !(sources.radius > 0.0)) {
            return;
        }
        const Vec3 center = sources.center;
        const double radius = sources.radius;
        const double falloff = sources.falloff;
        const float amount = sources.amount;

        // The plume sources flame and temperature only; smoke is emitted
        // by burn(), exactly like the graph. Sourcing density here would make
        // the oracle brighter than the product plume.
        for (Field* field : {&state.temperature, &state.flame}) {
            forSphereVoxels(field->grid, center, radius, falloff,
                            [&](int i, int j, int k, float weight) {
                                field->setVoxel(i, j, k, amount * weight);
                            });
        }

        const Vec3 value = sources.velocity * dt;
        for (int axis = 0; axis < 3; ++axis) {
            if (value[axis] == 0.0) {
                continue;
            }
            Field& component = state.velocity.component(axis);
            forSphereVoxels(component.grid, center, radius, falloff,
                            [&](int i, int j, int k, float weight) {
                                component.addVoxel(
                                    i, j, k,
                                    static_cast<float>(value[axis]) * weight);
                            });
        }
    }

    void scaleField(Field& field, double factor) {
        if (!(factor != 1.0)) {
            return;
        }
        const float f = static_cast<float>(factor);
        for (float& value : field.values) {
            value *= f;
        }
    }

    void applyDissipation(double dt) {
        const auto dissipate = [&](Field& field, double rate) {
            if (rate > 0.0) {
                scaleField(field, std::pow(std::max(0.0, 1.0 - rate), dt));
            }
        };
        dissipate(state.density, settings.densityDissipation);
        dissipate(state.temperature, settings.temperatureDissipation);
    }

    void applyCooling(double dt) {
        if (settings.temperatureCooling > 0.0) {
            scaleField(state.temperature,
                       std::pow(std::max(0.0, 1.0 - settings.temperatureCooling), dt));
        }
    }

    void advectVelocity(double dt) {
        VectorField next = state.velocity;
        for (int axis = 0; axis < 3; ++axis) {
            Field& destination = next.component(axis);
            const Field& source = state.velocity.component(axis);
            const Grid& grid = source.grid;
            parallelZSlices(grid.nz(), [&](int kBegin, int kEnd) {
                for (int k = kBegin; k < kEnd; ++k) {
                    for (int j = 0; j < grid.ny(); ++j) {
                        for (int i = 0; i < grid.nx(); ++i) {
                            const Vec3 position = grid.position(i, j, k);
                            const Vec3 velocity = state.velocity.sample(position);
                            const Vec3 traced = position - velocity * dt;
                            destination.setVoxel(i, j, k, source.sample(traced));
                        }
                    }
                }
            });
        }
        state.velocity = std::move(next);
    }

    void advectScalars(double dt) {
        Field nextDensity = state.density;
        Field nextTemperature = state.temperature;
        Field nextGoal = state.goalDivergence;
        const Grid& grid = state.cellGrid;
        parallelZSlices(grid.nz(), [&](int kBegin, int kEnd) {
            for (int k = kBegin; k < kEnd; ++k) {
                for (int j = 0; j < grid.ny(); ++j) {
                    for (int i = 0; i < grid.nx(); ++i) {
                        const Vec3 position = grid.position(i, j, k);
                        const Vec3 velocity = state.velocity.sample(position);
                        const Vec3 traced = position - velocity * dt;
                        nextDensity.setVoxel(i, j, k, state.density.sample(traced));
                        nextTemperature.setVoxel(i, j, k,
                                                state.temperature.sample(traced));
                        nextGoal.setVoxel(i, j, k,
                                         state.goalDivergence.sample(traced));
                    }
                }
            }
        });
        state.density = std::move(nextDensity);
        state.temperature = std::move(nextTemperature);
        state.goalDivergence = std::move(nextGoal);
    }

    void advectFlame(double dt) {
        const Grid& grid = state.flame.grid;
        Field next = state.flame;
        parallelZSlices(grid.nz(), [&](int kBegin, int kEnd) {
            for (int k = kBegin; k < kEnd; ++k) {
                for (int j = 0; j < grid.ny(); ++j) {
                    for (int i = 0; i < grid.nx(); ++i) {
                        const Vec3 position = grid.position(i, j, k);
                        const Vec3 velocity = state.velocity.sample(position);
                        const Vec3 traced = position - velocity * dt;
                        next.setVoxel(i, j, k, state.flame.sample(traced));
                    }
                }
            }
        });
        state.flame = std::move(next);
    }

    void applyBuoyancy(double dt) {
        const Vec3 direction = normalized(settings.buoyancyDirection);
        if (lengthSquared(direction) <= 0.0 || settings.buoyancy == 0.0) {
            return;
        }
        for (int axis = 0; axis < 3; ++axis) {
            if (direction[axis] == 0.0) {
                continue;
            }
            Field& component = state.velocity.component(axis);
            const Grid& grid = component.grid;
            const int last = grid.dimsAt(axis) - 1;
            parallelZSlices(grid.nz(), [&](int kBegin, int kEnd) {
                for (int k = kBegin; k < kEnd; ++k) {
                    for (int j = 0; j < grid.ny(); ++j) {
                        for (int i = 0; i < grid.nx(); ++i) {
                            const int coordinate = axis == 0 ? i : (axis == 1 ? j : k);
                            if (coordinate <= 0 || coordinate >= last) {
                                continue;
                            }
                            const Vec3 position = grid.position(i, j, k);
                            const double excess =
                                static_cast<double>(state.temperature.sample(position)) -
                                settings.ambientTemperature;
                            component.addVoxel(
                                i, j, k,
                                static_cast<float>(excess * settings.buoyancy * dt *
                                                   direction[axis]));
                        }
                    }
                }
            });
        }
    }

    void computeDivergence(Field& divergence) const {
        divergence.fill(0.0f);
        if (!state.cellGrid.valid() || state.velocity.empty()) {
            return;
        }
        const Vec3 h = state.cellGrid.voxelSize;
        const double invHx = 1.0 / h.x;
        const double invHy = 1.0 / h.y;
        const double invHz = 1.0 / h.z;

        const Field& vx = state.velocity.x;
        const Field& vy = state.velocity.y;
        const Field& vz = state.velocity.z;
        const int nx = state.cellGrid.nx();
        const int ny = state.cellGrid.ny();
        const int nz = state.cellGrid.nz();
        const std::size_t rowStride = static_cast<std::size_t>(nx);
        const std::size_t sliceStride = rowStride * static_cast<std::size_t>(ny);

        const float* vxData = vx.values.data();
        const float* vyData = vy.values.data();
        const float* vzData = vz.values.data();
        float* out = divergence.values.data();

        const std::size_t vxRow = static_cast<std::size_t>(vx.nx());
        const std::size_t vxSlice = vxRow * static_cast<std::size_t>(vx.ny());
        const std::size_t vyRow = static_cast<std::size_t>(vy.nx());
        const std::size_t vySlice = vyRow * static_cast<std::size_t>(vy.ny());
        const std::size_t vzRow = static_cast<std::size_t>(vz.nx());
        const std::size_t vzSlice = vzRow * static_cast<std::size_t>(vz.ny());

        parallelZSlices(nz, [&](int kBegin, int kEnd) {
            for (int k = kBegin; k < kEnd; ++k) {
                const std::size_t outSlice = sliceStride * static_cast<std::size_t>(k);
                const std::size_t vxSl = vxSlice * static_cast<std::size_t>(k);
                const std::size_t vySl = vySlice * static_cast<std::size_t>(k);
                const std::size_t vzSl = vzSlice * static_cast<std::size_t>(k);
                for (int j = 0; j < ny; ++j) {
                    const std::size_t outRow =
                        outSlice + rowStride * static_cast<std::size_t>(j);
                    const std::size_t vxR = vxSl + vxRow * static_cast<std::size_t>(j);
                    const std::size_t vyR = vySl + vyRow * static_cast<std::size_t>(j);
                    const std::size_t vzR = vzSl + vzRow * static_cast<std::size_t>(j);
                    for (int i = 0; i < nx; ++i) {
                        const std::size_t ii = static_cast<std::size_t>(i);
                        const double dvx =
                            (static_cast<double>(vxData[vxR + ii + 1]) -
                             static_cast<double>(vxData[vxR + ii])) *
                            invHx;
                        const double dvy =
                            (static_cast<double>(vyData[vyR + ii + vyRow]) -
                             static_cast<double>(vyData[vyR + ii])) *
                            invHy;
                        const double dvz =
                            (static_cast<double>(vzData[vzR + ii + vzSlice]) -
                             static_cast<double>(vzData[vzR + ii])) *
                            invHz;
                        out[outRow + ii] = static_cast<float>(dvx + dvy + dvz);
                    }
                }
            }
        });
    }

    void solvePressure() {
        const std::size_t count = state.cellGrid.sampleCount();
        if (count == 0 || rhs.size() != count) {
            return;
        }
        const Vec3 h = state.cellGrid.voxelSize;
        const double invHx2 = 1.0 / (h.x * h.x);
        const double invHy2 = 1.0 / (h.y * h.y);
        const double invHz2 = 1.0 / (h.z * h.z);
        const int nx = state.cellGrid.nx();
        const int ny = state.cellGrid.ny();
        const int nz = state.cellGrid.nz();
        const std::size_t rowStride = static_cast<std::size_t>(nx);
        const std::size_t sliceStride = rowStride * static_cast<std::size_t>(ny);
        const double omega = std::clamp(settings.sorOmega, 0.01, 1.99);

        std::vector<double> pressure(count, 0.0);
        for (std::size_t index = 0; index < count; ++index) {
            pressure[index] = static_cast<double>(state.pressure.values[index]);
        }

        const bool openBox = settings.anyOpen();
        if (!openBox) {
            double mean = 0.0;
            for (double value : pressure) {
                mean += value;
            }
            mean /= static_cast<double>(count);
            for (double& value : pressure) {
                value -= mean;
            }
        }

        const bool xMinOpen = openBox && settings.faceOpen(kXMin);
        const bool xMaxOpen = openBox && settings.faceOpen(kXMax);
        const bool yMinOpen = openBox && settings.faceOpen(kYMin);
        const bool yMaxOpen = openBox && settings.faceOpen(kYMax);
        const bool zMinOpen = openBox && settings.faceOpen(kZMin);
        const bool zMaxOpen = openBox && settings.faceOpen(kZMax);

        const double diagonalInterior = 2.0 * (invHx2 + invHy2 + invHz2);
        const double inverseDiagonalInterior = 1.0 / diagonalInterior;
        double* p = pressure.data();
        const double* rhsData = rhs.data();

        /// `out` is written in place for SOR; Jacobi reads the previous
        /// iteration from `p` and writes the next one into `out`.
        auto relax = [&](double* out, int i, int j, int k, bool jacobi) {
            const std::size_t index = state.cellGrid.index(i, j, k);
            double neighborSum = 0.0;
            double diagonal = 0.0;
            if (i > 0) {
                neighborSum += p[index - 1] * invHx2;
                diagonal += invHx2;
            } else if (xMinOpen) {
                diagonal += invHx2;
            }
            if (i + 1 < nx) {
                neighborSum += p[index + 1] * invHx2;
                diagonal += invHx2;
            } else if (xMaxOpen) {
                diagonal += invHx2;
            }
            if (j > 0) {
                neighborSum += p[index - rowStride] * invHy2;
                diagonal += invHy2;
            } else if (yMinOpen) {
                diagonal += invHy2;
            }
            if (j + 1 < ny) {
                neighborSum += p[index + rowStride] * invHy2;
                diagonal += invHy2;
            } else if (yMaxOpen) {
                diagonal += invHy2;
            }
            if (k > 0) {
                neighborSum += p[index - sliceStride] * invHz2;
                diagonal += invHz2;
            } else if (zMinOpen) {
                diagonal += invHz2;
            }
            if (k + 1 < nz) {
                neighborSum += p[index + sliceStride] * invHz2;
                diagonal += invHz2;
            } else if (zMaxOpen) {
                diagonal += invHz2;
            }
            const double target =
                diagonal > 0.0 ? (neighborSum - rhsData[index]) / diagonal : 0.0;
            const double previous = jacobi ? p[index] : out[index];
            out[index] = previous + omega * (target - previous);
        };

        // Jacobi reads only the previous iteration, so it can relax every cell
        // in one pass at the cost of a second pressure buffer and slower
        // convergence. G1 measures that trade against red-black SOR.
        if (settings.solver == Solver::Jacobi) {
            std::vector<double> next(count);
            const int iterations = std::max(0, settings.projectionIterations);
            for (int iteration = 0; iteration < iterations; ++iteration) {
                parallelZSlices(nz, [&](int kBegin, int kEnd) {
                    for (int k = kBegin; k < kEnd; ++k) {
                        for (int j = 0; j < ny; ++j) {
                            for (int i = 0; i < nx; ++i) {
                                relax(next.data(), i, j, k, true);
                            }
                        }
                    }
                });
                pressure.swap(next);
                p = pressure.data();
            }
            if (openBox) {
                for (std::size_t index = 0; index < count; ++index) {
                    state.pressure.values[index] = static_cast<float>(p[index]);
                }
            } else {
                double pressureMean = 0.0;
                for (double value : pressure) {
                    pressureMean += value;
                }
                pressureMean /= static_cast<double>(count);
                for (std::size_t index = 0; index < count; ++index) {
                    state.pressure.values[index] =
                        static_cast<float>(p[index] - pressureMean);
                }
            }
            return;
        }

        const bool degenerate = nx < 3 || ny < 3 || nz < 3;

        auto sweepColor = [&](int color) {
            parallelZSlices(nz, [&](int kBegin, int kEnd) {
                for (int k = kBegin; k < kEnd; ++k) {
                    const std::size_t slice =
                        sliceStride * static_cast<std::size_t>(k);
                    const bool kInterior = k > 0 && k + 1 < nz;
                    if (degenerate) {
                        for (int j = 0; j < ny; ++j) {
                            for (int i = 0; i < nx; ++i) {
                                if (((i + j + k) & 1) == color) {
                                    relax(p, i, j, k, false);
                                }
                            }
                        }
                        continue;
                    }
                    const int kParity = k & 1;
                    for (int j = 0; j < ny; ++j) {
                        const std::size_t row =
                            slice + rowStride * static_cast<std::size_t>(j);
                        const int parity = (color ^ (j & 1) ^ kParity) & 1;
                        if (parity == 0) {
                            relax(p, 0, j, k, false);
                        }
                        if (((nx - 1) & 1) == parity) {
                            relax(p, nx - 1, j, k, false);
                        }

                        const int start = parity == 0 ? 2 : 1;
                        if (kInterior && j > 0 && j + 1 < ny) {
                            for (int i = start; i + 1 < nx; i += 2) {
                                const std::size_t index =
                                    row + static_cast<std::size_t>(i);
                                const double center = p[index];
                                const double neighborSum =
                                    (p[index - 1] + p[index + 1]) * invHx2 +
                                    (p[index - rowStride] + p[index + rowStride]) *
                                        invHy2 +
                                    (p[index - sliceStride] +
                                     p[index + sliceStride]) *
                                        invHz2;
                                const double target =
                                    (neighborSum - rhsData[index]) *
                                    inverseDiagonalInterior;
                                p[index] = center + omega * (target - center);
                            }
                        } else {
                            for (int i = start; i + 1 < nx; i += 2) {
                                relax(p, i, j, k, false);
                            }
                        }
                    }
                }
            });
        };

        const int iterations = std::max(0, settings.projectionIterations);
        for (int iteration = 0; iteration < iterations; ++iteration) {
            sweepColor(0);
            sweepColor(1);
        }

        if (openBox) {
            for (std::size_t index = 0; index < count; ++index) {
                state.pressure.values[index] = static_cast<float>(pressure[index]);
            }
        } else {
            double pressureMean = 0.0;
            for (double value : pressure) {
                pressureMean += value;
            }
            pressureMean /= static_cast<double>(count);
            for (std::size_t index = 0; index < count; ++index) {
                state.pressure.values[index] =
                    static_cast<float>(pressure[index] - pressureMean);
            }
        }
    }

    double pressureResidual() const {
        return relativePressureResidual(state.cellGrid, settings,
                                        state.pressure.values.data(), rhs.data());
    }

    void subtractPressureGradient() {
        const Vec3 h = state.cellGrid.voxelSize;
        for (int axis = 0; axis < 3; ++axis) {
            Field& component = state.velocity.component(axis);
            const Grid& grid = component.grid;
            const int cells = state.cellGrid.dimsAt(axis);
            const double inverseSpacing = 1.0 / h[axis];
            parallelZSlices(grid.nz(), [&](int kBegin, int kEnd) {
                for (int k = kBegin; k < kEnd; ++k) {
                    for (int j = 0; j < grid.ny(); ++j) {
                        for (int i = 0; i < grid.nx(); ++i) {
                            const int face = axis == 0 ? i : (axis == 1 ? j : k);
                            if (face <= 0 || face >= cells) {
                                continue;
                            }
                            const int li = axis == 0 ? face - 1 : i;
                            const int lj = axis == 1 ? face - 1 : j;
                            const int lk = axis == 2 ? face - 1 : k;
                            const int ri = axis == 0 ? face : i;
                            const int rj = axis == 1 ? face : j;
                            const int rk = axis == 2 ? face : k;
                            const double gradient =
                                (static_cast<double>(
                                     state.pressure.voxel(ri, rj, rk)) -
                                 static_cast<double>(
                                     state.pressure.voxel(li, lj, lk))) *
                                inverseSpacing;
                            component.addVoxel(
                                i, j, k, static_cast<float>(-gradient));
                        }
                    }
                }
            });
        }
    }

    void enforceBoundary() {
        if (state.velocity.empty()) {
            return;
        }
        for (int axis = 0; axis < 3; ++axis) {
            Field& component = state.velocity.component(axis);
            const Grid& grid = component.grid;
            const int last = grid.dimsAt(axis) - 1;
            const int lowFace = axis * 2;
            const int highFace = lowFace + 1;
            const bool lowOpen = settings.faceOpen(lowFace);
            const bool highOpen = settings.faceOpen(highFace);
            parallelZSlices(grid.nz(), [&](int kBegin, int kEnd) {
                for (int k = kBegin; k < kEnd; ++k) {
                    for (int j = 0; j < grid.ny(); ++j) {
                        for (int i = 0; i < grid.nx(); ++i) {
                            const int coordinate = axis == 0 ? i : (axis == 1 ? j : k);
                            if (coordinate != 0 && coordinate != last) {
                                continue;
                            }
                            const bool open = coordinate == 0 ? lowOpen : highOpen;
                            if (open) {
                                const int neighbour = coordinate == 0 ? 1 : last - 1;
                                const int ni = axis == 0 ? neighbour : i;
                                const int nj = axis == 1 ? neighbour : j;
                                const int nk = axis == 2 ? neighbour : k;
                                component.setVoxel(i, j, k,
                                                   component.voxel(ni, nj, nk));
                                continue;
                            }
                            component.setVoxel(i, j, k, 0.0f);
                        }
                    }
                }
            });
        }
    }

    void burn(double dt, StageTimes* stages) {
        if (!(dt > 0.0) || state.flame.empty()) {
            return;
        }
        StageTimer timer(stages != nullptr ? &stages->burn : nullptr,
                         stages != nullptr);
        const double rate = burnSettings.lifespan > 0.0 ? 1.0 / burnSettings.lifespan : 0.0;
        const double control = std::max(0.0, static_cast<double>(burnSettings.consumptionControl));
        const double effectiveRate = rate * control;
        const bool consuming = burnSettings.consume && effectiveRate > 0.0;

        const std::size_t count = state.flame.size();
        std::vector<float>& flameValues = state.flame.values;
        std::vector<float>& densityValues = state.density.values;
        std::vector<float>& temperatureValues = state.temperature.values;
        std::vector<float>& divergenceValues = state.goalDivergence.values;

        for (std::size_t index = 0; index < count; ++index) {
            const double source = static_cast<double>(flameValues[index]);
            double remaining = source;
            double timeModifier = 1.0;

            if (consuming) {
                const double decay = std::min(source, effectiveRate * dt);
                remaining = std::max(0.0, source - decay);
                timeModifier = effectiveRate > 0.0 ? decay / (effectiveRate * dt) : 0.0;
            }
            flameValues[index] = static_cast<float>(remaining);

            if (burnSettings.emitSmoke) {
                double smokeRate =
                    fitRange(remaining, burnSettings.smokeSourceMin, burnSettings.smokeSourceMax) *
                    static_cast<double>(burnSettings.smokeAmount);
                if (consuming) {
                    smokeRate *= timeModifier;
                }
                densityValues[index] = static_cast<float>(std::max(
                    static_cast<double>(densityValues[index]), smokeRate));
            }

            if (burnSettings.emitTemperature) {
                const double target =
                    fitRange(remaining, burnSettings.temperatureSourceMin,
                             burnSettings.temperatureSourceMax) *
                    static_cast<double>(burnSettings.temperatureAmount);
                if (static_cast<double>(temperatureValues[index]) < target) {
                    const double blend =
                        std::exp(-burnSettings.temperaturePullStrength * dt);
                    const double blended =
                        target + (static_cast<double>(temperatureValues[index]) - target) *
                                     blend;
                    temperatureValues[index] =
                        static_cast<float>(std::max(0.0, blended));
                }
            }

            if (burnSettings.emitExpansion) {
                double expansion =
                    fitRange(remaining, burnSettings.expansionSourceMin,
                             burnSettings.expansionSourceMax) *
                    static_cast<double>(burnSettings.expansionAmount);
                if (consuming) {
                    expansion *= timeModifier;
                }
                divergenceValues[index] = static_cast<float>(
                    static_cast<double>(divergenceValues[index]) + expansion);
            }
        }
    }

    void step(double dt, StageTimes* stages) {
        const bool timed = stages != nullptr;
        {
            StageTimer timer((stages != nullptr ? &stages->sources : nullptr), timed);
            applySources(dt);
        }
        {
            StageTimer timer((stages != nullptr ? &stages->dissipation : nullptr), timed);
            applyDissipation(dt);
        }
        {
            StageTimer timer((stages != nullptr ? &stages->cooling : nullptr), timed);
            applyCooling(dt);
        }
        {
            StageTimer timer((stages != nullptr ? &stages->advectVelocity : nullptr), timed);
            advectVelocity(dt);
        }
        {
            StageTimer timer((stages != nullptr ? &stages->advectScalars : nullptr), timed);
            advectScalars(dt);
        }
        {
            StageTimer timer((stages != nullptr ? &stages->advectFlame : nullptr), timed);
            advectFlame(dt);
        }
        {
            StageTimer timer((stages != nullptr ? &stages->buoyancy : nullptr), timed);
            applyBuoyancy(dt);
        }
        {
            StageTimer timer((stages != nullptr ? &stages->divergence : nullptr), timed);
            computeDivergence(state.divergence);
        }
        {
            StageTimer timer((stages != nullptr ? &stages->solve : nullptr), timed);
            const std::size_t count = state.cellGrid.sampleCount();
            rhs.resize(count);
            for (std::size_t index = 0; index < count; ++index) {
                rhs[index] =
                    static_cast<double>(state.divergence.values[index]) -
                    static_cast<double>(state.goalDivergence.values[index]);
            }
            if (!settings.anyOpen()) {
                double mean = 0.0;
                for (double value : rhs) {
                    mean += value;
                }
                mean /= static_cast<double>(count);
                for (double& value : rhs) {
                    value -= mean;
                }
            }
            solvePressure();
        }
        {
            StageTimer timer((stages != nullptr ? &stages->gradient : nullptr), timed);
            subtractPressureGradient();
        }
        {
            StageTimer timer((stages != nullptr ? &stages->boundary : nullptr), timed);
            enforceBoundary();
            state.goalDivergence.fill(0.0f);
            computeDivergence(state.divergence);
        }
        burn(dt, stages);
    }
};

CpuSim::CpuSim(int threads) : m_impl(new Impl(threads)) {}
CpuSim::~CpuSim() = default;

void CpuSim::configure(const Grid& cellGrid, const SimSettings& settings,
                       const BurnSettings& burn) {
    m_impl->configure(cellGrid, settings, burn);
}

void CpuSim::reset() { m_impl->reset(); }

void CpuSim::setSources(const SourceSettings& sources) { m_impl->sources = sources; }

void CpuSim::step(double dt, StageTimes* stages) { m_impl->step(dt, stages); }

SimState& CpuSim::state() { return m_impl->state; }
const SimState& CpuSim::state() const { return m_impl->state; }

int CpuSim::threadCount() const { return m_impl->threads(); }

double CpuSim::pressureResidual() const { return m_impl->pressureResidual(); }

double CpuSim::divergenceRms() const {
    if (!m_impl->state.cellGrid.valid()) {
        return 0.0;
    }
    Field divergence(m_impl->state.cellGrid, 0.0f);
    m_impl->computeDivergence(divergence);
    double sum = 0.0;
    for (float value : divergence.values) {
        const double sample = static_cast<double>(value);
        sum += sample * sample;
    }
    return std::sqrt(sum / static_cast<double>(divergence.size()));
}

std::uint64_t CpuSim::hash() const { return hashState(m_impl->state); }

} // namespace simbench
