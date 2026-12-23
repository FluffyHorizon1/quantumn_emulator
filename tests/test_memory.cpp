// QE-8: surface-code memory wrapper over qpuforge QEC.
//
//   test_memory        the default (fast) checks
//   test_memory slow   d=3 Pauli-frame against qpuforge::run_memory_statevector, and the 20k-shot timing (label "slow")
#include <quantumn_emulator/quantumn_emulator.hpp>
#include <quantumn_emulator/device.hpp>
#include <quantumn_emulator/emulate.hpp>
#include <quantumn_emulator/memory.hpp>

#include "qe_test.hpp"

#include <chrono>
#include <cmath>
#include <cstring>

using namespace quantumn_emulator;

namespace {

struct Setup {
    Chip chip;
    DeviceModel dev;
};
const Setup& gen0() {   // qpuforge's d=3 surface-code preset (17 qubits), built once
    static const Setup s = [] {
        Chip c = Chip::from_design(qpuforge::gen0_surface17());
        DeviceModel d = DeviceModel::build(c);
        return Setup{std::move(c), std::move(d)};
    }();
    return s;
}

NoiseSpec noise(const std::vector<std::string>& off) {
    NoiseSpec n = NoiseSpec::from(gen0().chip, gen0().dev);
    for (const auto& s : off) n.off(s);
    return n;
}

bool same(const SurfaceMemoryResult& a, const SurfaceMemoryResult& b) {
    if (a.points.size() != b.points.size() || a.eps_per_round != b.eps_per_round || a.eps_per_round_err != b.eps_per_round_err) return false;
    for (std::size_t i = 0; i < a.points.size(); ++i) {
        const auto &p = a.points[i], &q = b.points[i];
        if (p.rounds != q.rounds || p.shots != q.shots || p.logical_errors != q.logical_errors || p.p_logical != q.p_logical ||
            p.sem != q.sem || p.detection_rate != q.detection_rate)
            return false;
    }
    return true;
}

// ----------------------------------------------------------------------------------- noiseless: exactly 0 errors
void test_noiseless() {
    CHECK(gen0().dev.design().surface_d == 3 && gen0().dev.report().q.size() == 17);
    const NoiseSpec quiet = noise({"all"});
    for (char basis : {'Z', 'X'}) {
        const SurfaceMemoryResult r = surface_memory(gen0().chip, gen0().dev, quiet, {1, 2, 3}, 2000, 5, basis);
        CHECK(r.d == 3 && r.points.size() == 3);
        for (const auto& p : r.points) {
            CHECKF(p.logical_errors == 0, "noiseless %c basis, R=%d: %ld logical errors", basis, p.rounds, p.logical_errors);
            CHECK(p.shots == 2000 && p.detection_rate == 0);
        }
        CHECK(r.eps_per_round == 0);
    }
}

// ----------------------------------------------------------------------------------- determinism
void test_same_seed() {
    const NoiseSpec full = noise({});
    const SurfaceMemoryResult a = surface_memory(gen0().chip, gen0().dev, full, {2, 3}, 4000, 17);
    const SurfaceMemoryResult b = surface_memory(gen0().chip, gen0().dev, full, {2, 3}, 4000, 17);
    CHECK(same(a, b));
    long errors = 0;
    for (const auto& p : a.points) errors += p.logical_errors;
    CHECKF(errors > 0, "no logical errors with full noise: the determinism check would be trivial");
    const SurfaceMemoryResult c = surface_memory(gen0().chip, gen0().dev, full, {2, 3}, 4000, 18);
    CHECK(!same(a, c));   // the seed matters
    for (const auto& p : a.points)
        std::printf("full noise R=%d: P_L %.4f +- %.4f (%ld/%ld), detection rate %.4f\n", p.rounds, p.p_logical, p.sem, p.logical_errors,
                    p.shots, p.detection_rate);
    std::printf("eps per round %.4e +- %.1e\n", a.eps_per_round, a.eps_per_round_err);
    CHECK(a.eps_per_round > 0 && a.eps_per_round < 0.5);
}

// ----------------------------------------------------------------------------------- the wrapper adds nothing
// The result is qpuforge's own, field by field: the same call made directly (with the seed scheme of qpuforge's `qec`
// command) gives the same counts in both bases, and the fit is qpuforge's fit over the returned points.
void test_wraps_qpuforge() {
    CHECK(surface_memory_seed(5, 3, 'Z') == 8 && surface_memory_seed(5, 3, 'X') == 8 + 7919);
    const NoiseSpec full = noise({});
    for (char basis : {'Z', 'X'}) {
        const std::vector<int> rounds{1, 2};
        const SurfaceMemoryResult w = surface_memory(gen0().chip, gen0().dev, full, rounds, 3000, 31, basis);
        CHECK(w.d == 3 && w.basis == basis && w.shots == 3000 && w.seed == 31 && w.points.size() == rounds.size());
        std::vector<qpuforge::MemoryResult> direct;
        long errors = 0;
        for (std::size_t i = 0; i < rounds.size() && i < w.points.size(); ++i) {
            const int r = rounds[i];
            const qpuforge::MemorySetup M = qpuforge::prepare_memory(gen0().dev.design(), gen0().dev.report(), full.model, r, basis);
            const qpuforge::MemoryResult m = qpuforge::run_memory_frame(M, 3000, 31 + std::uint64_t(r) + (basis == 'X' ? 7919u : 0u));
            const MemoryPoint& p = w.points[i];
            CHECKF(p.rounds == r && p.d == m.d && p.shots == m.shots && p.logical_errors == m.logical_errors, "%c R=%d: %ld errors, qpuforge %ld", basis,
                   r, p.logical_errors, m.logical_errors);
            CHECK(p.p_logical == m.p_logical && p.sem == m.p_logical_sem && p.eps_per_round == m.eps_per_round);
            CHECK(p.detection_rate == m.detection_rate && p.round_ns == m.round_ns && p.round_ns > 0);
            // P_L is errors / shots with its binomial standard error.
            CHECK(p.p_logical == double(p.logical_errors) / double(p.shots));
            CHECK(qe_test::rel_close(p.sem, std::sqrt(p.p_logical * (1 - p.p_logical) / double(p.shots)), 1e-12));
            errors += p.logical_errors;
            direct.push_back(m);
        }
        CHECKF(errors > 0, "%c basis: no logical errors with full noise, the comparison would be trivial", basis);
        CHECK(w.eps_per_round == qpuforge::fit_eps_per_round(direct) && w.eps_per_round_err == qpuforge::fit_eps_per_round_err(direct));
        CHECK(w.eps_per_round > 0 && w.eps_per_round_err > 0);
    }
}

// ----------------------------------------------------------------------------------- refusal of a non-surface chip
void test_refusal() {
    qpuforge::GenSpec s;
    s.topology = "line";
    s.rows = 1;
    s.cols = 5;
    const Chip line = Chip::from_design(qpuforge::generate(s));
    const DeviceModel dev = DeviceModel::build(line);
    const NoiseSpec n = NoiseSpec::from(line, dev);
    std::string ours, theirs;
    CHECK(qe_test::throws([&] { (void)surface_memory(line, dev, n, {2}, 100, 1); }, &ours));
    CHECK(qe_test::throws([&] { (void)qpuforge::prepare_memory(dev.design(), dev.report(), n.model, 2); }, &theirs));
    CHECKF(!theirs.empty() && ours == theirs, "message '%s' is not qpuforge's '%s'", ours.c_str(), theirs.c_str());
    CHECK(qe_test::contains(ours, "not a surface-code layout"));
    // Other guards.
    const NoiseSpec quiet = noise({"all"});
    CHECK(qe_test::throws([&] { (void)surface_memory(gen0().chip, gen0().dev, quiet, {}, 100, 1); }));
    CHECK(qe_test::throws([&] { (void)surface_memory(gen0().chip, gen0().dev, quiet, {2}, 0, 1); }));
    CHECK(qe_test::throws([&] { (void)surface_memory(line, gen0().dev, quiet, {2}, 100, 1); }));   // device of another chip
    // A NoiseSpec of the same layout with another materials value (same qubit count, other T1): refused.
    qpuforge::ChipDesign D = qpuforge::gen0_surface17();
    D.Q_dielectric *= 2;
    const Chip other = Chip::from_design(D);
    const DeviceModel other_dev = DeviceModel::build(other);
    const NoiseSpec other_noise = NoiseSpec::from(other, other_dev);
    CHECK(other_noise.model.T1_ns.size() == 17 && other_noise.model.T1_ns[0] != quiet.model.T1_ns[0]);
    std::string msg;
    CHECK(qe_test::throws([&] { (void)surface_memory(gen0().chip, gen0().dev, other_noise, {2}, 100, 1); }, &msg));
    CHECKF(qe_test::contains(msg, "made for another chip"), "message: %s", msg.c_str());
    // A NoiseModel set by hand (no design hash) with a value per qubit of another chip: refused, not read out of range.
    NoiseSpec hand;
    hand.model = n.model;   // the 5-qubit line's
    CHECK(hand.design_sha256.empty() && hand.model.T1_ns.size() == 5);
    CHECK(qe_test::throws([&] { (void)surface_memory(gen0().chip, gen0().dev, hand, {2}, 100, 1); }, &msg));
    CHECKF(qe_test::contains(msg, "qubit count"), "message: %s", msg.c_str());
}

// ----------------------------------------------------------------------------------- slow: frame vs state vector
void test_frame_vs_statevector() {
    // Leakage off: the state-vector emulator is qubit-only (qpuforge's CLI cross-check does the same).
    const NoiseSpec n = noise({"leakage"});
    const int R = 2;
    const SurfaceMemoryResult fr = surface_memory(gen0().chip, gen0().dev, n, {R}, 20000, 101);
    const qpuforge::MemorySetup M = qpuforge::prepare_memory(gen0().dev.design(), gen0().dev.report(), n.model, R, 'Z');
    const auto t0 = std::chrono::steady_clock::now();
    const qpuforge::MemoryResult sv = qpuforge::run_memory_statevector(M, n.model, 300, 202);
    const double secs = std::chrono::duration<double>(std::chrono::steady_clock::now() - t0).count();
    const auto& f = fr.points[0];
    const double combined = std::hypot(f.sem, sv.p_logical_sem);
    std::printf("d=3, R=%d: frame P_L %.4f +- %.4f (%ld shots), state vector %.4f +- %.4f (%ld shots, %.1f s); |diff| = %.2f combined SEM\n", R,
                f.p_logical, f.sem, f.shots, sv.p_logical, sv.p_logical_sem, sv.shots, secs, std::abs(f.p_logical - sv.p_logical) / combined);
    CHECK(sv.shots == 300 && sv.logical_errors > 0 && f.logical_errors > 0);
    CHECKF(std::abs(f.p_logical - sv.p_logical) < 4 * combined, "frame %.4f vs state vector %.4f: more than 4 combined SEM (%.4f)", f.p_logical,
           sv.p_logical, combined);
}

void time_20k_shots() {
    const NoiseSpec full = noise({});
    const auto t0 = std::chrono::steady_clock::now();
    const SurfaceMemoryResult r = surface_memory(gen0().chip, gen0().dev, full, {3}, 20000, 7);
    const double secs = std::chrono::duration<double>(std::chrono::steady_clock::now() - t0).count();
    std::printf("runtime: surface_memory d=3, R=3, 20000 shots (prepare + frame + decode): %.2f s; P_L %.4f +- %.4f\n", secs,
                r.points[0].p_logical, r.points[0].sem);
}

} // namespace

int main(int argc, char** argv) {
    if (argc > 1 && std::strcmp(argv[1], "slow") == 0) {
        time_20k_shots();
        test_frame_vs_statevector();
        return qe_test::finish("memory (slow)");
    }
    test_noiseless();
    test_same_seed();
    test_wraps_qpuforge();
    test_refusal();
    return qe_test::finish("memory");
}
