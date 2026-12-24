// quantumn_emulator — surface-code memory, wrapped over qpuforge's QEC.
//
// Logical error per round of a small surface-code memory is the number that ties a chip design to error correction.
// qpuforge already implements the experiment, the Pauli-frame sampler and the fit. This calls them and does not
// reimplement any of them:
//   qpuforge::prepare_memory, qpuforge::run_memory_frame, qpuforge::fit_eps_per_round.
// Every number is a model-based estimate of that sampler on the chip's noise model, not a measurement.
//
// The chip, the device model and the noise model must describe the same design. A chip that is not a surface-code
// layout is refused by qpuforge::prepare_memory ("chip is not a surface-code layout"), and that error is left as
// qpuforge raised it.
#pragma once

#include "emulate.hpp"

#include <cstdint>
#include <stdexcept>
#include <string>
#include <utility>
#include <vector>

namespace quantumn_emulator {

// One round count of a memory experiment. p_logical and sem are that round count's logical error rate and its
// binomial standard error. eps_per_round is the single logical error per round fitted across every round count in
// the call (qpuforge::fit_eps_per_round), so it is the same on every point.
struct MemoryPoint {
    int d{0};
    int rounds{0};
    double p_logical{0};
    double sem{0};
    double eps_per_round{0};
};

// rounds: the round counts to sample, each with `shots` shots. basis is 'Z' or 'X'.
inline std::vector<MemoryPoint> surface_memory(const Chip& chip, const DeviceModel& dev, const NoiseSpec& noise,
                                                std::vector<int> rounds, long shots, std::uint64_t seed, char basis = 'Z') {
    emulate_detail::require_same_chip(chip, dev, "surface_memory");
    if (!noise.design_sha256.empty() && noise.design_sha256 != emulate_detail::design_hash(dev.design()))
        throw std::invalid_argument("surface_memory: the NoiseSpec was made for another chip, or for other materials values");
    {   // A NoiseModel set by hand has no design hash, so the check above does not see it. qpuforge indexes these
        // per-qubit vectors by physical qubit without a bounds check. All six must fit the chip, as for Emulator, also
        // P1_init, which the Pauli-frame sampler does not read.
        const std::size_t n = dev.report().q.size();
        const qpuforge::NoiseModel& m = noise.model;
        if (m.T1_ns.size() != n || m.Tphi_ns.size() != n || m.p_thermal.size() != n || m.P1_init.size() != n || m.ro01.size() != n ||
            m.ro10.size() != n)
            throw std::invalid_argument("surface_memory: the NoiseSpec does not match the chip's qubit count");
    }
    if (rounds.empty()) throw std::invalid_argument("surface_memory: rounds is empty");
    if (shots < 1) throw std::invalid_argument("surface_memory: shots must be at least 1");
    if (basis != 'Z' && basis != 'X') throw std::invalid_argument("surface_memory: basis must be 'Z' or 'X'");
    for (int R : rounds)
        if (R < 1) throw std::invalid_argument("surface_memory: each round count must be at least 1");

    std::vector<qpuforge::MemoryResult> raw;
    raw.reserve(rounds.size());
    for (int R : rounds) {
        // prepare_memory throws std::runtime_error when the chip is not a surface-code layout. That is qpuforge's
        // error, and it is not wrapped.
        // The same seed is used for every round count, so the points are correlated. That is acceptable for
        // qpuforge::fit_eps_per_round, and it keeps each point equal to a direct run_memory_frame call at this seed.
        const qpuforge::MemorySetup M = qpuforge::prepare_memory(dev.design(), dev.report(), noise.model, R, basis);
        raw.push_back(qpuforge::run_memory_frame(M, shots, seed));
    }
    const double eps = qpuforge::fit_eps_per_round(raw);
    std::vector<MemoryPoint> out;
    out.reserve(raw.size());
    for (const auto& r : raw) {
        MemoryPoint p;
        p.d = r.d;
        p.rounds = r.rounds;
        p.p_logical = r.p_logical;
        p.sem = r.p_logical_sem;
        p.eps_per_round = eps;
        out.push_back(p);
    }
    return out;
}

} // namespace quantumn_emulator
