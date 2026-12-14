// QE-6: idle schedules and analytic T1 / T2 / thermal checks on the density backend.
//
// These check that the noise model is implemented as stated (closed forms of the relaxation and dephasing maps), not
// that it is physically accurate. The T1, T2 and thermal population the closed forms use are read from the device
// parameter table (DeviceModel::parameters_json), i.e. from qpuforge::analyze, independently of the noise model the
// emulator runs.
#include <quantumn_emulator/quantumn_emulator.hpp>
#include <quantumn_emulator/device.hpp>
#include <quantumn_emulator/emulate.hpp>
#include <quantumn_emulator/schedules.hpp>

#include "qe_test.hpp"

using namespace quantumn_emulator;

namespace {

const qpuforge::ChipDesign& line3() {
    static const qpuforge::ChipDesign D = [] {
        qpuforge::GenSpec s;
        s.topology = "line";
        s.rows = 1;
        s.cols = 3;
        return qpuforge::generate(s);
    }();
    return D;
}

Emulator emulator(const std::vector<std::string>& off) {
    Chip chip = Chip::from_design(line3());
    DeviceModel dev = DeviceModel::build(chip);
    NoiseSpec n = NoiseSpec::from(chip, dev);
    for (const auto& s : off) n.off(s);
    return Emulator(std::move(chip), std::move(dev), std::move(n));
}

int n_runs = 0;

// Density run of an idle schedule; trace, Hermiticity and positivity are checked on every run.
qpuforge::DensityMatrix run(const Emulator& emu, const Schedule& S, const char* label) {
    RunConfig cfg;
    cfg.backend = Backend::Density;
    const Result r = emu.run(S, cfg);
    const RhoCheck c = check_density(*r.rho);
    CHECKF(c.trace_err < 1e-12 && c.herm_err < 1e-12 && c.min_eig > -1e-12, "%s: rho check trace %.3g herm %.3g lambda_min %.3g", label,
           c.trace_err, c.herm_err, c.min_eig);
    ++n_runs;
    return *r.rho;
}

const int kQubit = 1;     // the middle qubit of the line; only it is simulated
const int kMoments[3] = {3, 5, 8};

// ----------------------------------------------------------------------------------- T1: P1(t) = exp(-t/T1)
void test_T1() {
    const Emulator emu = emulator({"thermal", "control"});   // no thermal excitation, ideal preparation
    const double T1_ns = emu.device().parameters_json()["qubits"][kQubit]["T1_us"].num() * 1e3;
    const double times[3] = {0.25 * T1_ns, 1.0 * T1_ns, 3.0 * T1_ns};
    for (int k = 0; k < 3; ++k) {
        const Schedule S = idle_schedule(kQubit, 3, {native_x(kQubit)}, times[k], kMoments[k]);
        const qpuforge::DensityMatrix rho = run(emu, S, "T1");
        const double P1 = rho.prob1(0), expect = std::exp(-times[k] / T1_ns);
        CHECKF(std::abs(P1 - expect) < 1e-12, "T1: t = %.4g T1, %d moments: P1 %.17g vs exp(-t/T1) %.17g (diff %.3g)", times[k] / T1_ns,
               kMoments[k], P1, expect, std::abs(P1 - expect));
    }
}

// ----------------------------------------------------------------------------------- T2: |rho01|(t) = exp(-t/T2) / 2
void test_T2() {
    const Emulator emu = emulator({"thermal", "control"});
    const auto q = emu.device().parameters_json()["qubits"][kQubit];
    const double T1_ns = q["T1_us"].num() * 1e3, Tphi_ns = q["Tphi_us"].num() * 1e3, T2_ns = q["T2_us"].num() * 1e3;
    // The table's T2 is the one of the closed form: 1/T2 = 1/(2 T1) + 1/T_phi.
    CHECK(qe_test::rel_close(1 / T2_ns, 1 / (2 * T1_ns) + 1 / Tphi_ns, 1e-12));
    CHECK(T2_ns < 2 * T1_ns);   // pure dephasing is present, so the check is not T1 alone
    const double times[3] = {0.25 * T2_ns, 1.0 * T2_ns, 3.0 * T2_ns};
    for (int k = 0; k < 3; ++k) {
        const Schedule S = idle_schedule(kQubit, 3, {native_sx(kQubit)}, times[k], kMoments[k]);
        const qpuforge::DensityMatrix rho = run(emu, S, "T2");
        const double c = std::abs(rho.coherence(0)), expect = 0.5 * std::exp(-times[k] / T2_ns);
        CHECKF(std::abs(c - expect) < 1e-12, "T2: t = %.4g T2, %d moments: |rho01| %.17g vs exp(-t/T2)/2 %.17g (diff %.3g)", times[k] / T2_ns,
               kMoments[k], c, expect, std::abs(c - expect));
    }
}

// ----------------------------------------------------------------------------------- thermal: P1(inf) = p_thermal
void test_thermal() {
    const Emulator emu = emulator({"control"});   // thermal on: initial thermal population and relaxation towards it
    const auto q = emu.device().parameters_json()["qubits"][kQubit];
    const double T1_ns = q["T1_us"].num() * 1e3, p_th = q["p_thermal"].num();
    CHECK(p_th > 1e-4);   // a population that differs visibly from 0, so the check is not trivially satisfied
    // Start far from equilibrium (X on the thermal state: P1 = 1 - p_thermal), idle 40 T1 in several moments.
    const Schedule S = idle_schedule(kQubit, 3, {native_x(kQubit)}, 40 * T1_ns, 7);
    const qpuforge::DensityMatrix rho = run(emu, S, "thermal");
    CHECKF(std::abs(rho.prob1(0) - p_th) < 1e-9, "thermal: P1(40 T1) %.17g vs p_thermal %.17g", rho.prob1(0), p_th);
    // And at an intermediate time the population relaxes as p_th + (1 - 2 p_th) exp(-t/T1).
    const Schedule S1 = idle_schedule(kQubit, 3, {native_x(kQubit)}, T1_ns, 4);
    const double P1 = run(emu, S1, "thermal 1 T1").prob1(0), expect = p_th + (1 - 2 * p_th) * std::exp(-1.0);
    CHECKF(std::abs(P1 - expect) < 1e-12, "thermal: P1(T1) %.17g vs %.17g", P1, expect);
}

// ----------------------------------------------------------------------------------- the schedule itself
void test_idle_schedule() {
    const Schedule S = idle_schedule(2, 3, {native_rz(2, 0.3), native_sx(2)}, 1000, 4);
    CHECK(S.prog.n_phys == 3 && S.prog.active == std::vector<int>{2});
    CHECK(S.prog.moments.size() == 5);
    CHECK(S.prog.moments[0].duration_ns == 0 && S.prog.moments[0].ops.size() == 2);
    double total = 0;
    for (std::size_t k = 1; k < S.prog.moments.size(); ++k) {
        CHECK(S.prog.moments[k].ops.empty());
        total += S.prog.moments[k].duration_ns;
    }
    CHECK(std::abs(total - 1000) < 1e-9 && S.prog.duration_ns == 1000);
    CHECK(S.prog.n_pulses == 1 && S.prog.n_virtual_rz == 1);
    // Guards: wrong qubit, non-native op, an opcode whose matrix does not match, bad sizes.
    CHECK(qe_test::throws([] { (void)idle_schedule(1, 3, {native_x(0)}, 10); }));
    qpuforge::Gate u{qpuforge::Op::U, {1}, qpuforge::gates::H(), 0, -1, "h"};
    CHECK(qe_test::throws([&] { (void)idle_schedule(1, 3, {u}, 10); }));
    qpuforge::Gate bad_x{qpuforge::Op::X, {1}, qpuforge::gates::I(), 0, -1, "x"};
    CHECK(qe_test::throws([&] { (void)idle_schedule(1, 3, {bad_x}, 10); }));
    CHECK(qe_test::throws([] { (void)idle_schedule(3, 3, {}, 10); }));
    CHECK(qe_test::throws([] { (void)idle_schedule(0, 3, {}, -1); }));
    CHECK(qe_test::throws([] { (void)idle_schedule(0, 3, {}, 10, 0); }));
    CHECK(qe_test::throws([] { (void)idle_schedule(0, 3, {}, 10, kMaxIdleMoments + 1); }));
    // Without noise, the idle schedule leaves the prepared state unchanged.
    const Emulator quiet = emulator({"all"});
    const qpuforge::DensityMatrix rho = run(quiet, idle_schedule(kQubit, 3, {native_x(kQubit)}, 5000, 3), "noiseless idle");
    CHECK(std::abs(rho.prob1(0) - 1) < 1e-15);
}

} // namespace

int main() {
    test_idle_schedule();
    test_T1();
    test_T2();
    test_thermal();
    CHECK(n_runs == 9);
    return qe_test::finish("idle");
}
