// quantumn_emulator — NoiseSpec and Emulator: noisy runs of circuits on a Chip, over qpuforge.
//
// One entry point that composes qpuforge's own pieces without reimplementing any of them:
//   qpuforge::noise_model  -> NoiseSpec (named sources can be switched off; forwards to NoiseModel::disable)
//   qpuforge::chip_graph + qpuforge::compile -> Schedule (layout, routing, native gates, timed moments)
//   Trajectories backend: qpuforge::run (state-vector trajectories, seeded per trajectory from (seed, index))
//   Density backend:      qpuforge::execute on a qpuforge::DensityMatrix (exact, 10 active qubits or fewer), returning rho
// check_density() reports the trace error, the Hermiticity error and the smallest eigenvalue of a density matrix
// (qpuforge::sym_eigen on the real 2N x 2N embedding), so trace and positivity can be checked after any run.
//
// The pieces must describe the same chip: a DeviceModel built from the Chip's design (after its sidecar), a NoiseSpec
// made from that DeviceModel, and Schedules whose two-qubit gates use the chip's couplers. Each is checked.
//
// Results are model-based estimates, not measurements: they describe qpuforge's noise model on the chip's inputs.
#pragma once

#include "chip.hpp"
#include "device.hpp"

#include <algorithm>
#include <cmath>
#include <complex>
#include <cstdint>
#include <limits>
#include <map>
#include <optional>
#include <random>
#include <stdexcept>
#include <string>
#include <utility>
#include <vector>

namespace quantumn_emulator {

using Circuit = qpuforge::Circuit;

namespace emulate_detail {
// Identity of a design as the device model sees it: the hash of what save_design writes for it (every input of
// qpuforge::analyze, to 12 significant digits). Two Chips from one chip file with different sidecars differ here.
inline std::string design_hash(const qpuforge::ChipDesign& D) { return chip_detail::sha256(chip_detail::design_file_text(D)); }
inline void require_same_chip(const Chip& chip, const DeviceModel& dev, const char* who) {
    if (dev.chip_sha256() != chip.chip_sha256 || chip_detail::design_file_text(dev.design()) != chip_detail::design_file_text(chip.design))
        throw std::invalid_argument(std::string(who) +
                                    ": the DeviceModel was built from a different chip, or from the same chip with other materials values");
}
} // namespace emulate_detail

// ------------------------------------------------------------------------------------------------ noise
struct NoiseSpec {
    qpuforge::NoiseModel model;          // from qpuforge::noise_model(design, report)
    std::vector<std::string> disabled;   // the names passed to off(), in order
    std::string design_sha256;           // the design it was made for (from()); empty for a NoiseModel set by hand

    // The noise model of the chip as the device model describes it. The DeviceModel must be built from this Chip.
    static NoiseSpec from(const Chip& chip, const DeviceModel& dev) {
        emulate_detail::require_same_chip(chip, dev, "NoiseSpec");
        NoiseSpec n;
        n.model = qpuforge::noise_model(dev.design(), dev.report());
        n.design_sha256 = emulate_detail::design_hash(dev.design());
        return n;
    }

    // The source names qpuforge::NoiseModel::disable understands.
    static const std::vector<std::string>& sources() {
        static const std::vector<std::string> s{"T1", "Tphi", "thermal", "zz", "exchange", "control", "readout", "reset", "leakage", "all"};
        return s;
    }

    // Switch a named source off (NoiseModel::disable). An unknown name throws instead of being ignored.
    NoiseSpec& off(const std::string& source) {
        if (std::find(sources().begin(), sources().end(), source) == sources().end()) {
            std::string known;
            for (const auto& s : sources()) known += (known.empty() ? "" : ", ") + s;
            throw std::invalid_argument("NoiseSpec: unknown noise source '" + source + "' (known: " + known + ")");
        }
        model.disable(source);
        disabled.push_back(source);
        return *this;
    }

