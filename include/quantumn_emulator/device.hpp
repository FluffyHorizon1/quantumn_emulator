// quantumn_emulator — DeviceModel: the chip's derived device parameters (its "datasheet").
//
// A thin view over qpuforge's lumped-element device physics: DeviceModel::build() calls qpuforge::analyze() on the
// Chip's design (after its materials sidecar) and, only when DeviceModelOptions::pulse_level_cz is set,
// qpuforge::calibrate_chip_cz() for a pulse-level CZ model. qpuforge's own CLI makes that second choice differently in
// its two commands (`run` never calibrates; `qec` calibrates whenever the coupler is physical); here it is an explicit
// option, off by default and off in CI, and the parameter table records which model was used.
//
// Every number is a model-based estimate, not a measurement: it comes from qpuforge's model run on the chip's
// (assumed) inputs. parameters_json() carries that banner and a provenance block (library pins, the chip and sidecar
// content hashes, and the materials report).
//
// The table's numbers are qpuforge's values unchanged, so relations such as 1/T1 = Gamma_diel + Gamma_Purcell hold to
// rounding (1e-12) on the in-memory Json. Written to a file (qpuforge::Json::dump) each number keeps 12 significant
// digits, so the same relations hold to about 1e-11 there.
#pragma once

#include "chip.hpp"
#include "emulator.hpp"

#include <algorithm>
#include <cmath>
#include <stdexcept>
#include <string>
#include <utility>
#include <vector>

namespace quantumn_emulator {

// Carried by every output whose numbers come from the model.
inline constexpr const char* kBanner = "model-based estimate, not a measurement";

struct DeviceModelOptions {
    qpuforge::AnalyzeOptions analyze;   // forwarded to qpuforge::analyze
    bool pulse_level_cz{false};         // also run qpuforge::calibrate_chip_cz (needs a physical coupler); off in CI
    std::string cz_cache;               // calibrate_chip_cz cache file; empty: no cache
};

namespace device_detail {
// JSON has no infinity: a rate of zero (an infinite time) is written as null.
inline qpuforge::Json num(double x) { return std::isfinite(x) ? qpuforge::Json(x) : qpuforge::Json(); }
} // namespace device_detail

// Library pins and versions of this build, for provenance blocks.
inline qpuforge::Json pins_json() {
    using qpuforge::Json;
    const DependencyPins p = dependency_pins();
    Json j = Json::object();
    j.set("quantumn_emulator_version", version());
    Json a = Json::object();
    a.set("commit", p.atomforge_commit);
    a.set("version", p.atomforge_version);
    j.set("atomforge", a);
    Json q = Json::object();
    q.set("commit", p.qpuforge_commit);
    q.set("version", p.qpuforge_version);
    j.set("qpuforge", q);
    return j;
}

class DeviceModel {
public:
    static DeviceModel build(const Chip& chip, const DeviceModelOptions& opt = {}) {
        // qpuforge::analyze needs |2> for the anharmonicity, ZZ and the CZ model: fewer levels overrun its buffers.
        if (opt.analyze.levels < 3)
            throw std::invalid_argument("DeviceModel: AnalyzeOptions::levels must be at least 3 (got " + std::to_string(opt.analyze.levels) + ")");
        DeviceModel m;
        m.opt_ = opt;
        m.design_ = chip.design;
        m.chip_sha256_ = chip.chip_sha256;
        m.chip_provenance_ = chip.provenance_json();
        m.report_ = qpuforge::analyze(m.design_, opt.analyze);
        if (opt.pulse_level_cz) {
            if (!m.design_.coupler.physical)
                throw std::invalid_argument("DeviceModel: pulse_level_cz needs a chip with a physical coupler (ChipDesign::coupler.physical)");
            m.calibration_ = qpuforge::calibrate_chip_cz(m.design_, m.report_, false, opt.cz_cache);
        }
        return m;
    }

    const qpuforge::ChipReport& report() const { return report_; }            // qpuforge's full report, unchanged
    const qpuforge::ChipDesign& design() const { return design_; }            // the design the report was computed from
    const std::vector<qpuforge::CZCalibration>& cz_calibration() const { return calibration_; }   // empty unless pulse_level_cz
    const DeviceModelOptions& options() const { return opt_; }
    const std::string& chip_sha256() const { return chip_sha256_; }
    bool pulse_level_cz() const { return opt_.pulse_level_cz; }

