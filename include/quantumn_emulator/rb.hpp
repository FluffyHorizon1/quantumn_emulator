// quantumn_emulator — single-qubit Clifford randomized benchmarking (RB) on the emulator.
//
// RB-style error per Clifford (EPC) on this emulator is a model-based estimate of gate error under the modelled
// noise only, not a measurement. qpuforge has no RB builder; what is new here is small:
//   * the 24 single-qubit Cliffords as qpuforge::M2 matrices, built from qpuforge::gates::H and qpuforge::gates::S;
//   * random Clifford sequences with the exact inverse, scheduled onto one physical qubit;
//   * a three-parameter least-squares fit of survival = A p^m + B, with EPC = (1 - p) / 2 and its standard error.
//
// Each Clifford is decomposed by qpuforge's own native decomposition (compile_detail::native_1q, an internal symbol:
// virtual RZ and at most two SX/X pulses). A pin bump has to re-check that symbol; it is not a public header API.
// The sequence is scheduled the way qpuforge::compile schedules one qubit: one moment of t_1q_ns
// per physical pulse, virtual RZs riding with the next pulse (zero time, no error). The schedule is built directly
// because qpuforge::compile merges consecutive single-qubit gates, which would collapse a sequence and its inverse to
// nothing. Runs use the emulator's backends unchanged. Only the benchmarked qubit is simulated, so the result has no
// static ZZ or exchange with idle neighbours: it is the isolated single-qubit error per Clifford.
#pragma once

#include "emulate.hpp"

#include <algorithm>
#include <atomic>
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

inline int clifford_1q_compose(int a, int b) {   // C_a C_b
    if (a < 0 || a >= 24 || b < 0 || b >= 24) throw std::invalid_argument("clifford_1q_compose: index out of range");
    return rb_detail::tables().mult[a][b];
}
inline int clifford_1q_inverse(int a) {
    if (a < 0 || a >= 24) throw std::invalid_argument("clifford_1q_inverse: index out of range");
    return rb_detail::tables().inv[a];
}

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
//
// A, B and p are not separately identifiable while every x satisfies x*(1-p) << 1: the decay is then a straight
// line, and any slope can be written as A*(1-p) with A growing as 1-p shrinks. The scan's lower edge (1-p = 1e-9)
// wins that tie by a tiny residual, with A and B of order 1e5 and a standard error of 0. That is a failed fit, not
// an error per Clifford. ok() is false for AtBound, IllConditioned and Imprecise, and the parameter fields are NaN.
//
// Imprecise: the standard error of 1 - p is above a quarter of 1 - p (is_imprecise; exactly a quarter stays ok).
// Lengths that are too short for the decay but not short enough to reach the scan edge can land on a
// well-conditioned interior minimum with a small A:
// on a generated 5-qubit line with err_1q 2.2e-4, lengths {2, 10, 30, 80} x 2 sequences gave Ok fits with EPC 2.8x
// to 11x err_1q for 8 of 12 seeds, every one with a relative standard error of 0.41 or more. Resolved fits in the
// tests and the report sit at 1-3 %.
struct RBFit {
    enum class Quality { Ok, Degenerate, AtBound, IllConditioned, Imprecise };
    double A{0}, B{0}, p{1}, A_sem{0}, B_sem{0}, p_sem{0}, rss{0};
    double rel_sem{0};   // p_sem / (1 - p) at the precision check; kept when that check rejects the fit
    Quality quality{Quality::Ok};
    // y constant to 1e-12 (rounding of a noiseless run) is Degenerate: p = 1, A = 0, nothing to fit, and ok().
    bool degenerate() const { return quality == Quality::Degenerate; }
    bool ok() const { return quality == Quality::Ok || quality == Quality::Degenerate; }
};

inline const char* rb_fit_quality_name(RBFit::Quality q) {
    switch (q) {
    case RBFit::Quality::Ok: return "ok";
    case RBFit::Quality::Degenerate: return "degenerate";
    case RBFit::Quality::AtBound: return "at_bound";
    case RBFit::Quality::IllConditioned: return "ill_conditioned";
    case RBFit::Quality::Imprecise: return "imprecise";
    }
    throw std::logic_error("rb_fit_quality_name: unknown quality");
}

