// QE-5: Emulator and NoiseSpec over qpuforge (trajectory and density-matrix backends).
#include <quantumn_emulator/quantumn_emulator.hpp>
#include <quantumn_emulator/device.hpp>
#include <quantumn_emulator/emulate.hpp>

#include "qe_test.hpp"

#include <cmath>
#include <random>

#ifdef _OPENMP
#include <omp.h>
#endif

using namespace quantumn_emulator;

namespace {

qpuforge::ChipDesign line(int n) {
    qpuforge::GenSpec s;
    s.topology = "line";
    s.rows = 1;
    s.cols = n;
    return qpuforge::generate(s);
}

const qpuforge::ChipDesign& line5() {
    static const qpuforge::ChipDesign D = line(5);
    return D;
}

Emulator make_emulator(const qpuforge::ChipDesign& D, const std::vector<std::string>& off = {}) {
    Chip chip = Chip::from_design(D);
    DeviceModel dev = DeviceModel::build(chip);
    NoiseSpec noise = NoiseSpec::from(chip, dev);
    for (const auto& s : off) noise.off(s);
    return Emulator(std::move(chip), std::move(dev), std::move(noise));
}

int n_density_runs = 0;

// Every density run in the tests goes through here: trace, Hermiticity and positivity of rho are checked each time.
Result run_density(const Emulator& emu, const Schedule& S, bool noisy, const char* label) {
    RunConfig cfg;
    cfg.backend = Backend::Density;
    cfg.noisy = noisy;
    Result r = emu.run(S, cfg);
    CHECKF(r.rho.has_value(), "%s: no density matrix", label);
    if (!r.rho) return r;
    const RhoCheck c = check_density(*r.rho);
    CHECKF(c.trace_err < 1e-12, "%s: |tr rho - 1| = %.3g", label, c.trace_err);
    CHECKF(c.herm_err < 1e-12, "%s: max|rho - rho^dagger| = %.3g", label, c.herm_err);
    CHECKF(c.min_eig > -1e-12, "%s: lambda_min = %.3g", label, c.min_eig);
    ++n_density_runs;
    return r;
}

// ----------------------------------------------------------------------------- ideal circuits through compile + routing
void test_ideal_compile() {
    const Emulator emu = make_emulator(line5());
    const std::vector<qpuforge::Circuit> circuits = {qpuforge::ghz(3), qpuforge::ghz(5), qpuforge::qft(4),
                                                     qpuforge::bernstein_vazirani(4, 0b1011ULL)};
    int swaps = 0;
    for (const auto& C : circuits) {
        const Schedule S = emu.compile(C);
        swaps += S.prog.n_swaps;
        const double F = compiled_vs_logical_fidelity(emu, C, S);
        CHECKF(1 - F < 1e-12, "%s: 1 - F = %.3g (swaps %d)", C.name.c_str(), 1 - F, S.prog.n_swaps);
        // The same program through the emulator without noise: exactly the ideal state (both backends).
        RunConfig ideal;
        ideal.noisy = false;
        ideal.trajectories = 1;
        const Result t = emu.run(S, ideal);
        CHECKF(std::abs(t.fidelity - 1) < 1e-12, "%s: ideal trajectory fidelity %.15f", C.name.c_str(), t.fidelity);
        const Result d = run_density(emu, S, false, C.name.c_str());
        CHECKF(std::abs(d.fidelity - 1) < 1e-12, "%s: ideal density fidelity %.15f", C.name.c_str(), d.fidelity);
    }
    // Routing is exercised: QFT-4 and BV-4 (a star of CXs onto the ancilla) need SWAPs on a line.
    CHECKF(swaps > 0, "no SWAP inserted: routing not exercised");
    // Random 5-qubit circuits (fixed seeds) whose routing leaves distinguishable logical states on other qubits: the
    // logical qubits must be read at their final positions. Negative control: reading them at their initial positions
    // must fail for at least one circuit, so the check above cannot pass with the wrong mapping.
    std::mt19937 rng(424242);
    std::uniform_real_distribution<double> ang(0, 2 * qpuforge::PI);
    std::uniform_int_distribution<int> qd(0, 4);
    double worst_moved = 1;
    for (int c = 0; c < 4; ++c) {
        qpuforge::Circuit R;
        R.n = 5;
        R.name = "random-" + std::to_string(c);
        for (int g = 0; g < 30; ++g) {
            const int a = qd(rng);
            int b = qd(rng);
            while (b == a) b = qd(rng);
            // Draw every angle into a local first: the evaluation order of function arguments is unspecified, so
            // U3(ang(rng), ang(rng), ang(rng)) would give different circuits under different compilers.
            const double t0 = ang(rng), t1 = ang(rng), t2 = ang(rng);
            if (g % 3 == 0) R.cx(a, b);
            else if (g % 3 == 1) R.cp(a, b, t0);
            else R.u(a, qpuforge::gates::U3(t0, t1, t2), "u3");
        }
        R.measure_all();
        const Schedule S = emu.compile(R);
        const double F = compiled_vs_logical_fidelity(emu, R, S);
        CHECKF(1 - F < 1e-12, "%s: 1 - F = %.3g (swaps %d)", R.name.c_str(), 1 - F, S.prog.n_swaps);
        Schedule wrong_map = S;
        wrong_map.prog.layout_final = S.prog.layout_initial;
        worst_moved = std::min(worst_moved, compiled_vs_logical_fidelity(emu, R, wrong_map));
    }
    CHECKF(worst_moved < 0.99, "routing never moved a distinguishable logical state (F at initial positions %.4f)", worst_moved);
    // The comparison is not vacuous: a circuit with one gate changed is far from the logical reference.
    qpuforge::Circuit wrong = qpuforge::qft(4);
    const Schedule Sw = emu.compile(wrong);
    wrong.gates[0].u = qpuforge::gates::RY(1.2);   // the reference now differs from what was compiled
    CHECK(compiled_vs_logical_fidelity(emu, wrong, Sw) < 0.99);
    // GHZ outcomes of the ideal program: only all-0 and all-1.
    RunConfig ideal;
    ideal.noisy = false;
    ideal.trajectories = 1;
    ideal.shots_per_traj = 2000;
    const Result g = emu.run(qpuforge::ghz(5), ideal);
    long n_ok = 0;
    for (const auto& [k, c] : g.counts) if (k == "00000" || k == "11111") n_ok += c;
    CHECK(g.shots == 2000 && n_ok == g.shots);
    // A schedule compiled for other logical qubits is refused, not read past its end.
    CHECK(qe_test::throws([&] { (void)compiled_vs_logical_fidelity(emu, qpuforge::ghz(5), emu.compile(qpuforge::ghz(3))); }));
}

// ----------------------------------------------------------------------------- the trajectory backend is qpuforge::run
// Counts, shots, fidelity and SEM equal qpuforge::run on qpuforge's own noise model for the chip, and the classical bits
// are in Qiskit order (c[n-1] ... c[0]): Bernstein-Vazirani with secret 0b1011 reads "1011", which is not a palindrome.
void test_trajectories_are_qpuforge() {
    const Emulator emu = make_emulator(line5());
    const qpuforge::Circuit bv = qpuforge::bernstein_vazirani(4, 0b1011ULL);
    const Schedule S = emu.compile(bv);
    RunConfig cfg;
    cfg.trajectories = 200;
    cfg.shots_per_traj = 10;
    cfg.seed = 5;
    const Result r = emu.run(S, cfg);
    qpuforge::RunOptions o;
    o.trajectories = 200;
    o.shots_per_traj = 10;
    o.seed = 5;
    const qpuforge::RunResult q = qpuforge::run(S.prog, qpuforge::noise_model(emu.device().design(), emu.device().report()), o);
    CHECK(r.counts == q.counts && r.shots == q.shots && r.shots == 2000);
    CHECK(r.fidelity == q.fidelity && r.fidelity_sem == q.fidelity_sem && r.fidelity < 1);
    RunConfig ideal;
    ideal.noisy = false;
    ideal.trajectories = 1;
    ideal.shots_per_traj = 500;
    const Result ri = emu.run(S, ideal);
    CHECKF(ri.counts.size() == 1 && ri.counts.count("1011") == 1 && ri.counts.at("1011") == 500, "ideal BV-4 counts are not {1011: 500}");
}

// ----------------------------------------------------------------------------- check_density on known matrices
// A 2-qubit "density matrix" with a known spectrum {0.6, 0.3, 0.15, -0.05} (trace 1, one negative eigenvalue), rotated
// by entangling unitaries with complex entries: check_density must find lambda_min = -0.05. Then a Hermiticity defect
// and a trace defect of known size.
void test_check_density() {
    qpuforge::DensityMatrix rho(2);
    const double lam[4] = {0.6, 0.3, 0.15, -0.05};
    for (std::size_t i = 0; i < 4; ++i)
        for (std::size_t j = 0; j < 4; ++j) rho.at(i, j) = i == j ? lam[i] : 0.0;
    rho.gate1(0, qpuforge::gates::U3(0.7, 0.3, 1.1));
    rho.gate1(1, qpuforge::gates::U3(1.9, -0.4, 0.2));
    rho.cz(0, 1);
    rho.gate1(0, qpuforge::gates::RX(0.9));
    rho.gate1(1, qpuforge::gates::RY(2.3));
    rho.cz(0, 1);
    rho.gate1(1, qpuforge::gates::U3(0.3, 2.0, -1.0));
    double max_imag = 0;
    for (std::size_t i = 0; i < 4; ++i)
        for (std::size_t j = 0; j < 4; ++j) max_imag = std::max(max_imag, std::abs(rho.at(i, j).imag()));
    CHECK(max_imag > 0.05);   // complex off-diagonal entries: the imaginary part of the embedding matters
    RhoCheck c = check_density(rho);
    CHECKF(std::abs(c.min_eig + 0.05) < 1e-12, "lambda_min %.17g, expected -0.05", c.min_eig);
    CHECKF(c.trace_err < 1e-14 && c.herm_err < 1e-14, "trace %.3g herm %.3g", c.trace_err, c.herm_err);
    rho.at(0, 1) += qpuforge::cplx(0.01, 0);   // Hermiticity defect of exactly 0.01
    c = check_density(rho);
    CHECKF(std::abs(c.herm_err - 0.01) < 1e-14, "herm_err %.17g, expected 0.01", c.herm_err);
    rho.at(0, 1) -= qpuforge::cplx(0.01, 0);
    rho.at(3, 3) += 0.002;                     // trace defect of exactly 0.002
    c = check_density(rho);
    CHECKF(std::abs(c.trace_err - 0.002) < 1e-14, "trace_err %.17g, expected 0.002", c.trace_err);
    rho.at(3, 3) -= 0.004;                     // and a trace of 0.998: lost probability is an error of the same size
    c = check_density(rho);
    CHECKF(std::abs(c.trace_err - 0.002) < 1e-14, "trace_err %.17g for a trace of 0.998, expected 0.002", c.trace_err);
    // A valid state passes all three.
    qpuforge::DensityMatrix ok(3);
    ok.set_product_thermal({0.1, 0.2, 0.3});
    ok.gate1(2, qpuforge::gates::H());
    ok.cz(1, 2);
    c = check_density(ok);
    CHECK(c.trace_err < 1e-12 && c.herm_err < 1e-12 && c.min_eig > -1e-12 && c.min_eig < 0.1);
}

// ----------------------------------------------------------------------------- noisy GHZ: trajectories vs density matrix
void test_traj_vs_density() {
    const Emulator emu = make_emulator(line5());
    for (int n : {3, 5}) {
        const qpuforge::Circuit C = qpuforge::ghz(n);
        const Schedule S = emu.compile(C);
        const Result d = run_density(emu, S, true, C.name.c_str());
        RunConfig cfg;
        cfg.trajectories = 4000;
        cfg.shots_per_traj = 0;
        cfg.seed = 2024;
        const Result t = emu.run(S, cfg);
        const double diff = std::abs(t.fidelity - d.fidelity);
        std::printf("%s noisy: F_traj %.5f +- %.5f, F_dm %.5f, |diff| %.2f SEM\n", C.name.c_str(), t.fidelity, t.fidelity_sem, d.fidelity,
                    diff / t.fidelity_sem);
        CHECKF(t.fidelity_sem > 0, "%s: SEM is zero", C.name.c_str());
        CHECKF(diff < 4 * t.fidelity_sem, "%s: |F_traj - F_dm| = %.3g >= 4 SEM = %.3g", C.name.c_str(), diff, 4 * t.fidelity_sem);
        CHECKF(d.fidelity < 0.999, "%s: noisy density fidelity %.6f is not below 1 (noise not applied?)", C.name.c_str(), d.fidelity);
        // The density backend agrees with qpuforge's own exact density fidelity for the same program, on qpuforge's own
        // noise model for the chip (not the emulator's copy, so a NoiseSpec that changed the model would show here).
        const qpuforge::NoiseModel ref = qpuforge::noise_model(emu.device().design(), emu.device().report());
        CHECKF(std::abs(d.fidelity - qpuforge::run_density_fidelity(S.prog, ref)) < 1e-12, "%s: vs run_density_fidelity", C.name.c_str());
    }
}

// ----------------------------------------------------------------------------- the start state with active reset
// A chip with active reset starts each qubit in |1> with its reset error, not with the thermal population. On the other
// chips of this file the two are equal, so only this test tells them apart.
void test_active_reset_start() {
    qpuforge::ChipDesign D = line5();
    D.active_reset = true;
    D.reset_err = 0.05;   // about ten times the thermal population of these qubits
    const Emulator emu = make_emulator(D);
    qpuforge::Compiled start;   // no moments: rho is the start state
    start.n_phys = 5;
    start.active = {0, 2};
    start.layout_initial = start.layout_final = start.active;
    const Result r = run_density(emu, Schedule{start, "start state"}, true, "active-reset start");
    for (int k = 0; k < 2 && r.rho; ++k) {
        const double p_thermal = emu.noise().model.p_thermal[std::size_t(start.active[std::size_t(k)])];
        CHECKF(p_thermal < 0.02, "thermal population %.4f is too close to the reset error for this test", p_thermal);
        CHECKF(std::abs(r.rho->prob1(k) - 0.05) < 1e-15, "start population %.17g, expected the reset error 0.05", r.rho->prob1(k));
    }
    const Schedule S = emu.compile(qpuforge::ghz(3));
    const qpuforge::NoiseModel ref = qpuforge::noise_model(emu.device().design(), emu.device().report());
    const double F = run_density(emu, S, true, "GHZ-3 with active reset").fidelity, Fq = qpuforge::run_density_fidelity(S.prog, ref);
    CHECKF(std::abs(F - Fq) < 1e-12, "GHZ-3 with active reset: F %.15f, run_density_fidelity %.15f", F, Fq);
}

// ----------------------------------------------------------------------------- determinism across OpenMP thread counts
void test_threads() {
#ifdef _OPENMP
    const Emulator emu = make_emulator(line5());
    const Schedule S = emu.compile(qpuforge::ghz(5));
    RunConfig cfg;
    cfg.trajectories = 300;
    cfg.shots_per_traj = 20;
    cfg.seed = 77;
    const int saved = omp_get_max_threads();
    omp_set_num_threads(4);
    int team = 0;
#pragma omp parallel
    {
#pragma omp single
        team = omp_get_num_threads();
    }
    if (team < 4) {   // e.g. OMP_THREAD_LIMIT below 4: the comparison would be 1 thread against 1 thread
        omp_set_num_threads(saved);
        std::printf("OpenMP runtime gives %d thread(s), not 4: thread-count determinism not tested\n", team);
        return;
    }
    omp_set_num_threads(1);
    const Result a = emu.run(S, cfg);
    omp_set_num_threads(4);
    const Result b = emu.run(S, cfg);
    omp_set_num_threads(saved);
    CHECK(a.counts == b.counts);
    CHECK(a.shots == b.shots && a.shots == 300L * 20L);
    CHECK(a.fidelity == b.fidelity && a.fidelity_sem == b.fidelity_sem);
    CHECK(a.counts.size() > 2);   // noise produced more than the two ideal outcomes: the comparison is not trivial
    cfg.seed = 78;                // and a different seed gives different counts
    CHECK(emu.run(S, cfg).counts != a.counts);
    if (a.counts == b.counts && a.fidelity == b.fidelity)
        std::printf("OpenMP: identical counts at 1 and 4 threads (%zu distinct outcomes)\n", a.counts.size());
#else
    std::printf("OpenMP off in this build: thread-count determinism not tested\n");
#endif
}

// ----------------------------------------------------------------------------- NoiseSpec and guards
void test_noise_spec_and_guards() {
    const Chip chip = Chip::from_design(line5());
    const DeviceModel dev = DeviceModel::build(chip);
    NoiseSpec n = NoiseSpec::from(chip, dev);
    CHECK(n.model.T1 && n.model.control && n.model.readout);
    n.off("T1").off("readout");
    CHECK(!n.model.T1 && !n.model.readout && n.model.Tphi && n.model.control);
    CHECK((n.disabled == std::vector<std::string>{"T1", "readout"}));
    CHECK(!n.to_json()["sources_on"]["T1"].boolean() && n.to_json()["sources_on"]["Tphi"].boolean());
    CHECK(!n.to_json()["sources_on"].has("leakage") && n.to_json()["qec_frame_only"].has("leakage"));   // not simulated here
    std::string msg;
    CHECK(qe_test::throws([&] { n.off("t1"); }, &msg));   // a typo is an error, not a silent no-op
    CHECK(qe_test::contains(msg, "unknown noise source"));
    // The noise model is qpuforge's, unchanged.
    const qpuforge::NoiseModel ref = qpuforge::noise_model(chip.design, dev.report());
    CHECK(NoiseSpec::from(chip, dev).model.T1_ns == ref.T1_ns && NoiseSpec::from(chip, dev).model.err_1q_ctrl == ref.err_1q_ctrl);

    // All sources off: the noisy density run is the ideal state.
    const Emulator quiet = make_emulator(line5(), {"all"});
    const Result r = run_density(quiet, quiet.compile(qpuforge::ghz(3)), true, "GHZ-3 all off");
    CHECK(std::abs(r.fidelity - 1) < 1e-12);

    // Mismatched chip and device model are refused: another chip, and the same chip with other materials values (the
    // chip file's hash is the same, the design after the sidecar is not).
    const Chip other = Chip::from_design(line(3));
    CHECK(qe_test::throws([&] { (void)NoiseSpec::from(other, dev); }));
    CHECK(qe_test::throws([&] { (void)Emulator(other, dev, NoiseSpec::from(chip, dev)); }));
    qpuforge::MaterialsSidecar lowQ;
    lowQ.schema = "forge.materials.v0";
    lowQ.produced_by.tool = "test";
    qpuforge::MaterialsQuantity q;
    q.name = "Q_dielectric"; q.unit = "dimensionless"; q.value = 1e4; q.provenance = "assumed";
    lowQ.quantities = {q};
    const Chip chipQ = Chip::from_design(line5(), &lowQ);
    CHECK(chipQ.chip_sha256 == chip.chip_sha256 && chipQ.design.Q_dielectric == 1e4);
    const DeviceModel devQ = DeviceModel::build(chipQ);
    CHECK(qe_test::throws([&] { (void)NoiseSpec::from(chipQ, dev); }, &msg));
    CHECK(qe_test::contains(msg, "other materials values"));
    CHECK(qe_test::throws([&] { (void)Emulator(chipQ, dev, NoiseSpec::from(chip, dev)); }));
    CHECK(qe_test::throws([&] { (void)Emulator(chip, dev, NoiseSpec::from(chipQ, devQ)); }, &msg));   // noise of the low-Q chip
    CHECK(qe_test::contains(msg, "NoiseSpec was made for another chip"));
    CHECK(!qe_test::throws([&] { (void)Emulator(chipQ, devQ, NoiseSpec::from(chipQ, devQ)); }));
    // A NoiseModel set by hand for a chip of another size is refused.
    NoiseSpec hand;
    const Chip c3 = Chip::from_design(line(3));
    hand.model = qpuforge::noise_model(c3.design, DeviceModel::build(c3).report());
    CHECK(qe_test::throws([&] { (void)Emulator(chip, dev, hand); }, &msg));
    CHECK(qe_test::contains(msg, "qubit count"));
    // Schedules must fit the chip: its size, and a coupler under every CZ.
    const Emulator emu5 = make_emulator(line5());
    CHECK(qe_test::throws([&] { (void)emu5.run(make_emulator(line(3)).compile(qpuforge::ghz(3))); }, &msg));
    CHECK(qe_test::contains(msg, "another size"));
    qpuforge::Compiled cz02;   // CZ between physical qubits 0 and 2: no coupler on a line
    cz02.n_phys = 5;
    cz02.active = {0, 1, 2};
    cz02.layout_initial = cz02.layout_final = {0, 1, 2};
    qpuforge::Moment m;
    m.ops.push_back({qpuforge::Op::CZ, {0, 2}, {}, 0, -1, "cz"});
    m.duration_ns = 50;
    cz02.moments.push_back(m);
    RunConfig dm;
    dm.backend = Backend::Density;
    CHECK(qe_test::throws([&] { (void)emu5.run(Schedule{cz02, "cz02"}, dm); }, &msg));
    CHECK(qe_test::contains(msg, "without a coupler"));
    // Run settings are checked rather than clamped.
    RunConfig bad;
    bad.trajectories = 0;
    CHECK(qe_test::throws([&] { (void)emu5.run(qpuforge::ghz(3), bad); }));
    bad.trajectories = 10;
    bad.shots_per_traj = -5;
    CHECK(qe_test::throws([&] { (void)emu5.run(qpuforge::ghz(3), bad); }));
    // The density backend takes exactly 10 active qubits and refuses 11 (an empty program on 10 qubits: rho = |0><0|).
    const Emulator big = make_emulator(line(11));
    qpuforge::Compiled ten;
    ten.n_phys = 11;
    for (int k = 0; k < 10; ++k) ten.active.push_back(k);
    ten.layout_initial = ten.layout_final = ten.active;
    const Result r10 = run_density(big, Schedule{ten, "10 idle qubits"}, true, "10 active qubits");
    CHECK(r10.rho && r10.rho->dim() == 1024);
    CHECK(qe_test::throws([&] { (void)big.run(qpuforge::ghz(11), dm); }, &msg));
    CHECK(qe_test::contains(msg, "10 active qubits"));

    // A mid-circuit reset has no single ideal final state: the density fidelity is NaN, not rho.fidelity(ideal).
    qpuforge::Circuit mid;
    mid.n = 1;
    mid.name = "mid-reset";
    mid.h(0);
    mid.reset(0);
    mid.h(0);
    const Schedule dyn = emu5.compile(mid);
    CHECK(dyn.prog.dynamic);
    const Result dyn_r = run_density(emu5, dyn, false, "mid-circuit reset");
    CHECK(std::isnan(dyn_r.fidelity));

    // An op or a measure on a qubit that is not active would be sim_index() == -1 inside qpuforge::execute.
    qpuforge::Compiled idle1;
    idle1.n_phys = 5;
    idle1.active = {0};
    idle1.layout_initial = idle1.layout_final = {0};
    qpuforge::Moment x1;
    qpuforge::Gate x;
    x.op = qpuforge::Op::X;
    x.q = {1};
    x.u = qpuforge::gates::X();
    x.name = "x";
    x1.ops.push_back(x);
    x1.duration_ns = 20;
    idle1.moments.push_back(x1);
    CHECK(qe_test::throws([&] { (void)emu5.run(Schedule{idle1, "x on idle"}, dm); }, &msg));
    CHECK(qe_test::contains(msg, "not active"));
    qpuforge::Compiled meas;
    meas.n_phys = 5;
    meas.active = {0};
    meas.measures = {{1, 0}};
    CHECK(qe_test::throws([&] { (void)emu5.ideal_state(Schedule{meas, "measure idle"}); }, &msg));
    CHECK(qe_test::contains(msg, "measures a qubit that is not active"));

    // 25 active qubits is under qpuforge's own 28, and a 4 GiB state vector. The emulator stops at 24, before allocating.
    const Emulator wide = make_emulator(line(25));
    qpuforge::Compiled many;
    many.n_phys = 25;
    for (int k = 0; k < 25; ++k) many.active.push_back(k);
    CHECK(qe_test::throws([&] { (void)wide.ideal_state(Schedule{many, "25"}); }, &msg));
    CHECK(qe_test::contains(msg, "24 active qubits"));
}

} // namespace

int main() {
    test_check_density();
    test_ideal_compile();
    test_trajectories_are_qpuforge();
    test_traj_vs_density();
    test_active_reset_start();
    test_threads();
    test_noise_spec_and_guards();
    CHECKF(n_density_runs >= 8, "only %d density runs were checked", n_density_runs);
    std::printf("%d density runs checked (trace, Hermiticity, lambda_min)\n", n_density_runs);
    return qe_test::finish("emulate");
}
