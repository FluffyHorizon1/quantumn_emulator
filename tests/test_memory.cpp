// QE-8: surface-code memory wrapper over qpuforge's QEC.
//
//   test_memory        noiseless, determinism, the wrapper against direct qpuforge calls, and a chip that is not a
//                      surface code (fast)
//   test_memory slow   d=3 Pauli frame against qpuforge::run_memory_statevector (label "slow")
//   test_memory time   20k shots, 3 rounds, printed for the PR body; not a CTest
#include <quantumn_emulator/quantumn_emulator.hpp>

#include "qe_test.hpp"

#include <chrono>
#include <cmath>
#include <cstring>
#include <string>
#include <utility>
#include <vector>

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
    // The 30-shot runs above see no logical error at seed 11, so they compare 0 with 0. At 4000 shots every point has
    // logical errors: each point, in both bases, is qpuforge's own result for that round count, basis, shot count and
    // seed, and eps is qpuforge's fit over those points.
    const std::vector<int> rr{1, 3};
    std::vector<MemoryPoint> z;
    for (char basis : {'Z', 'X'}) {
        const auto w = surface_memory(b.chip, b.dev, b.noise, rr, 4000, 5, basis);
        std::vector<qpuforge::MemoryResult> raw;
        for (int R : rr)
            raw.push_back(qpuforge::run_memory_frame(qpuforge::prepare_memory(b.dev.design(), b.dev.report(), b.noise.model, R, basis), 4000, 5));
        const double eps = qpuforge::fit_eps_per_round(raw);
        CHECK(w.size() == raw.size() && eps > 0);
        for (std::size_t i = 0; i < w.size() && i < raw.size(); ++i) {
            CHECKF(raw[i].logical_errors > 0, "basis %c R=%d: no logical error in 4000 shots, the comparison would be 0 with 0", basis, rr[i]);
            CHECKF(w[i].p_logical == raw[i].p_logical && w[i].sem == raw[i].p_logical_sem, "basis %c R=%d: P_L %.6g +- %.6g, qpuforge %.6g +- %.6g",
                   basis, rr[i], w[i].p_logical, w[i].sem, raw[i].p_logical, raw[i].p_logical_sem);
            CHECK(w[i].d == raw[i].d && w[i].rounds == rr[i] && raw[i].rounds == rr[i]);
            CHECKF(w[i].eps_per_round == eps, "basis %c R=%d: eps %.6g, qpuforge's fit %.6g", basis, rr[i], w[i].eps_per_round, eps);
        }
        CHECK(same_points(w, surface_memory(b.chip, b.dev, b.noise, rr, 4000, 5, basis)));   // the same seed again
        if (basis == 'Z') z = w;
        else CHECK(!same_points(z, w));   // the basis is not ignored
    }
    CHECK(!same_points(z, surface_memory(b.chip, b.dev, b.noise, rr, 4000, 6)));   // another seed is another sample
}

