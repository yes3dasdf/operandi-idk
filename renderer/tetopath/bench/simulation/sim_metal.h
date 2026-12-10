// simbench — Metal backend for the GPU smoke lab (G0).
#pragma once

#include <cstdint>
#include <memory>
#include <string>

#include "sim_types.h"

namespace simbench {

/// Dense Metal implementation of the same substep as `CpuSim`. Every stage is a
/// separate kernel; the whole frame is encoded into one command buffer unless
/// per-stage timings are requested. Stage timings are serialized (one command
/// buffer per stage, measured on the host) and flagged in `StageTimes`.
class MetalSim {
public:
    MetalSim();
    ~MetalSim();

    MetalSim(const MetalSim&) = delete;
    MetalSim& operator=(const MetalSim&) = delete;

    /// Load a pre-built `.metallib` (see run.sh). Call before `configure`.
    bool loadLibrary(const std::string& path, std::string* error = nullptr);
    bool available() const;
    bool supportsTextureFiltering() const;
    std::string deviceName() const;
    std::string lastError() const;

    void configure(const Grid& cellGrid, const SimSettings& settings,
                   const BurnSettings& burn = BurnSettings());
    void reset();
    void setSources(const SourceSettings& sources);

    /// One frame: sources, substep, burn. Waits for the GPU before returning.
    void step(double dt, StageTimes* stages = nullptr);

    /// Copy the current device fields into `state()`.
    void sync();

    SimState& state();
    const SimState& state() const;

    double divergenceRms();
    double pressureResidual();

    std::uint64_t hash();

private:
    struct Impl;
    std::unique_ptr<Impl> m_impl;
};

} // namespace simbench
