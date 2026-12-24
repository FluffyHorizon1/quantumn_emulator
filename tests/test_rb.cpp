// QE-7: single-qubit Clifford randomized benchmarking.
#include <quantumn_emulator/quantumn_emulator.hpp>
#include <quantumn_emulator/device.hpp>
#include <quantumn_emulator/emulate.hpp>
#include <quantumn_emulator/rb.hpp>

#include "qe_test.hpp"

#include <cmath>
#include <cstdint>
#include <initializer_list>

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

Emulator emulator(const qpuforge::ChipDesign& D, const std::vector<std::string>& off) {
    Chip chip = Chip::from_design(D);
    DeviceModel dev = DeviceModel::build(chip);
    NoiseSpec n = NoiseSpec::from(chip, dev);
    for (const auto& s : off) n.off(s);
    return Emulator(std::move(chip), std::move(dev), std::move(n));
}

// Every source except the single-qubit control error.
const std::vector<std::string> kAllButControl = {"T1", "Tphi", "thermal", "zz", "exchange", "readout", "reset", "leakage"};

// ----------------------------------------------------------------------------------- the Clifford table
void test_table() {
    const auto& t = clifford_1q_table();
    CHECK(t.size() == 24);
    double min_dist = 1e9;
    for (std::size_t i = 0; i < t.size(); ++i)
        for (std::size_t j = i + 1; j < t.size(); ++j) min_dist = std::min(min_dist, qpuforge::phase_distance(t[i], t[j]));
    CHECKF(min_dist > 1e-6, "two table entries are equal up to phase (min distance %.3g)", min_dist);
    // Closed under multiplication up to phase, to 1e-12.
    double worst = 0;
    for (const auto& a : t)
        for (const auto& b : t) {
            double best = 1e9;
            for (const auto& c : t) best = std::min(best, qpuforge::phase_distance(a * b, c));
            worst = std::max(worst, best);
        }
    CHECKF(worst < 1e-12, "closure: a product is %.3g from the table", worst);
    // Unitary, and the familiar generators are in it.
    for (const auto& u : t) CHECK(qpuforge::phase_distance(qpuforge::dagger(u) * u, qpuforge::gates::I()) < 1e-12);
    for (const auto& g : {qpuforge::gates::I(), qpuforge::gates::X(), qpuforge::gates::Y(), qpuforge::gates::Z(), qpuforge::gates::H(),
                          qpuforge::gates::S(), qpuforge::gates::Sdg(), qpuforge::gates::SX(), qpuforge::gates::SXdg()})
        CHECK(clifford_1q_index(g) >= 0);
    CHECK(clifford_1q_index(qpuforge::gates::T()) < 0);   // not a Clifford
    CHECK(qe_test::throws([] { (void)clifford_1q_compose(-1, 0); }));
    CHECK(qe_test::throws([] { (void)clifford_1q_compose(0, 24); }));
    CHECK(qe_test::throws([] { (void)clifford_1q_inverse(24); }));
    // Composition and inverse tables agree with the matrices.
    for (int a = 0; a < 24; ++a) {
        CHECK(clifford_1q_compose(a, clifford_1q_inverse(a)) == clifford_1q_index(qpuforge::gates::I()));
        for (int b = 0; b < 24; ++b)
            CHECK(qpuforge::phase_distance(t[std::size_t(clifford_1q_compose(a, b))], t[std::size_t(a)] * t[std::size_t(b)]) < 1e-12);
    }
    // A random sequence with its inverse multiplies to the identity.
    std::mt19937_64 rng(5);
    for (int m : {1, 2, 17}) {
        const auto seq = random_clifford_sequence(m, rng);
        CHECK(int(seq.size()) == m + 1);
        qpuforge::M2 U = qpuforge::gates::I();
        for (int c : seq) U = t[std::size_t(c)] * U;
        CHECK(qpuforge::phase_distance(U, qpuforge::gates::I()) < 1e-12);
    }
}

