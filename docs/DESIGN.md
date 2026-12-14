# quantumn_emulator: design note

**Status: design sketch for the MVP. Names and signatures are proposals and
may change in review.** Everything here is a
*model-based estimate, not a measurement*: results will be computed from
simplified models using assumed input values. See [LIMITATIONS.md](LIMITATIONS.md)
before reading any number.

What exists in v0.1.0: an ideal circuit evaluator (`EmulatedChip`) and an
atomforge substrate cell. The rest of this note describes the planned MVP.

Dependencies are pinned in `CMakeLists.txt` (atomforge `2b5be7a`, qpuforge
`e4f82d4` at the time of writing) and used as headers only.

## 1. What "chip emulation" means here

A *chip* is a qpuforge `ChipDesign`: a lumped-element transmon chip described by
junction normal-state resistances, shunt and coupling capacitances, readout
resonators, a coupler model, environment numbers and chip-wide materials numbers.
*Emulating* it means:

1. derive device parameters from the design with qpuforge's device physics
   (frequencies, anharmonicity, couplings, static ZZ, CZ timing, T1 and
   dephasing contributions, readout and gate errors);
2. run gate-level circuits on a noisy model of the whole processor built from
   those parameters;
3. report benchmark numbers, each tagged with the chip description, the
   materials file (content hash and provenance) and both library pins, so that a
   design or materials change shows up as a traceable change in a benchmark.

It is a design-exploration tool: "if the dielectric Q were in this range and the
gap had this value, what would this layout give?" It does not predict the
behaviour of a built device (see [LIMITATIONS.md](LIMITATIONS.md)).

## 2. Pipeline

```
materials file (forge.materials.v0)        chip file / generated chip / preset
      | qpuforge::load_materials                 | qpuforge::load_design / generate
      +-------> qpuforge::apply_materials <------+   (report: applied / skipped, provenance)
                          |
              qpuforge::analyze [+ calibrate_chip_cz if the coupler is physical]  -> device parameter table
                          |
              qpuforge::noise_model (+ named toggles, parameter sweeps)           -> noise spec
                          |
 circuit / QASM --> qpuforge::compile (chip graph) --> execute / run on state vector (trajectories)
                                                    or density matrix (exact, <= 10 active qubits)
                          |
   benchmarks: state fidelity, 1-qubit RB (new here), distance-3 surface-code memory
                          |
              report.json: numbers with standard errors, pins, content hashes,
              assumptions, and the "model-based estimate, not a measurement" banner
```

## 3. Reuse versus new

The rule: **wrap qpuforge, never duplicate it.** If we need different upstream
behaviour we ask for it upstream rather than forking it here.

| Reused unchanged from qpuforge | New in this repository (small) |
|---|---|
| chip description and JSON I/O, generated chips and presets | chip + materials loading with provenance and content hashes |
| device physics (`analyze`), CZ calibration | a parameter table in JSON |
| noise-model construction | range sweeps over assumed materials values |
| compiler (layout, routing, native gates) | idle schedules (qpuforge circuits have no delay operation) |
| state-vector and density-matrix backends, `execute`/`run` | a single-qubit Clifford randomized-benchmarking generator and fit |
| QEC memory experiments and decoders | density-matrix sanity checks, report format, CLI |
| materials-file reader (`apply_materials`) | |

atomforge has two roles. It can *write* a materials file, but at the pinned
commit all three values in it are `null` placeholders (see
[LIMITATIONS.md](LIMITATIONS.md) section 2), and the MVP does not depend on them. Its
other outputs (structures, formation energies, elastic constants) are not read by
qpuforge and do not feed any qubit parameter today. The scaffold's
`EmulatedChip::substrate_cell()` is exactly that: a cell for inspection only.

No second state-vector engine, no second noise model and no second decoder will
be added here.

## 4. API sketch (C++17, header-only, namespace `quantumn_emulator`)

The scaffold already defines `quantumn_emulator::ChipSpec` (qubit count, substrate
prototype, lattice constant) and `EmulatedChip`; that ideal-only path stays as it
is. To avoid a name clash, the planned chip type is called **`Chip`**.