// Exactly 0.25 is not imprecise ("above a quarter" is exclusive). A non-finite relative SEM fails the
// comparison, so NaN and +Inf are imprecise.
inline constexpr double kImpreciseRelSem = 0.25;
inline bool is_imprecise(double rel_sem) { return !(rel_sem <= kImpreciseRelSem); }

inline RBFit fit_rb_decay(const std::vector<double>& x, const std::vector<double>& y) {
    if (x.size() != y.size() || x.size() < 4) throw std::invalid_argument("fit_rb_decay: need at least 4 points");
    for (std::size_t i = 0; i < x.size(); ++i)
        if (!std::isfinite(x[i]) || !std::isfinite(y[i]))
            throw std::invalid_argument("fit_rb_decay: lengths and survivals must be finite");
    {
        std::vector<double> ux(x);
        std::sort(ux.begin(), ux.end());
        if (std::unique(ux.begin(), ux.end()) - ux.begin() < 3)
            throw std::invalid_argument("fit_rb_decay: need at least 3 distinct lengths for a three-parameter fit");
    }
    const std::size_t N = x.size();
    RBFit F;
    const auto [ymin, ymax] = std::minmax_element(y.begin(), y.end());
    if (*ymax - *ymin < 1e-12) {   // far below any decay a fit can resolve; above the rounding of long noiseless runs
        F.quality = RBFit::Quality::Degenerate;
        F.A = 0;
        F.B = y[0];
        F.p = 1;
        return F;
    }
    auto reject = [&](RBFit::Quality q) {
        F.quality = q;
        const double nan = std::numeric_limits<double>::quiet_NaN();
        F.A = F.B = F.p = F.A_sem = F.B_sem = F.p_sem = nan;
        return F;
    };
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
    const double u = 0.5 * (lo + hi);
    const double u_step = 8.95 / K;
    // The first or last few scan cells. Golden section can stop a cell or two inside the edge it started on.
    // A decay that lives there is not resolved from the edge of the search (1-p about 1e-9, or about 0.9).
    if (u <= -9.0 + 3.0 * u_step || u >= -0.05 - 3.0 * u_step) {
        F.rss = linear(1 - std::pow(10.0, u), F.A, F.B);
        return reject(RBFit::Quality::AtBound);
    }
    F.p = 1 - std::pow(10.0, u);
    F.rss = linear(F.p, F.A, F.B);
    // Survival is a probability: A and B outside this band are the same degeneracy (a huge amplitude hiding a tiny
    // decay) even when the scan stopped one cell inside the edge.
    if (!(F.A >= -0.1 && F.A <= 1.1) || !(F.B >= -0.1 && F.B <= 1.1)) return reject(RBFit::Quality::IllConditioned);
    // Covariance: J columns d/dA = p^x, d/dB = 1, d/dp = A x p^(x-1).
    std::vector<double> JtJ(9, 0.0);
    for (std::size_t i = 0; i < N; ++i) {
        const double j[3] = {std::pow(F.p, x[i]), 1.0, F.A * x[i] * std::pow(F.p, x[i] - 1)};
        for (int a = 0; a < 3; ++a)
            for (int b = 0; b < 3; ++b) JtJ[std::size_t(a * 3 + b)] += j[a] * j[b];
    }
    std::vector<double> C;
    try {
        C = qpuforge::inverse(JtJ, 3);
    } catch (const std::exception&) {
        return reject(RBFit::Quality::IllConditioned);
    }
    if (!(C[0] >= 0.0 && C[4] >= 0.0 && C[8] >= 0.0) || !std::isfinite(C[0] + C[4] + C[8]))
        return reject(RBFit::Quality::IllConditioned);
    const double s2 = F.rss / double(N - 3);
    F.A_sem = std::sqrt(std::max(0.0, s2 * C[0]));
    F.B_sem = std::sqrt(std::max(0.0, s2 * C[4]));
    F.p_sem = std::sqrt(std::max(0.0, s2 * C[8]));
    F.rel_sem = F.p_sem / (1.0 - F.p);
    if (is_imprecise(F.rel_sem)) return reject(RBFit::Quality::Imprecise);
    return F;
}