// ----------------------------------------------------------------------------------- noiseless
void test_noiseless() {
    const Emulator emu = emulator(line3(), {"all"});
    const std::vector<int> lengths = {1, 4, 16, 64, 400};
    const RBResult d = single_qubit_rb(emu, 1, lengths, 6, 11);   // density: exact, up to rounding
    for (std::size_t i = 0; i < lengths.size(); ++i)
        CHECKF(std::abs(d.survival[i] - 1) < 1e-12, "noiseless density survival at m=%d: %.17g", lengths[i], d.survival[i]);
    CHECK(d.fit_ok && d.fit_quality == "degenerate");
    CHECK(d.epc == 0 && d.epc_sem == 0);
    RBOptions traj;
    traj.backend = Backend::Trajectories;
    traj.trajectories = 5;
    traj.shots_per_traj = 20;
    const RBResult t = single_qubit_rb(emu, 1, lengths, 6, 11, traj);   // sampled: every shot reads 0
    for (std::size_t i = 0; i < lengths.size(); ++i)
        CHECKF(t.survival[i] == 1.0, "noiseless trajectory survival at m=%d: %.17g", lengths[i], t.survival[i]);
    CHECK(t.epc == 0);
}

// ----------------------------------------------------------------------------------- readout error only
// With readout assignment error as the only noise, every sequence ends in |0> and is read as 0 with probability
// 1 - P(read 1 | 0): the survival is that number at every length, and there is no decay to fit.
void test_readout_only() {
    const Emulator emu = emulator(line3(), {"T1", "Tphi", "thermal", "zz", "exchange", "control", "reset", "leakage"});
    const double ro01 = emu.noise().model.ro01[1];
    CHECK(ro01 > 0);
    const RBResult r = single_qubit_rb(emu, 1, {1, 8, 64}, 4, 3);
    for (std::size_t i = 0; i < r.survival.size(); ++i)
        CHECKF(std::abs(r.survival[i] - (1 - ro01)) < 1e-12, "readout only: survival %.15f vs 1 - ro01 = %.15f", r.survival[i], 1 - ro01);
    CHECK(r.epc == 0);
}

// ----------------------------------------------------------------------------------- control error only: analytic EPC
// Derivation (from qpuforge::execute): every SX or X pulse is followed by a Pauli channel that applies X, Y or Z with
// total probability p_pulse = 1.5 * err_1q_ctrl; virtual RZ has no error. That channel is depolarizing with Bloch
// shrink factor lambda = 1 - 4 p_pulse / 3 and commutes with every Clifford, so a sequence's survival is
// (1 + lambda^N) / 2 for N physical pulses. For m >= 2 the sequence's Cliffords are independent and uniform, so the
// mean survival is A p^m + B with p = E_C[lambda^n(C)], the average over the 24 Cliffords of the decomposition's pulse
// count n(C). EPC = (1 - p) / 2. Since n(C) is 0 or 1, this is exactly (2/3) * p_pulse * n_mean = err_1q_ctrl * n_mean:
// "1.5 err per pulse times the mean number of physical pulses per Clifford", converted from a Pauli probability to an
// error per Clifford.
void test_control_only() {
    qpuforge::ChipDesign D = line3();
    D.err_1q_control = 2e-3;   // exaggerated so that short sequences resolve the decay (test chip, not a chip value)
    const Emulator emu = emulator(D, kAllButControl);
    const double err = emu.noise().model.err_1q_ctrl, p_pulse = 1.5 * err, lambda = 1 - 4 * p_pulse / 3;
    double n_mean = 0, p_expect = 0;
    int counts[3] = {0, 0, 0};
    for (int c = 0; c < 24; ++c) {
        const int n = clifford_1q_pulses(c);
        CHECK(n >= 0 && n <= 2);
        ++counts[n];
        n_mean += n / 24.0;
        p_expect += std::pow(lambda, n) / 24.0;
    }
    std::printf("pulses per Clifford: %d x 0, %d x 1, %d x 2 (mean %.4f)\n", counts[0], counts[1], counts[2], n_mean);
    CHECK(counts[0] == 4 && counts[1] == 20 && counts[2] == 0);   // Z-type: virtual only; the rest one SX or X pulse
    const double epc_expect = (1 - p_expect) / 2;
    CHECK(qe_test::rel_close(epc_expect, (2.0 / 3.0) * p_pulse * n_mean, 1e-12));
    const RBResult r = single_qubit_rb(emu, 1, {2, 10, 25, 50, 100, 200, 400}, 30, 2026);
    CHECK(qe_test::rel_close(r.mean_pulses_per_clifford, n_mean, 1e-12));
    const double dev = std::abs(r.epc - epc_expect);
    std::printf("control-only RB: EPC %.6e +- %.2e, analytic %.6e (%.2f sigma, %.2f %%); A %.4f B %.4f\n", r.epc, r.epc_sem, epc_expect,
                dev / r.epc_sem, 100 * dev / epc_expect, r.A, r.B);
    CHECKF(r.epc_sem > 0, "EPC standard error is zero");
    CHECKF(dev <= 3 * r.epc_sem, "EPC %.6e is %.2f sigma from the analytic %.6e", r.epc, dev / r.epc_sem, epc_expect);
    CHECKF(dev <= 0.10 * epc_expect, "EPC %.6e is %.1f %% from the analytic %.6e", r.epc, 100 * dev / epc_expect, epc_expect);
    // The survival decays from about 1 towards 1/2 (depolarizing, no SPAM error).
    CHECK(r.survival.front() > 0.99 && r.survival.back() < r.survival.front());
    CHECK(std::abs(r.B - 0.5) < 0.05);
}