    // Which sources are on. Leakage is listed apart: only qpuforge's Pauli-frame QEC model (surface_memory) simulates
    // it; the trajectory and density backends are qubit-only.
    qpuforge::Json to_json() const {
        using qpuforge::Json;
        Json j = Json::object();
        Json on = Json::object();
        on.set("T1", model.T1);
        on.set("Tphi", model.Tphi);
        on.set("thermal", model.thermal);
        on.set("zz", model.zz);
        on.set("exchange", model.exchange_on);
        on.set("control", model.control);
        on.set("readout", model.readout);
        on.set("reset", model.reset);
        j.set("sources_on", on);
        Json qec = Json::object();
        qec.set("leakage", model.leakage);
        j.set("qec_frame_only", qec);
        Json d = Json::array();
        for (const auto& s : disabled) d.push(s);
        j.set("disabled", d);
        j.set("model", "qpuforge::noise_model (Markovian, qubit-level)");
        return j;
    }
};

// ------------------------------------------------------------------------------------------------ schedules
// A compiled program: native ops in timed moments on the chip's physical qubits. Idle periods are empty moments with
// a duration (qpuforge circuits have no delay operation).
struct Schedule {
    qpuforge::Compiled prog;
    std::string name;
};

// Logical circuit -> Schedule with qpuforge's compiler on the chip's coupler graph (qpuforge::chip_graph).
inline Schedule compile(const Circuit& C, const Chip& chip, const DeviceModel& dev, const qpuforge::CompileOptions& opt = {}) {
    emulate_detail::require_same_chip(chip, dev, "compile");
    const qpuforge::ChipGraph G = qpuforge::chip_graph(dev.design(), dev.report());
    return Schedule{qpuforge::compile(C, G, opt), C.name};
}

// ------------------------------------------------------------------------------------------------ density checks
struct RhoCheck {
    double trace_err{0};   // |tr rho - 1|
    double herm_err{0};    // max_ij |rho_ij - conj(rho_ji)|
    double min_eig{0};     // smallest eigenvalue (of the Hermitian part)
};

// Eigenvalues come from qpuforge::sym_eigen on the real embedding [[Re, -Im], [Im, Re]] of the Hermitian part of rho:
// a 2N x 2N real symmetric matrix whose spectrum is that of rho with each eigenvalue appearing twice (doubled
// multiplicity). sym_eigen is a cyclic
// Jacobi solver, O((2N)^3) per sweep: about 2 s at 7 active qubits and a minute at 8, so in practice this check is for
// up to about 8 qubits (a diagonal rho is immediate at any size).
inline RhoCheck check_density(const qpuforge::DensityMatrix& rho) {
    RhoCheck c;
    const std::size_t N = rho.dim();
    c.trace_err = std::abs(rho.trace() - 1.0);
    for (std::size_t i = 0; i < N; ++i)
        for (std::size_t j = 0; j < N; ++j) c.herm_err = std::max(c.herm_err, std::abs(rho.at(i, j) - std::conj(rho.at(j, i))));
    const std::size_t M = 2 * N;
    std::vector<double> E(M * M, 0.0);
    for (std::size_t i = 0; i < N; ++i)
        for (std::size_t j = 0; j < N; ++j) {
            const qpuforge::cplx h = 0.5 * (rho.at(i, j) + std::conj(rho.at(j, i)));   // Hermitian part
            E[i * M + j] = h.real();
            E[(i + N) * M + (j + N)] = h.real();
            E[i * M + (j + N)] = -h.imag();
            E[(i + N) * M + j] = h.imag();
        }
    std::vector<double> V;
    const std::vector<double> ev = qpuforge::sym_eigen(E, int(M), V);
    c.min_eig = ev.empty() ? 0.0 : ev.front();   // sym_eigen returns ascending eigenvalues
    return c;
}

// ------------------------------------------------------------------------------------------------ emulator
enum class Backend { Trajectories, Density };
inline const char* backend_name(Backend b) { return b == Backend::Density ? "density" : "trajectories"; }

struct RunConfig {
    Backend backend{Backend::Trajectories};
    int trajectories{400};     // Trajectories backend, >= 1
    int shots_per_traj{20};    // Trajectories backend: shots sampled from each trajectory's final state, >= 0
    unsigned seed{1234};
    bool noisy{true};          // false: the ideal (noise-free) program
};

struct Result {
    Backend backend{Backend::Trajectories};
    double fidelity{1}, fidelity_sem{0};   // <psi_ideal| rho |psi_ideal> before measurement; SEM over trajectories (0 for Density)
    std::map<std::string, long> counts;    // Trajectories backend: measured classical bits (Qiskit order), with readout error
    long shots{0};
    double duration_ns{0};
    int n_sim{0}, n_cz{0}, n_pulses{0}, n_swaps{0}, depth{0};
    std::optional<qpuforge::DensityMatrix> rho;   // Density backend only: the final state of the active qubits
};

class Emulator {
public:
    Emulator(Chip chip, DeviceModel dev, NoiseSpec noise) : chip_(std::move(chip)), dev_(std::move(dev)), noise_(std::move(noise)) {
        emulate_detail::require_same_chip(chip_, dev_, "Emulator");
        if (!noise_.design_sha256.empty() && noise_.design_sha256 != emulate_detail::design_hash(dev_.design()))
            throw std::invalid_argument("Emulator: the NoiseSpec was made for another chip, or for other materials values");
        const std::size_t n = dev_.report().q.size();
        const auto& m = noise_.model;
        if (m.T1_ns.size() != n || m.Tphi_ns.size() != n || m.p_thermal.size() != n || m.P1_init.size() != n || m.ro01.size() != n ||
            m.ro10.size() != n)
            throw std::invalid_argument("Emulator: the NoiseSpec does not match the chip's qubit count");
        graph_ = qpuforge::chip_graph(dev_.design(), dev_.report());
    }

