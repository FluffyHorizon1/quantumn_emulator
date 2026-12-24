// quantumn_emulator — one report from a chip to benchmark numbers.
//
// Every number is a model-based estimate. The report names the library pins, the chip and sidecar hashes, which
// materials values were applied or skipped, the device table, and the benchmarks that were asked for. It does not
// record directory names. A dielectric-Q sweep is labelled assumed: the three values are not computed by atomforge.
// Its GHZ fidelity is the benchmark's (density backend, full noise model, same schedule) at each assumed Q.
#pragma once

#include "memory.hpp"
#include "rb.hpp"

#include <algorithm>
#include <string>
#include <vector>

namespace quantumn_emulator {

// Three assumed values of Q_dielectric, low / nominal / high, and why they were chosen.
struct Range {
    double lo{3e5};
    double nominal{1e6};
    double hi{3e6};
    std::string reason{"assumed dielectric Q; not a computed materials value"};
};

struct ReportOptions {
    unsigned seed{1};
    bool ghz{true};
    bool rb1q{false};
    bool memory{false};
    bool sweep{true};
    Range q_range{};
    int ghz_trajectories{400};   // fidelity only (no per-trajectory shots); kept small for CI
};

// A generated chip. "line5" is a 5-qubit line. "gen0_surface17" is qpuforge's distance-3 preset.
inline qpuforge::ChipDesign preset_design(const std::string& name) {
    if (name == "line5") {
        qpuforge::GenSpec s;
        s.topology = "line";
        s.rows = 1;
        s.cols = 5;
        s.architecture = "fixed-coupling-cz";
        return qpuforge::generate(s);
    }
    if (name == "gen0_surface17") return qpuforge::gen0_surface17(3);
    throw std::invalid_argument("unknown preset '" + name + "' (known: line5, gen0_surface17)");
}

// The schedule of the report's GHZ benchmark and of each row of its sweep.
inline Schedule ghz_schedule(const Emulator& emu, int n) {
    // ---- Stopgap, begin. Delete everything down to "Stopgap, end" when the qpuforge pin in CMakeLists.txt moves to a
    // version whose default layout keeps the placement with the fewest SWAPs and places no gate on a dead coupler. The
    // default compile below the stopgap is then all that is needed.
    //
    // At this pin the default layout (compile_detail::auto_layout) places a chain greedily outwards from the centre of
    // the chip graph and never looks at the SWAPs that result, so on a short line (4 to 6 qubits) the last qubit lands
    // on the far side: GHZ-5 on the 5-qubit line gets the layout [3,2,1,0,4], 3 SWAPs, 13 CZ and 1055 ns, where the
    // trivial layout needs no SWAP, 4 CZ and 342 ns. On gen0_surface17 it is the other way round (default: no SWAP;
    // trivial: 8).
    //
    // So the trivial layout is used where it needs fewer SWAPs and its schedule is not the longer one, or where it is the
    // only one that can be used. The length keeps it off a weak coupler, whose CZ can cost more than the SWAPs around it.
    // Everywhere else the default compile below decides, as without the stopgap. A chip that has a report without the
    // stopgap keeps one: the default needs at most 3 SWAPs for a chain of five, and a SWAP adds at most one active qubit,
    // so a layout with fewer SWAPs has at most 7 and stays within the 10 of the density backend. The same limit, two
    // qubits more than the circuit has, holds where only the trivial layout can be used: there it can need dozens of
    // SWAPs, and the density runs take minutes.
    // A layout whose schedule takes 50 us or more cannot be used: it has a CZ on a dead coupler (no capacitance in the
    // chip file), which at this pin is a connection like any other, although its CZ never ends or, through the stray
    // capacitance of the qubits around it, takes up to milliseconds. In a triangle of qubits it can take only a few
    // microseconds; such a schedule is not recognised.
    {
        const auto routed = [&](const char* layout) -> std::optional<Schedule> {
            qpuforge::CompileOptions opt;
            opt.layout = layout;
            try {
                Schedule S = emu.compile(qpuforge::ghz(n), opt);
                if (!(S.prog.duration_ns < 5e4)) return std::nullopt;
                return S;
            } catch (const std::runtime_error&) {   // the layout needs qubits from separate pieces of the chip
                return std::nullopt;
            }
        };
        const std::optional<Schedule> normal = routed("auto"), trivial = routed("trivial");
        if (trivial && (normal ? trivial->prog.n_swaps < normal->prog.n_swaps && trivial->prog.duration_ns <= normal->prog.duration_ns
                               : trivial->prog.active.size() <= std::size_t(n) + 2))
            return *trivial;
    }
    // ---- Stopgap, end.
    return emu.compile(qpuforge::ghz(n));
}

// Build the report for a chip that already includes its sidecar, if any.
inline qpuforge::Json run_report(const Chip& chip, const ReportOptions& opt = {}) {
    using qpuforge::Json;
    if (opt.sweep) {
        const Range& R = opt.q_range;
        if (!(R.lo > 0 && R.nominal > 0 && R.hi > 0) || !(R.lo < R.nominal && R.nominal < R.hi))
            throw std::invalid_argument("run_report: Q range must be 0 < lo < nominal < hi");
    }
    const DeviceModel dev = DeviceModel::build(chip);
    const NoiseSpec noise = NoiseSpec::from(chip, dev);
    const Emulator emu(chip, dev, noise);
    const int n_q = int(dev.report().q.size());
    const int ghz_n = std::min(5, n_q);

    Json j = Json::object();
    j.set("schema", "quantumn_emulator.report.v0");
    j.set("banner", kBanner);
    j.set("seed", static_cast<double>(opt.seed));   // every unsigned value, not a narrowed int (which writes UINT_MAX as -1)
    j.set("pins", pins_json());
    j.set("provenance", chip.provenance_json());
    Json mat = Json::object();
    mat.set("applied", chip.materials.applied());
    mat.set("skipped", chip.materials.skipped());
    mat.set("summary", std::to_string(chip.materials.applied()) + " applied, " + std::to_string(chip.materials.skipped()) + " skipped");
    j.set("materials", mat);
    j.set("device", dev.parameters_json());

    Json benches = Json::object();
    if (opt.ghz) {
        const Schedule S = ghz_schedule(emu, ghz_n);
        RunConfig dens;
        dens.backend = Backend::Density;
        dens.seed = opt.seed;
        const Result d = emu.run(S, dens);
        RunConfig traj;
        traj.trajectories = opt.ghz_trajectories;
        traj.shots_per_traj = 0;
        traj.seed = opt.seed;
        const Result t = emu.run(S, traj);
        Json g = Json::object();
        g.set("n", ghz_n);
        g.set("fidelity", t.fidelity);
        g.set("fidelity_sem", t.fidelity_sem);
        g.set("density_fidelity", d.fidelity);
        g.set("trajectories", opt.ghz_trajectories);
        g.set("n_swaps", S.prog.n_swaps);   // the schedule the fidelity belongs to
        g.set("n_cz", S.prog.n_cz);
        g.set("duration_ns", S.prog.duration_ns);
        benches.set("ghz", g);
    }
    if (opt.rb1q) {
        RBOptions rbopt;
        rbopt.backend = Backend::Density;
        // Lengths come from this qubit's gate error. A fixed short set ({2,10,30,80}) leaves the decay in its
        // linear regime, and the fit then sits on its bound and would report an EPC of about 5e-10.
        const double err_1q = dev.report().q.empty() ? 0.0 : dev.report().q[0].err_1q;
        const RBResult rb = single_qubit_rb(emu, 0, rb_lengths_resolving(err_1q), 8, opt.seed, rbopt);
        Json r = Json::object();
        r.set("phys_qubit", rb.phys_qubit);
        r.set("fit", rb.fit_quality);
        r.set("backend", rb.backend);
        if (rb.fit_ok) {
            r.set("epc", rb.epc);
            r.set("epc_sem", rb.epc_sem);
            r.set("A", rb.A);
            r.set("B", rb.B);
            r.set("p", rb.p);
        } else {
            r.set("epc", Json());
            r.set("epc_sem", Json());
            r.set("A", Json());
            r.set("B", Json());
            r.set("p", Json());
        }
        benches.set("rb1q", r);
    }
    if (opt.memory) {
        // 20000 shots: about 300 and 700 logical errors at 1 and 3 rounds on gen0_surface17, so both points and the
        // fit are estimates. 100 shots saw no logical error at 1 round for 6 of 20 seeds. A chip with far fewer logical
        // errors can still show none: its sem is then qpuforge's floor (1e-6 / sqrt(shots)), not an uncertainty.
        const int shots = 20000;
        const std::vector<MemoryPoint> pts = surface_memory(chip, dev, noise, {1, 3}, shots, opt.seed);
        Json arr = Json::array();
        for (const auto& p : pts) {
            Json o = Json::object();
            o.set("d", p.d);
            o.set("rounds", p.rounds);
            o.set("p_logical", p.p_logical);
            o.set("sem", p.sem);
            o.set("eps_per_round", p.eps_per_round);
            arr.push(o);
        }
        Json m = Json::object();
        m.set("basis", "Z");
        m.set("shots", shots);
        m.set("points", arr);
        benches.set("memory", m);
    }
    j.set("benchmarks", benches);

    Json sweep = Json::array();
    if (opt.sweep) {
        for (double Q : {opt.q_range.lo, opt.q_range.nominal, opt.q_range.hi}) {
            qpuforge::ChipDesign D = chip.design;
            D.Q_dielectric = Q;
            const Chip c = Chip::from_design(std::move(D));
            const DeviceModel dv = DeviceModel::build(c);
            // The benchmark's quantity: the full noise model and the benchmark's schedule, so the row at the chip's own
            // Q repeats benchmarks.ghz.density_fidelity. Q_dielectric enters the model only through the dielectric
            // part of T1.
            const NoiseSpec ns = NoiseSpec::from(c, dv);
            const Emulator e(c, dv, ns);
            RunConfig dens;
            dens.backend = Backend::Density;
            dens.seed = opt.seed;
            const Result r = e.run(ghz_schedule(e, ghz_n), dens);
            Json o = Json::object();
            o.set("Q_dielectric", Q);
            o.set("provenance", "assumed");
            o.set("reason", opt.q_range.reason);
            o.set("mean_T1_us", dv.report().mean_T1_us);
            o.set("ghz_fidelity", r.fidelity);
            sweep.push(o);
        }
    }
    j.set("sweep_Q_dielectric", sweep);

    Json assumptions = Json::array();
    assumptions.push(std::string(kBanner));
    assumptions.push("Applied materials values are taken from the sidecar; placeholders are skipped and not invented.");
    assumptions.push(opt.q_range.reason);
    if (opt.sweep)
        assumptions.push("The sweep's ghz_fidelity is the fidelity of a GHZ state on " + std::to_string(ghz_n) +
                         " qubits at each Q_dielectric, from the density backend: the full noise model and the same schedule as "
                         "benchmarks.ghz.density_fidelity. The ZZ phases that build up during the schedule are not corrected and "
                         "count as error, so on a chip with strong ZZ it can lie below 1/2^n and need not rise with Q.");
    j.set("assumptions", assumptions);
    return j;
}

} // namespace quantumn_emulator
