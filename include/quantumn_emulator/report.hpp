// quantumn_emulator — report.json, benchmarks and the dielectric-Q range sweep.
//
// make_report() runs the MVP pipeline from a chip (a chip JSON file or a qpuforge preset) and an optional
// forge.materials.v0 sidecar to a report whose numbers are all model-based estimates, not measurements:
//   Chip -> DeviceModel (parameter table) -> NoiseSpec -> benchmarks (GHZ fidelity, 1-qubit RB, surface-code memory)
// with the library pins, content hashes, the materials report, standard errors and the assumptions behind each number.
// sweep_Q_dielectric() repeats the device model for an assumed range of the chip-wide dielectric quality factor, each
// value applied through a forge.materials.v0 sidecar with provenance "assumed" and the range's stated reason.
//
// No output carries a directory path, a user or host name, or any identifier of an organisation: input files are
// named by their base name and content hash only.
#pragma once

#include "chip.hpp"
#include "device.hpp"
#include "emulate.hpp"
#include "memory.hpp"
#include "rb.hpp"

#include <cmath>
#include <optional>
#include <stdexcept>
#include <string>
#include <utility>
#include <vector>

namespace quantumn_emulator {

// ------------------------------------------------------------------------------------------------ Q sweep
// An assumed range: low, nominal and high values and why they were chosen (e.g. 3e5 / 1e6 / 3e6).
struct Range {
    double lo{0}, nominal{0}, hi{0};
    std::string reason;
};

struct SweepPoint {
    std::string label;   // "lo", "nominal", "hi"
    double value{0};     // the Q_dielectric applied
    Chip chip;           // the base chip's design with Q_dielectric replaced (provenance "assumed")
    DeviceModel device;
    NoiseSpec noise;
};

// The sidecar a sweep point applies: Q_dielectric only, provenance "assumed".
inline qpuforge::MaterialsSidecar assumed_Q_sidecar(double Q, const std::string& reason) {
    qpuforge::MaterialsSidecar S;
    S.schema = "forge.materials.v0";
    S.produced_by.tool = "quantumn_emulator sweep_Q_dielectric";
    S.produced_by.potential_or_method = "assumed range: " + reason;
    qpuforge::MaterialsQuantity q;
    q.name = "Q_dielectric";
    q.unit = "dimensionless";
    q.value = Q;
    q.provenance = "assumed";
    S.quantities.push_back(q);
    return S;
}

inline std::vector<SweepPoint> sweep_Q_dielectric(const Chip& chip, const Range& r, const DeviceModelOptions& opt = {}) {
    if (!(std::isfinite(r.lo) && std::isfinite(r.nominal) && std::isfinite(r.hi)) || !(r.lo > 0) || !(r.lo <= r.nominal) || !(r.nominal <= r.hi))
        throw std::invalid_argument("sweep_Q_dielectric: the range must satisfy 0 < lo <= nominal <= hi");
    if (r.reason.empty()) throw std::invalid_argument("sweep_Q_dielectric: an assumed range needs a reason");
    std::vector<SweepPoint> out;
    const std::pair<const char*, double> pts[3] = {{"lo", r.lo}, {"nominal", r.nominal}, {"hi", r.hi}};
    for (const auto& [label, v] : pts) {
        const qpuforge::MaterialsSidecar S = assumed_Q_sidecar(v, r.reason);
        Chip c = Chip::from_design(chip.design, &S);   // qpuforge checks the value's range ([1e3, 1e10])
        c.chip_source = chip.chip_source + " (Q_dielectric swept)";
        DeviceModel d = DeviceModel::build(c, opt);
        NoiseSpec n = NoiseSpec::from(c, d);
        out.push_back(SweepPoint{label, v, std::move(c), std::move(d), std::move(n)});
    }
    return out;
}

// ------------------------------------------------------------------------------------------------ GHZ benchmark
struct GHZBench {
    std::string circuit;
    std::string layout;                                // the qpuforge layout used: "auto" or "trivial" (the shorter schedule)
    int n{0};
    int trajectories{0};
    double ghz_fidelity{0}, ghz_fidelity_sem{0};       // qpuforge::run_ghz_fidelity (best relative phase); SEM over batches
    std::optional<double> ghz_fidelity_exact;          // the same quantity on the exact density matrix (10 active qubits or fewer)
    double state_fidelity{0}, state_fidelity_sem{0};   // qpuforge::run: <psi_ideal|rho|psi_ideal> (phase-sensitive)
    std::optional<double> state_fidelity_exact;        // density backend, when 10 active qubits or fewer
    double duration_ns{0};
    int n_cz{0}, n_swaps{0}, active_qubits{0};
};

inline GHZBench ghz_bench(const Emulator& emu, int n, unsigned seed, int trajectories = 400, int batches = 10) {
    if (n < 2) throw std::invalid_argument("ghz_bench: n must be >= 2");
    if (batches < 2 || trajectories < batches) throw std::invalid_argument("ghz_bench: need at least 2 batches of at least 1 trajectory");
    const Circuit C = qpuforge::ghz(n);
    // Compile with qpuforge's auto layout and with its trivial layout, and use the shorter schedule: on a line the
    // trivial layout needs no SWAPs, while on other coupler graphs the auto layout is usually shorter.
    Schedule S = emu.compile(C);
    GHZBench g;
    g.layout = "auto";
    qpuforge::CompileOptions trivial;
    trivial.layout = "trivial";
    Schedule St = emu.compile(C, trivial);
    if (St.prog.duration_ns < S.prog.duration_ns) {
        S = std::move(St);
        g.layout = "trivial";
    }
    g.circuit = C.name;
    g.n = n;
    g.trajectories = trajectories;
    g.duration_ns = S.prog.duration_ns;
    g.n_cz = S.prog.n_cz;
    g.n_swaps = S.prog.n_swaps;
    g.active_qubits = int(S.prog.active.size());
    std::vector<int> logical(static_cast<std::size_t>(n));
    for (int l = 0; l < n; ++l) logical[std::size_t(l)] = l;
    // qpuforge::run_ghz_fidelity reports no standard error: run it in independent batches (seeds seed + b) and use
    // the spread of the batch estimates.
    double s = 0, s2 = 0;
    for (int b = 0; b < batches; ++b) {
        qpuforge::RunOptions o;
        o.trajectories = trajectories / batches;
        o.seed = seed + unsigned(b);
        const double f = qpuforge::run_ghz_fidelity(S.prog, emu.noise().model, logical, o).fidelity;
        s += f;
        s2 += f * f;
    }
    g.ghz_fidelity = s / batches;
    g.ghz_fidelity_sem = std::sqrt(std::max(0.0, (s2 - batches * g.ghz_fidelity * g.ghz_fidelity) / (batches - 1)) / batches);
    RunConfig cfg;
    cfg.trajectories = trajectories;
    cfg.shots_per_traj = 0;
    cfg.seed = seed;
    const Result t = emu.run(S, cfg);
    g.state_fidelity = t.fidelity;
    g.state_fidelity_sem = t.fidelity_sem;
    if (S.prog.active.size() <= 10) {
        RunConfig dm;
        dm.backend = Backend::Density;
        const Result d = emu.run(S, dm);
        g.state_fidelity_exact = d.fidelity;
        // What qpuforge::run_ghz_fidelity estimates from trajectories, on the exact density matrix:
        // (P_0...0 + P_1...1) / 2 + |rho_{0...0, 1...1}|, with every other active qubit in 0.
        const std::vector<int> sim = qpuforge::sim_index(S.prog);
        std::size_t ones = 0;
        for (int l = 0; l < n; ++l) ones |= std::size_t(1) << sim[std::size_t(S.prog.layout_final[std::size_t(l)])];
        const qpuforge::DensityMatrix& rho = *d.rho;
        g.ghz_fidelity_exact = 0.5 * (rho.at(0, 0).real() + rho.at(ones, ones).real()) + std::abs(rho.at(0, ones));
    }
    return g;
}

// ------------------------------------------------------------------------------------------------ report
struct ReportOptions {
    std::string chip_file;       // a chip JSON file, or
    std::string preset;          // "line5" | "gen0_surface17"
    std::string materials_file;  // optional forge.materials.v0 sidecar
    std::vector<std::string> benches;   // "ghz", "rb1q", "memory"; empty: ghz,rb1q (+ memory on a surface-code chip)
    unsigned seed{1234};
    int ghz_qubits{5};                  // capped at the chip's qubit count
    int trajectories{400};
    int rb_qubit{0};                    // physical qubit index for 1-qubit RB
    std::vector<int> rb_lengths{2, 50, 200, 500, 1000, 2000};
    int rb_seqs{20};
    std::vector<int> memory_rounds{1, 2, 3};
    long memory_shots{20000};
    std::optional<Range> sweep_Q;       // also report the device and GHZ benchmark across an assumed Q range
};

inline const std::vector<std::string>& known_presets() {
    static const std::vector<std::string> p{"line5", "gen0_surface17"};
    return p;
}
inline const std::vector<std::string>& known_benches() {
    static const std::vector<std::string> b{"ghz", "rb1q", "memory"};
    return b;
}

namespace report_detail {
inline qpuforge::ChipDesign preset_design(const std::string& name) {
    if (name == "line5") {
        qpuforge::GenSpec s;
        s.topology = "line";
        s.rows = 1;
        s.cols = 5;
        return qpuforge::generate(s);
    }
    if (name == "gen0_surface17") return qpuforge::gen0_surface17(3);
    throw std::invalid_argument("unknown preset '" + name + "' (known: line5, gen0_surface17)");
}
inline qpuforge::Json value_sem(double v, double sem) {
    qpuforge::Json j = qpuforge::Json::object();
    j.set("value", v);
    j.set("sem", sem);
    return j;
}
inline qpuforge::Json int_array(const std::vector<int>& v) {
    qpuforge::Json a = qpuforge::Json::array();
    for (int x : v) a.push(x);
    return a;
}
inline qpuforge::Json num_array(const std::vector<double>& v) {
    qpuforge::Json a = qpuforge::Json::array();
    for (double x : v) a.push(x);
    return a;
}
} // namespace report_detail

// The chip of a report: a file (with its sidecar) or a preset (with an optional sidecar). Chip records sources by
// base name only.
inline Chip load_report_chip(const ReportOptions& o) {
    if (o.chip_file.empty() == o.preset.empty()) throw std::invalid_argument("give exactly one of a chip file and a preset");
    if (!o.chip_file.empty()) return Chip::from_files(o.chip_file, o.materials_file);
    qpuforge::ChipDesign D = report_detail::preset_design(o.preset);
    Chip c = o.materials_file.empty() ? Chip::from_design(std::move(D)) : Chip::from_design_and_sidecar_file(std::move(D), o.materials_file);
    c.chip_source = "preset:" + o.preset;
    return c;
}

inline qpuforge::Json ghz_json(const GHZBench& g) {
    using qpuforge::Json;
    Json j = Json::object();
    j.set("circuit", g.circuit);
    j.set("qubits", g.n);
    j.set("layout", g.layout);
    j.set("ghz_fidelity", report_detail::value_sem(g.ghz_fidelity, g.ghz_fidelity_sem));
    j.set("ghz_fidelity_exact", g.ghz_fidelity_exact ? Json(*g.ghz_fidelity_exact) : Json());
    j.set("state_fidelity", report_detail::value_sem(g.state_fidelity, g.state_fidelity_sem));
    j.set("state_fidelity_exact", g.state_fidelity_exact ? Json(*g.state_fidelity_exact) : Json());
    j.set("trajectories", g.trajectories);
    j.set("duration_ns", g.duration_ns);
    j.set("n_cz", g.n_cz);
    j.set("n_swaps", g.n_swaps);
    j.set("active_qubits", g.active_qubits);
    j.set("method", "ghz_fidelity: qpuforge::run_ghz_fidelity, populations + coherence (best relative phase), SEM over 10 batches; "
                    "ghz_fidelity_exact: the same quantity on the exact density matrix; "
                    "state_fidelity: qpuforge::run trajectories, phase-sensitive; state_fidelity_exact: density matrix; "
                    "compiled with qpuforge's auto or trivial layout, whichever gives the shorter schedule");
    return j;
}

inline qpuforge::Json rb_json(const RBResult& r, double err_1q) {
    using qpuforge::Json;
    Json j = Json::object();
    j.set("qubit_index", r.phys_qubit);
    j.set("epc", report_detail::value_sem(r.epc, r.epc_sem));
    j.set("p", report_detail::value_sem(r.p, r.p_sem));
    j.set("A", r.A);
    j.set("B", r.B);
    j.set("lengths", report_detail::int_array(r.lengths));
    j.set("survival", report_detail::num_array(r.survival));
    j.set("survival_sem", report_detail::num_array(r.survival_sem));
    j.set("sequences_per_length", r.seqs);
    j.set("mean_pulses_per_clifford", r.mean_pulses_per_clifford);
    j.set("device_error_1q", err_1q);
    j.set("backend", r.backend);
    j.set("method", "random single-qubit Clifford sequences with the exact inverse, qpuforge native decomposition, fit A p^m + B, "
                    "EPC = (1 - p) / 2; a model-based estimate of gate error under the modelled noise only");
    return j;
}

inline qpuforge::Json memory_json(const SurfaceMemoryResult& m) {
    using qpuforge::Json;
    Json j = Json::object();
    j.set("distance", m.d);
    j.set("basis", std::string(1, m.basis));
    j.set("shots", static_cast<double>(m.shots));
    Json pts = Json::array();
    for (const auto& p : m.points) {
        Json o = Json::object();
        o.set("rounds", p.rounds);
        o.set("p_logical", report_detail::value_sem(p.p_logical, p.sem));
        o.set("logical_errors", static_cast<double>(p.logical_errors));
        o.set("eps_from_this_point", p.eps_per_round);
        o.set("detection_rate", p.detection_rate);
        o.set("round_ns", p.round_ns);
        pts.push(o);
    }
    j.set("points", pts);
    j.set("eps_per_round", report_detail::value_sem(m.eps_per_round, m.eps_per_round_err));
    j.set("method", "qpuforge::prepare_memory + run_memory_frame (Pauli-frame model, matching decoder), fit_eps_per_round");
    return j;
}

inline qpuforge::Json make_report(const ReportOptions& o) {
    using qpuforge::Json;
    for (const auto& b : o.benches)
        if (std::find(known_benches().begin(), known_benches().end(), b) == known_benches().end())
            throw std::invalid_argument("unknown benchmark '" + b + "' (known: ghz, rb1q, memory)");
    const Chip chip = load_report_chip(o);
    const DeviceModel dev = DeviceModel::build(chip);
    const NoiseSpec noise = NoiseSpec::from(chip, dev);
    const Emulator emu(chip, dev, noise);
    std::vector<std::string> benches = o.benches;
    if (benches.empty()) {
        benches = {"ghz", "rb1q"};
        if (chip.design.surface_d > 0) benches.push_back("memory");
    }
    auto wants = [&](const char* b) { return std::find(benches.begin(), benches.end(), b) != benches.end(); };
    const int nq = int(chip.design.qubits.size());

    Json j = Json::object();
    j.set("schema", "quantumn_emulator.report.v0");
    j.set("banner", kBanner);
    Json prov = pins_json();
    prov.set("chip", chip.provenance_json());
    j.set("provenance", prov);
    Json run = Json::object();
    run.set("chip", chip.chip_source);
    run.set("chip_name", chip.design.name);
    run.set("materials", chip.sidecar ? Json(chip.sidecar_source) : Json());
    run.set("materials_summary", std::to_string(chip.materials.applied()) + " applied, " + std::to_string(chip.materials.skipped()) + " skipped");
    run.set("seed", static_cast<double>(o.seed));
    Json bl = Json::array();
    for (const auto& b : benches) bl.push(b);
    run.set("benchmarks", bl);
    j.set("run", run);
    j.set("device", dev.parameters_json());
    j.set("noise", noise.to_json());

    Json bench = Json::object();
    const int n_ghz = std::min(o.ghz_qubits, nq);
    bench.set("ghz", wants("ghz") ? ghz_json(ghz_bench(emu, n_ghz, o.seed, o.trajectories)) : Json());
    if (wants("rb1q")) {
        if (o.rb_qubit < 0 || o.rb_qubit >= nq) throw std::invalid_argument("rb1q: qubit index out of range");
        const RBResult r = single_qubit_rb(emu, o.rb_qubit, o.rb_lengths, o.rb_seqs, o.seed);
        bench.set("rb1q", rb_json(r, dev.report().q[std::size_t(o.rb_qubit)].err_1q));
    } else {
        bench.set("rb1q", Json());
    }
    bench.set("memory", wants("memory") ? memory_json(surface_memory(chip, dev, noise, o.memory_rounds, o.memory_shots, o.seed)) : Json());
    j.set("benchmarks", bench);

    if (o.sweep_Q) {
        Json sw = Json::object();
        sw.set("quantity", "Q_dielectric");
        sw.set("provenance", "assumed");
        sw.set("reason", o.sweep_Q->reason);
        Json pts = Json::array();
        for (const auto& p : sweep_Q_dielectric(chip, *o.sweep_Q)) {
            Json e = Json::object();
            e.set("label", p.label);
            e.set("Q_dielectric", p.value);
            e.set("materials_summary", std::to_string(p.chip.materials.applied()) + " applied (provenance assumed)");
            e.set("mean_T1_us", p.device.report().mean_T1_us);
            e.set("mean_T2_us", p.device.report().mean_T2_us);
            e.set("mean_error_1q", p.device.report().mean_err_1q);
            const Emulator pe(p.chip, p.device, p.noise);
            const GHZBench g = ghz_bench(pe, n_ghz, o.seed, o.trajectories);
            e.set("ghz_fidelity", report_detail::value_sem(g.ghz_fidelity, g.ghz_fidelity_sem));
            e.set("ghz_fidelity_exact", g.ghz_fidelity_exact ? Json(*g.ghz_fidelity_exact) : Json());
            pts.push(e);
        }
        sw.set("points", pts);
        j.set("sweep", sw);
    } else {
        j.set("sweep", Json());
    }

    Json a = Json::array();
    a.push("Every number is a model-based estimate, not a measurement, and has not been compared with a physical device.");
    a.push("Device parameters come from qpuforge's lumped-element transmon model (qpuforge::analyze) of the chip description.");
    a.push(dev.pulse_level_cz() ? "CZ gates use qpuforge's pulse-level calibration (calibrate_chip_cz)."
                                : "CZ gates use the abstract CZ model of qpuforge::analyze (no pulse-level calibration).");
    if (chip.sidecar)
        a.push("Materials values come from the sidecar where applied (" + std::to_string(chip.materials.applied()) +
               " applied); every other value is the chip description's own. Each applied value keeps its provenance tag.");
    else
        a.push("No materials sidecar: Q_dielectric and the junction gap are the chip description's own values; their provenance is not recorded.");
    a.push("One chip-wide dielectric quality factor (decay rate 2 pi f / Q); no participation ratios or two-level-system spectra.");
    a.push("Markovian, qubit-level noise (qpuforge::noise_model): relaxation, dephasing, thermal population, static ZZ, Pauli control "
           "errors, readout and reset errors; no 1/f noise, drive crosstalk or leakage in the state-vector emulator.");
    if (wants("rb1q"))
        a.push("1-qubit RB: only the benchmarked qubit is simulated (no ZZ or exchange with idle neighbours); virtual RZ gates take "
               "zero time and carry no error; survival includes readout assignment error.");
    if (wants("memory")) a.push("Surface-code memory: qpuforge's Pauli-frame model (Clifford noise twirl) with its matching decoder.");
    if (o.sweep_Q) a.push("Q sweep: the values are assumed (provenance assumed), not computed: " + o.sweep_Q->reason);
    j.set("assumptions", a);
    return j;
}

} // namespace quantumn_emulator