    const Chip& chip() const { return chip_; }
    const DeviceModel& device() const { return dev_; }
    const NoiseSpec& noise() const { return noise_; }

    Schedule compile(const Circuit& C, const qpuforge::CompileOptions& opt = {}) const {
        return quantumn_emulator::compile(C, chip_, dev_, opt);
    }

    Result run(const Circuit& C, const RunConfig& cfg = {}) const { return run(compile(C), cfg); }

    Result run(const Schedule& S, const RunConfig& cfg = {}) const {
        const qpuforge::Compiled& P = S.prog;
        check_schedule(P);
        if (cfg.backend == Backend::Trajectories && cfg.trajectories < 1) throw std::invalid_argument("Emulator: trajectories must be >= 1");
        if (cfg.shots_per_traj < 0) throw std::invalid_argument("Emulator: shots_per_traj must be >= 0");
        Result r;
        r.backend = cfg.backend;
        r.duration_ns = P.duration_ns;
        r.n_sim = int(P.active.size());
        r.n_cz = P.n_cz;
        r.n_pulses = P.n_pulses;
        r.n_swaps = P.n_swaps;
        r.depth = int(P.moments.size());
        if (cfg.backend == Backend::Trajectories) {
            qpuforge::RunOptions o;
            o.trajectories = cfg.trajectories;
            o.shots_per_traj = cfg.shots_per_traj;
            o.seed = cfg.seed;
            o.noisy = cfg.noisy;
            const qpuforge::RunResult q = qpuforge::run(P, noise_.model, o);
            r.fidelity = q.fidelity;
            r.fidelity_sem = q.fidelity_sem;
            r.counts = q.counts;
            r.shots = q.shots;
            return r;
        }
        // Density backend: the public qpuforge::execute on a DensityMatrix, initial state as qpuforge::run_density_fidelity.
        const int n = int(P.active.size());
        if (n > 10) throw std::runtime_error("Emulator: the density backend is limited to 10 active qubits (this schedule has " + std::to_string(n) + ")");
        const std::vector<int> sim = qpuforge::sim_index(P);
        std::mt19937_64 rng(cfg.seed);
        qpuforge::StateVector ideal(n);
        qpuforge::execute(ideal, P, sim, noise_.model, false, rng);
        qpuforge::DensityMatrix rho(n);
        std::vector<double> p1(std::size_t(n), 0.0);
        if (cfg.noisy && noise_.model.thermal)
            for (int k = 0; k < n; ++k) p1[std::size_t(k)] = noise_.model.P1_init[std::size_t(P.active[std::size_t(k)])];
        rho.set_product_thermal(p1);
        qpuforge::execute(rho, P, sim, noise_.model, cfg.noisy, rng);
        // A program with mid-circuit measurement has no single ideal final state (as in qpuforge::run).
        r.fidelity = P.dynamic ? std::numeric_limits<double>::quiet_NaN() : rho.fidelity(ideal);
        r.rho = std::move(rho);
        return r;
    }

