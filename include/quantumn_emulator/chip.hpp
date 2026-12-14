// quantumn_emulator — Chip: a qpuforge chip design plus an optional forge.materials.v0 sidecar, with provenance.
//
// The materials -> device link is explicit and auditable: the sidecar is read and applied by qpuforge
// (materials_from_json / apply_materials), never by code here, and the Chip keeps
//   * the design after the sidecar was applied,
//   * the sidecar itself and qpuforge's per-quantity report (applied / skipped, before / after, note),
//   * qpuforge's own provenance block for the applied sidecar (qpuforge::materials_source_json: producer, system,
//     every quantity with its provenance tag and reference),
//   * the sha256 of the chip file and of the sidecar file (the bytes as read),
//   * where each materials value in use comes from (the sidecar with its tag, the chip file, or qpuforge's default
//     when the chip file does not give one).
// A sidecar whose values are all null placeholders (what atomforge writes today) changes nothing: 0 applied.
// The emulator never invents a materials number. Errors throw before the design is touched.
//
// Files are read once: the bytes that are hashed are the bytes that are parsed (by qpuforge::design_from_json and
// qpuforge::materials_from_json, the parsers behind qpuforge::load_design and qpuforge::load_materials). Sources are
// recorded by base name only, so no directory (which may name a user or a site) reaches an output; that includes the
// sidecar paths inside a chip file's own materials_source block.
//
// The hash of an in-memory design is that of the file qpuforge::save_design writes for it on POSIX systems (on
// Windows save_design writes CRLF line ends, so that file's hash differs). It covers what design_to_json writes: 12
// significant digits per number.
#pragma once

#include <qpuforge/qpuforge.hpp>

#include <cmath>
#include <optional>
#include <set>
#include <sstream>
#include <stdexcept>
#include <string>
#include <utility>

namespace quantumn_emulator {

// How a sidecar is applied.
//   use_loss_tangent: allow Q_dielectric = 1 / loss_tangent (uniform-loss model) when the sidecar gives no Q itself.
//   require_sidecar:  refuse to build a Chip without a sidecar.
struct MaterialsPolicy {
    bool use_loss_tangent{false};
    bool require_sidecar{false};
};

namespace chip_detail {
inline std::string read_bytes(const std::string& path) { return qpuforge::materials_detail::read_file(path); }
inline std::string sha256(const std::string& bytes) { return qpuforge::materials_detail::sha256_hex(bytes); }
// The text qpuforge::save_design writes for D (design_to_json, 12 significant digits, and a final newline).
inline std::string design_file_text(const qpuforge::ChipDesign& D) {
    std::ostringstream os;
    qpuforge::design_to_json(D).dump(os);
    os << "\n";
    return os.str();
}
inline std::string base_name(const std::string& path) {
    const auto p = path.find_last_of("/\\");
    return p == std::string::npos ? path : path.substr(p + 1);
}
// A chip file's materials_source block (qpuforge `materials apply`) with every "sidecar" path, in nested "previous"
// blocks too, reduced to its base name.
inline qpuforge::Json base_name_sidecars(const qpuforge::Json& j) {
    if (!j.is_obj()) return j;
    qpuforge::Json out = qpuforge::Json::object();
    for (const auto& [k, v] : j.items()) {
        if (k == "sidecar" && v.type() == qpuforge::Json::Type::Str) out.set(k, base_name(v.str()));
        else if (k == "previous") out.set(k, base_name_sidecars(v));
        else out.set(k, v);
    }
    return out;
}
inline void require_qubits(const qpuforge::ChipDesign& D, const std::string& where) {
    if (D.qubits.empty()) throw std::runtime_error(where + ": the chip has no qubits");
}
// Checks qpuforge's apply_materials does not repeat for a sidecar built in memory (the file reader makes them).
inline void check_in_memory_sidecar(const qpuforge::MaterialsSidecar& S) {
    if (S.produced_by.tool.empty())
        throw std::runtime_error("materials sidecar: produced_by.tool is missing (a sidecar names the tool or person that wrote it)");
    std::set<std::string> names;
    for (const auto& q : S.quantities)
        if (!names.insert(q.name).second) throw std::runtime_error("materials sidecar: quantity '" + q.name + "' appears twice");
}
} // namespace chip_detail

struct Chip {
    qpuforge::ChipDesign design;                         // after the sidecar was applied
    std::optional<qpuforge::MaterialsSidecar> sidecar;   // empty: no sidecar
    qpuforge::MaterialsReport materials;                 // one line per sidecar quantity, in file order (empty without one)
    std::string chip_sha256;      // sha256 of the chip file's bytes; for an in-memory design, of the file save_design would write
    std::string sidecar_sha256;   // sha256 of the sidecar file's bytes; empty for an in-memory sidecar
    std::string chip_source;      // base name of the chip file, or "in-memory design"
    std::string sidecar_source;   // base name of the sidecar file, "in-memory sidecar", or empty
    MaterialsPolicy policy;
    qpuforge::Json sidecar_block;            // qpuforge::materials_source_json of the applied sidecar; null without one
    qpuforge::Json chip_materials_source;    // the chip file's own materials_source block (qpuforge `materials apply`); or null
    std::string Q_source, gap_source;        // where design.Q_dielectric and design.gap_ueV come from