```cpp
namespace quantumn_emulator {

// ---- chip + materials
struct MaterialsPolicy { bool use_loss_tangent{false}; bool require_sidecar{false}; };
struct Chip {
    qpuforge::ChipDesign design;                       // after the materials file is applied
    std::optional<qpuforge::MaterialsSidecar> sidecar;
    qpuforge::MaterialsReport materials;               // applied / skipped lines (empty without a file)
    std::string chip_sha256, sidecar_sha256;
    static Chip from_files(const std::string& chip, const std::string& sidecar = "", MaterialsPolicy = {});
    static Chip from_design(qpuforge::ChipDesign, const qpuforge::MaterialsSidecar* = nullptr, MaterialsPolicy = {});
};

// ---- device parameters (thin view over qpuforge's chip report)
struct DeviceModelOptions { qpuforge::AnalyzeOptions analyze; bool pulse_level_cz{false}; std::string cz_cache; };
class DeviceModel {
public:
    static DeviceModel build(const Chip&, const DeviceModelOptions& = {});
    const qpuforge::ChipReport& report() const;        // full qpuforge report, unchanged
    qpuforge::Json parameters_json() const;            // f01, anharmonicity, T1 parts, dephasing parts, T2, ZZ, gate errors
};

// ---- noise
struct NoiseSpec {
    qpuforge::NoiseModel model;                        // from qpuforge::noise_model
    static NoiseSpec from(const Chip&, const DeviceModel&);
    NoiseSpec& off(const std::string& source);         // forwards to NoiseModel::disable
};
struct Range { double lo, nominal, hi; std::string reason; };   // e.g. assumed dielectric Q: 3e5 / 1e6 / 3e6
std::vector<NoiseSpec> sweep_Q_dielectric(const Chip&, const Range&, const DeviceModelOptions& = {});

// ---- circuits
using Circuit = qpuforge::Circuit;
struct Schedule { qpuforge::Compiled prog; };          // idles are empty moments with a duration
Schedule compile(const Circuit&, const Chip&, const DeviceModel&, const qpuforge::CompileOptions& = {});
Schedule idle_schedule(int phys_qubit, int n_phys, const std::vector<qpuforge::Gate>& prep, double t_ns);

// ---- emulator
enum class Backend { Trajectories, Density };
struct RunConfig { Backend backend{Backend::Trajectories}; int trajectories{400}; int shots_per_traj{20}; unsigned seed{1234}; };
struct Result {
    double fidelity{1}, fidelity_sem{0};
    std::map<std::string, long> counts;
    double duration_ns{0};
    std::optional<qpuforge::DensityMatrix> rho;        // Density backend only
};
class Emulator {
public:
    Emulator(Chip, DeviceModel, NoiseSpec);
    Result run(const Circuit&, const RunConfig& = {}) const;
    Result run(const Schedule&, const RunConfig& = {}) const;
};

// ---- benchmarks
struct RBResult { double epc, epc_sem, A, B; std::vector<int> lengths; std::vector<double> survival; };
RBResult single_qubit_rb(const Emulator&, int phys_qubit, std::vector<int> lengths, int seqs, unsigned seed);
struct MemoryPoint { int d, rounds; double p_logical, sem, eps_per_round; };
std::vector<MemoryPoint> surface_memory(const Chip&, const DeviceModel&, const NoiseSpec&,
                                        std::vector<int> rounds, long shots, std::uint64_t seed, char basis = 'Z');

// ---- validation helpers (public so users can check their own runs)
struct RhoCheck { double trace_err, herm_err, min_eig; };
RhoCheck check_density(const qpuforge::DensityMatrix&);
}
```

## 5. Numerical-correctness plan

All tests run in CI under gcc and clang, with `-Wall -Wextra -Werror` on the
`-Werror` leg and `-ffp-contract=off` (as qpuforge does, because fused
multiply-add contraction moves its numbers), and with fixed seeds. A tolerance
is only as good as its stated reason, so each one is justified below. Passing
these checks shows the code agrees with closed-form results. It does not show the
model agrees with a device.

