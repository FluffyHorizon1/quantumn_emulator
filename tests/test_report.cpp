// QE-9: report.json, the dielectric-Q sweep, and the quantumn_emulator CLI.
#include <quantumn_emulator/quantumn_emulator.hpp>

#include "qe_test.hpp"

#include <algorithm>
#include <cmath>
#include <cstdlib>
#include <cstring>
#include <sstream>
#include <string>
#include <sys/wait.h>
#include <utility>
#include <vector>

using namespace quantumn_emulator;
using qpuforge::Json;

namespace {

qpuforge::ChipDesign line5() {
    return preset_design("line5");
}

std::vector<std::string> keys_of(const Json& o) {
    std::vector<std::string> k;
    for (const auto& kv : o.items()) k.push_back(kv.first);
    return k;
}

void test_report_structure() {
    ReportOptions opt;
    opt.seed = 3;
    opt.ghz = true;
    opt.rb1q = true;
    opt.memory = false;
    opt.sweep = true;
    opt.ghz_trajectories = 400;
    const Json j = run_report(Chip::from_design(line5()), opt);

    const std::vector<std::string> top = {"schema", "banner", "seed", "pins", "provenance", "materials", "device", "benchmarks",
                                           "sweep_Q_dielectric", "assumptions"};
    CHECK(keys_of(j) == top);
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
    const Json j = run_report(Chip::from_design(preset_design("gen0_surface17")), opt);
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

    // The report is the one the default layout gives:
    // - where the trivial layout cannot be routed: it starts on a spare qubit without a coupler, or on a separate pair;
    // - where neither needs a SWAP, but the placements differ (a line of seven);
    // - where the trivial layout has the shorter schedule but more SWAPs, and more active qubits than the density backend
    //   takes: qubits 0 to 4 are far apart on a chain of 12, and the default goes to a star with slow couplers;
    // - where the trivial layout needs no SWAP but lies across a dead coupler, so that its schedule never ends or takes
    //   milliseconds.
    const std::vector<Case> as_default = {
        {"a spare qubit and a line", chip_of(line, {{{0}, {}}, chain5}), true},
        {"a pair and a line", chip_of(line, {{{0, 1}, {{0, 1}}}, chain5}), false},
        {"a line of seven", chip_of(line, {chain7}), false},
        {"a chain of 12 and a slow star", chip_of(line, {chain12, {{1, 0, 2, 0, 2}, star5, slow}}, far_apart), false},
        {"a line with a dead end", dead_end, false},
        {"a line with a weak end", weak_end, false},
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

    // The report has a schedule without SWAPs:
    // - where only the trivial layout can be routed: the default starts at the centre of a star that has four qubits;
    // - where the trivial layout needs no SWAP and the default does, also if its schedule is the longer one (slow couplers).
    const std::vector<Case> without_swaps = {
        {"a line and a star of four", chip_of(line, {chain5, {{1, 0, 2, 0}, star4}}), true},
        {"a slow line and a star of five", chip_of(line, {{chain5.like, chain5.couplers, slow}, {{1, 0, 2, 0, 2}, star5}}), false},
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

int cli(const std::string& args, std::string* err, std::string* out = nullptr) {
    const std::string errpath = qe_test::tmp_path("cli_err.txt");
    const std::string outpath = qe_test::tmp_path("cli_out.txt");
    const std::string cmd = std::string("\"") + QE_CLI + "\" " + args + " >\"" + outpath + "\" 2>\"" + errpath + "\"";
    const int rc = std::system(cmd.c_str());
    auto slurp_if = [](const std::string& path, std::string* dest) {
        if (!dest) return;
        try {
            *dest = qe_test::slurp(path);
        } catch (const std::exception&) {
            dest->clear();
        }
    };
    slurp_if(errpath, err);
    slurp_if(outpath, out);
    if (rc == -1 || !WIFEXITED(rc)) return 127;
    return WEXITSTATUS(rc);
}

void test_cli_guards() {
    std::string err, out;
    CHECK(cli("", &err, &out) == 2);
    CHECKF(qe_test::contains(err, "usage:"), "usage text '%s'", err.c_str());
    CHECK(cli("--help", &err, &out) == 0);
    CHECKF(qe_test::contains(out, "usage:"), "help stdout '%s'", out.c_str());
    CHECK(!qe_test::contains(err, "usage:"));
    CHECK(cli("run --not-a-flag", &err) == 2);
    CHECKF(qe_test::contains(err, "unknown option"), "message '%s'", err.c_str());
    CHECK(cli("run --chip " + qe_test::tmp_path("no-such-chip.json"), &err) == 1);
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
    qpuforge::save_design(preset_design("line5"), chip);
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
    const Json j = run_report(Chip::from_design(preset_design("gen0_surface17")), opt);
    CHECK(j["benchmarks"].has("memory"));
    CHECK(!j["benchmarks"].has("ghz") && !j["benchmarks"].has("rb1q"));
    const Json& pts = j["benchmarks"]["memory"]["points"];
    CHECK(pts.size() == 2);
    CHECK(pts[0]["rounds"].num() == 1 && pts[1]["rounds"].num() == 3);
    CHECK(pts[0]["p_logical"].num() >= 0 && pts[0]["sem"].num() > 0);
    // Each point is an estimate only if it contains logical errors: without one, qpuforge states P_L = 0 with its floor
    // for the standard error (1e-6 / sqrt(shots)), and the fit over the two points loses a point.
    const double shots = j["benchmarks"]["memory"]["shots"].num();
    CHECKF(pts[0]["p_logical"].num() > 0 && pts[1]["p_logical"].num() > 0,
           "memory benchmark with %g shots: P_L %.4g +- %.2g at 1 round and %.4g +- %.2g at 3 rounds, a point without a logical error", shots,
           pts[0]["p_logical"].num(), pts[0]["sem"].num(), pts[1]["p_logical"].num(), pts[1]["sem"].num());
    CHECKF(pts[0]["sem"].num() < 0.1 * pts[0]["p_logical"].num() && pts[1]["sem"].num() < 0.1 * pts[1]["p_logical"].num(),
           "memory benchmark with %g shots: a standard error above a tenth of its value (%.2g of %.4g, %.2g of %.4g)", shots,
           pts[0]["sem"].num(), pts[0]["p_logical"].num(), pts[1]["sem"].num(), pts[1]["p_logical"].num());
}

void test_cli_writes_banner() {
    const std::string out = qe_test::tmp_path("report.json");
    std::string err;
    const int rc = cli("run --preset line5 --bench ghz --seed 3 --out " + out, &err);
    CHECKF(rc == 0, "cli failed: %s", err.c_str());
    const Json j = Json::parse(qe_test::slurp(out));
    CHECK(j["banner"].str() == "model-based estimate, not a measurement");
    CHECK(j["benchmarks"].has("ghz"));
    CHECK(j["sweep_Q_dielectric"].size() == 3);
    CHECK(j["sweep_Q_dielectric"][0]["provenance"].str() == "assumed");
}

} // namespace

int main() {
    test_report_structure();
    test_sweep_gen0();
    test_ghz_layouts();
    test_placeholder_sidecar();
    test_report_memory();
    test_cli_guards();
    test_cli_seed_and_files();
    test_cli_writes_banner();
    return qe_test::finish("report");
}
