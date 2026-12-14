// QE-4: DeviceModel and the device parameter table.
//
//   test_device                      the default (fast) checks
//   test_device slow                 pulse-level CZ calibration on a chip with a physical coupler (label "slow")
//   test_device write-golden <path>  regenerate tests/data/golden-device-line3.json (review the diff before committing)
#include <quantumn_emulator/quantumn_emulator.hpp>
#include <quantumn_emulator/device.hpp>

#include "qe_test.hpp"

#include <cstring>
#include <sstream>
#include <vector>

using namespace quantumn_emulator;
using qpuforge::Json;

namespace {

qpuforge::ChipDesign generated(const std::string& architecture) {
    qpuforge::GenSpec s;
    s.topology = "line";
    s.rows = 1;
    s.cols = 3;
    s.architecture = architecture;
    return qpuforge::generate(s);
}
qpuforge::ChipDesign line3() {   // the generated 3-qubit line chip the golden values belong to
    static const qpuforge::ChipDesign D = generated("fixed-coupling-cz");
    return D;
}

const char* kGolden = "golden-device-line3.json";

std::vector<std::string> keys_of(const Json& o) {
    std::vector<std::string> k;
    for (const auto& kv : o.items()) k.push_back(kv.first);
    return k;
}
std::string join(const std::vector<std::string>& v) {
    std::string s;
    for (const auto& x : v) s += (s.empty() ? "" : ",") + x;
    return s;
}
void check_keys(const Json& o, const std::vector<std::string>& expected, const char* where) {
    CHECKF(o.is_obj(), "%s is not an object", where);
    const auto got = keys_of(o);
    CHECKF(got == expected, "%s keys\n   got      %s\n   expected %s", where, join(got).c_str(), join(expected).c_str());
}

// A null time is an infinite time: rate 0.
double rate_per_s(const Json& t_us) { return t_us.is_null() ? 0.0 : 1e6 / t_us.num(); }

// ------------------------------------------------------------------------------------ reconstruction from the table
// Gamma_diel = 2 pi f / Q, 1/T1 = Gamma_diel + Gamma_Purcell, 1/T2 = 1/(2 T1) + 1/T_phi, and 1/T_phi = the sum of its
// parts, rebuilt from the table's own numbers. tol is 1e-12 on the in-memory table (the issue's tolerance).
void check_reconstruction(const Json& table, const char* label, double tol = 1e-12) {
    const double Q = table["chip_wide"]["Q_dielectric"].num();
    const double Tphi_other_us = table["chip_wide"]["Tphi_other_us"].num();
    CHECK(table["qubits"].size() > 0);
    for (std::size_t i = 0; i < table["qubits"].size(); ++i) {
        const Json& q = table["qubits"][i];
        const double f_Hz = q["f01_GHz"].num() * 1e9;
        const double G_diel = rate_per_s(q["T1_dielectric_us"]);
        const double G_purcell = rate_per_s(q["T1_purcell_us"]);
        const double G1 = rate_per_s(q["T1_us"]);
        const double Gphi = rate_per_s(q["Tphi_us"]);
        const double G2 = rate_per_s(q["T2_us"]);
        // Every rate is finite and the T1 and T2 terms are present, so no relation below can pass vacuously.
        for (double r : {G_diel, G_purcell, G1, Gphi, G2}) CHECKF(std::isfinite(r), "%s q%zu: a rate is not finite", label, i);
        CHECKF(G_diel > 0 && G_purcell > 0 && G1 > 0 && G2 > 0 && Gphi > 0, "%s q%zu: a rate that must be present is zero", label, i);
        // Gamma_diel = 2 pi f / Q_dielectric
        CHECKF(qe_test::rel_close(G_diel, 2 * qpuforge::PI * f_Hz / Q, tol), "%s q%zu: Gamma_diel %.17g vs 2 pi f / Q %.17g (rel %.3g)",
               label, i, G_diel, 2 * qpuforge::PI * f_Hz / Q, qe_test::rel_diff(G_diel, 2 * qpuforge::PI * f_Hz / Q));
        // 1/T1 = Gamma_diel + Gamma_Purcell
        CHECKF(qe_test::rel_close(G1, G_diel + G_purcell, tol), "%s q%zu: 1/T1 %.17g vs %.17g (rel %.3g)", label, i, G1, G_diel + G_purcell,
               qe_test::rel_diff(G1, G_diel + G_purcell));
        // 1/T2 = 1/(2 T1) + 1/T_phi
        CHECKF(qe_test::rel_close(G2, 0.5 * G1 + Gphi, tol), "%s q%zu: 1/T2 %.17g vs %.17g (rel %.3g)", label, i, G2, 0.5 * G1 + Gphi,
               qe_test::rel_diff(G2, 0.5 * G1 + Gphi));
        // The dephasing parts add up to 1/T_phi (flux, charge, photon, and the chip's Tphi_other).
        const double parts = rate_per_s(q["Tphi_flux_us"]) + rate_per_s(q["Tphi_charge_us"]) + rate_per_s(q["Tphi_photon_us"]) +
                             1e6 / Tphi_other_us;
        CHECKF(qe_test::rel_close(Gphi, parts, tol), "%s q%zu: 1/Tphi %.17g vs sum of parts %.17g", label, i, Gphi, parts);
    }
}

// The table written to text (qpuforge::Json::dump keeps 12 significant digits) and read back: each number is off by at
// most 5e-12 relative, so a relation of three numbers holds to about 2e-11; 1e-10 leaves room for that and nothing
// more. The 1e-12 relations above are those of the in-memory table.
void check_round_trip(const Json& table, const char* label) {
    std::ostringstream os;
    table.dump(os);
    const Json back = Json::parse(os.str());
    check_reconstruction(back, label, 1e-10);
}

// ------------------------------------------------------------------------------------ the table is a view of the report
// Every field equals qpuforge's report or the design exactly (an infinite time is written as null).
void check_view(const Json& t, const DeviceModel& dev) {
    const auto& R = dev.report();
    const auto& D = dev.design();
    auto time_eq = [](const Json& j, double us) { return std::isfinite(us) ? (j.type() == Json::Type::Num && j.num() == us) : j.is_null(); };
    CHECK(t["qubits"].size() == R.q.size() && R.q.size() == D.qubits.size());
    for (std::size_t i = 0; i < R.q.size(); ++i) {
        const Json& q = t["qubits"][i];
        const auto& r = R.q[i];
        CHECKF(q["id"].num() == r.id && q["role"].str() == D.qubits[i].role, "q%zu id/role", i);
        CHECKF(q["f01_GHz"].num() == r.f01 && q["f01_dressed_GHz"].num() == r.f01_dressed && q["anharmonicity_GHz"].num() == r.alpha,
               "q%zu frequencies", i);
        CHECKF(q["EJ_GHz"].num() == r.EJ && q["EC_GHz"].num() == r.EC && q["EJ_over_EC"].num() == r.EJ_EC, "q%zu energies", i);
        CHECKF(time_eq(q["T1_us"], r.T1_us) && time_eq(q["T1_dielectric_us"], r.T1_diel_us) && time_eq(q["T1_purcell_us"], r.T1_purcell_us),
               "q%zu T1 parts", i);
        CHECKF(time_eq(q["Tphi_us"], r.Tphi_us) && time_eq(q["Tphi_flux_us"], r.Tphi_flux_us) && time_eq(q["Tphi_charge_us"], r.Tphi_charge_us) &&
                   time_eq(q["Tphi_photon_us"], r.Tphi_photon_us) && time_eq(q["T2_us"], r.T2_us),
               "q%zu dephasing and T2", i);
        CHECKF(q["p_thermal"].num() == r.p_thermal && q["readout_error_0to1"].num() == r.ro_err_0to1 &&
                   q["readout_error_1to0"].num() == r.ro_err_1to0 && q["error_1q"].num() == r.err_1q,
               "q%zu errors", i);
    }
    CHECK(t["pairs"].size() == R.pairs.size());
    double max_zz = 0;
    for (std::size_t k = 0; k < R.pairs.size(); ++k) {
        const Json& p = t["pairs"][k];
        const auto& r = R.pairs[k];
        CHECKF(p["a"].num() == r.a && p["b"].num() == r.b && p["designed"].boolean() == r.designed, "pair %zu ids", k);
        CHECKF(p["g_MHz"].num() == r.g_MHz && p["detuning_MHz"].num() == r.delta_MHz && p["zz_static_kHz"].num() == r.zz_kHz &&
                   p["zz_idle_kHz"].num() == r.zz_idle_kHz,
               "pair %zu couplings", k);
        if (r.designed) CHECKF(p["t_cz_ns"].num() == r.t_cz_ns && p["error_2q"].num() == r.err_2q, "pair %zu CZ", k);
        else CHECKF(p["t_cz_ns"].is_null() && p["error_2q"].is_null(), "pair %zu: CZ fields of an uncoupled pair", k);
        CHECKF(p["cz_calibrated"].boolean() == r.cz_calibrated && p["flags"].str() == r.flags, "pair %zu flags", k);
        max_zz = std::max(max_zz, std::abs(r.zz_idle_kHz));
    }
    const Json& s = t["summary"];
    CHECK(s["mean_error_1q"].num() == R.mean_err_1q && s["mean_error_2q"].num() == R.mean_err_2q);
    CHECK(time_eq(s["mean_T1_us"], R.mean_T1_us) && time_eq(s["mean_T2_us"], R.mean_T2_us) && s["n_collisions"].num() == R.n_collisions);
    CHECK(s["max_abs_zz_idle_kHz"].num() == max_zz);   // from the pairs (see device.hpp)
    const Json& cw = t["chip_wide"];
    CHECK(cw["Q_dielectric"].num() == D.Q_dielectric && cw["junction_gap_ueV"].num() == D.gap_ueV && cw["T_eff_mK"].num() == D.T_eff_mK);
    CHECK(cw["flux_noise_uPhi0"].num() == D.flux_noise_uPhi0 && cw["charge_noise_e"].num() == D.charge_noise_e &&
          cw["Tphi_other_us"].num() == D.Tphi_other_us);
    CHECK(t["warnings"].size() == R.warnings.size());
    for (std::size_t i = 0; i < R.warnings.size() && i < t["warnings"].size(); ++i) CHECK(t["warnings"][i].str() == R.warnings[i]);
    CHECK(t["model"]["pulse_level_cz"].boolean() == dev.pulse_level_cz());
    CHECK(t["chip"]["name"].str() == D.name && t["chip"]["n_qubits"].num() == double(D.qubits.size()));
}

// ------------------------------------------------------------------------------------ golden values
// Charge and flux dephasing are a difference of nearly equal transmon energies, so those times lose about six digits.
// On clang 22.1 with libc++ the golden comparison of Tphi_flux_us, Tphi_charge_us, Tphi_us and T2_us failed at
// relative differences from 1.5e-9 to 3.6e-5 (Ubuntu gcc and the CI clang still matched 1e-9). 1e-4 covers that
// spread. mean_T2_us is the mean of those T2 values. Every other number stays at 1e-9. -ffp-contract=off is still on.
double golden_tol(const std::string& where) {
    const auto dot = where.rfind('.');
    const std::string leaf = dot == std::string::npos ? where : where.substr(dot + 1);
    if (leaf == "Tphi_us" || leaf == "Tphi_flux_us" || leaf == "Tphi_charge_us" || leaf == "T2_us" || leaf == "mean_T2_us")
        return 1e-4;
    return 1e-9;
}

// Every numeric leaf of `golden` must match `actual` to golden_tol (numbers, not text); every other leaf exactly.
void compare_golden(const Json& golden, const Json& actual, const std::string& where, int& n_numbers) {
    if (golden.type() == Json::Type::Num) {
        CHECKF(actual.type() == Json::Type::Num, "%s: not a number", where.c_str());
        if (actual.type() != Json::Type::Num) return;
        ++n_numbers;
        const double g = golden.num(), a = actual.num();
        const double tol = golden_tol(where);
        CHECKF(std::isfinite(a), "%s: not finite", where.c_str());
        CHECKF(qe_test::rel_close(a, g, tol), "%s: %.15g vs golden %.15g (rel %.3g, tol %.0e)", where.c_str(), a, g,
               qe_test::rel_diff(a, g), tol);
        return;
    }
    CHECKF(golden.type() == actual.type(), "%s: type differs from golden", where.c_str());
    if (golden.type() != actual.type()) return;
    switch (golden.type()) {
    case Json::Type::Null: return;
    case Json::Type::Bool: CHECKF(golden.boolean() == actual.boolean(), "%s", where.c_str()); return;
    case Json::Type::Str: CHECKF(golden.str() == actual.str(), "%s: '%s' vs golden '%s'", where.c_str(), actual.str().c_str(), golden.str().c_str()); return;
    case Json::Type::Arr:
        CHECKF(golden.size() == actual.size(), "%s: %zu entries vs golden %zu", where.c_str(), actual.size(), golden.size());
        for (std::size_t i = 0; i < golden.size() && i < actual.size(); ++i)
            compare_golden(golden[i], actual[i], where + "[" + std::to_string(i) + "]", n_numbers);
        return;
    case Json::Type::Obj:
        CHECKF(keys_of(golden) == keys_of(actual), "%s: keys differ from golden", where.c_str());
        for (const auto& [k, v] : golden.items())
            if (actual.has(k)) compare_golden(v, actual[k], where + "." + k, n_numbers);
        return;
    default: return;
    }
}

// The part of the table that is pinned by the golden file: the physics, not the provenance (which names the pins).
Json golden_subset(const Json& table) {
    Json g = Json::object();
    g.set("note", "Golden device parameters of qpuforge::generate({topology: line, rows: 1, cols: 3}), no sidecar, "
                  "default DeviceModelOptions. Written by `test_device write-golden`; model-based estimate, not a measurement.");
    for (const char* k : {"chip", "model", "chip_wide", "qubits", "pairs", "summary"}) g.set(k, table[k]);
    return g;
}

void test_golden(const Json& table) {
    const Json golden = Json::parse(qe_test::slurp(qe_test::data_path(kGolden)));
    int n = 0;
    for (const char* k : {"chip", "model", "chip_wide", "qubits", "pairs", "summary"}) {
        CHECKF(golden.has(k), "golden has no '%s'", k);
        compare_golden(golden[k], table[k], k, n);
    }
    CHECKF(n >= 90, "only %d golden numbers compared", n);
    // Anchors that do not come from the golden file: inverse design hits its targets (generate()'s line pattern:
    // f_hi 5.4 / f_lo 4.8 GHz with a -/+30 MHz stagger, anharmonicity -0.22 GHz, coupling 12 MHz). It iterates to a
    // residual of about 5e-9 GHz; 1e-6 GHz (1 kHz) is far above that and far below the 0.2-0.5 MHz between the bare
    // f01 and the dressed one, so the bare frequency is the one checked.
    const double target[3] = {5.37, 4.77, 5.43};
    for (int i = 0; i < 3; ++i) {
        const Json& q = table["qubits"][std::size_t(i)];
        CHECKF(std::abs(q["f01_GHz"].num() - target[i]) < 1e-6, "q%d f01 %.9f vs target %.2f", i, q["f01_GHz"].num(), target[i]);
        CHECKF(std::abs(q["f01_dressed_GHz"].num() - target[i]) > 1e-4, "q%d: dressed f01 equals the bare target", i);
        CHECKF(std::abs(q["anharmonicity_GHz"].num() + 0.22) < 1e-6, "q%d alpha %.9f", i, q["anharmonicity_GHz"].num());
    }
    for (std::size_t k = 0; k < table["pairs"].size(); ++k) {
        const Json& p = table["pairs"][k];
        if (p["designed"].boolean()) CHECKF(std::abs(p["g_MHz"].num() - 12.0) < 1e-3, "pair %zu g %.6f MHz", k, p["g_MHz"].num());
    }
}

// ------------------------------------------------------------------------------------ key set
void test_key_set(const Json& t) {
    check_keys(t, {"schema", "banner", "chip", "model", "chip_wide", "qubits", "pairs", "summary", "warnings", "provenance"}, "table");
    check_keys(t["chip"], {"name", "architecture", "n_qubits", "surface_code_distance"}, "chip");
    check_keys(t["model"], {"device_physics", "analyze_levels", "parasitic_g_MHz", "pulse_level_cz", "cz_model"}, "model");
    check_keys(t["chip_wide"], {"Q_dielectric", "junction_gap_ueV", "T_eff_mK", "flux_noise_uPhi0", "charge_noise_e", "Tphi_other_us"},
               "chip_wide");
    CHECK(t["qubits"].size() > 0);
    for (std::size_t i = 0; i < t["qubits"].size(); ++i)
        check_keys(t["qubits"][i],
                   {"id", "role", "f01_GHz", "f01_dressed_GHz", "anharmonicity_GHz", "EJ_GHz", "EC_GHz", "EJ_over_EC", "T1_us",
                    "T1_dielectric_us", "T1_purcell_us", "Tphi_us", "Tphi_flux_us", "Tphi_charge_us", "Tphi_photon_us", "T2_us",
                    "p_thermal", "readout_error_0to1", "readout_error_1to0", "error_1q"},
                   "qubit");
    CHECK(t["pairs"].size() >= 2);
    for (std::size_t i = 0; i < t["pairs"].size(); ++i)
        check_keys(t["pairs"][i],
                   {"a", "b", "designed", "g_MHz", "detuning_MHz", "zz_static_kHz", "zz_idle_kHz", "t_cz_ns", "error_2q",
                    "cz_calibrated", "flags"},
                   "pair");
    check_keys(t["summary"], {"mean_error_1q", "mean_error_2q", "mean_T1_us", "mean_T2_us", "max_abs_zz_idle_kHz", "n_collisions"},
               "summary");
    check_keys(t["provenance"], {"quantumn_emulator_version", "atomforge", "qpuforge", "chip"}, "provenance");
    check_keys(t["provenance"]["atomforge"], {"commit", "version"}, "provenance.atomforge");
    check_keys(t["provenance"]["qpuforge"], {"commit", "version"}, "provenance.qpuforge");
    check_keys(t["provenance"]["chip"],
               {"chip_source", "chip_sha256", "sidecar_source", "sidecar_sha256", "use_loss_tangent", "materials", "materials_in_use",
                "chip_file_materials_source"},
               "provenance.chip");
    check_keys(t["provenance"]["chip"]["materials"], {"summary", "applied", "skipped", "sidecar"}, "provenance.chip.materials");
    check_keys(t["provenance"]["chip"]["materials_in_use"], {"Q_dielectric", "junction_gap_ueV"}, "provenance.chip.materials_in_use");
}

// ------------------------------------------------------------------------------------ banner and provenance
void test_banner_and_provenance(const Chip& chip, const DeviceModel& dev, const Json& t) {
    CHECK(t["banner"].str() == "model-based estimate, not a measurement");
    CHECK(t["schema"].str() == "quantumn_emulator.device_parameters.v0");
    const auto pins = dependency_pins();
    CHECK(t["provenance"]["atomforge"]["commit"].str() == pins.atomforge_commit);
    CHECK(t["provenance"]["atomforge"]["version"].str() == pins.atomforge_version);
    CHECK(t["provenance"]["qpuforge"]["commit"].str() == pins.qpuforge_commit);
    CHECK(t["provenance"]["qpuforge"]["version"].str() == pins.qpuforge_version);
    CHECK(t["provenance"]["quantumn_emulator_version"].str() == version());
    CHECK(t["provenance"]["chip"]["chip_sha256"].str() == chip.chip_sha256);
    CHECK(dev.chip_sha256() == chip.chip_sha256);
    int designed = 0;
    for (const auto& p : dev.report().pairs) designed += p.designed ? 1 : 0;
    CHECK(designed == 2);
    CHECK(!t["model"]["pulse_level_cz"].boolean() && dev.cz_calibration().empty());
}

// ------------------------------------------------------------------------------------ variants of the chip
void test_variants(const Json& base_table) {
    // No flux or charge noise: those dephasing times are infinite and written as null; the relations still hold.
    {
        qpuforge::ChipDesign D = line3();
        D.flux_noise_uPhi0 = 0;
        D.charge_noise_e = 0;
        const Chip chip = Chip::from_design(D);
        const DeviceModel dev = DeviceModel::build(chip);
        const Json t = dev.parameters_json();
        for (std::size_t i = 0; i < t["qubits"].size(); ++i) {
            CHECKF(t["qubits"][i]["Tphi_flux_us"].is_null() && t["qubits"][i]["Tphi_charge_us"].is_null(), "q%zu: zero noise not null", i);
            CHECK(!t["qubits"][i]["Tphi_us"].is_null() && !t["qubits"][i]["T2_us"].is_null());
        }
        check_reconstruction(t, "line3 without flux and charge noise");
        check_view(t, dev);
    }
    // A physical coupler with the default options: no pulse-level calibration (qpuforge's `qec` would calibrate here).
    {
        qpuforge::ChipDesign D = line3();
        D.coupler.physical = true;
        const DeviceModel dev = DeviceModel::build(Chip::from_design(D));
        CHECK(dev.cz_calibration().empty());
        for (const auto& p : dev.report().pairs) CHECK(!p.cz_calibrated);
        CHECK(!dev.parameters_json()["model"]["pulse_level_cz"].boolean());
    }
    // A tunable coupler: the idle ZZ of a coupled pair is the coupler's residual, not the static ZZ.
    {
        const Chip chip = Chip::from_design(generated("tunable-coupler-cz"));
        const DeviceModel dev = DeviceModel::build(chip);
        const Json t = dev.parameters_json();
        int differ = 0;
        for (std::size_t k = 0; k < t["pairs"].size(); ++k)
            if (t["pairs"][k]["designed"].boolean()) differ += t["pairs"][k]["zz_idle_kHz"].num() != t["pairs"][k]["zz_static_kHz"].num();
        CHECK(differ == 2);
        CHECK(t["summary"]["max_abs_zz_idle_kHz"].num() < std::abs(base_table["summary"]["max_abs_zz_idle_kHz"].num()));
        check_view(t, dev);
        check_reconstruction(t, "tunable-coupler line3");
    }
    // A readout resonator 0.5 GHz above qubit 0: qpuforge warns, and the warning reaches the table.
    {
        qpuforge::ChipDesign D = line3();
        D.qubits[0].ro.f_GHz = 5.87;
        const DeviceModel dev = DeviceModel::build(Chip::from_design(D));
        const Json t = dev.parameters_json();
        CHECK(t["warnings"].size() >= 1 && !dev.report().warnings.empty());
        bool found = false;
        for (std::size_t i = 0; i < t["warnings"].size(); ++i) found = found || qe_test::contains(t["warnings"][i].str(), "readout resonator");
        CHECK(found);
        check_view(t, dev);
    }
    // A sidecar file: the table carries its hash.
    {
        const Chip chip = Chip::from_design_and_sidecar_file(line3(), qe_test::data_path("materials-values.json"));
        const Json t = DeviceModel::build(chip).parameters_json();
        CHECK(!chip.sidecar_sha256.empty());
        CHECK(t["provenance"]["chip"]["sidecar_sha256"].str() == chip.sidecar_sha256);
        CHECK(t["provenance"]["chip"]["sidecar_source"].str() == "materials-values.json");
    }
}

// ------------------------------------------------------------------------------------ options
void test_options() {
    // pulse_level_cz is explicit and refuses a chip without a physical coupler.
    DeviceModelOptions o;
    o.pulse_level_cz = true;
    std::string msg;
    CHECK(qe_test::throws([&] { (void)DeviceModel::build(Chip::from_design(line3()), o); }, &msg));
    CHECK(qe_test::contains(msg, "physical coupler"));
    // Fewer than 3 transmon levels would overrun qpuforge's buffers: refused.
    for (int levels : {0, 1, 2}) {
        DeviceModelOptions bad;
        bad.analyze.levels = levels;
        CHECK(qe_test::throws([&] { (void)DeviceModel::build(Chip::from_design(line3()), bad); }, &msg));
        CHECK(qe_test::contains(msg, "levels"));
    }
    // AnalyzeOptions are forwarded: a parasitic threshold above every coupling keeps only the designed pairs.
    DeviceModelOptions few;
    few.analyze.parasitic_g_MHz = 1e9;
    const DeviceModel d = DeviceModel::build(Chip::from_design(line3()), few);
    CHECK(d.report().pairs.size() == 2);
    for (const auto& p : d.report().pairs) CHECK(p.designed);
    CHECK(d.parameters_json()["model"]["parasitic_g_MHz"].num() == 1e9);
    DeviceModelOptions lv;
    lv.analyze.levels = 4;
    CHECK(DeviceModel::build(Chip::from_design(line3()), lv).parameters_json()["model"]["analyze_levels"].num() == 4);
}

// ------------------------------------------------------------------------------------ slow: pulse-level CZ
void test_pulse_level_cz() {
    qpuforge::ChipDesign D = line3();
    D.coupler.physical = true;
    const Chip chip = Chip::from_design(D);
    DeviceModelOptions o;
    o.pulse_level_cz = true;
    const DeviceModel dev = DeviceModel::build(chip, o);
    const Json t = dev.parameters_json();
    CHECK(dev.cz_calibration().size() == 2);
    CHECK(t["model"]["pulse_level_cz"].boolean());
    for (const auto& c : dev.cz_calibration()) {
        bool seen = false;
        for (std::size_t k = 0; k < t["pairs"].size(); ++k) {
            const Json& p = t["pairs"][k];
            if (p["a"].num() == c.a && p["b"].num() == c.b) {
                seen = true;
                CHECK(p["cz_calibrated"].boolean() && p["t_cz_ns"].num() == c.t_cz_ns);
            }
        }
        CHECK(seen);
    }
    check_view(t, dev);   // includes the summary's maximum idle ZZ, taken from the calibrated pairs
    std::printf("pulse-level CZ: max |idle ZZ| %.3f kHz (qpuforge's ChipReport::max_abs_zz_kHz %.3f kHz)\n",
                t["summary"]["max_abs_zz_idle_kHz"].num(), dev.report().max_abs_zz_kHz);
}

} // namespace