    // The noiseless final state of a schedule over its active qubits (sim index order, qpuforge::sim_index).
    qpuforge::StateVector ideal_state(const Schedule& S) const {
        check_schedule(S.prog);
        const int n = int(S.prog.active.size());
        // EmulatedChip stops at 24. 28 active qubits is a 4 GiB state vector (16 bytes per amplitude).
        if (n > 24)
            throw std::runtime_error("Emulator: the state-vector backend is limited to 24 active qubits (this schedule has " +
                                     std::to_string(n) + ")");
        std::mt19937_64 rng(1);
        qpuforge::StateVector psi(n);
        qpuforge::execute(psi, S.prog, qpuforge::sim_index(S.prog), noise_.model, false, rng);
        return psi;
    }

private:
    // A schedule runs only on the chip it was made for: the same number of physical qubits, active qubits on the chip,
    // and every CZ on a pair with a coupler. (qpuforge::execute would apply a CZ between any two simulated qubits.)
    void check_schedule(const qpuforge::Compiled& P) const {
        if (P.n_phys != graph_.n) throw std::invalid_argument("Emulator: the schedule is for a chip of another size");
        for (int q : P.active)
            if (q < 0 || q >= graph_.n) throw std::invalid_argument("Emulator: the schedule's active qubits are not on the chip");
        auto active = [&](int q) { return std::find(P.active.begin(), P.active.end(), q) != P.active.end(); };
        for (const auto& m : P.moments)
            for (const auto& g : m.ops) {
                // qpuforge::execute indexes sim_index(), which is -1 for a qubit that is not active.
                for (int q : g.q)
                    if (!active(q))
                        throw std::invalid_argument("Emulator: the schedule has an op on a qubit that is not active");
                if (g.op == qpuforge::Op::CZ && (g.q.size() != 2 || !graph_.adjacent(g.q[0], g.q[1])))
                    throw std::invalid_argument("Emulator: the schedule has a CZ on a pair without a coupler on this chip");
            }
        for (const auto& meas : P.measures)
            if (!active(meas.first))
                throw std::invalid_argument("Emulator: the schedule measures a qubit that is not active");
    }

    Chip chip_;
    DeviceModel dev_;
    NoiseSpec noise_;
    qpuforge::ChipGraph graph_;
};

// Fidelity |<psi_L|psi_C>|^2 between qpuforge::simulate_logical(C) and the compiled schedule's noiseless final state,
// with logical qubit l read at its final physical position (Compiled::layout_final); every other active qubit (routing
// ancillas) must end in |0>. For checking compile + routing; S must be compiled from C, without mid-circuit measurement.
inline double compiled_vs_logical_fidelity(const Emulator& emu, const Circuit& C, const Schedule& S) {
    if (S.prog.dynamic) throw std::invalid_argument("compiled_vs_logical_fidelity: the program has mid-circuit measurement or reset");
    if (int(S.prog.layout_final.size()) != C.n)
        throw std::invalid_argument("compiled_vs_logical_fidelity: the schedule was not compiled from this circuit (qubit counts differ)");
    const qpuforge::StateVector L = qpuforge::simulate_logical(C);
    const qpuforge::StateVector P = emu.ideal_state(S);
    const std::vector<int> sim = qpuforge::sim_index(S.prog);
    std::vector<int> pos(std::size_t(C.n));
    for (int l = 0; l < C.n; ++l) {
        pos[std::size_t(l)] = sim[std::size_t(S.prog.layout_final[std::size_t(l)])];
        if (pos[std::size_t(l)] < 0) throw std::logic_error("compiled_vs_logical_fidelity: a logical qubit ends on an inactive qubit");
    }
    qpuforge::cplx overlap = 0;
    for (std::size_t i = 0; i < L.dim(); ++i) {
        std::size_t j = 0;
        for (int l = 0; l < C.n; ++l)
            if ((i >> l) & 1U) j |= std::size_t(1) << pos[std::size_t(l)];
        overlap += std::conj(L.amps()[i]) * P.amps()[j];
    }
    return std::norm(overlap);
}

} // namespace quantumn_emulator