// ----------------------------------------------------------------------------------- the EPC standard error is calibrated
// "Within 3 sigma" is only a check if sigma is right: over independent seeds, (EPC - analytic) / SEM must scatter with
// unit spread. For 16 seeds the RMS of a calibrated z lies in [0.5, 1.6] with probability 0.999. The seeds are fixed, so
// the outcome is deterministic: at their RMS of 1.2 the band [0.5, 2] catches a SEM that is 1.7 times too small or 2.5
// times too large. A factor of 2 too large passes it, so the halving from p to EPC is checked exactly in the loop.
void test_sem_calibration() {
    qpuforge::ChipDesign D = line3();
    D.err_1q_control = 2e-3;
    const Emulator emu = emulator(D, kAllButControl);
    const double lambda = 1 - 4 * (1.5 * emu.noise().model.err_1q_ctrl) / 3;
    double p_expect = 0;
    for (int c = 0; c < 24; ++c) p_expect += std::pow(lambda, clifford_1q_pulses(c)) / 24.0;
    const double epc_expect = (1 - p_expect) / 2;
    const int K = 16;
    double z2 = 0, zsum = 0;
    std::vector<RBResult> runs;
    for (int k = 0; k < K; ++k) {
        const RBResult r = single_qubit_rb(emu, 1, {2, 10, 25, 50, 100, 200, 400}, 12, 9000 + unsigned(k));
        // EPC = (1 - p) / 2, so its standard error is half that of p. Exact: a factor of 2 stays inside the band below.
        CHECK(r.epc == (1 - r.p) / 2 && r.epc_sem == r.p_sem / 2);
        const double z = (r.epc - epc_expect) / r.epc_sem;
        z2 += z * z;
        zsum += z;
        runs.push_back(r);
    }
    const double rms = std::sqrt(z2 / K), mean = zsum / K;
    std::printf("EPC standard error calibration over %d seeds: RMS z %.3f, mean z %.3f\n", K, rms, mean);
    CHECKF(rms >= 0.5 && rms <= 2.0, "RMS of (EPC - analytic) / SEM is %.3f, outside [0.5, 2]", rms);
    CHECKF(std::abs(mean) < 3.0 / std::sqrt(double(K)), "mean z %.3f: the EPC estimate is biased", mean);
    // survival_sem is the error of the mean over a length's sequences: the scatter of that mean over the seeds has its
    // size. The standard deviation of the sequences instead would be sqrt(12) = 3.5 times too large (ratio 0.29).
    double ratio2 = 0;
    const std::size_t L = runs[0].survival.size();
    for (std::size_t i = 0; i < L; ++i) {
        double m = 0, var = 0, sem2 = 0;
        for (const auto& r : runs) m += r.survival[i] / K;
        for (const auto& r : runs) {
            var += (r.survival[i] - m) * (r.survival[i] - m) / (K - 1);
            sem2 += r.survival_sem[i] * r.survival_sem[i] / K;
        }
        ratio2 += var / sem2 / double(L);
    }
    std::printf("survival standard error: scatter over seeds / SEM = %.3f\n", std::sqrt(ratio2));
    CHECKF(std::sqrt(ratio2) >= 0.7 && std::sqrt(ratio2) <= 1.4, "scatter of the mean survival / survival_sem = %.3f, outside [0.7, 1.4]",
           std::sqrt(ratio2));
}

