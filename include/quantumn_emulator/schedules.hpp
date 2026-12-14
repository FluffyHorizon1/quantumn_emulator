// quantumn_emulator — schedules built directly as qpuforge::Compiled programs.
//
// qpuforge's Circuit has no delay or idle operation, and its compiler merges consecutive single-qubit gates, so some
// validation programs are built here as Compiled schedules: native ops (virtual RZ, SX, X) in timed moments.
// qpuforge::execute runs them like any compiled program.
#pragma once

#include "emulate.hpp"

#include <cmath>
#include <cstdio>
#include <stdexcept>
#include <string>
#include <vector>

namespace quantumn_emulator {

// Native single-qubit ops for hand-built schedules, with the matrix qpuforge::execute applies (Gate::u).
// Field by field: an aggregate initializer would follow qpuforge::Gate's declaration order.
inline qpuforge::Gate native_x(int q) {
    qpuforge::Gate g;
    g.op = qpuforge::Op::X;
    g.q = {q};
    g.u = qpuforge::gates::X();
    g.name = "x";
    return g;
}
inline qpuforge::Gate native_sx(int q) {
    qpuforge::Gate g;
    g.op = qpuforge::Op::SX;
    g.q = {q};
    g.u = qpuforge::gates::SX();
    g.name = "sx";
    return g;
}
inline qpuforge::Gate native_rz(int q, double angle) {
    qpuforge::Gate g;
    g.op = qpuforge::Op::RZ;
    g.q = {q};
    g.u = qpuforge::gates::RZ(angle);
    g.theta = angle;
    g.name = "rz";
    return g;
}

namespace schedule_detail {
// A native single-qubit op on qubit q whose matrix matches its opcode (execute applies Gate::u, so an X with an
// identity matrix would silently do nothing).
inline void check_native_1q(const qpuforge::Gate& g, int q, const char* who) {
    using qpuforge::Op;
    if (g.q.size() != 1 || g.q[0] != q) throw std::invalid_argument(std::string(who) + ": a preparation op acts on another qubit");
    qpuforge::M2 expect;
    if (g.op == Op::X) expect = qpuforge::gates::X();
    else if (g.op == Op::SX) expect = qpuforge::gates::SX();
    else if (g.op == Op::RZ) expect = qpuforge::gates::RZ(g.theta);
    else throw std::invalid_argument(std::string(who) + ": preparation ops must be native single-qubit ops (RZ, SX, X)");
    if (qpuforge::phase_distance(g.u, expect) > 1e-12)
        throw std::invalid_argument(std::string(who) + ": the matrix of a preparation op does not match its opcode");
}
} // namespace schedule_detail

// More moments than this would allocate without a bound. 100000 empty moments is finer than a gate time.
inline constexpr int kMaxIdleMoments = 100000;

// Prepare physical qubit `phys_qubit` (of a chip with `n_phys` qubits) with the native ops `prep`, then idle for
// t_ns, split into n_moments equal empty moments. Only that qubit is simulated.
//
// The preparation sits in a moment of zero duration: qpuforge::execute applies no noise in a zero-length moment, so
// the preparation is ideal and the qubit idles for exactly t_ns. This makes the decay of the idle period directly
// comparable with closed forms (exp(-t/T1), exp(-t/T2)); it is a validation schedule, not a pulse-accurate program.
inline Schedule idle_schedule(int phys_qubit, int n_phys, const std::vector<qpuforge::Gate>& prep, double t_ns, int n_moments = 1) {
    if (n_phys < 1 || phys_qubit < 0 || phys_qubit >= n_phys) throw std::invalid_argument("idle_schedule: qubit out of range");
    if (!(t_ns >= 0) || !std::isfinite(t_ns)) throw std::invalid_argument("idle_schedule: t_ns must be finite and >= 0");
    if (n_moments < 1 || n_moments > kMaxIdleMoments)
        throw std::invalid_argument("idle_schedule: n_moments must be in [1, " + std::to_string(kMaxIdleMoments) + "]");
    qpuforge::Compiled P;
    P.n_phys = n_phys;
    P.nclbits = 0;
    P.dynamic = false;
    P.layout_initial = P.layout_final = {phys_qubit};
    P.active = {phys_qubit};
    qpuforge::Moment m0;   // zero-duration preparation
    for (const auto& g : prep) {
        schedule_detail::check_native_1q(g, phys_qubit, "idle_schedule");
        m0.ops.push_back(g);
        if (g.op == qpuforge::Op::RZ) ++P.n_virtual_rz;
        else ++P.n_pulses;
    }
    P.moments.push_back(m0);
    for (int k = 0; k < n_moments; ++k) {
        qpuforge::Moment idle;
        idle.duration_ns = t_ns / n_moments;
        P.moments.push_back(idle);
    }
    P.duration_ns = t_ns;
    char name[64];
    std::snprintf(name, sizeof name, "idle %.6g ns on physical qubit %d", t_ns, phys_qubit);
    return Schedule{P, name};
}

} // namespace quantumn_emulator
