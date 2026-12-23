// QE-8: surface-code memory wrapper over qpuforge's QEC.
//
//   test_memory        noiseless, determinism, and a chip that is not a surface code (fast)
//   test_memory slow   d=3 Pauli frame against qpuforge::run_memory_statevector (label "slow")
//   test_memory time   20k shots, 3 rounds, printed for the PR body; not a CTest
#include <quantumn_emulator/quantumn_emulator.hpp>

#include "qe_test.hpp"

#include <chrono>
#include <cmath>
#include <cstring>
#include <string>
#include <utility>

using namespace quantumn_emulator;

namespace {

qpuforge::ChipDesign line3() {
    qpuforge::GenSpec s;
    s.topology = "line";
    s.rows = 1;
    s.cols = 3;
    s.architecture = "fixed-coupling-cz";
    return qpuforge::generate(s);
}

struct Built {
    Chip chip;
    DeviceModel dev;
    NoiseSpec noise;
};

Built gen0(bool quiet) {
    Chip chip = Chip::from_design(qpuforge::gen0_surface17(3));
    DeviceModel dev = DeviceModel::build(chip);
    NoiseSpec noise = NoiseSpec::from(chip, dev);
    if (quiet) noise.off("all");
    return Built{std::move(chip), std::move(dev), std::move(noise)};
}

bool same_points(const std::vector<MemoryPoint>& a, const std::vector<MemoryPoint>& b) {
    if (a.size() != b.size()) return false;
    for (std::size_t i = 0; i < a.size(); ++i) {
        if (a[i].d != b[i].d || a[i].rounds != b[i].rounds) return false;
        if (a[i].p_logical != b[i].p_logical || a[i].sem != b[i].sem || a[i].eps_per_round != b[i].eps_per_round) return false;
    }
    return true;
}

void test_noiseless() {
    const Built b = gen0(true);
    const std::vector<MemoryPoint> pts = surface_memory(b.chip, b.dev, b.noise, {1, 3}, 200, 7, 'Z');
    CHECK(pts.size() == 2);
    for (const auto& p : pts) {
        CHECK(p.d == 3);
        CHECK(p.p_logical == 0.0);
        CHECK(p.sem > 0.0);   // the binomial floor, not a claim of observed errors
        CHECK(p.eps_per_round == 0.0);
    }
    CHECK(pts[0].rounds == 1 && pts[1].rounds == 3);
}

void test_same_seed() {
    const Built b = gen0(false);
    const std::vector<int> rounds{1, 2};
    const auto a = surface_memory(b.chip, b.dev, b.noise, rounds, 30, 11);
    const auto c = surface_memory(b.chip, b.dev, b.noise, rounds, 30, 11);
    CHECK(same_points(a, c));
    // The wrapper is qpuforge's sampler: the same seed, shots and rounds, called directly, match.
    const qpuforge::MemorySetup M = qpuforge::prepare_memory(b.dev.design(), b.dev.report(), b.noise.model, 1, 'Z');
    const qpuforge::MemoryResult r = qpuforge::run_memory_frame(M, 30, 11);
    CHECK(a[0].p_logical == r.p_logical && a[0].sem == r.p_logical_sem && a[0].d == r.d && a[0].rounds == r.rounds);
}

void test_not_a_surface_code() {
    const Chip chip = Chip::from_design(line3());
    const DeviceModel dev = DeviceModel::build(chip);
    const NoiseSpec noise = NoiseSpec::from(chip, dev);
    std::string msg;
    CHECK(qe_test::throws([&] { (void)surface_memory(chip, dev, noise, {1}, 4, 1); }, &msg));
    CHECKF(qe_test::contains(msg, "not a surface-code layout"), "message '%s'", msg.c_str());
}

void test_guards() {
    const Built b = gen0(true);
    CHECK(qe_test::throws([&] { (void)surface_memory(b.chip, b.dev, b.noise, {}, 4, 1); }));
    CHECK(qe_test::throws([&] { (void)surface_memory(b.chip, b.dev, b.noise, {0}, 4, 1); }));
    CHECK(qe_test::throws([&] { (void)surface_memory(b.chip, b.dev, b.noise, {1}, 0, 1); }));
    CHECK(qe_test::throws([&] { (void)surface_memory(b.chip, b.dev, b.noise, {1}, 4, 1, 'Y'); }));
    const Chip other = Chip::from_design(line3());
    const DeviceModel dev_other = DeviceModel::build(other);
    CHECK(qe_test::throws([&] { (void)surface_memory(b.chip, dev_other, b.noise, {1}, 4, 1); }));
    // A NoiseSpec built for another chip, with this chip's DeviceModel.
    const NoiseSpec noise_other = NoiseSpec::from(other, dev_other);
    std::string msg;
    CHECK(qe_test::throws([&] { (void)surface_memory(b.chip, b.dev, noise_other, {1}, 4, 1); }, &msg));
    CHECK(qe_test::contains(msg, "NoiseSpec was made for another chip"));
    // A NoiseModel set by hand has no design hash. With another chip's per-qubit vectors it is refused: qpuforge
    // would read them past their end (heap-buffer-overflow in qpuforge::build_frame_program under ASan).
    NoiseSpec hand;
    hand.model = noise_other.model;
    CHECK(hand.design_sha256.empty() && hand.model.T1_ns.size() == 3 && b.dev.report().q.size() == 17);
    std::string hand_msg;
    CHECKF(qe_test::throws([&] { (void)surface_memory(b.chip, b.dev, hand, {1}, 4, 1); }, &hand_msg),
           "a hand-set NoiseSpec for %zu qubits was accepted on a chip of %zu", hand.model.T1_ns.size(), b.dev.report().q.size());
    CHECKF(qe_test::contains(hand_msg, "qubit count"), "message '%s'", hand_msg.c_str());
}

// d=3, one round, few shots: the Pauli frame and qpuforge's state-vector memory agree within 4 combined SEM.
void test_frame_vs_statevector() {
    const Built b = gen0(false);
    const int rounds = 3;
    const long shots = 40;
    const unsigned seed = 19;
    const std::vector<MemoryPoint> frame = surface_memory(b.chip, b.dev, b.noise, {rounds}, shots, seed);
    const qpuforge::MemorySetup M = qpuforge::prepare_memory(b.dev.design(), b.dev.report(), b.noise.model, rounds, 'Z');
    const qpuforge::MemoryResult sv = qpuforge::run_memory_statevector(M, b.noise.model, shots, seed);
    const double combined = std::sqrt(frame[0].sem * frame[0].sem + sv.p_logical_sem * sv.p_logical_sem);
    const double diff = std::abs(frame[0].p_logical - sv.p_logical);
    std::printf("frame vs statevector: P_L %.4f +- %.4f vs %.4f +- %.4f (|diff| %.3f combined SEM)\n", frame[0].p_logical, frame[0].sem,
                sv.p_logical, sv.p_logical_sem, combined == 0 ? 0.0 : diff / combined);
    CHECK(frame[0].d == 3 && sv.d == 3);
    CHECKF(diff <= 4.0 * combined, "|P_frame - P_sv| = %.4g, 4 combined SEM = %.4g", diff, 4.0 * combined);
}

void test_time_20k() {
    const Built b = gen0(false);
    const auto t0 = std::chrono::steady_clock::now();
    const std::vector<MemoryPoint> pts = surface_memory(b.chip, b.dev, b.noise, {3}, 20000, 1);
    const double secs = std::chrono::duration<double>(std::chrono::steady_clock::now() - t0).count();
    std::printf("surface_memory d=%d R=%d shots=%ld: %.2f s, P_L %.4f +- %.4f, eps/round %.4e\n", pts[0].d, pts[0].rounds, 20000L, secs,
                pts[0].p_logical, pts[0].sem, pts[0].eps_per_round);
}

} // namespace

int main(int argc, char** argv) {
    if (argc > 1 && std::strcmp(argv[1], "slow") == 0) {
        test_frame_vs_statevector();
        return qe_test::finish("memory (slow)");
    }
    if (argc > 1 && std::strcmp(argv[1], "time") == 0) {
        test_time_20k();
        return 0;
    }
    test_noiseless();
    test_same_seed();
    test_not_a_surface_code();
    test_guards();
    return qe_test::finish("memory");
}