// ----------------------------------------------------------------------------------- full noise: documented sanity band
void test_full_noise() {
    const Emulator emu = emulator(line3(), {});
    const double err_1q = emu.device().report().q[1].err_1q;
    const RBResult r = single_qubit_rb(emu, 1, {2, 50, 200, 500, 1000, 2000}, 20, 7);
    const double ratio = r.epc / err_1q;
    std::printf("full-noise RB on Q1: EPC %.4e +- %.1e, QubitReport::err_1q %.4e, ratio %.3f\n", r.epc, r.epc_sem, err_1q, ratio);
    // err_1q on this generated line is about 2.2e-4, and the fitted EPC is about 2e-4. Tolerance: [0.5, 2] times
    // err_1q (about [1.1e-4, 4.4e-4]). An EPC parked on the fit's scan floor (~5e-10) is outside that band.
    CHECK(r.fit_ok && r.fit_quality == "ok");
    CHECKF(ratio >= 0.5 && ratio <= 2.0, "EPC / err_1q = %.3f is outside [0.5, 2]", ratio);
    CHECKF(r.epc > 1e-4 && r.epc < 4.5e-4, "EPC %.4e is not the known ~2e-4", r.epc);
    CHECK(r.survival.size() == 6 && r.survival_sem.size() == 6);
}

