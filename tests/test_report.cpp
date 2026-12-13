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
    CHECK(j["benchmarks"]["rb1q"]["epc"].num() >= 0);
    CHECK(j["benchmarks"]["rb1q"]["backend"].str() == "density");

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

int cli(const std::string& args, std::string* err) {
    const std::string errpath = qe_test::tmp_path("cli_err.txt");
    const std::string cmd = std::string("\"") + QE_CLI + "\" " + args + " 2>\"" + errpath + "\"";
    const int rc = std::system(cmd.c_str());
    if (err) {
        try {
            *err = qe_test::slurp(errpath);
        } catch (const std::exception&) {
            err->clear();
        }
    }
    if (rc == -1 || !WIFEXITED(rc)) return 127;
    return WEXITSTATUS(rc);
}

void test_cli_guards() {
    std::string err;
    CHECK(cli("", &err) == 2);
    CHECKF(qe_test::contains(err, "usage:"), "usage text '%s'", err.c_str());
    CHECK(cli("run --not-a-flag", &err) == 2);
    CHECKF(qe_test::contains(err, "unknown option"), "message '%s'", err.c_str());
    CHECK(cli("run --chip " + qe_test::tmp_path("no-such-chip.json"), &err) == 1);
    CHECKF(qe_test::contains(err, "cannot open"), "message '%s'", err.c_str());
    CHECK(cli("dance", &err) == 2);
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
    test_cli_guards();
    test_cli_writes_banner();
    return qe_test::finish("report");
}
