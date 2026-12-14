// QE-9: report.json, the dielectric-Q sweep, and the quantumn_emulator CLI.
#include <quantumn_emulator/quantumn_emulator.hpp>

#include "qe_test.hpp"

#include <cmath>
#include <cstdlib>
#include <cstring>
#include <sstream>
#include <string>
#include <sys/wait.h>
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

    std::ostringstream dumped;
    j.dump(dumped);
    CHECK(dumped.str().find(QE_TEST_TMPDIR) == std::string::npos);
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
    opt.seed = 1;
    const Json j = run_report(Chip::from_design(preset_design("gen0_surface17")), opt);
    CHECK(j["benchmarks"].has("memory"));
    CHECK(!j["benchmarks"].has("ghz") && !j["benchmarks"].has("rb1q"));
    const Json& pts = j["benchmarks"]["memory"]["points"];
    CHECK(pts.size() == 2);
    CHECK(pts[0]["rounds"].num() == 1 && pts[1]["rounds"].num() == 3);
    CHECK(pts[0]["p_logical"].num() >= 0 && pts[0]["sem"].num() > 0);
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
    test_placeholder_sidecar();
    test_report_memory();
    test_cli_guards();
    test_cli_seed_and_files();
    test_cli_writes_banner();
    return qe_test::finish("report");
}