// ----------------------------------------------------------------------------------- fit and guards
void test_fit_and_guards() {
    // Exact data are recovered.
    std::vector<double> x, y;
    for (int m : {1, 5, 20, 60, 150, 300})
        for (int k = 0; k < 3; ++k) { x.push_back(m); y.push_back(0.47 * std::pow(0.9931, m) + 0.51); }
    const RBFit f = fit_rb_decay(x, y);
    CHECKF(std::abs(f.p - 0.9931) < 1e-9 && std::abs(f.A - 0.47) < 1e-7 && std::abs(f.B - 0.51) < 1e-7, "fit p %.12f A %.9f B %.9f",
           f.p, f.A, f.B);
    CHECK(f.ok() && f.quality == RBFit::Quality::Ok);
    CHECK(qe_test::throws([] { (void)fit_rb_decay({1, 2}, {1, 1}); }));
    // The survivals of a short full-noise run: a real drop of about 1e-2, still linear in m. The unconstrained
    // residual is smallest at the scan floor (1-p = 1e-9, A and B of order 1e5). That must be a failed fit.
    const RBFit floor = fit_rb_decay({2, 10, 30, 80}, {0.991407, 0.989855, 0.987070, 0.978750});
    // At lengths this short the last cells of the scan differ by less than the rounding of pow(), so the maths library
    // decides which of the two guards names the failure.
    CHECK(floor.quality == RBFit::Quality::AtBound || floor.quality == RBFit::Quality::IllConditioned);
    CHECK(!floor.ok() && std::isnan(floor.p) && std::isnan(floor.A));
    // A drop that gets steeper, at lengths in the thousands: the edge wins by far more than that rounding.
    const RBFit edge = fit_rb_decay({500, 1000, 2000, 4000}, {0.9889875, 0.98795, 0.9858, 0.9812});
    CHECK(edge.quality == RBFit::Quality::AtBound && std::isnan(edge.p) && std::isnan(edge.A));
    const Emulator full = emulator(line3(), {});
    const RBResult short_rb = single_qubit_rb(full, 0, {2, 10, 30, 80}, 2, 1);
    CHECK(!short_rb.fit_ok);
    CHECK(short_rb.fit_quality == "at_bound" || short_rb.fit_quality == "ill_conditioned");
    CHECK(std::isnan(short_rb.epc));
    CHECK(qe_test::throws([&] { (void)single_qubit_rb(full, 0, {2, 10}, 1, 1); }));   // 2 sequences: rejected before simulating
    // Fewer than 3 distinct lengths is rejected before any sequence runs. The message is this exact
    // single_qubit_rb text: fit_rb_decay throws its own "3 distinct" line only after the sequences, and
    // 4e6 of them took about 47 s at -O1. rb_sequences_simulated stays 0 when the up-front check fires.
    {
        rb_sequences_simulated.store(0, std::memory_order_relaxed);
        std::string msg;
        try {
            (void)single_qubit_rb(full, 0, {2, 2, 10, 10}, 1000000, 1);
        } catch (const std::invalid_argument& e) {
            msg = e.what();
        }
        CHECKF(msg == "single_qubit_rb: need at least 3 distinct sequence lengths before any sequence is simulated",
               "two distinct lengths: message '%s'", msg.c_str());
        const auto simulated = rb_sequences_simulated.load(std::memory_order_relaxed);
        CHECKF(simulated == 0, "sequences simulated before rejection: %llu",
               static_cast<unsigned long long>(simulated));
        CHECK(qe_test::throws([] { (void)fit_rb_decay({1, 1, 5, 5}, {1, 0.9, 0.8, 0.7}); }));
    }
    // Exactly a quarter stays ok. The next double below stays ok; the next double above is imprecise.
    // Flipping <= to < rejects 0.25. A threshold of 0.1 or 0.04 rejects 0.25 as well.
    CHECK(!is_imprecise(0.25));
    CHECK(!is_imprecise(std::nextafter(0.25, 0.0)));
    CHECK(is_imprecise(std::nextafter(0.25, 1.0)));
    // NaN and +Inf fail `rel_sem <= 0.25`, so both are imprecise. -Inf passes that comparison.
    {
        const double nan = std::numeric_limits<double>::quiet_NaN();
        const double inf = std::numeric_limits<double>::infinity();
        CHECK(is_imprecise(nan));
        CHECK(is_imprecise(inf));
        CHECK(!is_imprecise(-inf));
    }
    // The same cut on a fixed decay plus a fixed noise pattern. sigma 0.04014 leaves p_sem/(1-p) near 0.175
    // (ok, inside 0.15-0.20); sigma 0.07455 leaves it near 0.325 (imprecise, inside 0.30-0.35).
    {
        const double p0 = 0.9931, A0 = 0.47, B0 = 0.51;
        const double z[8] = {1, -1, 0.5, -0.5, 0.25, -0.25, 0.75, -0.75};
        auto series = [&](double sigma) {
            std::vector<double> xs, ys;
            std::size_t i = 0;
            for (int m : {1, 5, 20, 60, 150, 300})
                for (int k = 0; k < 4; ++k, ++i) {
                    xs.push_back(m);
                    ys.push_back(A0 * std::pow(p0, m) + B0 + sigma * z[i % 8]);
                }
            return fit_rb_decay(xs, ys);
        };
        const RBFit precise = series(0.04014);
        const double rel = precise.p_sem / (1.0 - precise.p);
        CHECK(precise.quality == RBFit::Quality::Ok && precise.ok());
        CHECKF(rel >= 0.15 && rel <= 0.20, "relative SEM %.4f is outside 0.15-0.20", rel);
        const RBFit loose = series(0.07455);
        CHECK(loose.quality == RBFit::Quality::Imprecise && !loose.ok());
        CHECK(std::isnan(loose.p) && std::isnan(loose.A));
        CHECKF(loose.rel_sem >= 0.30 && loose.rel_sem <= 0.35, "relative SEM %.4f is outside 0.30-0.35", loose.rel_sem);
    }
    // NaN and Inf are rejected before the length sort (sorting a NaN is undefined).
    {
        std::string msg;
        const double nan = std::numeric_limits<double>::quiet_NaN();
        const double inf = std::numeric_limits<double>::infinity();
        CHECK(qe_test::throws([&] { (void)fit_rb_decay({nan, 2, 3, 4}, {0.9, 0.8, 0.7, 0.6}); }, &msg));
        CHECKF(qe_test::contains(msg, "finite"), "NaN length: '%s'", msg.c_str());
        CHECK(qe_test::throws([&] { (void)fit_rb_decay({1, 2, 3, 4}, {0.9, inf, 0.7, 0.6}); }, &msg));
        CHECKF(qe_test::contains(msg, "finite"), "infinite survival: '%s'", msg.c_str());
        CHECK(qe_test::throws([&] { (void)fit_rb_decay({1, 2, -inf, 4}, {0.9, 0.8, 0.7, 0.6}); }, &msg));
        CHECK(qe_test::throws([&] { (void)fit_rb_decay({1, 2, 3, 4}, {0.9, 0.8, nan, 0.6}); }, &msg));
    }
    // Imprecise, on its own: the same short lengths over 12 seeds. Seeds that avoid the scan edge land on an
    // interior minimum with a small A and an EPC several times err_1q; none may come back ok, and the guard that
    // catches them must be the precision check (relative standard error of 1 - p above 1/4).
    {
        const double err_1q = full.device().report().q[0].err_1q;
        int imprecise = 0;
        for (unsigned seed = 1; seed <= 12; ++seed) {
            const RBResult r = single_qubit_rb(full, 0, {2, 10, 30, 80}, 2, seed);
            if (r.fit_quality == "imprecise") ++imprecise;
            CHECKF(!r.fit_ok, "short lengths, seed %u: fit %s with EPC %.3g (err_1q %.3g)", seed, r.fit_quality.c_str(), r.epc, err_1q);
        }
        std::printf("short lengths over 12 seeds: %d rejected as imprecise\n", imprecise);
        CHECK(imprecise >= 1);
    }
    const Emulator emu = emulator(line3(), {"all"});
    CHECK(qe_test::throws([&] { (void)single_qubit_rb(emu, 3, {1, 2}, 2, 1); }));   // no such qubit
    CHECK(qe_test::throws([&] { (void)single_qubit_rb(emu, 0, {0, 2}, 2, 1); }));   // length 0
    // The schedule: one moment per physical pulse, t_1q each; RZ is virtual.
    const Schedule S = clifford_sequence_schedule({clifford_1q_index(qpuforge::gates::H()), clifford_1q_index(qpuforge::gates::S())}, 2, 3, 25);
    CHECK(S.prog.n_pulses == 1 && S.prog.duration_ns == 25 && S.prog.active == std::vector<int>{2});
    CHECK(S.prog.measures.size() == 1 && S.prog.measures[0].first == 2);
}

