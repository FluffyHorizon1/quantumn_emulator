// quantumn_emulator — surface-code memory: logical error per round of a small surface-code memory on the chip.
//
// A wrapper over qpuforge's QEC code, used unchanged: qpuforge::prepare_memory (schedule, Pauli-frame program, detector
// error model, decoder) -> qpuforge::run_memory_frame (Pauli-frame sampling and decoding) for each round count ->
// qpuforge::fit_eps_per_round / fit_eps_per_round_err. The chip must be laid out as a rotated surface code
// (ChipDesign::surface_d > 0, e.g. qpuforge::gen0_surface17); any other chip is refused with qpuforge's own error.
//
// The numbers are model-based estimates, not measurements: the Pauli-frame model of qpuforge's noise model, with the
// detector error model's decoder.
#pragma once

#include "emulate.hpp"

#include <cstdint>
#include <stdexcept>
#include <string>
#include <vector>

namespace quantumn_emulator {

struct MemoryPoint {
    int d{0}, rounds{0};
    long shots{0}, logical_errors{0};
    double p_logical{0}, sem{0};          // P_L of this round count and its binomial standard error (qpuforge)
    double eps_per_round{0};              // from this P_L alone (qpuforge::eps_from_PL)
    double detection_rate{0}, round_ns{0};
};

struct SurfaceMemoryResult {
    int d{0};
    char basis{'Z'};
    long shots{0};
    std::uint64_t seed{0};
    std::vector<MemoryPoint> points;      // one per round count, in the order given
    double eps_per_round{0};              // qpuforge::fit_eps_per_round over the round counts
    double eps_per_round_err{0};          // qpuforge::fit_eps_per_round_err
};

// The seed used for round count r: the scheme of qpuforge's `qec` command (seed + r, and + 7919 for the X basis).
inline std::uint64_t surface_memory_seed(std::uint64_t seed, int rounds, char basis) {
    return seed + std::uint64_t(rounds) + (basis == 'X' ? 7919ULL : 0ULL);
}

inline SurfaceMemoryResult surface_memory(const Chip& chip, const DeviceModel& dev, const NoiseSpec& noise, const std::vector<int>& rounds,
                                          long shots, std::uint64_t seed, char basis = 'Z') {
    emulate_detail::require_same_chip(chip, dev, "surface_memory");
    emulate_detail::require_matching_noise(noise, dev, "surface_memory");
    if (rounds.empty()) throw std::invalid_argument("surface_memory: no round counts");
    if (shots < 1) throw std::invalid_argument("surface_memory: shots must be >= 1");
    SurfaceMemoryResult R;
    R.basis = basis;
    R.shots = shots;
    R.seed = seed;
    std::vector<qpuforge::MemoryResult> all;
    for (int r : rounds) {
        // prepare_memory throws qpuforge's own error for a chip that is not a surface-code layout.
        const qpuforge::MemorySetup M = qpuforge::prepare_memory(dev.design(), dev.report(), noise.model, r, basis);
        const qpuforge::MemoryResult m = qpuforge::run_memory_frame(M, shots, surface_memory_seed(seed, r, basis));
        MemoryPoint p;
        p.d = m.d;
        p.rounds = m.rounds;
        p.shots = m.shots;
        p.logical_errors = m.logical_errors;
        p.p_logical = m.p_logical;
        p.sem = m.p_logical_sem;
        p.eps_per_round = m.eps_per_round;
        p.detection_rate = m.detection_rate;
        p.round_ns = m.round_ns;
        R.points.push_back(p);
        R.d = m.d;
        all.push_back(m);
    }
    R.eps_per_round = qpuforge::fit_eps_per_round(all);
    R.eps_per_round_err = qpuforge::fit_eps_per_round_err(all);
    return R;
}

} // namespace quantumn_emulator
