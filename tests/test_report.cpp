// QE-9: report.json, the dielectric-Q sweep, and the quantumn_emulator CLI.
#include <quantumn_emulator/quantumn_emulator.hpp>

#include "qe_test.hpp"

#include <algorithm>
#include <cmath>
#include <cstdlib>
#include <cstring>
#include <fstream>
#include <sstream>
#include <string>
#ifndef _WIN32
#include <sys/wait.h>
#endif
#include <utility>
#include <vector>

using namespace quantumn_emulator;
using qpuforge::Json;

namespace {

// The two presets, generated once: qpuforge's inverse design takes about 0.6 s for the line and 2.5 s for gen0.
const qpuforge::ChipDesign& line5() {
    static const qpuforge::ChipDesign D = preset_design("line5");
    return D;
}
const qpuforge::ChipDesign& gen0() {
    static const qpuforge::ChipDesign D = preset_design("gen0_surface17");
    return D;
}

using Keys = std::vector<std::string>;

Keys keys_of(const Json& o) {
    Keys k;
    for (const auto& kv : o.items()) k.push_back(kv.first);
    return k;
}

std::string text_of(const Json& j) {
    std::ostringstream os;
    j.dump(os);
    return os.str();
}

bool parse(const std::string& text, Json& j) {
    try {
        j = Json::parse(text);
        return true;
    } catch (const std::exception&) {
        return false;
    }
}

// Every report has all of these, also where a benchmark or the sweep was not asked for.
const Keys& top_level_keys() {
    static const Keys k = {"schema", "banner",     "seed",               "pins",       "provenance", "materials",
                           "device", "benchmarks", "sweep_Q_dielectric", "assumptions"};
    return k;
}

// sha256 of tests/data/materials-values.json (also pinned in test_chip.cpp)
const char* kValuesSha = "6fbd58823862a819bdf42cc3d45a6847ef8a5b94d7104fab0e84d8d7973ce77e";

void test_report_structure() {
    ReportOptions opt;
    opt.seed = 3;
    opt.ghz = true;
    opt.rb1q = true;
    opt.memory = false;
    opt.sweep = true;
    opt.ghz_trajectories = 400;
    const Json j = run_report(Chip::from_design(line5()), opt);

    CHECK(keys_of(j) == top_level_keys());
    CHECK(line5().qubits.size() == 5 && line5().architecture == "fixed-coupling-cz");
    CHECK(j["banner"].str() == "model-based estimate, not a measurement");
    CHECK(j["schema"].str() == "quantumn_emulator.report.v0");
    CHECK(j["pins"]["atomforge"]["commit"].str() == dependency_pins().atomforge_commit);
    CHECK(j["pins"]["qpuforge"]["commit"].str() == dependency_pins().qpuforge_commit);
    CHECK(j["device"]["banner"].str() == j["banner"].str());
    CHECK(j["benchmarks"].has("ghz") && j["benchmarks"].has("rb1q") && !j["benchmarks"].has("memory"));

    const Json& g = j["benchmarks"]["ghz"];
    CHECK(g["n"].num() == 5);
    CHECK(g["fidelity_sem"].num() > 0);
    const double diff = std::abs(g["fidelity"].num() - g["density_fidelity"].num());
    CHECKF(diff < 4 * g["fidelity_sem"].num(), "GHZ |F_traj - F_dm| %.4g vs 4 SEM %.4g", diff, 4 * g["fidelity_sem"].num());
    {   // The GHZ schedule needs no SWAP: on a line the chain fits in either direction. The two placements do not have the
        // same fidelity, because the qubits differ; the report may use either.
        const Chip chip = Chip::from_design(line5());
        const DeviceModel dev = DeviceModel::build(chip);
        const Emulator emu(chip, dev, NoiseSpec::from(chip, dev));
        RunConfig dens;
        dens.backend = Backend::Density;
        double f_plain = 1, ns_plain = 0;
        for (const std::vector<int>& placement : {std::vector<int>{0, 1, 2, 3, 4}, std::vector<int>{4, 3, 2, 1, 0}}) {
            qpuforge::CompileOptions manual;
            manual.layout = "manual";
            manual.manual_layout = placement;
            const Schedule plain = emu.compile(qpuforge::ghz(5), manual);
            CHECK(plain.prog.n_swaps == 0 && plain.prog.n_cz == 4);
            f_plain = std::min(f_plain, emu.run(plain, dens).fidelity);
            ns_plain = plain.prog.duration_ns;
        }
        CHECKF(g["density_fidelity"].num() >= f_plain - 1e-12,
               "GHZ-5 on the 5-qubit line: the report's density fidelity %.4f is below the %.4f of a schedule without SWAPs",
               g["density_fidelity"].num(), f_plain);
        CHECKF(g.has("n_swaps") && g["n_swaps"].num() == 0, "GHZ-5 on the 5-qubit line: the report's schedule has SWAPs, or does not state them");
        CHECK(g.has("duration_ns") && qe_test::rel_close(g["duration_ns"].num(), ns_plain, 1e-9) && g.has("n_cz") && g["n_cz"].num() == 4);
    }
    const Json& rb = j["benchmarks"]["rb1q"];
    CHECK(rb["fit"].str() == "ok");
    CHECK(rb["backend"].str() == "density");
    // The report's EPC on this line is about 2e-4. Tolerance: [0.5, 2] x qubit 0's error_1q. A fit on the scan
    // floor (epc about 5e-10, or a null epc) is outside the band.
    const double err_1q = j["device"]["qubits"][0]["error_1q"].num();
    const double epc = rb["epc"].num();
    CHECKF(err_1q > 1e-4 && err_1q < 4e-4, "error_1q %.4e is not the ~2e-4 this band is written for", err_1q);
    CHECKF(epc >= 0.5 * err_1q && epc <= 2.0 * err_1q, "report EPC %.4e vs error_1q %.4e", epc, err_1q);

    const Json& sw = j["sweep_Q_dielectric"];
    CHECK(sw.size() == 3);
    for (std::size_t i = 0; i < 3; ++i) {
        CHECK(sw[i]["provenance"].str() == "assumed");
        CHECK(!sw[i]["reason"].str().empty());
        if (i > 0) {
            CHECK(sw[i]["Q_dielectric"].num() > sw[i - 1]["Q_dielectric"].num());
            CHECKF(sw[i]["mean_T1_us"].num() > sw[i - 1]["mean_T1_us"].num(), "T1 not increasing in Q");
            CHECKF(sw[i]["ghz_fidelity"].num() > sw[i - 1]["ghz_fidelity"].num(), "GHZ fidelity not increasing in Q");
        }
    }

    // The sweep's GHZ fidelity is the benchmark's quantity: the same noise model and the same schedule. At the chip's
    // own Q the row repeats benchmarks.ghz.density_fidelity (and the device table's mean T1).
    const double chip_Q = j["device"]["chip_wide"]["Q_dielectric"].num();
    bool at_chip_Q = false;
    for (std::size_t i = 0; i < sw.size(); ++i) {
        if (sw[i]["Q_dielectric"].num() != chip_Q) continue;
        at_chip_Q = true;
        CHECKF(qe_test::rel_close(sw[i]["ghz_fidelity"].num(), g["density_fidelity"].num(), 1e-12),
               "sweep row at the chip's own Q %.0e: ghz_fidelity %.4f, but benchmarks.ghz.density_fidelity is %.4f", chip_Q,
               sw[i]["ghz_fidelity"].num(), g["density_fidelity"].num());
        CHECK(qe_test::rel_close(sw[i]["mean_T1_us"].num(), j["device"]["summary"]["mean_T1_us"].num(), 1e-12));
    }
    CHECKF(at_chip_Q, "the default range has no row at the chip's own Q %.0e", chip_Q);
    // The report says which quantity the rows hold: it may contain the sweep without the GHZ benchmark.
    bool stated = false;
    for (std::size_t i = 0; i < j["assumptions"].size(); ++i) stated = stated || qe_test::contains(j["assumptions"][i].str(), "sweep's ghz_fidelity");
    CHECKF(stated, "the report does not say what the sweep's ghz_fidelity is");

    std::ostringstream dumped;
    j.dump(dumped);
    CHECK(dumped.str().find(QE_TEST_TMPDIR) == std::string::npos);
}

// The same on the 17-qubit preset, where qpuforge's default layout is the one without SWAPs.
void test_sweep_gen0() {
    ReportOptions opt;
    opt.ghz = true;
    opt.rb1q = false;
    opt.memory = false;
    opt.sweep = true;
    opt.ghz_trajectories = 50;
    const Json j = run_report(Chip::from_design(gen0()), opt);
    const Json& sw = j["sweep_Q_dielectric"];
    CHECK(sw.size() == 3);
    for (std::size_t i = 1; i < sw.size(); ++i) {
        CHECKF(sw[i]["mean_T1_us"].num() > sw[i - 1]["mean_T1_us"].num(), "gen0: T1 not increasing in Q");
        CHECKF(sw[i]["ghz_fidelity"].num() > sw[i - 1]["ghz_fidelity"].num(), "gen0: GHZ fidelity not increasing in Q (%.4f then %.4f)",
               sw[i - 1]["ghz_fidelity"].num(), sw[i]["ghz_fidelity"].num());
    }
    CHECKF(sw.size() == 3 && qe_test::rel_close(sw[2]["ghz_fidelity"].num(), j["benchmarks"]["ghz"]["density_fidelity"].num(), 1e-12),
           "gen0 sweep row at Q %.0e: ghz_fidelity %.4f, benchmark %.4f", sw[2]["Q_dielectric"].num(), sw[2]["ghz_fidelity"].num(),
           j["benchmarks"]["ghz"]["density_fidelity"].num());
    CHECK(j["benchmarks"]["ghz"]["n_swaps"].num() == 0);
}

// A chip made of separate pieces. Its qubits are copies of the 5-qubit line's, and neighbours in a piece are copies of
// neighbours on the line.
struct Piece {
    std::vector<int> like;                       // like[k]: the line's qubit that qubit k of the piece copies
    std::vector<std::pair<int, int>> couplers;   // between qubits of the piece
    double C_scale{1.0};                         // coupling capacitance relative to the line's
};

// order[i]: the qubit, counted through the pieces, that gets index i on the chip. Empty: the order of the pieces.
qpuforge::ChipDesign chip_of(const qpuforge::ChipDesign& line, const std::vector<Piece>& pieces, const std::vector<int>& order = {}) {
    qpuforge::ChipDesign D = line;
    D.qubits.clear();
    D.couplings.clear();
    int id = 0;
    for (const Piece& p : pieces) {
        const int first = id;
        for (std::size_t k = 0; k < p.like.size(); ++k) {
            qpuforge::QubitDesign q = line.qubits[std::size_t(p.like[k])];
            q.id = id++;
            q.x_um = 2000.0 * double(k);
            q.y_um = 8000.0 * double(first);
            D.qubits.push_back(q);
        }
        for (const auto& [a, b] : p.couplers) {
            qpuforge::CouplingDesign c = line.couplings.front();
            c.a = first + a;
            c.b = first + b;
            c.C_fF *= p.C_scale;
            D.couplings.push_back(c);
        }
    }
    const std::vector<qpuforge::QubitDesign> q = D.qubits;
    for (std::size_t i = 0; i < order.size(); ++i) D.qubits[i] = q[std::size_t(order[i])];
    return D;
}

// The report compiles its GHZ circuit with two layouts. The one it uses has the fewer SWAPs, and the second one never costs
// a chip the report that qpuforge's default layout alone gives it.
void test_ghz_layouts() {
    const qpuforge::ChipDesign line = line5();
    const Piece chain5{{0, 1, 2, 3, 4}, {{0, 1}, {1, 2}, {2, 3}, {3, 4}}};
    const Piece chain7{{0, 1, 0, 1, 0, 1, 0}, {{0, 1}, {1, 2}, {2, 3}, {3, 4}, {4, 5}, {5, 6}}};
    const Piece chain12{{0, 1, 0, 1, 0, 1, 0, 1, 0, 1, 0, 1}, {{0, 1}, {1, 2}, {2, 3}, {3, 4}, {4, 5}, {5, 6}, {6, 7}, {7, 8}, {8, 9}, {9, 10}, {10, 11}}};
    const std::vector<std::pair<int, int>> star4 = {{0, 1}, {0, 2}, {0, 3}}, star5 = {{0, 1}, {0, 2}, {0, 3}, {3, 4}};
    const std::vector<int> far_apart = {0, 11, 1, 10, 2, 3, 4, 5, 6, 7, 8, 9, 12, 13, 14, 15, 16};   // qubits 0 to 4 on chain12
    const double slow = 0.02;   // coupling capacitance of a slow coupler, relative to the line's
    struct Case {
        const char* name;
        qpuforge::ChipDesign design;
        bool sweep;
    };
    RunConfig dens;
    dens.backend = Backend::Density;
    ReportOptions opt;
    opt.ghz = true;
    opt.rb1q = false;
    opt.ghz_trajectories = 50;
    std::string msg;

    // A line of five with a sixth qubit beside the middle one, and the last coupler of the line dead, or so weak that its
    // CZ takes 20 ms.
    qpuforge::ChipDesign dead_end = chip_of(line, {{{0, 1, 2, 3, 4, 1}, {{0, 1}, {1, 2}, {2, 3}, {3, 4}, {2, 5}}}}), weak_end = dead_end;
    dead_end.couplings[3].C_fF = 0;
    weak_end.couplings[3].C_fF = 1e-6;
    // The same chip with the couplings of gen0_surface17 (3 MHz), and a last coupler of 2 % of the others' strength: one CZ
    // on it takes longer than the default layout's whole schedule.
    qpuforge::GenSpec gentle;
    gentle.topology = "line";
    gentle.rows = 1;
    gentle.cols = 5;
    gentle.g = 0.003;
    qpuforge::ChipDesign slow_end = chip_of(qpuforge::generate(gentle), {{{0, 1, 2, 3, 4, 1}, {{0, 1}, {1, 2}, {2, 3}, {3, 4}, {2, 5}}}});
    slow_end.couplings[3].C_fF *= 0.02;

    // The report is the one the default layout gives:
    // - where the trivial layout cannot be routed: it starts on a spare qubit without a coupler, or on a separate pair;
    // - where neither needs a SWAP, but the placements differ (a line of seven);
    // - where the trivial layout has the shorter schedule but more SWAPs, and more active qubits than the density backend
    //   takes: qubits 0 to 4 are far apart on a chain of 12, and the default goes to a star with slow couplers;
    // - where the trivial layout needs fewer SWAPs but has the longer schedule: across a dead coupler, where it never ends
    //   or takes milliseconds, and across weak ones.
    const std::vector<Case> as_default = {
        {"a spare qubit and a line", chip_of(line, {{{0}, {}}, chain5}), true},
        {"a pair and a line", chip_of(line, {{{0, 1}, {{0, 1}}}, chain5}), false},
        {"a line of seven", chip_of(line, {chain7}), false},
        {"a chain of 12 and a slow star", chip_of(line, {chain12, {{1, 0, 2, 0, 2}, star5, slow}}, far_apart), false},
        {"a line with a dead end", dead_end, false},
        {"a line with a weak end", weak_end, false},
        {"a line with a slow end", slow_end, false},
        {"a slow line and a star of five", chip_of(line, {{chain5.like, chain5.couplers, slow}, {{1, 0, 2, 0, 2}, star5}}), false},
    };
    for (const Case& c : as_default) {
        const Chip chip = Chip::from_design(c.design);
        const DeviceModel dev = DeviceModel::build(chip);
        const Emulator emu(chip, dev, NoiseSpec::from(chip, dev));
        opt.sweep = c.sweep;
        Json j;
        const bool failed = qe_test::throws([&] { j = run_report(chip, opt); }, &msg);
        CHECKF(!failed, "%s: no report, '%s'", c.name, msg.c_str());
        if (failed) continue;
        const Json& g = j["benchmarks"]["ghz"];
        const Schedule S = emu.compile(qpuforge::ghz(5));
        const double f = g["density_fidelity"].num(), f_default = emu.run(S, dens).fidelity;
        CHECKF(f == f_default, "%s: density fidelity %.4f, with the default layout %.4f", c.name, f, f_default);
        CHECKF(g["n_swaps"].num() == S.prog.n_swaps && g["n_cz"].num() == S.prog.n_cz && g["duration_ns"].num() == S.prog.duration_ns,
               "%s: %g SWAPs, %g CZ, %.4g ns in the report; the schedule has %d, %d, %.4g", c.name, g["n_swaps"].num(), g["n_cz"].num(),
               g["duration_ns"].num(), S.prog.n_swaps, S.prog.n_cz, S.prog.duration_ns);
        if (c.sweep) CHECK(j["sweep_Q_dielectric"].size() == 3 && qe_test::rel_close(j["sweep_Q_dielectric"][2]["ghz_fidelity"].num(), f, 1e-12));
    }

    // A line of nine whose middle coupler is dead: the default layout lies across it, qubits 0 to 4 do not.
    qpuforge::ChipDesign dead_middle =
        chip_of(line, {{{0, 1, 0, 1, 0, 1, 0, 1, 0}, {{0, 1}, {1, 2}, {2, 3}, {3, 4}, {4, 5}, {5, 6}, {6, 7}, {7, 8}}}});
    dead_middle.couplings[4].C_fF = 0;

    // The report has a schedule without SWAPs:
    // - where only the trivial layout can be routed: the default starts at the centre of a star that has four qubits;
    // - where the trivial layout needs no SWAP and the default does, or lies across a dead coupler.
    const std::vector<Case> without_swaps = {
        {"a line and a star of four", chip_of(line, {chain5, {{1, 0, 2, 0}, star4}}), true},
        {"a line of nine with a dead middle", dead_middle, true},
    };
    for (const Case& c : without_swaps) {
        opt.sweep = c.sweep;
        Json j;
        const bool failed = qe_test::throws([&] { j = run_report(Chip::from_design(c.design), opt); }, &msg);
        CHECKF(!failed, "%s: no report, '%s'", c.name, msg.c_str());
        if (failed) continue;
        const Json& g = j["benchmarks"]["ghz"];
        CHECKF(g["n_swaps"].num() == 0, "%s: a schedule with %g SWAPs", c.name, g["n_swaps"].num());
        if (c.sweep)
            CHECK(j["sweep_Q_dielectric"].size() == 3 &&
                  qe_test::rel_close(j["sweep_Q_dielectric"][2]["ghz_fidelity"].num(), g["density_fidelity"].num(), 1e-12));
    }

    // Both layouts need SWAPs: the report has no more of them than the trivial layout (2 on this star; the default takes 3).
    {
        const Chip star = Chip::from_design(chip_of(line, {{{1, 0, 2, 0, 2}, star5}}));
        const DeviceModel dev = DeviceModel::build(star);
        qpuforge::CompileOptions trivial;
        trivial.layout = "trivial";
        const int swaps = Emulator(star, dev, NoiseSpec::from(star, dev)).compile(qpuforge::ghz(5), trivial).prog.n_swaps;
        opt.sweep = false;
        const Json j = run_report(star, opt);
        const double n = j["benchmarks"]["ghz"]["n_swaps"].num();
        CHECKF(n > 0 && n <= swaps, "a star of five: a schedule with %g SWAPs, the trivial layout needs %d", n, swaps);
    }

    // Only the trivial layout can be routed, but it needs more than 20 SWAPs: qubits 0 to 4 are far apart on a chain of
    // eight, and the default starts at the centre of a star of four. The error is qpuforge's own, as from a direct
    // compile, or a layout is found that needs few SWAPs.
    {
        const Piece chain8{{0, 1, 0, 1, 0, 1, 0, 1}, {{0, 1}, {1, 2}, {2, 3}, {3, 4}, {4, 5}, {5, 6}, {6, 7}}};
        const Chip scattered = Chip::from_design(chip_of(line, {chain8, {{1, 0, 2, 0}, star4}}, {0, 7, 1, 6, 2, 3, 4, 5, 8, 9, 10, 11}));
        Json j;
        const bool failed = qe_test::throws([&] { j = run_report(scattered, opt); }, &msg);
        if (failed) CHECKF(qe_test::contains(msg, "disconnected"), "a scattered chain and a star of four: message '%s'", msg.c_str());
        else CHECKF(j["benchmarks"]["ghz"]["n_swaps"].num() <= 3, "a scattered chain and a star of four: %g SWAPs", j["benchmarks"]["ghz"]["n_swaps"].num());
    }

    // Only the trivial layout can be routed, and it needs 2 SWAPs and 7 qubits: qubit 4 is the far end of a chain of seven.
    {
        const Chip far_end = Chip::from_design(chip_of(line, {chain7, {{1, 0, 2, 0}, star4}}, {0, 1, 2, 3, 6, 4, 5, 7, 8, 9, 10}));
        Json j;
        const bool failed = qe_test::throws([&] { j = run_report(far_end, opt); }, &msg);
        CHECKF(!failed && j["benchmarks"]["ghz"]["n_swaps"].num() <= 2, "a chain of seven and a star of four: %s", failed ? msg.c_str() : "more than 2 SWAPs");
    }

    // The default layout of this 3x3 grid crosses a dead coupler, where a CZ takes just under a millisecond. The trivial
    // layout avoids it with 2 SWAPs.
    {
        qpuforge::ChipDesign grid = qpuforge::generate(qpuforge::GenSpec{});
        grid.couplings[3].C_fF = 0;
        const Json j = run_report(Chip::from_design(grid), opt);
        CHECKF(j["benchmarks"]["ghz"]["duration_ns"].num() < 1e4, "a 3x3 grid with a dead coupler: a schedule of %.4g ns", j["benchmarks"]["ghz"]["duration_ns"].num());
    }

    // ghz_schedule takes circuits of other sizes too: a chain of eight where only the trivial layout can be routed.
    {
        const Piece chain8{{0, 1, 0, 1, 0, 1, 0, 1}, {{0, 1}, {1, 2}, {2, 3}, {3, 4}, {4, 5}, {5, 6}, {6, 7}}};
        const Chip chip8 = Chip::from_design(chip_of(line, {chain8, {{1, 0, 2, 0}, star4}}));
        const DeviceModel dev8 = DeviceModel::build(chip8);
        const Emulator emu8(chip8, dev8, NoiseSpec::from(chip8, dev8));
        int swaps = -1;
        const bool failed = qe_test::throws([&] { swaps = ghz_schedule(emu8, 8).prog.n_swaps; }, &msg);
        CHECKF(!failed && swaps == 0, "GHZ-8 on a chain of eight beside a star of four: %d SWAPs, '%s'", swaps, failed ? msg.c_str() : "");
    }

    // No layout can be routed: the error is qpuforge's own, as from a direct compile.
    const Chip chip = Chip::from_design(chip_of(line, {{{0, 1, 2, 3, 4}, {}}}));
    const DeviceModel dev = DeviceModel::build(chip);
    const Emulator emu(chip, dev, NoiseSpec::from(chip, dev));
    std::string direct;
    CHECK(qe_test::throws([&] { (void)emu.compile(qpuforge::ghz(5)); }, &direct));
    CHECK(qe_test::throws([&] { (void)run_report(chip, opt); }, &msg));
    CHECKF(msg == direct, "message '%s', from a direct compile '%s'", msg.c_str(), direct.c_str());
}

void test_placeholder_sidecar() {
    const Chip chip = Chip::from_design_and_sidecar_file(line5(), qe_test::data_path("materials-contract-CuAu.json"));
    ReportOptions opt;
    opt.ghz = true;
    opt.rb1q = false;
    opt.sweep = false;
    opt.ghz_trajectories = 50;
    const Json j = run_report(chip, opt);
    CHECK(j["materials"]["applied"].num() == 0);
    CHECK(j["materials"]["skipped"].num() == 3);
    CHECK(j["materials"]["summary"].str() == "0 applied, 3 skipped");
    CHECK(j["banner"].str() == "model-based estimate, not a measurement");
}

// Runs the command-line tool and returns its exit status. stdout_to: where its standard output goes instead of into *out.
int cli(const std::string& args, std::string* err, std::string* out = nullptr, const char* stdout_to = nullptr) {
    const std::string errpath = qe_test::tmp_path("cli_err.txt");
    const std::string outpath = qe_test::tmp_path("cli_out.txt");
    std::string cmd =
        std::string("\"") + QE_CLI + "\" " + args + " >\"" + (stdout_to ? stdout_to : outpath.c_str()) + "\" 2>\"" + errpath + "\"";
#ifdef _WIN32
    cmd = "\"" + cmd + "\"";   // cmd.exe drops the first and the last quote of a command that starts with one
#endif
    const int rc = std::system(cmd.c_str());
    auto slurp_if = [](const std::string& path, std::string* dest) {
        if (!dest) return;
        try {
            *dest = qe_test::slurp(path);
        } catch (const std::exception&) {
            dest->clear();
        }
#ifdef _WIN32
        dest->erase(std::remove(dest->begin(), dest->end(), '\r'), dest->end());   // the console streams write CRLF
#endif
    };
    slurp_if(errpath, err);
    slurp_if(outpath, out);
#ifdef _WIN32
    return rc;   // system() returns the exit status itself
#else
    if (rc == -1 || !WIFEXITED(rc)) return 127;
    return WEXITSTATUS(rc);
#endif
}

void test_cli_guards() {
    std::string err, out;
    CHECK(cli("", &err, &out) == 2);
    CHECKF(qe_test::contains(err, "usage:"), "usage text '%s'", err.c_str());
    for (const char* help : {"--help", "-h", "help"}) {
        const int rc = cli(help, &err, &out);
        CHECKF(rc == 0 && qe_test::contains(out, "usage:"), "%s: exit code %d, stdout '%s'", help, rc, out.c_str());
        CHECKF(err.empty(), "%s: stderr '%s'", help, err.c_str());
    }
    CHECK(cli("run --not-a-flag", &err) == 2);
    CHECKF(qe_test::contains(err, "unknown option"), "message '%s'", err.c_str());
    CHECK(cli("run --chip \"" + qe_test::tmp_path("no-such-chip.json") + "\"", &err) == 1);
    CHECKF(qe_test::contains(err, "cannot open"), "message '%s'", err.c_str());
    CHECK(cli("dance", &err) == 2);
    CHECK(cli("run --preset line5 --bench ,", &err) == 2);
    CHECKF(qe_test::contains(err, "no benchmark"), "message '%s'", err.c_str());
    CHECK(cli("run --preset line5 --bench ghz --seed -1", &err) == 2);
    CHECKF(qe_test::contains(err, "unsigned"), "message '%s'", err.c_str());
    CHECK(cli("run --preset line5 --bench ghz --seed 4294967297", &err) == 2);
    CHECKF(qe_test::contains(err, "unsigned"), "message '%s'", err.c_str());
}

void test_cli_seed_and_files() {
    const std::string chip = qe_test::tmp_path("line5.json");
    qpuforge::save_design(line5(), chip);
    const std::string out = qe_test::tmp_path("cli_chip_report.json");
    std::string err;
    const std::string side = qe_test::data_path("materials-contract-CuAu.json");
    const int rc = cli("run --chip \"" + chip + "\" --materials \"" + side + "\" --bench ghz --seed 4294967295 --out \"" + out + "\"", &err);
    CHECKF(rc == 0, "cli failed: %s", err.c_str());
    const Json j = Json::parse(qe_test::slurp(out));
    CHECK(j["seed"].num() == 4294967295.0);
    CHECK(j["materials"]["applied"].num() == 0);
    CHECK(j["materials"]["skipped"].num() == 3);
    CHECK(j["provenance"]["chip_source"].str() == "line5.json");
    CHECK(j["provenance"]["sidecar_source"].str() == "materials-contract-CuAu.json");
    std::ostringstream dumped;
    j.dump(dumped);
    CHECK(dumped.str().find(QE_TEST_TMPDIR) == std::string::npos);
}

void test_report_memory() {
    ReportOptions opt;
    opt.ghz = false;
    opt.rb1q = false;
    opt.sweep = false;
    opt.memory = true;
    opt.seed = 5;   // not the default
    const Chip chip = Chip::from_design(gen0());
    const Json j = run_report(chip, opt);
    CHECK(j["benchmarks"].has("memory"));
    CHECK(!j["benchmarks"].has("ghz") && !j["benchmarks"].has("rb1q"));
    const Json& pts = j["benchmarks"]["memory"]["points"];
    CHECK(pts.size() == 2);
    CHECK(pts[0]["rounds"].num() == 1 && pts[1]["rounds"].num() == 3);
    CHECK(pts[0]["p_logical"].num() >= 0 && pts[0]["sem"].num() > 0);
    // Each point is an estimate only if it contains logical errors: without one, qpuforge states P_L = 0 with its floor
    // for the standard error (1e-6 / sqrt(shots)), and the fit over the two points loses a point.
    const double shots = j["benchmarks"]["memory"]["shots"].num();
    CHECK(shots == 20000);   // docs/LIMITATIONS.md states it
    CHECKF(pts[0]["p_logical"].num() > 0 && pts[1]["p_logical"].num() > 0,
           "memory benchmark with %g shots: P_L %.4g +- %.2g at 1 round and %.4g +- %.2g at 3 rounds, a point without a logical error", shots,
           pts[0]["p_logical"].num(), pts[0]["sem"].num(), pts[1]["p_logical"].num(), pts[1]["sem"].num());
    CHECKF(pts[0]["sem"].num() < 0.1 * pts[0]["p_logical"].num() && pts[1]["sem"].num() < 0.1 * pts[1]["p_logical"].num(),
           "memory benchmark with %g shots: a standard error above a tenth of its value (%.2g of %.4g, %.2g of %.4g)", shots,
           pts[0]["sem"].num(), pts[0]["p_logical"].num(), pts[1]["sem"].num(), pts[1]["p_logical"].num());
    // The points are surface_memory's own, for the shot count and the seed the report states.
    const DeviceModel dev = DeviceModel::build(chip);
    const std::vector<MemoryPoint> direct = surface_memory(chip, dev, NoiseSpec::from(chip, dev), {1, 3}, long(shots), opt.seed);
    CHECK(keys_of(j["benchmarks"]["memory"]) == Keys({"basis", "shots", "points"}) && j["benchmarks"]["memory"]["basis"].str() == "Z");
    for (std::size_t i = 0; i < pts.size() && i < direct.size(); ++i) {
        CHECK(keys_of(pts[i]) == Keys({"d", "rounds", "p_logical", "sem", "eps_per_round"}) && pts[i]["d"].num() == 3);
        CHECKF(pts[i]["p_logical"].num() == direct[i].p_logical && pts[i]["sem"].num() == direct[i].sem &&
                   pts[i]["eps_per_round"].num() == direct[i].eps_per_round,
               "memory point %zu: P_L %.5f +- %.5f, eps %.4e; surface_memory with the stated %g shots gives %.5f +- %.5f, eps %.4e", i,
               pts[i]["p_logical"].num(), pts[i]["sem"].num(), pts[i]["eps_per_round"].num(), shots, direct[i].p_logical, direct[i].sem,
               direct[i].eps_per_round);
    }
}

void test_cli_writes_banner() {
    const std::string out = qe_test::tmp_path("report.json");
    std::string err;
    const int rc = cli("run --preset line5 --bench ghz --seed 3 --out \"" + out + "\"", &err);
    CHECKF(rc == 0, "cli failed: %s", err.c_str());
    const Json j = Json::parse(qe_test::slurp(out));
    CHECK(j["banner"].str() == "model-based estimate, not a measurement");
    CHECK(keys_of(j["benchmarks"]) == Keys({"ghz"}));
    CHECK(j["sweep_Q_dielectric"].size() == 3);
    CHECK(j["sweep_Q_dielectric"][0]["provenance"].str() == "assumed");
}

// ----------------------------------------------------------------------------- the report holds the library's results
// run_report copies results and computes none. Every block is compared with the call that produces it, for the same
// inputs: a block that drops a field, repeats another quantity, or ignores an option fails here.
void test_report_is_the_librarys_results() {
    const Chip chip = Chip::from_design(line5());
    const DeviceModel dev = DeviceModel::build(chip);
    const Emulator emu(chip, dev, NoiseSpec::from(chip, dev));
    ReportOptions opt;
    opt.seed = 3;
    opt.ghz = true;
    opt.rb1q = true;
    opt.memory = false;
    opt.sweep = true;
    opt.ghz_trajectories = 300;   // not the default
    opt.q_range = Range{2e5, 8e5, 2.5e6, "test range of assumed dielectric Q"};
    const Json j = run_report(chip, opt);

    // The structure below the top level.
    CHECK(text_of(j["pins"]) == text_of(pins_json()));
    CHECK(keys_of(j["pins"]) == Keys({"quantumn_emulator_version", "atomforge", "qpuforge"}));
    CHECK(keys_of(j["pins"]["atomforge"]) == Keys({"commit", "version"}) && keys_of(j["pins"]["qpuforge"]) == Keys({"commit", "version"}));
    CHECK(keys_of(j["materials"]) == Keys({"applied", "skipped", "summary"}));
    CHECK(keys_of(j["benchmarks"]) == Keys({"ghz", "rb1q"}));
    const Json& g = j["benchmarks"]["ghz"];
    const Json& r = j["benchmarks"]["rb1q"];
    CHECK(keys_of(g) == Keys({"n", "fidelity", "fidelity_sem", "density_fidelity", "trajectories", "n_swaps", "n_cz", "duration_ns"}));
    CHECK(keys_of(r) == Keys({"phys_qubit", "fit", "backend", "epc", "epc_sem", "A", "B", "p"}));

    // The device table and the provenance block are the DeviceModel's and the Chip's own, with the chip's hash.
    CHECK(text_of(j["device"]) == text_of(dev.parameters_json()));
    CHECK(text_of(j["provenance"]) == text_of(chip.provenance_json()));
    CHECK(chip.chip_sha256.size() == 64 && j["provenance"]["chip_sha256"].str() == chip.chip_sha256);

    // GHZ: the trajectory estimate with its own standard error at this seed, and the density value.
    const Schedule S = ghz_schedule(emu, 5);
    RunConfig traj;
    traj.trajectories = opt.ghz_trajectories;
    traj.shots_per_traj = 0;
    traj.seed = opt.seed;
    const Result t = emu.run(S, traj);
    RunConfig dens;
    dens.backend = Backend::Density;
    const Result d = emu.run(S, dens);
    CHECKF(g["fidelity"].num() == t.fidelity && g["fidelity_sem"].num() == t.fidelity_sem,
           "GHZ %.6f +- %.6f; the emulator gives %.6f +- %.6f for this schedule, seed and trajectory count", g["fidelity"].num(),
           g["fidelity_sem"].num(), t.fidelity, t.fidelity_sem);
    CHECK(g["density_fidelity"].num() == d.fidelity && t.fidelity != d.fidelity);
    CHECK(g["n"].num() == 5 && g["trajectories"].num() == opt.ghz_trajectories);
    traj.seed = opt.seed + 1;
    CHECK(emu.run(S, traj).fidelity != t.fidelity);   // so the equality above shows the seed reached the sampler

    // RB: the fit's error per Clifford and its standard error, not the device table's per-gate error.
    RBOptions rbopt;
    rbopt.backend = Backend::Density;
    const double err_1q = dev.report().q[0].err_1q;
    const RBResult rb = single_qubit_rb(emu, 0, rb_lengths_resolving(err_1q), 8, opt.seed, rbopt);
    CHECK(rb.fit_ok && r["fit"].str() == rb.fit_quality && r["phys_qubit"].num() == 0);
    CHECKF(r["epc"].num() == rb.epc && r["epc_sem"].num() == rb.epc_sem && rb.epc_sem > 0,
           "rb1q EPC %.6e +- %.2e; single_qubit_rb gives %.6e +- %.2e", r["epc"].num(), r["epc_sem"].num(), rb.epc, rb.epc_sem);
    CHECK(r["A"].num() == rb.A && r["B"].num() == rb.B && r["p"].num() == rb.p && rb.epc != err_1q);

    // Sweep: the range that was asked for, and each row computed at the Q it states.
    const Json& sw = j["sweep_Q_dielectric"];
    const double qs[3] = {opt.q_range.lo, opt.q_range.nominal, opt.q_range.hi};
    CHECK(sw.size() == 3);
    for (std::size_t i = 0; i < 3 && i < sw.size(); ++i) {
        CHECK(keys_of(sw[i]) == Keys({"Q_dielectric", "provenance", "reason", "mean_T1_us", "ghz_fidelity"}));
        CHECKF(sw[i]["Q_dielectric"].num() == qs[i], "sweep row %zu is at Q %.3g, the range asks for %.3g", i, sw[i]["Q_dielectric"].num(), qs[i]);
        CHECK(sw[i]["provenance"].str() == "assumed" && sw[i]["reason"].str() == opt.q_range.reason);
        qpuforge::ChipDesign D = chip.design;
        D.Q_dielectric = qs[i];
        const Chip c = Chip::from_design(D);
        const DeviceModel dv = DeviceModel::build(c);
        const Emulator e(c, dv, NoiseSpec::from(c, dv));
        const double f = e.run(ghz_schedule(e, 5), dens).fidelity;
        CHECKF(sw[i]["mean_T1_us"].num() == dv.report().mean_T1_us && sw[i]["ghz_fidelity"].num() == f,
               "sweep row at Q %.3g: T1 %.4f us and GHZ %.6f; a device model at that Q gives %.4f us and %.6f", qs[i],
               sw[i]["mean_T1_us"].num(), sw[i]["ghz_fidelity"].num(), dv.report().mean_T1_us, f);
    }

    // Assumptions: the banner, the placeholder rule, the reason given for the range, and what the sweep holds.
    const Json& as = j["assumptions"];
    CHECKF(as.size() == 4, "%zu assumptions recorded", as.size());
    if (as.size() == 4) {
        CHECK(as[0].str() == "model-based estimate, not a measurement" && qe_test::contains(as[1].str(), "placeholders are skipped"));
        CHECK(as[2].str() == opt.q_range.reason && qe_test::contains(as[3].str(), "the full noise model and the same schedule") &&
              qe_test::contains(as[3].str(), "not corrected and count as error") && qe_test::contains(as[3].str(), "need not rise with Q"));
    }
}

// A sidecar that applies values: the count is not always "0 applied", and the sidecar is named by base name and hash.
void test_applied_sidecar() {
    const Chip chip = Chip::from_design_and_sidecar_file(line5(), qe_test::data_path("materials-values.json"));
    ReportOptions opt;
    opt.ghz = opt.rb1q = opt.memory = opt.sweep = false;
    const Json j = run_report(chip, opt);
    CHECKF(j["materials"]["applied"].num() == 2 && j["materials"]["skipped"].num() == 1 && j["materials"]["summary"].str() == "2 applied, 1 skipped",
           "materials block '%s' for a sidecar that applies 2 values and skips 1", j["materials"]["summary"].str().c_str());
    CHECK(j["provenance"]["sidecar_source"].str() == "materials-values.json" && j["provenance"]["sidecar_sha256"].str() == kValuesSha);
    CHECK(j["device"]["chip_wide"]["Q_dielectric"].num() == 1e6 && j["device"]["chip_wide"]["junction_gap_ueV"].num() == 190);
    CHECK(keys_of(j) == top_level_keys());
    CHECK(keys_of(j["benchmarks"]).empty() && j["sweep_Q_dielectric"].size() == 0 && j["assumptions"].size() == 3);
}

// A chip with fewer than five qubits: the GHZ circuit uses all of them, in the benchmark and in the sweep.
void test_small_chip() {
    ReportOptions opt;
    opt.ghz_trajectories = 50;
    const Json j = run_report(Chip::from_design(chip_of(line5(), {{{0, 1, 2}, {{0, 1}, {1, 2}}}})), opt);
    CHECK(j["benchmarks"]["ghz"]["n"].num() == 3 && j["sweep_Q_dielectric"].size() == 3);
    CHECK(qe_test::contains(j["assumptions"][3].str(), "a GHZ state on 3 qubits"));
}

// Gate errors that the longest RB sequences do not resolve: the fit fails, and the report states no number for it.
void test_failed_rb_fit() {
    qpuforge::ChipDesign D = line5();
    D.err_1q_control = 0;
    D.t_1q_ns = 1;
    ReportOptions opt;
    opt.ghz = opt.sweep = false;
    opt.rb1q = true;
    const Chip chip = Chip::from_design(D);
    const Json j = run_report(chip, opt);
    const Json& r = j["benchmarks"]["rb1q"];
    const DeviceModel dev = DeviceModel::build(chip);
    RBOptions dens;
    dens.backend = Backend::Density;
    const Emulator emu(chip, dev, NoiseSpec::from(chip, dev));
    const RBResult rb = single_qubit_rb(emu, 0, rb_lengths_resolving(dev.report().q[0].err_1q), 8, opt.seed, dens);
    CHECKF(!rb.fit_ok && r["fit"].str() == rb.fit_quality, "RB at an error_1q of %.2g: the report says '%s', single_qubit_rb '%s'",
           j["device"]["qubits"][0]["error_1q"].num(), r["fit"].str().c_str(), rb.fit_quality.c_str());
    for (const char* k : {"epc", "epc_sem", "A", "B", "p"}) CHECKF(r.has(k) && r[k].is_null(), "the report states %s for a failed RB fit", k);
}

void test_library_guards() {
    const Chip chip = Chip::from_design(line5());
    ReportOptions opt;
    opt.ghz = opt.rb1q = opt.memory = false;
    opt.sweep = true;
    for (const Range& bad : {Range{1e6, 3e5, 3e6, "x"}, Range{3e5, 1e6, 1e6, "x"}, Range{0, 1e6, 3e6, "x"}, Range{-1, 1e6, 3e6, "x"},
                             Range{3e5, std::nan(""), 3e6, "x"}}) {
        opt.q_range = bad;
        std::string msg;
        CHECKF(qe_test::throws([&] { (void)run_report(chip, opt); }, &msg) && qe_test::contains(msg, "0 < lo < nominal < hi"),
               "the range %g / %g / %g was accepted (message '%s')", bad.lo, bad.nominal, bad.hi, msg.c_str());
    }
    std::string msg;
    opt.sweep = false;   // the range is not used, so the last bad one does no harm
    CHECKF(!qe_test::throws([&] { (void)run_report(chip, opt); }, &msg), "a report without the sweep: '%s'", msg.c_str());
    CHECK(qe_test::throws([] { (void)preset_design("line7"); }, &msg));
    CHECKF(qe_test::contains(msg, "unknown preset 'line7'"), "message '%s'", msg.c_str());
}

// ----------------------------------------------------------------------------- the command-line tool
// The 5-qubit line as a chip file: a run of the tool with it does not repeat the inverse design, as --preset line5 does.
std::string line5_file() {
    const std::string path = qe_test::tmp_path("line5.json");
    qpuforge::save_design(line5(), path);
    return path;
}

void test_cli_more_guards() {
    std::string err, out;
    CHECK(cli("run", &err, &out) == 2);   // neither --chip nor --preset
    CHECKF(qe_test::contains(err, "exactly one of --chip and --preset") && out.empty(), "message '%s'", err.c_str());
    CHECK(cli("run --chip a.json --preset line5", &err, &out) == 2);
    CHECKF(qe_test::contains(err, "exactly one of --chip and --preset") && out.empty(), "message '%s'", err.c_str());
    CHECK(cli("dance", &err, &out) == 2);
    CHECKF(qe_test::contains(err, "unknown command 'dance'") && out.empty(), "message '%s'", err.c_str());
    CHECK(cli("run --preset", &err, &out) == 2);   // a flag without its value
    CHECKF(qe_test::contains(err, "--preset needs a value") && out.empty(), "message '%s'", err.c_str());
    CHECK(cli("run --preset line5 --bench ghz,typo", &err, &out) == 2);
    CHECKF(qe_test::contains(err, "unknown benchmark 'typo'") && out.empty(), "message '%s'", err.c_str());
    CHECK(cli("run --preset line7 --bench ghz", &err, &out) == 1);
    CHECKF(qe_test::contains(err, "unknown preset 'line7'") && out.empty(), "message '%s'", err.c_str());
    const int rc = cli("run --chip \"" + line5_file() + "\" --bench ghz --out \"" + qe_test::tmp_path("no-such-dir/report.json") + "\"", &err, &out);
    CHECKF(rc == 1 && qe_test::contains(err, "cannot write") && out.empty(), "exit code %d, message '%s'", rc, err.c_str());
}

// Without --out the report is printed on stdout, and it is the file --out writes. Each benchmark that is named runs,
// and no other.
void test_cli_stdout_and_benches() {
    std::string err, out, out2;
    const std::string line = "run --chip \"" + line5_file() + "\"", args = line + " --bench rb1q --seed 2";
    CHECK(cli(args, &err, &out) == 0);
    CHECKF(err.empty(), "stderr '%s'", err.c_str());
    Json j;
    CHECKF(parse(out, j), "stdout is not a JSON document (%zu bytes)", out.size());
    if (parse(out, j)) {
        CHECK(out.back() == '\n' && j["banner"].str() == "model-based estimate, not a measurement" && j["seed"].num() == 2);
        CHECK(keys_of(j["benchmarks"]) == Keys({"rb1q"}) && j["benchmarks"]["rb1q"]["fit"].str() == "ok");
        CHECK(j["sweep_Q_dielectric"].size() == 3);   // the sweep does not depend on the benchmarks
    }
    const std::string path = qe_test::tmp_path("cli_stdout_twin.json");
    std::ofstream(path) << std::string(2 * out.size(), 'x');   // an older, longer file
    CHECK(cli(args + " --out \"" + path + "\"", &err, &out2) == 0 && out2.empty());
    CHECK(!out.empty() && qe_test::slurp(path) == out);   // the same bytes

    // --bench memory runs when it is named: on a chip that is not a surface code the run then fails with qpuforge's
    // refusal, and prints no report. (The memory numbers themselves are checked in test_report_memory.)
    int rc = cli(line + " --bench memory", &err, &out2);
    CHECKF(rc == 1 && qe_test::contains(err, "not a surface-code layout") && out2.empty(), "exit code %d, message '%s'", rc, err.c_str());
    rc = cli(line + " --bench memory --out \"" + path + "\"", &err, &out2);
    CHECKF(rc == 1 && qe_test::slurp(path) == out, "exit code %d; a run that fails leaves the older report as it was", rc);
}

// --preset with --materials and nothing else: the sidecar is applied to the preset that was named, also in the sweep, and is
// named by base name and content hash only. Everything not given on the command line has its default.
void test_cli_preset_with_sidecar() {
    std::string err, out;
    const std::string side = qe_test::data_path("materials-values.json");
    CHECK(cli("run --preset gen0_surface17 --materials \"" + side + "\"", &err, &out) == 0);
    Json j;
    CHECKF(parse(out, j), "stdout is not a JSON document (%zu bytes)", out.size());
    if (!parse(out, j)) return;
    CHECKF(j["materials"]["summary"].str() == "2 applied, 1 skipped", "materials '%s' with --preset and --materials", j["materials"]["summary"].str().c_str());
    CHECK(j["provenance"]["sidecar_source"].str() == "materials-values.json" && j["provenance"]["sidecar_sha256"].str() == kValuesSha);
    CHECK(j["device"]["chip"]["n_qubits"].num() == 17 && j["device"]["chip_wide"]["Q_dielectric"].num() == 1e6);
    const Json &g = j["benchmarks"]["ghz"], &sw = j["sweep_Q_dielectric"];
    CHECK(keys_of(j["benchmarks"]) == Keys({"ghz", "rb1q"}) && j["seed"].num() == 1 && g["trajectories"].num() == 400);
    CHECK(ReportOptions{}.seed == 1);   // the library's default is the tool's
    const double f_sweep = sw[1]["ghz_fidelity"].num(), f = g["density_fidelity"].num();
    CHECKF(sw.size() == 3 && sw[1]["Q_dielectric"].num() == 1e6 && qe_test::rel_close(f_sweep, f, 1e-12),
           "the sidecar's Q is 1e6: the sweep's second row is at Q %.3g with ghz_fidelity %.4f, the benchmark has %.4f",
           sw[1]["Q_dielectric"].num(), f_sweep, f);
    CHECKF(out.find(QE_TEST_DATA_DIR) == std::string::npos && out.find(QE_TEST_TMPDIR) == std::string::npos, "a directory name is in the output");
}

// A report that could not be written is a failed run, whether it goes to a file or to standard output. A report smaller
// than the file's buffer (about 8 kB: a chip of up to three qubits without a sidecar) reaches the disk only on close.
void test_cli_failed_write() {
    if (!std::ifstream("/dev/full")) return;   // Linux: it opens for writing, and every write to it fails
    const std::string chip = qe_test::tmp_path("pair.json");
    qpuforge::save_design(chip_of(line5(), {{{0, 1}, {{0, 1}}}}), chip);
    std::string err, out;
    CHECK(cli("run --chip \"" + chip + "\" --bench ghz", &err, &out) == 0);
    CHECKF(out.size() < 8000, "a report of %zu bytes no longer fits the buffer: use a smaller one here", out.size());
    int rc = cli("run --chip \"" + chip + "\" --bench ghz --out /dev/full", &err);
    CHECKF(rc == 1 && qe_test::contains(err, "cannot write"), "a report of %zu bytes that could not be written: exit code %d, message '%s'", out.size(), rc,
           err.c_str());
    for (const std::string& file : {chip, line5_file()}) {   // a small report and a larger one
        rc = cli("run --chip \"" + file + "\" --bench ghz", &err, nullptr, "/dev/full");
        CHECKF(rc == 1 && qe_test::contains(err, "cannot write"), "a report to a full standard output: exit code %d, message '%s'", rc, err.c_str());
    }
#ifndef _WIN32
    // The first 4096 bytes can be written and the rest cannot, as on a disk that fills up: only a flush before the check sees it.
    const std::string part = qe_test::tmp_path("cli_part.txt");
    rc = std::system(("trap '' XFSZ; ulimit -f 8; \"" + std::string(QE_CLI) + "\" run --chip \"" + chip + "\" --bench ghz >\"" + part + "\" 2>/dev/null").c_str());
    CHECKF(WIFEXITED(rc) && WEXITSTATUS(rc) == 1 && qe_test::slurp(part).size() == 4096, "a report cut off after %zu bytes: exit code %d",
           qe_test::slurp(part).size(), WEXITSTATUS(rc));
#endif
}

// A report that lacks a field makes qpuforge::Json throw where the test reads it. That is a failed check with its
// message, not an abort that loses the failures already printed, and the remaining tests still run.
template <class Test>
void run(const char* name, Test&& test) {
    try {
        test();
    } catch (const std::exception& e) {
        std::printf("FAIL %s: unexpected exception: %s\n", name, e.what());
        ++qe_test::failures();
    }
}

} // namespace

int main() {
    run("test_report_structure", test_report_structure);
    run("test_sweep_gen0", test_sweep_gen0);
    run("test_ghz_layouts", test_ghz_layouts);
    run("test_placeholder_sidecar", test_placeholder_sidecar);
    run("test_report_memory", test_report_memory);
    run("test_cli_guards", test_cli_guards);
    run("test_cli_seed_and_files", test_cli_seed_and_files);
    run("test_cli_writes_banner", test_cli_writes_banner);
    run("test_report_is_the_librarys_results", test_report_is_the_librarys_results);
    run("test_applied_sidecar", test_applied_sidecar);
    run("test_small_chip", test_small_chip);
    run("test_failed_rb_fit", test_failed_rb_fit);
    run("test_library_guards", test_library_guards);
    run("test_cli_more_guards", test_cli_more_guards);
    run("test_cli_stdout_and_benches", test_cli_stdout_and_benches);
    run("test_cli_preset_with_sidecar", test_cli_preset_with_sidecar);
    run("test_cli_failed_write", test_cli_failed_write);
    return qe_test::finish("report");
}