// Each series below is rejected by one fit guard. Taking that guard out (and leaving the others) makes the
// fit come back ok, on gcc and on clang. The guards stay in the fitter.
void test_guard_scan_edge() {
    // p = 0.05 is past the fast end of the scan (about 0.11). The edge point has A and B near 0.22 and 0.50,
    // inside [-0.1, 1.1], so the amplitude guard would accept it.
    std::vector<double> x, y;
    for (int m : {1, 2, 3, 4, 8, 16}) {
        x.push_back(m);
        y.push_back(0.48 * std::pow(0.05, m) + 0.50);
    }
    const RBFit f = fit_rb_decay(x, y);
    CHECK(f.quality == RBFit::Quality::AtBound);
    CHECK(!f.ok() && std::isnan(f.p) && std::isnan(f.A) && std::isnan(f.B));
}

void test_guard_unphysical_amplitude() {
    // Exact curves whose optimum is interior. One has A = 1.5 and one has B = -0.2, each outside [-0.1, 1.1].
    // The covariance of either curve is finite, with a non-negative diagonal.
    auto series = [](std::initializer_list<int> ms, double A, double B, double p) {
        std::vector<double> x, y;
        for (int m : ms) {
            x.push_back(m);
            y.push_back(A * std::pow(p, m) + B);
        }
        return fit_rb_decay(x, y);
    };
    const auto lengths = {1, 5, 20, 60, 150, 300};
    const RBFit a = series(lengths, 1.5, 0.2, 0.99);
    CHECK(a.quality == RBFit::Quality::IllConditioned);
    CHECK(!a.ok() && std::isnan(a.A) && std::isnan(a.B) && std::isnan(a.p));
    const RBFit b = series(lengths, 0.4, -0.2, 0.98);
    CHECK(b.quality == RBFit::Quality::IllConditioned);
    CHECK(!b.ok() && std::isnan(b.A) && std::isnan(b.B) && std::isnan(b.p));
}