// Lengths that reach the curved part of A p^m + B when the error per Clifford is near `error_per_gate`.
// 1 - p is about 2 * EPC, so the longest length is about 1 / (2 * error_per_gate) and m * (1 - p) is about 1.
// Shorter than that, the decay is still a straight line and fit_rb_decay reports AtBound instead of an EPC.
// The result is clamped to [200, 4000]: below 200 a large gate error is already resolved, and above 4000 a
// smaller error is reported as a failed fit rather than as a fabricated EPC.
inline std::vector<int> rb_lengths_resolving(double error_per_gate) {
    const double epc = std::isfinite(error_per_gate) && error_per_gate > 0 ? std::min(0.2, error_per_gate) : 2e-4;
    const int m_max = std::clamp(static_cast<int>(std::lround(1.0 / (2.0 * epc))), 200, 4000);
    std::vector<int> lengths;
    for (int part : {500, 40, 10, 4, 2, 1}) {
        const int m = std::max(2, m_max / part);
        if (lengths.empty() || m > lengths.back()) lengths.push_back(m);
    }
    return lengths;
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
    double epc{0}, epc_sem{0};             // error per Clifford (1 - p) / 2; NaN when the fit failed
    double mean_pulses_per_clifford{0};    // over the 24 Cliffords of the decomposition used
    bool fit_ok{false};                    // false: epc is not a result (at_bound, ill_conditioned or imprecise)
    std::string fit_quality{"ill_conditioned"};   // ok, degenerate, at_bound, ill_conditioned, imprecise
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

// How many sequences single_qubit_rb has simulated. A rejection before any run leaves this unchanged.
// Atomic so two threads can each run RB without a data race on the count. The count does not order the runs.
inline std::atomic<std::uint64_t> rb_sequences_simulated{0};

inline RBResult single_qubit_rb(const Emulator& emu, int phys_qubit, std::vector<int> lengths, int seqs, unsigned seed,
                                const RBOptions& opt = {}) {
    if (lengths.empty() || seqs < 1) throw std::invalid_argument("single_qubit_rb: need at least one length and one sequence");
    for (int m : lengths) if (m < 1) throw std::invalid_argument("single_qubit_rb: sequence lengths must be >= 1");
    // Before any sequence is simulated: the fit needs four points, and a late throw would have wasted the runs.
    if (static_cast<long long>(lengths.size()) * seqs < 4)
        throw std::invalid_argument("single_qubit_rb: need at least 4 sequences in total for the fit");
    {   // three parameters need three distinct lengths; repeats of one length do not separate A, B and p.
        // This throw is the one before any sequence is simulated. fit_rb_decay has its own "3 distinct" message,
        // reached only after the runs, so the two texts must not be the same.
        std::vector<int> u(lengths);
        std::sort(u.begin(), u.end());
        if (std::unique(u.begin(), u.end()) - u.begin() < 3)
            throw std::invalid_argument(
                "single_qubit_rb: need at least 3 distinct sequence lengths before any sequence is simulated");
    }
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
            rb_sequences_simulated.fetch_add(1, std::memory_order_relaxed);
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
    const RBFit F = fit_rb_decay(xs, ys);
    R.fit_ok = F.ok();
    R.fit_quality = rb_fit_quality_name(F.quality);
    if (!F.ok()) {
        const double nan = std::numeric_limits<double>::quiet_NaN();
        R.A = R.B = R.p = R.p_sem = R.epc = R.epc_sem = nan;
        return R;
    }
    R.A = F.A;
    R.B = F.B;
    R.p = F.p;
    R.p_sem = F.p_sem;
    R.epc = (1 - R.p) / 2;
    R.epc_sem = R.p_sem / 2;
    return R;
}

} // namespace quantumn_emulator