void test_not_a_surface_code() {
    const Chip chip = Chip::from_design(line3());
    const DeviceModel dev = DeviceModel::build(chip);
    const NoiseSpec noise = NoiseSpec::from(chip, dev);
    std::string msg;
    CHECK(qe_test::throws([&] { (void)surface_memory(chip, dev, noise, {1}, 4, 1); }, &msg));
    CHECKF(qe_test::contains(msg, "not a surface-code layout"), "message '%s'", msg.c_str());
    // qpuforge's error as qpuforge raises it: the text of a direct prepare_memory call, and a std::runtime_error.
    std::string direct;
    CHECK(qe_test::throws([&] { (void)qpuforge::prepare_memory(dev.design(), dev.report(), noise.model, 1, 'Z'); }, &direct));
    CHECKF(msg == direct, "message '%s', qpuforge's '%s'", msg.c_str(), direct.c_str());
    bool runtime_error = false;
    try {
        (void)surface_memory(chip, dev, noise, {1}, 4, 1);
    } catch (const std::runtime_error&) {
        runtime_error = true;
    } catch (const std::exception&) {
    }
    CHECK(runtime_error);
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
    // The chip against a DeviceModel and a NoiseSpec that agree with each other. Of surface_memory's own guards only the
    // chip/device one refuses this; without it qpuforge would, with another message, so the message is checked.
    CHECK(qe_test::throws([&] { (void)surface_memory(b.chip, dev_other, noise_other, {1}, 4, 1); }, &msg));
    CHECKF(qe_test::contains(msg, "DeviceModel was built from a different chip"), "message '%s'", msg.c_str());
    // A NoiseModel set by hand has no design hash. With another chip's per-qubit vectors it is refused: qpuforge
    // would read them past their end (heap-buffer-overflow in qpuforge::build_frame_program under ASan).
    NoiseSpec hand;
    hand.model = noise_other.model;
    CHECK(hand.design_sha256.empty() && hand.model.T1_ns.size() == 3 && b.dev.report().q.size() == 17);
    std::string hand_msg;
    CHECKF(qe_test::throws([&] { (void)surface_memory(b.chip, b.dev, hand, {1}, 4, 1); }, &hand_msg),
           "a hand-set NoiseSpec for %zu qubits was accepted on a chip of %zu", hand.model.T1_ns.size(), b.dev.report().q.size());
    CHECKF(qe_test::contains(hand_msg, "qubit count"), "message '%s'", hand_msg.c_str());
    // One vector at a time, too short and too long: each of the six is compared with the chip's qubit count.
    using Model = qpuforge::NoiseModel;
    const std::vector<std::pair<const char*, std::vector<double> Model::*>> vectors = {
        {"T1_ns", &Model::T1_ns},     {"Tphi_ns", &Model::Tphi_ns}, {"p_thermal", &Model::p_thermal},
        {"P1_init", &Model::P1_init}, {"ro01", &Model::ro01},       {"ro10", &Model::ro10},
    };
    for (const auto& v : vectors)
        for (const std::size_t size : {std::size_t(16), std::size_t(18)}) {
            hand.model = b.noise.model;
            (hand.model.*v.second).resize(size, 0.0);
            CHECKF(qe_test::throws([&] { (void)surface_memory(b.chip, b.dev, hand, {1}, 4, 1); }, &hand_msg) && qe_test::contains(hand_msg, "qubit count"),
                   "a hand-set NoiseSpec with %s for %zu qubits was accepted on a chip of 17", v.first, size);
        }
    // With the chip's own sizes a hand-set NoiseSpec is accepted.
    hand.model = b.noise.model;
    CHECKF(!qe_test::throws([&] { (void)surface_memory(b.chip, b.dev, hand, {1}, 4, 1); }, &hand_msg), "message '%s'", hand_msg.c_str());
}

// d=3, three rounds: the Pauli frame and qpuforge's state-vector memory agree within 4 combined SEM.
void test_frame_vs_statevector() {
    const Built b = gen0(false);
    const int rounds = 3;
    const long shots = 40;
    const unsigned seed = 19;
    // The frame side is cheap, so it is sampled where it sees logical errors: 40 frame shots see none at this seed,
    // and 0 +- 0 is within 4 SEM of any state-vector count up to 11 of 40. The state-vector side keeps 40 shots.
    const std::vector<MemoryPoint> frame = surface_memory(b.chip, b.dev, b.noise, {rounds}, 4000, seed);
    const qpuforge::MemorySetup M = qpuforge::prepare_memory(b.dev.design(), b.dev.report(), b.noise.model, rounds, 'Z');
    const qpuforge::MemoryResult sv = qpuforge::run_memory_statevector(M, b.noise.model, shots, seed);
    const double combined = std::sqrt(frame[0].sem * frame[0].sem + sv.p_logical_sem * sv.p_logical_sem);
    const double diff = std::abs(frame[0].p_logical - sv.p_logical);
    std::printf("frame vs statevector: P_L %.4f +- %.4f vs %.4f +- %.4f (|diff| %.3f combined SEM)\n", frame[0].p_logical, frame[0].sem,
                sv.p_logical, sv.p_logical_sem, combined == 0 ? 0.0 : diff / combined);
    CHECK(frame[0].d == 3 && sv.d == 3);
    CHECKF(frame[0].p_logical > 0 && sv.p_logical > 0, "a side saw no logical error (frame %.4f, state vector %.4f): nothing is compared",
           frame[0].p_logical, sv.p_logical);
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
