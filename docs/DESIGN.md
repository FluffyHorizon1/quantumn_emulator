# quantumn_emulator: design note

**Status: describes v0.1.0. Names and signatures may still change.** Every result is a
*model-based estimate, not a measurement*: it is computed from simplified models using
assumed input values. See [LIMITATIONS.md](LIMITATIONS.md) before reading any number.

Dependencies are pinned in `CMakeLists.txt` (atomforge `2b5be7a`, qpuforge
`e4f82d4` at the time of writing) and used as headers only.

## 1. What "chip emulation" means here

A *chip* is a qpuforge `ChipDesign`: a lumped-element transmon chip described by
junction normal-state resistances, shunt and coupling capacitances, readout
resonators, a coupler model, environment numbers, chip-wide materials numbers, and
assumed times and errors of the operations (single-qubit gate, readout and reset times;
control, readout and reset errors). *Emulating* it means:

1. derive device parameters from the design with qpuforge's device physics
   (frequencies, anharmonicity, couplings, static ZZ, CZ timing, T1 and
   dephasing contributions). The gate and readout errors are the decoherence
   during the operation plus the control and readout errors that the chip
   description states;
2. run gate-level circuits on a noisy model built from those parameters. A run
   covers the qubits that the compiled circuit uses; the other qubits, and their
   ZZ coupling and exchange with the used ones, are left out;
3. report benchmark numbers. A report names the chip and both library pins and
   holds the content hashes of the chip description and the materials file, so
   that a design or materials change shows up as a traceable change in a
   benchmark. The chip description itself is not copied into the report.

It is a design-exploration tool: "if the dielectric Q were in this range and the
gap had this value, what would this design give?" It does not predict the
behaviour of a built device (see [LIMITATIONS.md](LIMITATIONS.md)).

## 2. Pipeline

```
materials file (forge.materials.v0)        chip file / generated chip / preset
      | qpuforge::materials_from_json            | qpuforge::design_from_json / generate
      +-------> qpuforge::apply_materials <------+   (report: applied / skipped, provenance)
                          |
              qpuforge::analyze [+ calibrate_chip_cz when pulse_level_cz is set]  -> device parameter table
                          |
              qpuforge::noise_model (+ sources switched off by name)              -> noise spec
                          |
        circuit --> qpuforge::compile (chip graph) --> execute / run on state vector (trajectories)
                                                    or density matrix (exact, <= 10 active qubits)
                          |
   benchmarks: GHZ state fidelity (this path)
               1-qubit RB (new here: its own schedules instead of qpuforge::compile, same backends)
               surface-code memory (qpuforge::prepare_memory, which compiles its own circuit, and
               run_memory_frame, a Pauli-frame sampler instead of these backends)
                          |
              report.json: device table, benchmarks, dielectric-Q sweep, pins, content hashes,
              assumptions, and the "model-based estimate, not a measurement" banner
```

A circuit is built in code or read with `qpuforge::load_qasm`; the command takes a chip, not a
circuit. The calibration step is a choice of the caller (`DeviceModelOptions::pulse_level_cz`,
off by default). It needs a chip with a physical coupler, and the device table says which CZ
model was used. `run_report` and the command do not offer it: a report uses qpuforge's abstract
CZ model.

## 3. Reuse versus new

The rule: **wrap qpuforge, never duplicate it.** If we need different upstream
behaviour we ask for it upstream rather than forking it here.

| Reused unchanged from qpuforge | New in this repository (small) |
|---|---|
| chip description and JSON I/O, generated chips and presets | chip + materials loading with provenance and content hashes |
| device physics (`analyze`), CZ calibration | a parameter table in JSON |
| noise-model construction | a sweep over assumed values of the dielectric Q |
| compiler (layout, routing, native gates) | idle schedules (qpuforge circuits have no delay operation) |
| state-vector and density-matrix backends, `execute`/`run` | a single-qubit Clifford randomized-benchmarking generator and fit |
| QEC memory experiments and decoders | density-matrix sanity checks, report format, CLI |
| materials-file reader (`materials_from_json`, `apply_materials`) | |