    // The device parameter table. Times in microseconds, frequencies in GHz (couplings and ZZ in MHz / kHz as named),
    // errors as probabilities. A zero rate (infinite time) is written as null.
    qpuforge::Json parameters_json() const {
        using qpuforge::Json;
        using device_detail::num;
        const auto& D = design_;
        const auto& R = report_;
        Json j = Json::object();
        j.set("schema", "quantumn_emulator.device_parameters.v0");
        j.set("banner", kBanner);

        Json chip = Json::object();
        chip.set("name", D.name);
        chip.set("architecture", D.architecture);
        chip.set("n_qubits", int(D.qubits.size()));
        chip.set("surface_code_distance", D.surface_d);
        j.set("chip", chip);

        Json model = Json::object();
        model.set("device_physics", "qpuforge::analyze (lumped-element transmon model)");
        model.set("analyze_levels", opt_.analyze.levels);
        model.set("parasitic_g_MHz", opt_.analyze.parasitic_g_MHz);
        model.set("pulse_level_cz", opt_.pulse_level_cz);
        model.set("cz_model", opt_.pulse_level_cz ? "pulse-level calibration (qpuforge::calibrate_chip_cz)"
                                                   : "abstract CZ model of qpuforge::analyze (no pulse-level calibration)");
        j.set("model", model);

        // Chip-wide inputs the per-qubit numbers depend on (materials values after the sidecar, environment).
        Json cw = Json::object();
        cw.set("Q_dielectric", D.Q_dielectric);
        cw.set("junction_gap_ueV", D.gap_ueV);
        cw.set("T_eff_mK", D.T_eff_mK);
        cw.set("flux_noise_uPhi0", D.flux_noise_uPhi0);
        cw.set("charge_noise_e", D.charge_noise_e);
        cw.set("Tphi_other_us", D.Tphi_other_us);
        j.set("chip_wide", cw);

        Json qs = Json::array();
        if (R.q.size() != D.qubits.size())
            throw std::logic_error("DeviceModel: analyze() returned " + std::to_string(R.q.size()) +
                                   " qubits for a design of " + std::to_string(D.qubits.size()));
        for (std::size_t i = 0; i < R.q.size(); ++i) {
            const auto& q = R.q[i];
            Json o = Json::object();
            o.set("id", q.id);
            o.set("role", D.qubits[i].role);
            o.set("f01_GHz", q.f01);
            o.set("f01_dressed_GHz", q.f01_dressed);
            o.set("anharmonicity_GHz", q.alpha);
            o.set("EJ_GHz", q.EJ);
            o.set("EC_GHz", q.EC);
            o.set("EJ_over_EC", q.EJ_EC);
            o.set("T1_us", num(q.T1_us));
            o.set("T1_dielectric_us", num(q.T1_diel_us));
            o.set("T1_purcell_us", num(q.T1_purcell_us));
            o.set("Tphi_us", num(q.Tphi_us));
            o.set("Tphi_flux_us", num(q.Tphi_flux_us));
            o.set("Tphi_charge_us", num(q.Tphi_charge_us));
            o.set("Tphi_photon_us", num(q.Tphi_photon_us));
            o.set("T2_us", num(q.T2_us));
            o.set("p_thermal", q.p_thermal);
            o.set("readout_error_0to1", q.ro_err_0to1);
            o.set("readout_error_1to0", q.ro_err_1to0);
            o.set("error_1q", q.err_1q);
            qs.push(o);
        }
        j.set("qubits", qs);

        Json ps = Json::array();
        for (const auto& p : R.pairs) {
            Json o = Json::object();
            o.set("a", p.a);
            o.set("b", p.b);
            o.set("designed", p.designed);
            o.set("g_MHz", p.g_MHz);
            o.set("detuning_MHz", p.delta_MHz);
            o.set("zz_static_kHz", p.zz_kHz);
            o.set("zz_idle_kHz", p.zz_idle_kHz);
            o.set("t_cz_ns", p.designed ? Json(p.t_cz_ns) : Json());   // CZ fields only for pairs with a coupler
            o.set("error_2q", p.designed ? Json(p.err_2q) : Json());
            o.set("cz_calibrated", p.cz_calibrated);
            o.set("flags", p.flags);
            ps.push(o);
        }
        j.set("pairs", ps);

        Json s = Json::object();
        s.set("mean_error_1q", R.mean_err_1q);
        s.set("mean_error_2q", R.mean_err_2q);
        s.set("mean_T1_us", num(R.mean_T1_us));
        s.set("mean_T2_us", num(R.mean_T2_us));
        // Taken from the pairs: calibrate_chip_cz rewrites each pair's idle ZZ but not ChipReport::max_abs_zz_kHz.
        double max_zz = 0;
        for (const auto& p : R.pairs) max_zz = std::max(max_zz, std::abs(p.zz_idle_kHz));
        s.set("max_abs_zz_idle_kHz", max_zz);
        s.set("n_collisions", R.n_collisions);
        j.set("summary", s);

        Json w = Json::array();
        for (const auto& msg : R.warnings) w.push(msg);
        j.set("warnings", w);

        Json prov = pins_json();
        prov.set("chip", chip_provenance_);
        j.set("provenance", prov);
        return j;
    }

private:
    DeviceModel() = default;   // only build() makes one
    DeviceModelOptions opt_;
    qpuforge::ChipDesign design_;
    std::string chip_sha256_;
    qpuforge::Json chip_provenance_;
    qpuforge::ChipReport report_;
    std::vector<qpuforge::CZCalibration> calibration_;
};

} // namespace quantumn_emulator