int main(int argc, char** argv) {
    if (argc > 1 && std::strcmp(argv[1], "slow") == 0) {
        test_pulse_level_cz();
        return qe_test::finish("device (slow)");
    }
    const Chip chip = Chip::from_design(line3());
    const DeviceModel dev = DeviceModel::build(chip);
    const Json table = dev.parameters_json();
    if (argc > 2 && std::strcmp(argv[1], "write-golden") == 0) {
        std::ofstream f(argv[2]);
        golden_subset(table).dump(f);
        f << "\n";
        std::printf("wrote %s\n", argv[2]);
        return f ? 0 : 1;
    }
    check_reconstruction(table, "line3");
    check_round_trip(table, "line3, written and read back");
    test_golden(table);
    test_key_set(table);
    check_view(table, dev);
    test_banner_and_provenance(chip, dev, table);
    test_variants(table);
    test_options();

    // The same checks on the chip with the assumed sidecar (Q_dielectric 1e6, gap 190 ueV): the table follows it, and
    // E_J scales with the gap at fixed Rn.
    const qpuforge::MaterialsSidecar S = qpuforge::load_materials(qe_test::data_path("materials-values.json"));
    const Chip assumed = Chip::from_design(line3(), &S);
    const DeviceModel dev2 = DeviceModel::build(assumed);
    const Json t2 = dev2.parameters_json();
    CHECK(t2["chip_wide"]["Q_dielectric"].num() == 1e6 && t2["chip_wide"]["junction_gap_ueV"].num() == 190);
    CHECK(t2["provenance"]["chip"]["materials"]["summary"].str() == "2 applied, 1 skipped");
    check_reconstruction(t2, "line3+assumed");
    check_round_trip(t2, "line3+assumed, written and read back");
    test_key_set(t2);
    check_view(t2, dev2);
    for (std::size_t i = 0; i < 3; ++i)
        CHECK(qe_test::rel_close(t2["qubits"][i]["EJ_GHz"].num() / table["qubits"][i]["EJ_GHz"].num(), 190.0 / 180.0, 1e-12));
    return qe_test::finish("device");
}