atomforge has two roles. It can *write* a materials file, but at the pinned
commit all three values in it are `null` placeholders (see
[LIMITATIONS.md](LIMITATIONS.md) section 2), and nothing here depends on them. Its
other outputs (structures, formation energies, elastic constants) are not read by
qpuforge and do not feed any qubit parameter today. The scaffold's
`EmulatedChip::substrate_cell()` is exactly that: a cell for inspection only.

No second state-vector engine, no second noise model and no second decoder will
be added here.

## 4. API (C++17, header-only, namespace `quantumn_emulator`)

An outline; the headers are the reference. `#include <quantumn_emulator/quantumn_emulator.hpp>`
brings in all of them.

```cpp
// ---- chip.hpp: a chip and its materials file (called a sidecar in the code)
struct MaterialsPolicy { bool use_loss_tangent{false}; bool require_sidecar{false}; };
struct Chip {
    qpuforge::ChipDesign design;                       // after the materials file was applied
    std::optional<qpuforge::MaterialsSidecar> sidecar;
    qpuforge::MaterialsReport materials;               // applied / skipped lines, one per quantity (empty without a sidecar)
    std::string chip_sha256, sidecar_sha256;
    std::string Q_source, gap_source;                  // where the two materials values in use come from
    static Chip from_files(const std::string& chip, const std::string& sidecar = "", MaterialsPolicy = {});
    static Chip from_design(qpuforge::ChipDesign, const qpuforge::MaterialsSidecar* = nullptr, MaterialsPolicy = {});
    static Chip from_design_and_sidecar_file(qpuforge::ChipDesign, const std::string& sidecar, MaterialsPolicy = {});
    qpuforge::Json provenance_json() const;
};

// ---- device.hpp: device parameters (a thin view over qpuforge's chip report)
struct DeviceModelOptions { qpuforge::AnalyzeOptions analyze; bool pulse_level_cz{false}; std::string cz_cache; };
class DeviceModel {
public:
    static DeviceModel build(const Chip&, const DeviceModelOptions& = {});
    const qpuforge::ChipReport& report() const;        // full qpuforge report, unchanged
    qpuforge::Json parameters_json() const;            // f01, anharmonicity, T1 parts, dephasing parts, T2, ZZ, gate errors
};

// ---- emulate.hpp: noise, schedules, runs
struct NoiseSpec {
    qpuforge::NoiseModel model;                        // from qpuforge::noise_model
    static NoiseSpec from(const Chip&, const DeviceModel&);
    static const std::vector<std::string>& sources();  // T1, Tphi, thermal, zz, exchange, control, readout, reset, leakage, all
    NoiseSpec& off(const std::string& source);         // forwards to NoiseModel::disable; an unknown name throws
};
using Circuit = qpuforge::Circuit;
struct Schedule { qpuforge::Compiled prog; std::string name; };
Schedule compile(const Circuit&, const Chip&, const DeviceModel&, const qpuforge::CompileOptions& = {});
enum class Backend { Trajectories, Density };
struct RunConfig { Backend backend{Backend::Trajectories}; int trajectories{400}; int shots_per_traj{20};
                   unsigned seed{1234}; bool noisy{true}; };
struct Result {                                        // and shots, active qubits, CZ, pulse and SWAP counts, depth
    // fidelity of the state before measurement; NaN for a circuit with a mid-circuit measurement or reset
    double fidelity{1}, fidelity_sem{0};
    std::map<std::string, long> counts;                // Trajectories backend only
    double duration_ns{0};
    std::optional<qpuforge::DensityMatrix> rho;        // Density backend only
};
class Emulator {
public:
    Emulator(Chip, DeviceModel, NoiseSpec);
    Schedule compile(const Circuit&, const qpuforge::CompileOptions& = {}) const;
    Result run(const Circuit&, const RunConfig& = {}) const;
    Result run(const Schedule&, const RunConfig& = {}) const;
    qpuforge::StateVector ideal_state(const Schedule&) const;
};
// validation helpers (public so users can check their own runs)
struct RhoCheck { double trace_err{0}, herm_err{0}, min_eig{0}; };
RhoCheck check_density(const qpuforge::DensityMatrix&);
double compiled_vs_logical_fidelity(const Emulator&, const Circuit&, const Schedule&);

// ---- schedules.hpp: idle periods are empty moments with a duration
// prep: native_x(q), native_sx(q) and native_rz(q, angle) only; it is ideal and takes no time
Schedule idle_schedule(int phys_qubit, int n_phys, const std::vector<qpuforge::Gate>& prep, double t_ns, int n_moments = 1);

// ---- rb.hpp, memory.hpp: benchmarks
struct RBOptions { Backend backend{Backend::Density}; int trajectories{100}; int shots_per_traj{10}; };
struct RBResult { /* lengths, survival, A, B, p, epc, epc_sem */ bool fit_ok{false}; std::string fit_quality{"ill_conditioned"}; };
RBResult single_qubit_rb(const Emulator&, int phys_qubit, std::vector<int> lengths, int seqs, unsigned seed,
                         const RBOptions& = {});
// lengths for a decay of about this error per gate, at most 4000; the report uses them
std::vector<int> rb_lengths_resolving(double error_per_gate);
struct MemoryPoint { int d{0}, rounds{0}; double p_logical{0}, sem{0}, eps_per_round{0}; };
std::vector<MemoryPoint> surface_memory(const Chip&, const DeviceModel&, const NoiseSpec&,
                                        std::vector<int> rounds, long shots, std::uint64_t seed, char basis = 'Z');

// ---- report.hpp: one report per chip; the quantumn_emulator command is a thin layer over it
struct Range { double lo{3e5}, nominal{1e6}, hi{3e6}; std::string reason; };   // assumed dielectric Q of the sweep
struct ReportOptions { /* seed, which benchmarks, whether to sweep, the Q range, GHZ trajectories */ };
qpuforge::ChipDesign preset_design(const std::string& name);    // "line5" or "gen0_surface17"
// GHZ-n as a report runs it: qpuforge's default layout, or the trivial one where that needs fewer SWAPs
Schedule ghz_schedule(const Emulator&, int n);
qpuforge::Json run_report(const Chip&, const ReportOptions& = {});
```