void test_guard_bad_covariance() {
    // Lengths 100 to 400 sit on the floor of p = 0.8 (p^m under 1e-10). Fitted A and B stay inside [-0.1, 1.1]
    // and p stays near 0.8, inside the scan. The Gauss-Newton inverse has a negative diagonal.
    std::vector<double> x, y;
    for (int m : {100, 200, 300, 400}) {
        x.push_back(m);
        y.push_back(0.05 * std::pow(0.8, m));
    }
    const RBFit f = fit_rb_decay(x, y);
    CHECK(f.quality == RBFit::Quality::IllConditioned);
    CHECK(!f.ok() && std::isnan(f.p) && std::isnan(f.A) && std::isnan(f.B));
}

// The residual variance is RSS / (N - 3). Listing every point twice leaves the best fit where it is and doubles RSS and
// J^T J, so each variance falls by (2N - 3) / (N - 3): 3 for N = 6. With RSS / N it would fall by 2.
void test_fit_degrees_of_freedom() {
    const double noise[6] = {4e-3, -5e-3, 3e-3, -2e-3, 5e-3, -4e-3};
    std::vector<double> x, y;
    std::size_t i = 0;
    for (int m : {1, 20, 60, 150, 300, 600}) {
        x.push_back(m);
        y.push_back(0.47 * std::pow(0.9931, m) + 0.51 + noise[i++]);
    }
    const RBFit once = fit_rb_decay(x, y);
    std::vector<double> xx(x), yy(y);
    xx.insert(xx.end(), x.begin(), x.end());
    yy.insert(yy.end(), y.begin(), y.end());
    const RBFit twice = fit_rb_decay(xx, yy);
    CHECK(once.quality == RBFit::Quality::Ok && twice.quality == RBFit::Quality::Ok);
    CHECKF(std::abs(once.p - twice.p) < 1e-7, "p moved from %.12f to %.12f", once.p, twice.p);
    const double r_p = std::pow(once.p_sem / twice.p_sem, 2), r_A = std::pow(once.A_sem / twice.A_sem, 2), r_B = std::pow(once.B_sem / twice.B_sem, 2);
    CHECKF(std::abs(r_p - 3) < 1e-3 && std::abs(r_A - 3) < 1e-3 && std::abs(r_B - 3) < 1e-3, "variance ratios p %.6f A %.6f B %.6f, expected 3",
           r_p, r_A, r_B);
}

// A completed run counts every sequence. The rejection path above leaves the counter at zero.
void test_sequence_counter() {
    const Emulator emu = emulator(line3(), {"all"});
    const std::vector<int> lengths{1, 2, 4, 8};
    const int seqs = 2;
    rb_sequences_simulated.store(0, std::memory_order_relaxed);
    const RBResult r = single_qubit_rb(emu, 1, lengths, seqs, 11);
    const std::uint64_t n = rb_sequences_simulated.load(std::memory_order_relaxed);
    const std::uint64_t expect = static_cast<std::uint64_t>(lengths.size()) * static_cast<std::uint64_t>(seqs);
    CHECK(r.fit_ok && r.fit_quality == "degenerate");
    CHECKF(n == expect, "sequences simulated %llu, expected %llu", static_cast<unsigned long long>(n),
           static_cast<unsigned long long>(expect));
    (void)single_qubit_rb(emu, 1, lengths, seqs, 12);
    CHECK(rb_sequences_simulated.load(std::memory_order_relaxed) == n + expect);
}

} // namespace

int main() {
    test_table();
    test_fit_and_guards();
    test_guard_scan_edge();
    test_guard_unphysical_amplitude();
    test_guard_bad_covariance();
    test_fit_degrees_of_freedom();
    test_sequence_counter();
    test_noiseless();
    test_readout_only();
    test_control_only();
    test_sem_calibration();
    test_full_noise();
    return qe_test::finish("rb");
}
