// QE-9: report.json, the CLI and the dielectric-Q range sweep.
//
//   test_report                      the checks
//   test_report write-golden <path>  regenerate tests/data/golden-report-line5.json (review the diff before committing)
#include <quantumn_emulator/quantumn_emulator.hpp>
#include <quantumn_emulator/cli.hpp>
#include <quantumn_emulator/report.hpp>

#include "qe_test.hpp"

#include <cstdlib>
#include <cstring>
#include <regex>
#include <sstream>

using namespace quantumn_emulator;
using qpuforge::Json;

namespace {

const char* kGolden = "golden-report-line5.json";

ReportOptions line5_options() {
    ReportOptions o;
    o.preset = "line5";
    o.seed = 1234;
    return o;
}

const Json& line5_report() {   // the default report on the 5-qubit line, made once
    static const Json r = make_report(line5_options());
    return r;
}

std::string text_of(const Json& j) {
    std::ostringstream os;
    j.dump(os);
    return os.str();
}

// ----------------------------------------------------------------------------------- golden structure, SEM bands
bool is_value_sem(const Json& j) { return j.is_obj() && j.size() == 2 && j.has("value") && j.has("sem"); }
bool volatile_key(const std::string& k) {   // values that change with a pin bump, not with the physics
    return k == "commit" || k == "version" || k == "quantumn_emulator_version" || k.find("sha256") != std::string::npos;
}

void compare_report(const Json& g, const Json& a, const std::string& where, int& n_bands, int& n_exact) {
    if (is_value_sem(g)) {   // a number with its standard error: the value must lie in the stated SEM band
        CHECKF(is_value_sem(a), "%s: not a value/sem pair", where.c_str());
        if (!is_value_sem(a)) return;
        const double gv = g["value"].num(), av = a["value"].num();
        const double band = 4 * std::max(g["sem"].num(), a["sem"].num());
        CHECKF(std::abs(av - gv) <= band + 1e-12 * std::abs(gv), "%s: %.10g vs golden %.10g outside 4 SEM (%.3g)", where.c_str(), av, gv, band);
        CHECKF(a["sem"].num() >= 0 && (g["sem"].num() > 0) == (a["sem"].num() > 0), "%s: SEM %.3g vs golden %.3g", where.c_str(), a["sem"].num(),
               g["sem"].num());
        ++n_bands;
        return;
    }
    CHECKF(g.type() == a.type(), "%s: type differs from golden", where.c_str());
    if (g.type() != a.type()) return;
    switch (g.type()) {
    case Json::Type::Num:
        CHECKF(qe_test::rel_close(a.num(), g.num(), 1e-9), "%s: %.12g vs golden %.12g", where.c_str(), a.num(), g.num());
        ++n_exact;
        return;
    case Json::Type::Str: return;   // strings are compared by the callers that care (keys, banner, summaries)
    case Json::Type::Bool: CHECKF(a.boolean() == g.boolean(), "%s", where.c_str()); return;
    case Json::Type::Arr:
        CHECKF(a.size() == g.size(), "%s: %zu entries vs golden %zu", where.c_str(), a.size(), g.size());
        for (std::size_t i = 0; i < g.size() && i < a.size(); ++i) compare_report(g[i], a[i], where + "[" + std::to_string(i) + "]", n_bands, n_exact);
        return;
    case Json::Type::Obj: {
        std::vector<std::string> kg, ka;
        for (const auto& kv : g.items()) kg.push_back(kv.first);
        for (const auto& kv : a.items()) ka.push_back(kv.first);
        CHECKF(kg == ka, "%s: keys differ from golden", where.c_str());
        for (const auto& [k, v] : g.items())
            if (a.has(k) && !volatile_key(k)) compare_report(v, a[k], where + "." + k, n_bands, n_exact);
        return;
    }
    default: return;
    }
}

void test_golden_report() {
    const Json& r = line5_report();
    const Json golden = Json::parse(qe_test::slurp(qe_test::data_path(kGolden)));
    int bands = 0, exact = 0;
    compare_report(golden, r, "report", bands, exact);
    std::printf("golden report: %d values checked in their SEM bands, %d exact numbers\n", bands, exact);
    CHECK(bands >= 4 && exact >= 100);
    // The benchmark numbers carry standard errors, and the ones from sampling have a positive SEM.
    const Json& b = r["benchmarks"];
    CHECK(b["ghz"]["ghz_fidelity"]["sem"].num() > 0 && b["ghz"]["state_fidelity"]["sem"].num() > 0);
    CHECK(b["rb1q"]["epc"]["sem"].num() > 0);
    CHECK(b["memory"].is_null());   // not a surface-code chip: no memory benchmark by default
    CHECK(r["run"]["benchmarks"].size() == 2);
    for (const char* k : {"schema", "banner", "provenance", "run", "device", "noise", "benchmarks", "sweep", "assumptions"}) CHECKF(r.has(k), "no '%s'", k);
}

// ----------------------------------------------------------------------------------- banner, pins, assumptions
void test_banner_and_provenance() {
    const Json& r = line5_report();
    const std::string banner = "model-based estimate, not a measurement";
    CHECK(r["banner"].str() == banner);
    CHECK(r["device"]["banner"].str() == banner);
    const std::string text = text_of(r);
    CHECK(qe_test::contains(text, banner));
    const auto pins = dependency_pins();
    CHECK(r["provenance"]["atomforge"]["commit"].str() == pins.atomforge_commit);
    CHECK(r["provenance"]["qpuforge"]["commit"].str() == pins.qpuforge_commit);
    CHECK(qe_test::contains(text, pins.atomforge_commit) && qe_test::contains(text, pins.qpuforge_commit));
    CHECK(r["provenance"]["chip"]["chip_sha256"].str().size() == 64);
    CHECK(r["assumptions"].size() >= 5);
    CHECK(qe_test::contains(r["assumptions"][0].str(), "model-based estimate, not a measurement"));
}

// ----------------------------------------------------------------------------------- no identifiers
// The words of the docs_banner denylist (QE-2), as whole words, case-insensitive; plus anything that names the machine
// or the input directories.
void check_no_identifiers(const std::string& text, const char* label) {
    std::string lower = text;
    for (auto& c : lower) c = char(std::tolower(static_cast<unsigned char>(c)));
    const char* deny[] = {"labs?", "laborator(y|ies)", "foundr(y|ies)", "customers?", "clients?", "fabs?", "tape-?outs?",
                          "wafer[ _-]?(id|lot|map|number)s?", "lot[ _-]?(id|number)s?", "pdks?", "ndas?"};
    for (const char* w : deny) {
        const std::regex re(std::string("(^|[^a-z0-9])") + w + "($|[^a-z0-9])");
        std::smatch m;
        CHECKF(!std::regex_search(lower, m, re), "%s: denylisted word '%s' in the output", label, m.str(0).c_str());
    }
    CHECKF(!qe_test::contains(text, QE_TEST_DATA_DIR), "%s: an input directory appears in the output", label);
    CHECKF(!qe_test::contains(text, QE_TEST_TMPDIR), "%s: an output directory appears in the output", label);
    if (const char* user = std::getenv("USER"); user && std::strlen(user) >= 4)
        CHECKF(!qe_test::contains(lower, std::string(" ") + user) && !qe_test::contains(text, std::string("/") + user), "%s: the user name appears",
               label);
}

// ----------------------------------------------------------------------------------- CLI guards and placeholder sidecar
int cli(const std::vector<std::string>& args, std::string& out, std::string& err) {
    std::ostringstream o, e;
    const int rc = cli_main(args, o, e);
    out = o.str();
    err = e.str();
    return rc;
}

void test_cli() {
    std::string out, err;
    CHECK(cli({}, out, err) == 2 && qe_test::contains(err, "usage:"));
    CHECK(cli({"run", "--preset", "line5", "--frobnicate"}, out, err) == 2 && qe_test::contains(err, "unknown option '--frobnicate'"));
    CHECK(cli({"walk"}, out, err) == 2 && qe_test::contains(err, "unknown command"));
    CHECK(cli({"run"}, out, err) == 2 && qe_test::contains(err, "exactly one of --chip and --preset"));
    CHECK(cli({"run", "--chip", "a.json", "--preset", "line5"}, out, err) == 2);
    CHECK(cli({"run", "--preset", "line7"}, out, err) == 2 && qe_test::contains(err, "unknown preset"));
    CHECK(cli({"run", "--preset", "line5", "--bench", "ghz,xeb"}, out, err) == 2 && qe_test::contains(err, "unknown benchmark 'xeb'"));
    CHECK(cli({"run", "--preset", "line5", "--seed"}, out, err) == 2 && qe_test::contains(err, "--seed needs a value"));
    CHECK(cli({"run", "--preset", "line5", "--seed", "x1"}, out, err) == 2);
    CHECK(cli({"run", "--preset", "line5", "--sweep-q", "3e5,1e6,3e6"}, out, err) == 2 && qe_test::contains(err, "--sweep-reason"));
    // Missing files: a run error with a message, not a crash.
    const std::string missing = qe_test::tmp_path("no-such-chip.json");
    CHECK(cli({"run", "--chip", missing}, out, err) == 1 && qe_test::contains(err, "cannot open"));
    CHECK(cli({"run", "--preset", "line5", "--materials", qe_test::tmp_path("no-such-sidecar.json")}, out, err) == 1 &&
          qe_test::contains(err, "cannot open"));
    // memory on a chip that is not a surface code: qpuforge's refusal, as a run error.
    CHECK(cli({"run", "--preset", "line5", "--bench", "memory"}, out, err) == 1 && qe_test::contains(err, "not a surface-code layout"));

    // A placeholder-only sidecar (atomforge's output today) gives "0 applied" in the report.
    const std::string path = qe_test::tmp_path("report-placeholder.json");
    CHECK(cli({"run", "--preset", "line5", "--materials", qe_test::data_path("materials-contract-CuAu.json"), "--bench", "ghz", "--out", path}, out,
              err) == 0);
    CHECKF(qe_test::contains(err, "0 applied"), "stderr: %s", err.c_str());
    const std::string text = qe_test::slurp(path);
    const Json r = Json::parse(text);
    CHECK(r["run"]["materials_summary"].str() == "0 applied, 3 skipped");
    CHECK(r["provenance"]["chip"]["materials"]["summary"].str() == "0 applied, 3 skipped");
    CHECK(r["run"]["materials"].str() == "materials-contract-CuAu.json");   // base name only
    CHECK(r["provenance"]["chip"]["sidecar_sha256"].str() == "e3175a48838cd2247393a4cca083b6859ebab92c4f5551311cdca526b647ff26");
    CHECK(r["benchmarks"]["rb1q"].is_null() && !r["benchmarks"]["ghz"].is_null());
    CHECK(qe_test::contains(text, "model-based estimate, not a measurement"));
    check_no_identifiers(text, "placeholder report");
    // The same chip through a chip file: the file is named by its base name only.
    qpuforge::GenSpec s;
    s.topology = "line";
    s.rows = 1;
    s.cols = 3;
    const std::string chip_path = qe_test::tmp_path("report-chip.json");
    qpuforge::save_design(qpuforge::generate(s), chip_path);
    CHECK(cli({"run", "--chip", chip_path, "--materials", qe_test::data_path("materials-values.json"), "--bench", "rb1q"}, out, err) == 0);
    const Json r2 = Json::parse(out);
    CHECK(r2["run"]["chip"].str() == "report-chip.json" && r2["run"]["materials_summary"].str() == "2 applied, 1 skipped");
    check_no_identifiers(out, "chip-file report");
}

// ----------------------------------------------------------------------------------- Q sweep: monotone T1 and GHZ fidelity
void test_sweep() {
    const Chip chip = Chip::from_design(report_detail::preset_design("line5"));
    const Range range{3e5, 1e6, 3e6, "assumed spread of dielectric Q for a test chip"};
    const auto pts = sweep_Q_dielectric(chip, range);
    CHECK(pts.size() == 3);
    std::vector<double> ghz;
    for (const auto& p : pts) {
        CHECK(p.chip.materials.applied() == 1);
        CHECK(p.chip.sidecar && p.chip.sidecar->quantities[0].provenance == "assumed");
        CHECK(p.chip.provenance_json()["materials"]["sidecar"]["quantities"][0]["provenance"].str() == "assumed");
        CHECK(p.chip.provenance_json()["materials_in_use"]["Q_dielectric"]["source"].str() == "sidecar: Q_dielectric, provenance assumed");
        CHECK(p.device.parameters_json()["chip_wide"]["Q_dielectric"].num() == p.value);
        const Emulator emu(p.chip, p.device, p.noise);
        const GHZBench g = ghz_bench(emu, 5, 99);
        std::printf("Q %.0e: mean T1 %.2f us, GHZ-5 fidelity exact %.4f, sampled %.4f +- %.4f (layout %s)\n", p.value,
                    p.device.report().mean_T1_us, *g.ghz_fidelity_exact, g.ghz_fidelity, g.ghz_fidelity_sem, g.layout.c_str());
        CHECK(g.layout == "trivial" && g.n_swaps == 0);   // on a line the GHZ chain needs no SWAP
        // The sampled estimate (qpuforge::run_ghz_fidelity) agrees with the exact value within 4 SEM.
        CHECKF(std::abs(g.ghz_fidelity - *g.ghz_fidelity_exact) < 4 * g.ghz_fidelity_sem, "Q %.0e: sampled %.4f vs exact %.4f (SEM %.4f)",
               p.value, g.ghz_fidelity, *g.ghz_fidelity_exact, g.ghz_fidelity_sem);
        ghz.push_back(*g.ghz_fidelity_exact);
    }
    for (std::size_t q = 0; q < pts[0].device.report().q.size(); ++q) {
        const double a = pts[0].device.report().q[q].T1_us, b = pts[1].device.report().q[q].T1_us, c = pts[2].device.report().q[q].T1_us;
        CHECKF(a < b && b < c, "qubit %zu: T1 not monotone across the Q sweep (%.3f, %.3f, %.3f us)", q, a, b, c);
    }
    CHECKF(ghz[0] < ghz[1] && ghz[1] < ghz[2], "GHZ fidelity not monotone across the Q sweep (%.4f, %.4f, %.4f)", ghz[0], ghz[1], ghz[2]);
    // Guards: an assumed range needs ordered values and a reason; qpuforge checks the physical range of each value.
    CHECK(qe_test::throws([&] { (void)sweep_Q_dielectric(chip, Range{1e6, 3e5, 3e6, "x"}); }));
    CHECK(qe_test::throws([&] { (void)sweep_Q_dielectric(chip, Range{3e5, 1e6, 3e6, ""}); }));
    std::string msg;
    CHECK(qe_test::throws([&] { (void)sweep_Q_dielectric(chip, Range{10, 1e6, 3e6, "x"}); }, &msg));
    CHECK(qe_test::contains(msg, "out of range"));
    // In a report the sweep carries its provenance and reason.
    ReportOptions o = line5_options();
    o.benches = {"ghz"};
    o.trajectories = 100;
    o.sweep_Q = range;
    const Json r = make_report(o);
    CHECK(r["sweep"]["provenance"].str() == "assumed" && r["sweep"]["reason"].str() == range.reason);
    CHECK(r["sweep"]["points"].size() == 3);
    check_no_identifiers(text_of(r), "sweep report");
}

} // namespace

int main(int argc, char** argv) {
    if (argc > 2 && std::strcmp(argv[1], "write-golden") == 0) {
        std::ofstream f(argv[2]);
        line5_report().dump(f);
        f << "\n";
        std::printf("wrote %s\n", argv[2]);
        return f ? 0 : 1;
    }
    test_golden_report();
    test_banner_and_provenance();
    check_no_identifiers(text_of(line5_report()), "line5 report");
    test_cli();
    test_sweep();
    return qe_test::finish("report");
}