The first scaffold's `ChipSpec` (qubit count, substrate prototype, lattice constant) and
`EmulatedChip` (`emulator.hpp`) stay as they were: the ideal-only path.

Three rules, and where they end:

- **The pieces must describe one chip.** A `Chip`, a `DeviceModel` and a `NoiseSpec` of different
  chips, or of one chip with different materials values, are refused. So is a schedule made for a
  chip of another size, or one with a CZ where the chip has no coupler. Not noticed are a schedule
  compiled for another chip of the same size and couplers (it keeps that chip's gate times), a
  noise model put into a `NoiseSpec` by hand (at most its number of qubits is checked), and a
  `NoiseSpec` from a `DeviceModel` with other `DeviceModelOptions`. So compile, and form the noise,
  from the `DeviceModel` that you run.
- **What is asked for by name must exist.** An unknown noise source, benchmark, preset or
  command-line option is an error, and so is an unknown quantity in a materials file. The report
  says where the dielectric Q and the gap in use come from: the materials file, the chip file or
  qpuforge's default or, for a preset or another design in memory that no materials file changed,
  `chip design (in memory)`. All other defaults of a chip file are silent: a key that is missing,
  misspelt or of the wrong type takes qpuforge's default without a message, and the times of the
  single-qubit gate, the readout and the reset, and the control and reset errors, are not listed in
  the report. An unknown `architecture` means fixed coupling, and an unknown layout name in
  `qpuforge::CompileOptions` the automatic layout. Compare a new chip file with the device table in
  its report.
- **A failed fit is not a number, in randomized benchmarking.** A decay that the sequence lengths
  do not resolve gives `fit_ok = false` and an error per Clifford of NaN (`null` in the report),
  with the reason in `fit_quality` (`fit` in the report). A survival that is the same at every
  length counts as a good fit (`degenerate`) with an error per Clifford of 0. That is right without
  noise; on the trajectory backend it is also the result when too few shots were taken to see an
  error. The surface-code memory has no such flag. Its `eps_per_round` is a fit only if at least two
  round counts have a logical error rate between 0 and 1/2, otherwise the estimate from the last
  round count alone, and with few shots the fit can be negative. Read it together with `p_logical`
  at each round count. Where that is 0, `sem` is only a floor that qpuforge sets, not an uncertainty.

## 5. Numerical checks

The tests run in CI under gcc and clang, with and without `-Werror`, always with
`-Wall -Wextra` and `-ffp-contract=off` (as qpuforge does, because fused
multiply-add contraction moves its numbers), and with fixed seeds. The slow tests, marked
below, run nightly under sanitizers. A tolerance is only as good as its reason, so the table
gives it. Passing these checks shows the code agrees with closed-form results and with qpuforge.
It does not show the model agrees with a device.

| Check (test) | Reference | Tolerance and why |
|---|---|---|
| Idle T1: X gate, then idle for t; excited population P1(t) (`idle`) | exp(-t/T1), thermal population off | 1e-12 absolute. The density backend applies one relaxation map per moment, so the error is floating-point rounding only (about 1e-16 per operation). |
| Idle T2: SX gate, then idle; coherence magnitude (`idle`) | (1/2)·exp(-t/T2), with 1/T2 = 1/(2·T1) + 1/Tphi as in qpuforge's `analyze` | 1e-12 absolute, same reason. Checks the coherence factor of the relaxation map and the dephasing factor. |
| Thermal steady state (`idle`) | P1(infinity) = thermal population | 1e-9 absolute after t = 40·T1 (e^-40 is about 4e-18, far below the tolerance). |
| Ideal circuits through compile and route (`emulate`) | qpuforge's ideal logical simulation of GHZ-3, GHZ-5, QFT-4, Bernstein-Vazirani with 4 secret bits and four random 5-qubit circuits, on a line of 5 qubits | 1 - F < 1e-12. A compiler bug gives an O(1) error; rounding gives O(1e-15). |
| Density matrix after every Density run in `emulate` and `idle` | trace = 1, Hermitian, smallest eigenvalue >= 0 | trace and Hermiticity error < 1e-12; smallest eigenvalue > -1e-12 (eigensolver error is about n·eps·norm). |
| Trajectories versus density matrix (`emulate`, `report`) | same program: GHZ-3 and GHZ-5 with all noise | \|F_traj - F_dm\| < 4·SEM. For a Gaussian standard error the false-failure rate is about 6e-5 per comparison; seeds are fixed, so it is deterministic in CI. |
| Backends against qpuforge (`emulate`) | `qpuforge::run` and `qpuforge::run_density_fidelity` on the same program and noise | exact for the counts and the fidelity of trajectories; 1e-12 for the fidelity of the density backend: the same operations, so only rounding can differ. |
| Device parameters (`device`, `chip`) | dielectric decay rate = 2πf/Q; 1/T1 = decay rate + Purcell rate; 1/Tphi = sum of its parts; Josephson energy proportional to the gap at fixed junction resistance | 1e-12 relative: same formulas, different association order. |
| Device table of a generated 3-qubit line (`device`) | a stored copy, `tests/data/golden-device-line3.json` | 1e-9 relative: the file keeps 12 significant digits, and compilers round differently. 1e-4 for Tphi, its flux and charge parts, T2 and the mean T2: the flux and charge parts come from differences that lose about six digits. |
| Materials plumbing (`chip`) | a file whose values are all `null` changes nothing (bit-identical chip JSON); an `assumed` file changes exactly the fields reported as applied | exact |
| Materials file written by atomforge (`chip_atomforge_roundtrip`, slow) | a tiny atomforge search writes the file, qpuforge reads it, the chip is unchanged ("0 applied, 3 skipped") | exact |
| Randomized benchmarking without noise, and with readout error only (`rb`) | survival 1, or 1 minus the probability of reading 1 in state 0, at every length; error per Clifford 0 | 1e-12 absolute on the density backend (rounding); exact on the trajectory backend without noise |
| Randomized benchmarking, control errors only (`rb`) | error per Clifford = control error per gate × mean number of pulses per Clifford (20/24); the derivation is in the test | within 3 standard errors of the fit **and** 10 % relative, so that a large standard error alone cannot make the check pass. The standard error itself is checked over 16 seeds. |
| Randomized benchmarking, full noise (`rb`, `report`, CI job `e2e`) | error per Clifford against the device's per-gate `err_1q` (about 2e-4 on the generated line) | within [0.5, 2] × `err_1q`: a sanity band, because a Clifford has 20/24 pulses on average and the two are not the same quantity. A fit is a failure at either end of the search range (`at_bound`; 1 - p from 1e-9 to about 0.9), with an amplitude or offset outside [-0.1, 1.1] (`ill_conditioned`), and with a standard error of 1 - p above a quarter of 1 - p (`imprecise`). Fewer than 3 distinct lengths are rejected before any run. |
| Surface-code memory (`memory`) | no noise gives zero logical errors; the same seed gives what `qpuforge::run_memory_frame` gives | exact. This checks the wrapper, not the error rate: both sides are qpuforge's sampler. |
| Surface-code memory (`memory_statevector`, slow) | Pauli-frame model versus qpuforge's state-vector simulation at distance 3 | 4·combined SEM. State-vector shots are slow, so there are few of them: this catches gross differences only. |
| Pulse-level CZ (`device_pulse_level_cz`, slow) | the device table shows what `qpuforge::calibrate_chip_cz` returned, on a 3-qubit line | exact |
| `check_density` itself (`emulate`) | a 2-qubit matrix with eigenvalues 0.6, 0.3, 0.15 and -0.05, then with a Hermiticity and a trace defect of known size | 1e-12 for the smallest eigenvalue, 1e-14 for the two defects: rounding only |
| Dielectric-Q sweep (`report`) | mean T1 and GHZ fidelity rise with Q on both presets; the row at the chip's own Q repeats the density fidelity of the GHZ benchmark | order only for the rise. 1e-12 relative for the repeat: the same schedule and noise model, computed twice. |
| Report against the library (`report`) | the blocks of a report against the calls that produce them, for the same chip, seed and options: the device table, the provenance block, the GHZ fidelities, the randomized-benchmarking and memory numbers, and every sweep row recomputed at its Q | exact: a report copies results and computes none |
| Determinism (`emulate`) | same seed gives identical counts at 1 and 4 OpenMP threads | exact: each trajectory is seeded from (seed, index) |

No closed form is checked here for ZZ coupling, exchange, two-qubit control errors or reset errors.
Both backends and `qpuforge::run` apply these terms in the same qpuforge function (`execute`), so
their agreement is not an independent check of them. Neither preset has a pair of qubits near
enough to resonance for exchange, and reset errors occur only in the surface-code memory. qpuforge's
own tests check exchange against the Rabi formula, and the reset error rate.

A new analytic test comes with a perturbation proof in its pull request: change one constant or
line (for example T1 by 1 %) and show that the test fails.

## 6. Provenance and limits

Limits are in [LIMITATIONS.md](LIMITATIONS.md). In short: not validated against
hardware; materials values are assumed; one chip-wide dielectric Q; Markovian
qubit-level noise; scale limits. The README and every report carry the banner
"model-based estimate, not a measurement". The `docs_banner` test checks it in the
README and in LIMITATIONS.md, and checks the README and the Markdown files in `docs/`
against a short denylist of identifier words. The `device` and `report` tests and the CI
job `e2e` check it in the device table and in the reports.

## 7. Open points

1. atomforge supplies no materials values and has no data for oxides or
   substrates, so the materials stage is plumbing with assumed numbers until
   upstream physics exists.
2. qpuforge does not declare a stable public API; we pin by commit and test the
   pins. Bumping the qpuforge pin must re-check the internal symbols used here:
   `compile_detail::native_1q` (single-qubit RB: the native decomposition of each
   Clifford), and `materials_detail::read_file` and `materials_detail::sha256_hex`
   (reading chip and materials files, and their content hashes).
3. Consuming qpuforge through `add_subdirectory` would pull in its executables and
   tests, so we use headers only.
4. Pulse-level CZ calibration of a 17-qubit chip takes minutes (259 s on two threads
   for qpuforge's Alpha-1 v1.1, says its `results/PROVENANCE.md`), so it stays out of
   the CI of pull requests; the nightly run calibrates a 3-qubit line.
5. A report compiles its GHZ circuit with qpuforge's default layout and with the
   trivial one, and uses the trivial one where that needs fewer SWAPs (`ghz_schedule` in
   `report.hpp`; [LIMITATIONS.md](LIMITATIONS.md) section 6 has the whole rule). This is a
   stopgap: at the pinned commit the default layout does not count the SWAPs that result,
   and for GHZ-5 on the 5-qubit line it needs three where the trivial layout needs none.
   Bumping the qpuforge pin must re-check it, and remove it once the default layout keeps
   the placement with the fewest SWAPs and places no gate on a dead coupler.