    // Read a chip JSON file and, optionally, a forge.materials.v0 sidecar file.
    static Chip from_files(const std::string& chip_path, const std::string& sidecar_path = "", MaterialsPolicy pol = {}) {
        if (pol.require_sidecar && sidecar_path.empty())
            throw std::runtime_error("Chip: a materials sidecar is required (MaterialsPolicy::require_sidecar)");
        const std::string chip_bytes = chip_detail::read_bytes(chip_path);
        qpuforge::Json cj;
        qpuforge::ChipDesign D;
        try {
            cj = qpuforge::Json::parse(chip_bytes);
            if (!cj.is_obj() || !cj["qubits"].is_arr() || cj["qubits"].size() == 0)
                throw std::runtime_error("not a chip description (expected a JSON object with a non-empty \"qubits\" array)");
            D = qpuforge::design_from_json(cj);
        } catch (const std::exception& e) {   // qpuforge's reader can also throw std::out_of_range
            throw std::runtime_error(chip_path + ": " + e.what());
        }
        // Where the materials values come from before any sidecar: the chip file, or qpuforge's default when the chip
        // file does not give a number (design_from_json fills it in silently).
        const qpuforge::Json& m = cj["materials"];
        const bool file_sets = cj.has("materials_source");
        const std::string from_file = file_sets ? "chip file (its materials_source block names an earlier sidecar)" : "chip file";
        const std::string q_src = m["Q_dielectric"].type() == qpuforge::Json::Type::Num ? from_file : "qpuforge default (not given in the chip file)";
        const std::string g_src = m["junction_gap_ueV"].type() == qpuforge::Json::Type::Num ? from_file : "qpuforge default (not given in the chip file)";
        Chip c = sidecar_path.empty() ? build(std::move(D), nullptr, "", "", pol, q_src, g_src)
                                      : build_with_file(std::move(D), sidecar_path, pol, q_src, g_src);
        c.chip_sha256 = chip_detail::sha256(chip_bytes);
        c.chip_source = chip_detail::base_name(chip_path);
        if (file_sets) c.chip_materials_source = chip_detail::base_name_sidecars(cj["materials_source"]);
        return c;
    }

    // An in-memory design (generated chip or preset) and, optionally, an in-memory sidecar.
    static Chip from_design(qpuforge::ChipDesign D, const qpuforge::MaterialsSidecar* S = nullptr, MaterialsPolicy pol = {}) {
        if (pol.require_sidecar && !S) throw std::runtime_error("Chip: a materials sidecar is required (MaterialsPolicy::require_sidecar)");
        if (S) chip_detail::check_in_memory_sidecar(*S);
        return build(std::move(D), S, "in-memory sidecar", "", pol, "chip design (in memory)", "chip design (in memory)");
    }

    // An in-memory design and a sidecar file.
    static Chip from_design_and_sidecar_file(qpuforge::ChipDesign D, const std::string& sidecar_path, MaterialsPolicy pol = {}) {
        return build_with_file(std::move(D), sidecar_path, pol, "chip design (in memory)", "chip design (in memory)");
    }

