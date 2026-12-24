// QE-3: Chip from a chip design and a forge.materials.v0 sidecar, with provenance.
//
//   test_chip          the default (fast) checks
//   test_chip slow     in-process atomforge search -> sidecar -> qpuforge reader -> Chip (label "slow")
//
// The test chip's own materials values (Q_dielectric 4.5e6, gap 172 ueV) are set on purpose to differ from
// qpuforge's ChipDesign defaults (3e6, 180) and from every number in the fixtures, so that a value invented or
// defaulted anywhere on the way shows up as a change.
#include <quantumn_emulator/quantumn_emulator.hpp>

#include "qe_test.hpp"

#include <chrono>
#include <cstring>
#include <set>

using namespace quantumn_emulator;
using qpuforge::Json;

namespace {

// Exact (bit-level for numbers) equality of two in-memory JSON trees. Stronger than comparing dumped text, which
// keeps 12 significant digits.
bool json_equal(const Json& a, const Json& b) {
    if (a.type() != b.type()) return false;
    switch (a.type()) {
    case Json::Type::Null: return true;
    case Json::Type::Bool: return a.boolean() == b.boolean();
    case Json::Type::Num: {
        const double x = a.num(), y = b.num();
        return std::memcmp(&x, &y, sizeof x) == 0;
    }
    case Json::Type::Str: return a.str() == b.str();
    case Json::Type::Arr:
        if (a.size() != b.size()) return false;
        for (std::size_t i = 0; i < a.size(); ++i)
            if (!json_equal(a[i], b[i])) return false;
        return true;
    case Json::Type::Obj: {
        const auto& ia = a.items();
        const auto& ib = b.items();
        if (ia.size() != ib.size()) return false;
        for (std::size_t i = 0; i < ia.size(); ++i)
            if (ia[i].first != ib[i].first || !json_equal(ia[i].second, ib[i].second)) return false;
        return true;
    }
    }
    return false;
}
bool same_design(const qpuforge::ChipDesign& a, const qpuforge::ChipDesign& b) {
    return json_equal(qpuforge::design_to_json(a), qpuforge::design_to_json(b));
}
std::string text_of(const qpuforge::ChipDesign& D) {
    std::ostringstream o;
    qpuforge::design_to_json(D).dump(o);
    return o.str();
}

const double kChipQ = 4.5e6, kChipGap = 172.0;   // the test chip's own values (see the header comment)

qpuforge::ChipDesign line3() {   // generated once: qpuforge's inverse design is the slow part
    static const qpuforge::ChipDesign D = [] {
        qpuforge::GenSpec s;
        s.topology = "line";
        s.rows = 1;
        s.cols = 3;
        qpuforge::ChipDesign d = qpuforge::generate(s);
        d.Q_dielectric = kChipQ;
        d.gap_ueV = kChipGap;
        return d;
    }();
    return D;
}

std::string replace_once(std::string s, const std::string& from, const std::string& to) {
    const auto p = s.find(from);
    if (p == std::string::npos) throw std::runtime_error("test: '" + from + "' not found");
    return s.replace(p, from.size(), to);
}

const std::string kPlaceholder = "materials-contract-CuAu.json";
const std::string kAssumed = "materials-values.json";
const std::string kLossTangent = "materials-loss-tangent.json";
// sha256 of the fixtures as copied from qpuforge (tests/data/SOURCES.md): an edit to a fixture fails here.
const std::string kPlaceholderSha = "e3175a48838cd2247393a4cca083b6859ebab92c4f5551311cdca526b647ff26";
const std::string kAssumedSha = "6fbd58823862a819bdf42cc3d45a6847ef8a5b94d7104fab0e84d8d7973ce77e";
const std::string kLossTangentSha = "b45e42dbc2710e2ac5e6762abe77ec51d9bc2b9bde7128ddf7edee8bc9e50336";

std::string write_chip(const std::string& name) {
    const std::string path = qe_test::tmp_path(name);
    qpuforge::save_design(line3(), path);
    return path;
}

// The chip as read from the file differs from qpuforge's defaults and from the fixture numbers.
void check_test_chip(const qpuforge::ChipDesign& before) {
    const qpuforge::ChipDesign defaults;
    CHECK(before.Q_dielectric == kChipQ && before.gap_ueV == kChipGap);
    CHECK(before.Q_dielectric != defaults.Q_dielectric && before.gap_ueV != defaults.gap_ueV);
    CHECK(before.Q_dielectric != 1e6 && before.gap_ueV != 190);   // the assumed fixture's values
}

std::vector<std::string> quantity_tags(const Json& prov) {   // provenance tag of each sidecar quantity, file order
    std::vector<std::string> tags;
    const Json& q = prov["materials"]["sidecar"]["quantities"];
    for (std::size_t i = 0; i < q.size(); ++i) tags.push_back(q[i]["provenance"].is_null() ? "null" : q[i]["provenance"].str());
    return tags;
}

// ----------------------------------------------------------------------------------------- placeholder sidecar
void test_placeholder_sidecar() {
    const std::string chip_path = write_chip("chip_placeholder.json");
    const qpuforge::ChipDesign before = qpuforge::load_design(chip_path);   // the design as read from the file
    check_test_chip(before);
    const Chip c = Chip::from_files(chip_path, qe_test::data_path(kPlaceholder));

    CHECK(c.sidecar.has_value());
    CHECKF(c.materials.applied() == 0, "applied %d", c.materials.applied());
    CHECKF(c.materials.skipped() == 3, "skipped %d", c.materials.skipped());
    CHECK(c.materials.lines.size() == 3);
    for (const auto& l : c.materials.lines) {
        CHECK(!l.applied);
        CHECK(l.before == l.after);
        CHECKF(qe_test::contains(l.note, "placeholder"), "note '%s'", l.note.c_str());
    }
    // The ChipDesign JSON is bit-identical before and after (numbers compared as exact doubles, and as text): the
    // chip's own Q and gap survive, and nothing is taken from the fixture's qpuforge_default_for_reference numbers.
    CHECK(same_design(before, c.design));
    CHECK(text_of(before) == text_of(c.design));

    // Content hashes of the bytes as read; sources by base name only.
    CHECK(c.chip_sha256 == qpuforge::materials_detail::sha256_hex(qe_test::slurp(chip_path)));
    CHECKF(c.sidecar_sha256 == kPlaceholderSha, "sidecar sha %s", c.sidecar_sha256.c_str());
    CHECK(c.chip_source == "chip_placeholder.json");
    CHECK(c.sidecar_source == kPlaceholder);

    // Provenance block: "0 applied", every quantity tagged placeholder, the values in use are the chip file's own.
    const Json p = c.provenance_json();
    CHECK(p["materials"]["summary"].str() == "0 applied, 3 skipped");
    CHECK(p["materials"]["applied"].num() == 0);
    CHECK(p["materials"]["sidecar"]["produced_by"]["tool"].str() == "atomforge");
    CHECK(p["materials"]["sidecar"]["sidecar_sha256"].str() == kPlaceholderSha);
    CHECK((quantity_tags(p) == std::vector<std::string>{"placeholder", "placeholder", "placeholder"}));
    CHECK(p["materials_in_use"]["Q_dielectric"]["value"].num() == kChipQ);
    CHECK(p["materials_in_use"]["junction_gap_ueV"]["value"].num() == kChipGap);
    CHECK(p["materials_in_use"]["Q_dielectric"]["source"].str() == "chip file");
    CHECK(p["materials_in_use"]["junction_gap_ueV"]["source"].str() == "chip file");
    CHECK(p["sidecar_sha256"].str() == kPlaceholderSha);
    CHECK(p["chip_file_materials_source"].is_null());

    // The in-memory route gives the same result.
    const qpuforge::MaterialsSidecar S = qpuforge::load_materials(qe_test::data_path(kPlaceholder));
    const qpuforge::ChipDesign D = line3();
    const Chip c2 = Chip::from_design(D, &S);
    CHECK(c2.materials.applied() == 0 && c2.materials.skipped() == 3);
    CHECK(same_design(D, c2.design));
    CHECK(c2.sidecar_sha256.empty());
    CHECK(c2.provenance_json()["sidecar_sha256"].is_null());
    CHECK(c2.provenance_json()["materials"]["sidecar"]["sidecar_sha256"].is_null());   // no file: no file hash
    CHECK(c2.provenance_json()["materials_in_use"]["Q_dielectric"]["source"].str() == "chip design (in memory)");
}

// ----------------------------------------------------------------------------------------- assumed sidecar
void test_assumed_sidecar() {
    const std::string chip_path = write_chip("chip_assumed.json");
    const qpuforge::ChipDesign before = qpuforge::load_design(chip_path);
    check_test_chip(before);
    const Chip c = Chip::from_files(chip_path, qe_test::data_path(kAssumed));
    CHECKF(c.sidecar_sha256 == kAssumedSha, "sidecar sha %s", c.sidecar_sha256.c_str());

    CHECKF(c.materials.applied() == 2, "applied %d", c.materials.applied());
    CHECKF(c.materials.skipped() == 1, "skipped %d", c.materials.skipped());
    std::set<std::string> applied;
    for (const auto& l : c.materials.lines) {
        if (l.applied) applied.insert(l.quantity);
        if (l.quantity == "Q_dielectric") {
            CHECK(l.applied && l.before == kChipQ && l.after == 1e6);
            CHECK(c.design.Q_dielectric == l.after);   // changed to the reported value
        } else if (l.quantity == "junction_gap_ueV") {
            CHECK(l.applied && l.before == kChipGap && l.after == 190);
            CHECK(c.design.gap_ueV == l.after);
        } else {
            CHECK(l.quantity == "loss_tangent" && !l.applied);
        }
    }
    CHECK((applied == std::set<std::string>{"Q_dielectric", "junction_gap_ueV"}));

    // Exactly those two fields change: restoring them gives the original design bit for bit.
    qpuforge::ChipDesign restored = c.design;
    restored.Q_dielectric = before.Q_dielectric;
    restored.gap_ueV = before.gap_ueV;
    CHECK(same_design(restored, before));
    CHECK(!same_design(c.design, before));

    // E_J scales with the gap at fixed Rn (Ambegaokar-Baratoff, qpuforge::EJ_from_Rn_GHz) to 1e-12 relative.
    const double ratio = 190.0 / kChipGap;
    const auto R0 = qpuforge::analyze(before), R1 = qpuforge::analyze(c.design);
    CHECK(R0.q.size() == 3 && R1.q.size() == 3);
    for (std::size_t i = 0; i < c.design.qubits.size(); ++i) {
        CHECK(c.design.qubits[i].Rn_kOhm == before.qubits[i].Rn_kOhm);   // fixed Rn
        const double ab = qpuforge::EJ_from_Rn_GHz(c.design.qubits[i].Rn_kOhm, c.design.gap_ueV) /
                          qpuforge::EJ_from_Rn_GHz(before.qubits[i].Rn_kOhm, before.gap_ueV);
        CHECKF(qe_test::rel_close(ab, ratio, 1e-12), "qubit %zu: EJ_from_Rn ratio %.17g vs %.17g", i, ab, ratio);
        const double an = R1.q[i].EJ / R0.q[i].EJ;   // the E_J the device model uses
        CHECKF(qe_test::rel_close(an, ratio, 1e-12), "qubit %zu: analyze EJ ratio %.17g vs %.17g", i, an, ratio);
        CHECK(R1.q[i].f01 > R0.q[i].f01);           // larger E_J, higher frequency
    }

    const Json p = c.provenance_json();
    CHECK(p["materials"]["summary"].str() == "2 applied, 1 skipped");
    CHECK((quantity_tags(p) == std::vector<std::string>{"assumed", "null", "assumed"}));   // Q, loss_tangent, gap (file order)
    CHECK(p["materials_in_use"]["Q_dielectric"]["value"].num() == 1e6);
    CHECK(p["materials_in_use"]["junction_gap_ueV"]["value"].num() == 190);
    CHECK(p["materials_in_use"]["Q_dielectric"]["source"].str() == "sidecar: Q_dielectric, provenance assumed");
    CHECK(p["materials_in_use"]["junction_gap_ueV"]["source"].str() == "sidecar: junction_gap_ueV, provenance assumed");
}

// ----------------------------------------------------------------------------------------- loss tangent policy
void test_loss_tangent_policy() {
    const std::string chip_path = write_chip("chip_losstangent.json");
    const qpuforge::ChipDesign before = qpuforge::load_design(chip_path);
    const std::string sc = qe_test::data_path(kLossTangent);
    const Chip off = Chip::from_files(chip_path, sc);   // default policy: the conversion is opt-in
    CHECK(off.sidecar_sha256 == kLossTangentSha);
    CHECK(off.materials.applied() == 0);
    CHECK(same_design(off.design, before));
    CHECK(off.provenance_json()["materials_in_use"]["Q_dielectric"]["source"].str() == "chip file");
    MaterialsPolicy pol;
    pol.use_loss_tangent = true;
    const Chip on = Chip::from_files(chip_path, sc, pol);
    CHECK(on.materials.applied() == 1);
    CHECK(on.design.Q_dielectric == 1.0 / 2.5e-7);
    CHECK(on.design.gap_ueV == kChipGap);
    const Json p = on.provenance_json();
    CHECK(p["use_loss_tangent"].boolean());
    CHECK(p["materials"]["sidecar"]["loss_tangent_opt_in"].boolean());
    CHECK(qe_test::contains(p["materials_in_use"]["Q_dielectric"]["source"].str(), "loss_tangent, provenance assumed"));
    // The policy also reaches the constructor for an in-memory design and a sidecar file.
    const Chip mem_off = Chip::from_design_and_sidecar_file(line3(), sc);
    CHECK(mem_off.materials.applied() == 0 && mem_off.design.Q_dielectric == kChipQ);
    const Chip mem_on = Chip::from_design_and_sidecar_file(line3(), sc, pol);
    CHECK(mem_on.materials.applied() == 1 && mem_on.design.Q_dielectric == 1.0 / 2.5e-7);
    CHECK(mem_on.provenance_json()["use_loss_tangent"].boolean());
}

// ----------------------------------------------------------------------------------------- malformed inputs
void expect_rejected(const std::string& chip_path, const std::string& name, const std::string& text, const std::string& what) {
    const std::string path = qe_test::tmp_path(name);
    qe_test::write_file(path, text);
    std::string msg;
    CHECKF(qe_test::throws([&] { (void)Chip::from_files(chip_path, path); }, &msg), "%s: accepted", name.c_str());
    CHECKF(qe_test::contains(msg, what), "%s: message '%s' lacks '%s'", name.c_str(), msg.c_str(), what.c_str());
    CHECKF(qe_test::contains(msg, path), "%s: message '%s' does not name the file", name.c_str(), msg.c_str());
}

void test_malformed_sidecars() {
    const std::string chip_path = write_chip("chip_malformed.json");
    const std::string assumed = qe_test::slurp(qe_test::data_path(kAssumed));
    const std::string placeholder = qe_test::slurp(qe_test::data_path(kPlaceholder));
    expect_rejected(chip_path, "bad_v1.json", replace_once(assumed, "forge.materials.v0", "forge.materials.v1"),
                    "schema must be \"forge.materials.v0\"");
    expect_rejected(chip_path, "bad_placeholder_number.json", replace_once(placeholder, "\"value\": null", "\"value\": 1000000"),
                    "a placeholder must have value null");
    expect_rejected(chip_path, "bad_range_Q.json", replace_once(assumed, "\"value\": 1000000", "\"value\": 10"), "out of range");
    expect_rejected(chip_path, "bad_range_gap.json", replace_once(assumed, "\"value\": 190", "\"value\": 5000"), "out of range");
    expect_rejected(chip_path, "bad_json.json", "{\"schema\": ", "");

    // A hand-built sidecar whose first quantity is valid and whose second is out of range: nothing is applied.
    qpuforge::MaterialsSidecar bad;
    bad.schema = "forge.materials.v0";
    bad.produced_by.tool = "test";
    qpuforge::MaterialsQuantity q;
    q.name = "Q_dielectric"; q.unit = "dimensionless"; q.value = 1e6; q.provenance = "assumed";
    bad.quantities.push_back(q);
    q.name = "junction_gap_ueV"; q.unit = "ueV"; q.value = 5000;
    bad.quantities.push_back(q);
    const qpuforge::ChipDesign D = line3();
    qpuforge::ChipDesign D_copy = D;
    std::string msg;
    CHECK(qe_test::throws([&] { (void)Chip::from_design(D, &bad); }, &msg));
    CHECKF(qe_test::contains(msg, "out of range"), "message '%s'", msg.c_str());
    // The qpuforge call the Chip relies on leaves the design untouched when it throws.
    CHECK(qe_test::throws([&] { (void)qpuforge::apply_materials(bad, D_copy); }));
    CHECK(same_design(D, D_copy));
    // A placeholder that carries a number, built in memory.
    qpuforge::MaterialsSidecar bad2 = bad;
    bad2.quantities.resize(1);
    bad2.quantities[0].placeholder = true;
    CHECK(qe_test::throws([&] { (void)Chip::from_design(D, &bad2); }, &msg));
    CHECKF(qe_test::contains(msg, "a placeholder must have value null"), "message '%s'", msg.c_str());
    // Wrong schema in memory.
    qpuforge::MaterialsSidecar bad3 = bad;
    bad3.quantities.resize(1);
    bad3.schema = "forge.materials.v1";
    CHECK(qe_test::throws([&] { (void)Chip::from_design(D, &bad3); }, &msg));
    CHECKF(qe_test::contains(msg, "schema must be \"forge.materials.v0\""), "message '%s'", msg.c_str());
    // In memory, the checks the file reader makes: a producer, and each quantity once.
    qpuforge::MaterialsSidecar dup = bad;
    dup.quantities = {bad.quantities[0], bad.quantities[0]};
    dup.quantities[1].value = 2e6;
    CHECK(qe_test::throws([&] { (void)Chip::from_design(D, &dup); }, &msg));
    CHECKF(qe_test::contains(msg, "appears twice"), "message '%s'", msg.c_str());
    qpuforge::MaterialsSidecar anon = bad;
    anon.quantities.resize(1);
    anon.produced_by.tool.clear();
    CHECK(qe_test::throws([&] { (void)Chip::from_design(D, &anon); }, &msg));
    CHECKF(qe_test::contains(msg, "produced_by.tool"), "message '%s'", msg.c_str());

    // A quantity tagged placeholder by its provenance or by its status is never applied, even when the in-memory
    // placeholder flag (which only qpuforge's file reader sets) is left false: with a number it is refused, as the
    // file reader refuses it; with null it is skipped as a placeholder.
    qpuforge::MaterialsSidecar tagged;
    tagged.schema = "forge.materials.v0";
    tagged.produced_by.tool = "test";
    qpuforge::MaterialsQuantity t;
    t.name = "Q_dielectric"; t.unit = "dimensionless"; t.value = 2e6; t.provenance = "placeholder";   // flag left false
    tagged.quantities = {t};
    CHECK(!tagged.quantities[0].placeholder);
    CHECK(qe_test::throws([&] { (void)Chip::from_design(D, &tagged); }, &msg));
    CHECKF(qe_test::contains(msg, "a placeholder must have value null"), "provenance placeholder: message '%s'", msg.c_str());
    tagged.quantities[0].provenance = "assumed";
    tagged.quantities[0].status = "placeholder";
    CHECK(qe_test::throws([&] { (void)Chip::from_design(D, &tagged); }, &msg));
    CHECKF(qe_test::contains(msg, "a placeholder must have value null"), "status placeholder: message '%s'", msg.c_str());
    tagged.quantities[0].value.reset();
    const Chip skipped = Chip::from_design(D, &tagged);
    CHECK(skipped.materials.applied() == 0 && same_design(skipped.design, D));
    CHECK(qe_test::contains(skipped.materials.lines[0].note, "placeholder"));
    CHECK(skipped.sidecar && skipped.sidecar->quantities[0].placeholder);

    // Policy and file guards.
    MaterialsPolicy req;
    req.require_sidecar = true;
    CHECK(qe_test::throws([&] { (void)Chip::from_files(chip_path, "", req); }));
    CHECK(qe_test::throws([&] { (void)Chip::from_design(D, nullptr, req); }));
    CHECK(!qe_test::throws([&] { (void)Chip::from_files(chip_path, qe_test::data_path(kPlaceholder), req); }));
    CHECK(qe_test::throws([&] { (void)Chip::from_files(qe_test::tmp_path("no-such-chip.json")); }, &msg));
    CHECK(qe_test::contains(msg, "cannot open"));
    CHECK(qe_test::throws([&] { (void)Chip::from_files(chip_path, qe_test::tmp_path("no-such-sidecar.json")); }));
}

// ----------------------------------------------------------------------------------------- chip inputs that are not chips
void expect_not_a_chip(const std::string& name, const std::string& text) {
    const std::string path = qe_test::tmp_path(name);
    qe_test::write_file(path, text);
    std::string msg;
    bool runtime_error = false;
    try {
        (void)Chip::from_files(path);
    } catch (const std::runtime_error& e) {   // one exception type for every input error, naming the file
        runtime_error = true;
        msg = e.what();
    } catch (const std::exception&) {
    }
    CHECKF(runtime_error, "%s: accepted, or not a std::runtime_error", name.c_str());
    CHECKF(qe_test::contains(msg, path), "%s: message '%s' does not name the file", name.c_str(), msg.c_str());
}

void test_not_a_chip() {
    expect_not_a_chip("chip_is_a_sidecar.json", qe_test::slurp(qe_test::data_path(kAssumed)));
    expect_not_a_chip("chip_empty_object.json", "{}");
    expect_not_a_chip("chip_array.json", "[]");
    expect_not_a_chip("chip_number.json", "42");
    expect_not_a_chip("chip_no_qubits.json", "{\"qubits\": []}");
    expect_not_a_chip("chip_couplings_object.json", "{\"qubits\": [{\"id\": 0}], \"couplings\": {\"c\": {\"a\": 0}}}");
    expect_not_a_chip("chip_qubits_as_object.json", "{\"qubits\": {\"q0\": {\"Rn_kOhm\": 10}}}");
    CHECK(qe_test::throws([] { (void)Chip::from_design(qpuforge::ChipDesign{}); }));   // no qubits
}

// ----------------------------------------------------------------------------------------- no sidecar, sources, hashes
void test_no_sidecar_and_sources() {
    const std::string chip_path = write_chip("chip_nosidecar.json");
    const Chip c = Chip::from_files(chip_path);
    CHECK(!c.sidecar.has_value());
    CHECK(c.materials.lines.empty());
    CHECK(c.sidecar_sha256.empty());
    CHECK(same_design(c.design, qpuforge::load_design(chip_path)));
    const Json p = c.provenance_json();
    CHECK(p["sidecar_source"].is_null() && p["sidecar_sha256"].is_null() && p["materials"]["sidecar"].is_null());
    CHECK(p["materials"]["summary"].str() == "0 applied, 0 skipped");
    CHECK(p["materials_in_use"]["Q_dielectric"]["value"].num() == kChipQ);

    // A chip file that does not give the materials values: qpuforge's defaults are used, and said so.
    Json j = qpuforge::design_to_json(line3());
    Json no_mat = Json::object();
    for (const auto& [k, v] : j.items())
        if (k != "materials") no_mat.set(k, v);
    const std::string bare = qe_test::tmp_path("chip_no_materials.json");
    std::ostringstream os;
    no_mat.dump(os, 0);
    qe_test::write_file(bare, os.str());
    const Chip d = Chip::from_files(bare);
    CHECK(d.design.Q_dielectric == qpuforge::ChipDesign{}.Q_dielectric);
    CHECK(d.provenance_json()["materials_in_use"]["Q_dielectric"]["source"].str() == "qpuforge default (not given in the chip file)");
    CHECK(d.provenance_json()["materials_in_use"]["junction_gap_ueV"]["source"].str() == "qpuforge default (not given in the chip file)");
    // The file hash is of the bytes as written (here, a different layout from save_design's).
    CHECK(d.chip_sha256 == qpuforge::materials_detail::sha256_hex(os.str()));
    CHECK(d.chip_sha256 != qpuforge::materials_detail::sha256_hex(text_of(d.design) + "\n"));

    // A chip file written by `qpuforge materials apply` names its sidecar: that block is carried along, with the
    // sidecar paths (given here as absolute paths, also in the nested "previous" block of a second apply) reduced to
    // base names.
    const std::string applied = qe_test::tmp_path("chip_applied.json");
    (void)qpuforge::materials_apply_file(chip_path, qe_test::data_path(kAssumed), applied);
    const Chip e = Chip::from_files(applied);
    const Json pe = e.provenance_json();
    CHECK(pe["chip_file_materials_source"].is_obj());
    CHECK(pe["chip_file_materials_source"]["sidecar_sha256"].str() == kAssumedSha);
    CHECK(pe["chip_file_materials_source"]["sidecar"].str() == kAssumed);
    CHECK(qe_test::contains(pe["materials_in_use"]["Q_dielectric"]["source"].str(), "materials_source"));
    CHECK(e.design.Q_dielectric == 1e6);
    const std::string applied2 = qe_test::tmp_path("chip_applied_twice.json");
    (void)qpuforge::materials_apply_file(applied, qe_test::data_path(kLossTangent), applied2);
    CHECK(qe_test::contains(qe_test::slurp(applied2), QE_TEST_DATA_DIR));   // qpuforge writes the paths as given
    const Json pe2 = Chip::from_files(applied2).provenance_json();
    CHECK(pe2["chip_file_materials_source"]["sidecar"].str() == kLossTangent);
    CHECK(pe2["chip_file_materials_source"]["previous"]["sidecar"].str() == kAssumed);
    for (const Json* pj : {&pe, &pe2}) {
        std::ostringstream text;
        pj->dump(text);
        CHECKF(!qe_test::contains(text.str(), QE_TEST_DATA_DIR) && !qe_test::contains(text.str(), QE_TEST_TMPDIR),
               "a directory appears in the provenance block");
    }

    // An in-memory design hashes the file qpuforge::save_design would write for it: the same hash as that file (on
    // POSIX; on Windows save_design writes CRLF line ends).
    const Chip g = Chip::from_design(line3());
    CHECK(g.chip_source == "in-memory design");
#ifndef _WIN32
    CHECK(g.chip_sha256 == qpuforge::materials_detail::sha256_hex(qe_test::slurp(chip_path)));
#endif
    qpuforge::ChipDesign other = line3();
    other.qubits[1].Rn_kOhm *= 1.001;
    CHECK(Chip::from_design(other).chip_sha256 != g.chip_sha256);
    // A design and a sidecar file.
    const Chip h = Chip::from_design_and_sidecar_file(line3(), qe_test::data_path(kAssumed));
    CHECK(h.materials.applied() == 2 && h.sidecar_sha256 == kAssumedSha && h.sidecar_source == kAssumed);
}

// ----------------------------------------------------------------------------------------- slow: atomforge round trip
void test_atomforge_round_trip() {
    atomforge::SearchOptions o;   // tiny settings: pipeline plumbing only, not a materials result
    o.verbose = false;
    o.mc_parents = {"fcc"};
    o.mc_fractions = {0.5};
    o.mc_sweeps = 10;
    o.ss_seeds = 1;
    o.ss_parents = {"fcc"};
    o.ss_fractions = {0.5};
    o.md_steps = 100;
    const auto t0 = std::chrono::steady_clock::now();
    const atomforge::SearchResult R = atomforge::binary_search("Cu", "Au", o);
    atomforge::MaterialsOptions mo;
    mo.timestamp = "2026-01-01T00:00:00+00:00";
    const std::string text = atomforge::materials_contract_json(R, mo);
    const double secs = std::chrono::duration<double>(std::chrono::steady_clock::now() - t0).count();
    std::printf("atomforge binary_search + sidecar: %.2f s\n", secs);
#if !defined(__SANITIZE_ADDRESS__) && !defined(QE_SANITIZED)
    CHECKF(secs <= 10.0, "tiny search took %.2f s (> 10 s)", secs);
#endif
    const std::string path = qe_test::tmp_path("atomforge-CuAu.json");
    qe_test::write_file(path, text);

    const qpuforge::MaterialsSidecar S = qpuforge::load_materials(path);
    CHECK(S.produced_by.tool == "atomforge");
    CHECK(S.produced_by.commit == dependency_pins().atomforge_commit);
    CHECK(S.quantities.size() == 3);
    for (const auto& q : S.quantities) CHECK(q.placeholder && !q.value);

    const std::string chip_path = write_chip("chip_atomforge.json");
    const qpuforge::ChipDesign before = qpuforge::load_design(chip_path);
    check_test_chip(before);
    const Chip c = Chip::from_files(chip_path, path);
    CHECKF(c.materials.applied() == 0, "applied %d", c.materials.applied());
    CHECK(c.materials.skipped() == 3);
    CHECK(same_design(c.design, before));
    CHECK(c.provenance_json()["materials"]["summary"].str() == "0 applied, 3 skipped");
}

} // namespace

int main(int argc, char** argv) {
    if (argc > 1 && std::strcmp(argv[1], "slow") == 0) {
        test_atomforge_round_trip();
        return qe_test::finish("chip (slow)");
    }
    test_placeholder_sidecar();
    test_assumed_sidecar();
    test_loss_tangent_policy();
    test_malformed_sidecars();
    test_not_a_chip();
    test_no_sidecar_and_sources();
    return qe_test::finish("chip");
}
