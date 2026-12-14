// quantumn_emulator — one report from a chip to benchmark numbers.
//
// Every number is a model-based estimate. The report names the library pins, the chip and sidecar hashes, which
// materials values were applied or skipped, the device table, and the benchmarks that were asked for. It does not
// record directory names. A dielectric-Q sweep is labelled assumed: the three values are not computed by atomforge.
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
        const Schedule S = emu.compile(qpuforge::ghz(ghz_n));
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
        const std::vector<MemoryPoint> pts = surface_memory(chip, dev, noise, {1, 3}, 100, opt.seed);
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
        m.set("shots", 100);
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
            // Q_dielectric sets the dielectric part of T1. Other channels (ZZ, control error) are not monotone in
            // Q on this model, so the sweep's GHZ fidelity is the T1 channel alone.
            NoiseSpec ns = NoiseSpec::from(c, dv);
            ns.off("Tphi").off("thermal").off("zz").off("exchange").off("control").off("readout").off("reset").off("leakage");
            const Emulator e(c, dv, ns);
            RunConfig dens;
            dens.backend = Backend::Density;
            dens.seed = opt.seed;
            const Result r = e.run(qpuforge::ghz(std::min(5, int(dv.report().q.size()))), dens);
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
    j.set("assumptions", assumptions);
    return j;
}

} // namespace quantumn_emulator