| Check | Reference | Tolerance and why |
|---|---|---|
| Idle T1: X gate, then idle for t; excited population P1(t) | exp(-t/T1), thermal population off | 1e-12 absolute. The density backend applies one relaxation map per moment, so the error is floating-point rounding only (about 1e-16 per operation, at most about 1e3 operations). |
| Idle T2: SX gate, then idle; coherence magnitude | (1/2)·exp(-t/T2), with 1/T2 = 1/(2·T1) + 1/Tphi as in qpuforge's `analyze` | 1e-12 absolute, same reason. Checks the coherence factor of the relaxation map and the dephasing factor. |
| Thermal steady state | P1(infinity) = thermal population | 1e-9 absolute after t = 40·T1 (e^-40 is about 4e-18, far below the tolerance). |
| Ideal circuits through compile and route | qpuforge's ideal logical simulation on GHZ-n, QFT-4, Bernstein-Vazirani and random Clifford+T circuits up to 6 qubits | 1 - F < 1e-12. A compiler bug gives an O(1) error; rounding gives O(1e-15). |
| Density matrix after every Density run in tests | trace = 1, Hermitian, smallest eigenvalue >= 0 | trace and Hermiticity error < 1e-12; smallest eigenvalue > -1e-12 (eigensolver error is about n·eps·norm). |
| Trajectories versus density matrix | same program, at most 8 active qubits | \|F_traj - F_dm\| < 4·SEM. For a Gaussian standard error the false-failure rate is about 6e-5 per comparison; seeds are fixed, so it is deterministic in CI. |
| Device parameters | dielectric decay rate = 2πf/Q; 1/T1 = decay rate + Purcell rate; Josephson energy proportional to the gap at fixed junction resistance | 1e-12 relative: same formulas, different association order. |
| Materials plumbing | a file whose values are all `null` changes nothing (bit-identical chip JSON); an `assumed` file changes exactly the fields reported as applied | exact |
| Randomized benchmarking | control-only noise: error per Clifford against the analytic value from qpuforge's single-qubit error model and the known mean pulse count | within 3 standard errors of the fit **and** 10 % relative. The 10 % allows for the zero-duration virtual-Z and Clifford-composition model; the constant is to be derived and documented in the test. |
| Randomized benchmarking, full noise | EPC against the device's per-gate `err_1q` (about 2e-4 on the generated line) | within [0.5, 2] × `err_1q`. Sequence lengths have to reach the curved part of the decay; a fit that sits on the scan floor is a failure, not an EPC. So is a fit whose standard error of 1 - p is above a quarter of 1 - p (quality imprecise), and fewer than 3 distinct lengths is rejected before any run. |
| Surface-code memory | no noise gives zero logical errors; Pauli-frame model versus qpuforge's state-vector check at distance 3 | exact for the first; 4·combined SEM for the second |
| Determinism | same seed gives identical counts at 1 and N OpenMP threads | exact: each trajectory is seeded from (seed, index) |

Each analytic test PR records a perturbation proof: change one constant (for
example T1 by 1 %), show that the test fails, and note it in the PR description.

## 6. Provenance and limits

Limits are in [LIMITATIONS.md](LIMITATIONS.md). In short: not validated against
hardware; materials values are assumed; one chip-wide dielectric Q; Markovian
qubit-level noise; scale limits. The README and every report carry the banner
"model-based estimate, not a measurement", and the `docs_banner` test guards the
banner and a short denylist of identifier words in the docs.

## 7. Open points

1. atomforge supplies no materials values and has no data for oxides or
   substrates, so the materials stage is plumbing with assumed numbers until
   upstream physics exists.
2. qpuforge does not declare a stable public API; we pin by commit and test the
   pins. Bumping the qpuforge pin must re-check `qpuforge::compile_detail::native_1q`:
   single-qubit RB calls that internal symbol for each Clifford's native decomposition.
3. Consuming qpuforge through `add_subdirectory` would pull in its executables and
   tests, so we use headers only.
4. Pulse-level CZ calibration cost on a 17-qubit chip has not been measured, so it
   stays out of CI.
