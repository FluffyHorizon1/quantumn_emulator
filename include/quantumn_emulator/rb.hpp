// quantumn_emulator — single-qubit Clifford randomized benchmarking (RB) on the emulator.
//
// RB-style error per Clifford (EPC) on this emulator is a model-based estimate of gate error under the modelled
// noise only, not a measurement. qpuforge has no RB builder; what is new here is small:
//   * the 24 single-qubit Cliffords as qpuforge::M2 matrices, built from qpuforge::gates::H and qpuforge::gates::S;
//   * random Clifford sequences with the exact inverse, scheduled onto one physical qubit;
//   * a three-parameter least-squares fit of survival = A p^m + B, with EPC = (1 - p) / 2 and its standard error.
//
// Each Clifford is decomposed by qpuforge's own native decomposition (compile_detail::native_1q: virtual RZ and at most
// two SX/X pulses), and the sequence is scheduled the way qpuforge::compile schedules one qubit: one moment of t_1q_ns
// per physical pulse, virtual RZs riding with the next pulse (zero time, no error). The schedule is built directly
// because qpuforge::compile merges consecutive single-qubit gates, which would collapse a sequence and its inverse to
// nothing. Runs use the emulator's backends unchanged. Only the benchmarked qubit is simulated, so the result has no
// static ZZ or exchange with idle neighbours: it is the isolated single-qubit error per Clifford.
#pragma once

#include "emulate.hpp"

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <limits>
#include <random>
#include <stdexcept>
#include <string>
#include <vector>