    // Provenance block: sources and hashes, qpuforge's block for the applied sidecar, and the source of each value in use.
    qpuforge::Json provenance_json() const {
        using qpuforge::Json;
        Json j = Json::object();
        j.set("chip_source", chip_source);
        j.set("chip_sha256", chip_sha256);
        j.set("sidecar_source", sidecar ? Json(sidecar_source) : Json());
        j.set("sidecar_sha256", sidecar && !sidecar_sha256.empty() ? Json(sidecar_sha256) : Json());
        j.set("use_loss_tangent", policy.use_loss_tangent);
        Json m = Json::object();
        m.set("summary", std::to_string(materials.applied()) + " applied, " + std::to_string(materials.skipped()) + " skipped");
        m.set("applied", materials.applied());
        m.set("skipped", materials.skipped());
        m.set("sidecar", sidecar_block);
        j.set("materials", m);
        Json used = Json::object();   // the values the device model uses, each with its source
        auto entry = [](double v, const std::string& src) {
            Json e = Json::object();
            e.set("value", v);
            e.set("source", src);
            return e;
        };
        used.set("Q_dielectric", entry(design.Q_dielectric, Q_source));
        used.set("junction_gap_ueV", entry(design.gap_ueV, gap_source));
        j.set("materials_in_use", used);
        j.set("chip_file_materials_source", chip_materials_source);
        return j;
    }

private:
    static Chip build_with_file(qpuforge::ChipDesign D, const std::string& sidecar_path, MaterialsPolicy pol, const std::string& q_src,
                                const std::string& g_src) {
        const std::string bytes = chip_detail::read_bytes(sidecar_path);
        qpuforge::MaterialsSidecar S;
        try {
            S = qpuforge::materials_from_json(qpuforge::Json::parse(bytes));
        } catch (const std::exception& e) {
            throw std::runtime_error(sidecar_path + ": " + e.what());
        }
        Chip c = build(std::move(D), &S, chip_detail::base_name(sidecar_path), bytes, pol, q_src, g_src);
        c.sidecar_sha256 = chip_detail::sha256(bytes);
        return c;
    }

    static Chip build(qpuforge::ChipDesign D, const qpuforge::MaterialsSidecar* S, const std::string& sidecar_name, const std::string& sidecar_bytes,
                      MaterialsPolicy pol, std::string q_src, std::string g_src) {
        chip_detail::require_qubits(D, "Chip");
        Chip c;
        c.policy = pol;
        c.chip_sha256 = chip_detail::sha256(chip_detail::design_file_text(D));
        c.chip_source = "in-memory design";
        if (S) {
            // A quantity tagged placeholder by its status or its provenance is a placeholder whether or not its flag is
            // set: qpuforge's file reader sets the flag from the tags, but its checks (and apply_materials) test only
            // the flag, which a sidecar built in memory may leave unset. With the flag set, qpuforge refuses a
            // placeholder that carries a number and never applies one.
            qpuforge::MaterialsSidecar Sn = *S;
            for (auto& q : Sn.quantities) q.placeholder = q.placeholder || q.status == "placeholder" || q.provenance == "placeholder";
            qpuforge::MaterialsApplyOptions opt;
            opt.use_loss_tangent = pol.use_loss_tangent;
            // apply_materials checks every quantity before it writes D, and leaves D unchanged when it throws.
            c.materials = qpuforge::apply_materials(Sn, D, opt);
            c.sidecar = Sn;
            c.sidecar_source = sidecar_name;
            c.sidecar_block = qpuforge::materials_source_json(Sn, c.materials, sidecar_name, sidecar_bytes, pol.use_loss_tangent);
            if (sidecar_bytes.empty()) c.sidecar_block.set("sidecar_sha256", qpuforge::Json());   // no file: no file hash
            // apply_materials writes one report line per quantity, in order.
            for (std::size_t i = 0; i < c.materials.lines.size() && i < Sn.quantities.size(); ++i) {
                const auto& l = c.materials.lines[i];
                if (!l.applied) continue;
                const auto& q = Sn.quantities[i];
                std::string src = "sidecar: " + q.name + ", provenance " + q.provenance;
                if (!q.reference.empty()) src += " (" + q.reference + ")";
                if (q.name == "loss_tangent") src += "; Q_dielectric = 1 / loss_tangent (uniform-loss model, opted in)";
                // Key on the field the line writes. A future quantity must not be recorded as the source of Q or the gap.
                if (l.field == "materials.junction_gap_ueV") g_src = src;
                else if (l.field == "materials.Q_dielectric") q_src = src;
            }
        }
        c.Q_source = std::move(q_src);
        c.gap_source = std::move(g_src);
        c.design = std::move(D);
        return c;
    }
};

} // namespace quantumn_emulator
