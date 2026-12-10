// simbench — CPU oracle for the GPU smoke lab.
#pragma once

#include <memory>

#include "sim_types.h"

namespace simbench {

/// Dense CPU reference solve: the same operator ordering and fused passes as
/// tetosim's S7 `SmokeSolver` (dissipation, cooling, fused advection, buoyancy,
/// red-black SOR projection, boundary, burn), but with a fixed iteration budget
/// so the comparison against Metal is deterministic and termination-free.
class CpuSim {
public:
    /// `threads == 0` uses the platform's hardware concurrency.
    explicit CpuSim(int threads = 0);
    ~CpuSim();

    CpuSim(const CpuSim&) = delete;
    CpuSim& operator=(const CpuSim&) = delete;

    void configure(const Grid& cellGrid, const SimSettings& settings,
                   const BurnSettings& burn = BurnSettings());
    void reset();
    void setSources(const SourceSettings& sources);

    /// One frame: sources, substep, burn.
    void step(double dt, StageTimes* stages = nullptr);

    SimState& state();
    const SimState& state() const;

    int threadCount() const;

    double divergenceRms() const;
    /// Relative L2 residual of the pressure system at the last solve.
    double pressureResidual() const;
    std::uint64_t hash() const;

private:
    struct Impl;
    std::unique_ptr<Impl> m_impl;
};

} // namespace simbench