namespace quantumn_emulator {

// ------------------------------------------------------------------------------------------------ Clifford group
// The 24 single-qubit Cliffords: breadth-first closure of words in {H, S} from the identity, one matrix per element
// (elements are equal when their phase_distance is below 1e-6; distinct Cliffords are O(1) apart).
inline const std::vector<qpuforge::M2>& clifford_1q_table() {
    static const std::vector<qpuforge::M2> table = [] {
        std::vector<qpuforge::M2> t{qpuforge::gates::I()};
        const qpuforge::M2 gens[2] = {qpuforge::gates::H(), qpuforge::gates::S()};
        for (std::size_t i = 0; i < t.size(); ++i)
            for (const auto& g : gens) {
                const qpuforge::M2 c = g * t[i];
                bool seen = false;
                for (const auto& x : t)
                    if (qpuforge::phase_distance(c, x) < 1e-6) { seen = true; break; }
                if (!seen) t.push_back(c);
            }
        if (t.size() != 24) throw std::logic_error("clifford_1q_table: the closure has " + std::to_string(t.size()) + " elements, not 24");
        return t;
    }();
    return table;
}

// Index of U in the table (up to global phase), or -1.
inline int clifford_1q_index(const qpuforge::M2& U, double tol = 1e-9) {
    const auto& t = clifford_1q_table();
    for (std::size_t k = 0; k < t.size(); ++k)
        if (qpuforge::phase_distance(U, t[k]) < tol) return int(k);
    return -1;
}

namespace rb_detail {
struct Tables {
    int mult[24][24];   // mult[a][b] = index of C_a C_b
    int inv[24];
};
inline const Tables& tables() {
    static const Tables T = [] {
        Tables x{};
        const auto& t = clifford_1q_table();
        for (int a = 0; a < 24; ++a) {
            for (int b = 0; b < 24; ++b) {
                x.mult[a][b] = clifford_1q_index(t[std::size_t(a)] * t[std::size_t(b)]);
                if (x.mult[a][b] < 0) throw std::logic_error("clifford_1q_table is not closed under multiplication");
            }
            x.inv[a] = clifford_1q_index(qpuforge::dagger(t[std::size_t(a)]));
            if (x.inv[a] < 0) throw std::logic_error("clifford_1q_table is not closed under inversion");
        }
        return x;
    }();
    return T;
}
} // namespace rb_detail

inline int clifford_1q_compose(int a, int b) { return rb_detail::tables().mult[a][b]; }   // C_a C_b
inline int clifford_1q_inverse(int a) { return rb_detail::tables().inv[a]; }

// Native ops of one Clifford on physical qubit q, from qpuforge's decomposition.
inline std::vector<qpuforge::Gate> clifford_1q_native(int index, int q) {
    return qpuforge::compile_detail::native_1q(q, clifford_1q_table().at(std::size_t(index)));
}
inline int clifford_1q_pulses(int index) {
    int n = 0;
    for (const auto& g : clifford_1q_native(index, 0)) n += (g.op == qpuforge::Op::SX || g.op == qpuforge::Op::X) ? 1 : 0;
    return n;
}

// ------------------------------------------------------------------------------------------------ sequences
// Schedule of a Clifford sequence (indices applied in order) on physical qubit `q`, measured at the end into cbit 0.
inline Schedule clifford_sequence_schedule(const std::vector<int>& seq, int q, int n_phys, double t_1q_ns) {
    if (q < 0 || q >= n_phys) throw std::invalid_argument("clifford_sequence_schedule: qubit out of range");
    if (!(t_1q_ns > 0)) throw std::invalid_argument("clifford_sequence_schedule: t_1q_ns must be > 0");
    qpuforge::Compiled P;
    P.n_phys = n_phys;
    P.nclbits = 1;
    P.layout_initial = P.layout_final = {q};
    P.active = {q};
    P.measures = {{q, 0}};
    std::vector<qpuforge::Gate> pending_rz;
    for (int c : seq) {
        if (c < 0 || c >= 24) throw std::invalid_argument("clifford_sequence_schedule: Clifford index out of range");
        for (const auto& g : clifford_1q_native(c, q)) {
            if (g.op == qpuforge::Op::RZ) {
                pending_rz.push_back(g);
                ++P.n_virtual_rz;
                continue;
            }
            qpuforge::Moment m;   // RZ frame updates first, then the pulse, as qpuforge::compile places them
            m.ops = pending_rz;
            m.ops.push_back(g);
            m.duration_ns = t_1q_ns;
            P.moments.push_back(m);
            pending_rz.clear();
            ++P.n_pulses;
        }
    }
    if (!pending_rz.empty()) {   // trailing frame updates: zero time
        qpuforge::Moment m;
        m.ops = pending_rz;
        P.moments.push_back(m);
    }
    P.duration_ns = t_1q_ns * P.n_pulses;
    return Schedule{P, "RB sequence (" + std::to_string(seq.size()) + " Cliffords)"};
}

// m random Cliffords followed by the one that inverts their product (m + 1 Cliffords in total).
inline std::vector<int> random_clifford_sequence(int m, std::mt19937_64& rng) {
    std::uniform_int_distribution<int> pick(0, 23);
    std::vector<int> seq;
    int product = 0;   // index 0 is the identity
    for (int k = 0; k < m; ++k) {
        const int c = pick(rng);
        seq.push_back(c);
        product = clifford_1q_compose(c, product);   // C_k ... C_1
    }
    seq.push_back(clifford_1q_inverse(product));
    return seq;
}

// ------------------------------------------------------------------------------------------------ fit
// Least squares of y = A p^x + B over (x_i, y_i): for each p the best A, B are linear (closed form), so the residual
// is minimised over p alone (a log-spaced scan of 1 - p, then golden-section refinement). Standard errors from the
// Gauss-Newton covariance s^2 (J^T J)^-1 with s^2 = RSS / (N - 3).
struct RBFit {
    double A{0}, B{0}, p{1}, A_sem{0}, B_sem{0}, p_sem{0}, rss{0};
    bool degenerate{false};   // y constant to 1e-12 (rounding of a noiseless run): p = 1, A = 0, nothing to fit
};

inline RBFit fit_rb_decay(const std::vector<double>& x, const std::vector<double>& y) {
    if (x.size() != y.size() || x.size() < 4) throw std::invalid_argument("fit_rb_decay: need at least 4 points");
    const std::size_t N = x.size();
    RBFit F;
    const auto [ymin, ymax] = std::minmax_element(y.begin(), y.end());
    if (*ymax - *ymin < 1e-12) {   // far below any decay a fit can resolve; above the rounding of long noiseless runs
        F.degenerate = true;
        F.B = y[0];
        return F;
    }
    auto linear = [&](double p, double& A, double& B) {
        double sx = 0, sy = 0;
        for (std::size_t i = 0; i < N; ++i) { sx += std::pow(p, x[i]); sy += y[i]; }
        const double mx = sx / double(N), my = sy / double(N);
        double sxx = 0, sxy = 0;
        for (std::size_t i = 0; i < N; ++i) {
            const double dx = std::pow(p, x[i]) - mx;
            sxx += dx * dx;
            sxy += dx * (y[i] - my);
        }
        A = sxx > 0 ? sxy / sxx : 0.0;
        B = my - A * mx;
        double rss = 0;
        for (std::size_t i = 0; i < N; ++i) {
            const double r = y[i] - A * std::pow(p, x[i]) - B;
            rss += r * r;
        }
        return rss;
    };
    // Scan u = log10(1 - p) over [-9, -0.05].
    const int K = 600;
    double best_u = -9, best = std::numeric_limits<double>::infinity();
    std::vector<double> us(K + 1);
    for (int k = 0; k <= K; ++k) {
        us[std::size_t(k)] = -9 + (8.95 * k) / K;
        double A, B;
        const double r = linear(1 - std::pow(10.0, us[std::size_t(k)]), A, B);
        if (r < best) { best = r; best_u = us[std::size_t(k)]; }
    }
    double lo = std::max(-9.0, best_u - 8.95 / K), hi = std::min(-0.05, best_u + 8.95 / K);
    const double g = 0.5 * (std::sqrt(5.0) - 1);
    double c = hi - g * (hi - lo), d = lo + g * (hi - lo), A, B;
    double fc = linear(1 - std::pow(10.0, c), A, B), fd = linear(1 - std::pow(10.0, d), A, B);
    for (int it = 0; it < 200 && hi - lo > 1e-13; ++it) {
        if (fc < fd) { hi = d; d = c; fd = fc; c = hi - g * (hi - lo); fc = linear(1 - std::pow(10.0, c), A, B); }
        else { lo = c; c = d; fc = fd; d = lo + g * (hi - lo); fd = linear(1 - std::pow(10.0, d), A, B); }
    }
    F.p = 1 - std::pow(10.0, 0.5 * (lo + hi));
    F.rss = linear(F.p, F.A, F.B);
    // Covariance: J columns d/dA = p^x, d/dB = 1, d/dp = A x p^(x-1).
    std::vector<double> JtJ(9, 0.0);
    for (std::size_t i = 0; i < N; ++i) {
        const double j[3] = {std::pow(F.p, x[i]), 1.0, F.A * x[i] * std::pow(F.p, x[i] - 1)};
        for (int a = 0; a < 3; ++a)
            for (int b = 0; b < 3; ++b) JtJ[std::size_t(a * 3 + b)] += j[a] * j[b];
    }
    const std::vector<double> C = qpuforge::inverse(JtJ, 3);
    const double s2 = F.rss / double(N - 3);
    F.A_sem = std::sqrt(std::max(0.0, s2 * C[0]));
    F.B_sem = std::sqrt(std::max(0.0, s2 * C[4]));
    F.p_sem = std::sqrt(std::max(0.0, s2 * C[8]));
    return F;
}

// ------------------------------------------------------------------------------------------------ RB
struct RBOptions {
    Backend backend{Backend::Density};   // Density: exact survival per sequence (one active qubit); Trajectories: sampled
    int trajectories{100};               // Trajectories backend
    int shots_per_traj{10};
};

struct RBResult {
    int phys_qubit{0};
    std::vector<int> lengths;              // m: random Cliffords per sequence (each sequence also has its inverse)
    int seqs{0};                           // sequences per length
    std::vector<double> survival;          // mean survival per length
    std::vector<double> survival_sem;      // standard error of that mean (over sequences)
    double A{0}, B{0}, p{1}, p_sem{0};     // survival = A p^m + B
    double epc{0}, epc_sem{0};             // error per Clifford (1 - p) / 2
    double mean_pulses_per_clifford{0};    // over the 24 Cliffords of the decomposition used
    std::string backend;
};

// Survival probability of one sequence: probability of reading 0 at the end, with readout assignment error when the
// noise model has readout on (Density backend: from rho; Trajectories backend: from the counts).
inline double rb_survival(const Emulator& emu, const Schedule& S, const RBOptions& opt, unsigned seed) {
    RunConfig cfg;
    cfg.backend = opt.backend;
    cfg.trajectories = opt.trajectories;
    cfg.shots_per_traj = opt.shots_per_traj;
    cfg.seed = seed;
    const Result r = emu.run(S, cfg);
    if (opt.backend == Backend::Density) {
        const double p1 = r.rho->prob1(0), p0 = 1 - p1;
        const auto& nm = emu.noise().model;
        if (!nm.readout) return p0;
        const int q = S.prog.active[0];
        return p0 * (1 - nm.ro01[std::size_t(q)]) + p1 * nm.ro10[std::size_t(q)];
    }
    const auto it = r.counts.find("0");
    return r.shots > 0 ? double(it == r.counts.end() ? 0 : it->second) / double(r.shots) : 0.0;
}

inline RBResult single_qubit_rb(const Emulator& emu, int phys_qubit, std::vector<int> lengths, int seqs, unsigned seed,
                                const RBOptions& opt = {}) {
    if (lengths.empty() || seqs < 1) throw std::invalid_argument("single_qubit_rb: need at least one length and one sequence");
    for (int m : lengths) if (m < 1) throw std::invalid_argument("single_qubit_rb: sequence lengths must be >= 1");
    const int n_phys = int(emu.device().report().q.size());
    if (phys_qubit < 0 || phys_qubit >= n_phys) throw std::invalid_argument("single_qubit_rb: qubit out of range");
    const double t_1q = emu.device().design().t_1q_ns;
    RBResult R;
    R.phys_qubit = phys_qubit;
    R.lengths = lengths;
    R.seqs = seqs;
    R.backend = backend_name(opt.backend);
    for (int c = 0; c < 24; ++c) R.mean_pulses_per_clifford += clifford_1q_pulses(c) / 24.0;
    std::vector<double> xs, ys;
    for (std::size_t li = 0; li < lengths.size(); ++li) {
        double s = 0, s2 = 0;
        for (int k = 0; k < seqs; ++k) {
            // Each sequence has its own stream, so a result does not depend on the order or number of other lengths.
            std::mt19937_64 rng(std::uint64_t(seed) * 1000003ULL + std::uint64_t(lengths[li]) * 7919ULL + std::uint64_t(k) * 104729ULL + 3ULL);
            const std::vector<int> seq = random_clifford_sequence(lengths[li], rng);
            const Schedule S = clifford_sequence_schedule(seq, phys_qubit, n_phys, t_1q);
            const double v = rb_survival(emu, S, opt, unsigned(rng()));
            xs.push_back(lengths[li]);
            ys.push_back(v);
            s += v;
            s2 += v * v;
        }
        const double mean = s / seqs;
        R.survival.push_back(mean);
        const double var = seqs > 1 ? std::max(0.0, (s2 - seqs * mean * mean) / (seqs - 1)) : 0.0;   // sample variance
        R.survival_sem.push_back(std::sqrt(var / seqs));
    }
    if (xs.size() >= 4) {
        const RBFit F = fit_rb_decay(xs, ys);
        R.A = F.A;
        R.B = F.B;
        R.p = F.p;
        R.p_sem = F.p_sem;
    } else {
        throw std::invalid_argument("single_qubit_rb: need at least 4 sequences in total for the fit");
    }
    R.epc = (1 - R.p) / 2;
    R.epc_sem = R.p_sem / 2;
    return R;
}

} // namespace quantumn_emulator
