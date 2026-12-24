# Limitations: what quantumn_emulator is not

> **Status: model-based estimate, not a measurement.** Every number this project
> produces comes from a simplified model that is run on **assumed** input values.
> None of it has been compared with a physical device.

This page is the short list of reasons not to over-read a result. It applies to
v0.1.0 as described in [DESIGN.md](DESIGN.md).

## 1. Not validated against hardware

- No output has been compared with data from a physical chip. The project makes
  no claim about the accuracy of its estimates, and nothing here should be read
  as a performance, yield or reliability prediction for any real device.
- qpuforge has a characterisation interface intended for a future comparison
  against measured data. Nothing in this repository uses it, and no comparison is
  planned here yet.
- The benchmark numbers (state fidelity, randomized-benchmarking error
  per Clifford, surface-code logical error per round) describe the *model*. A
  model can be internally consistent, and well tested against closed-form
  results, and still be wrong about a real device.

## 2. Materials values are assumed, not computed

- atomforge exposes a small materials interface (`forge.materials.v0`) with three
  quantities: dielectric quality factor, loss tangent and superconducting gap.
  At the pinned atomforge commit, **all three are written as `null`
  placeholders**. atomforge does not compute them today.
- Its element table also has no Nb, O, N or Si entries, so it has no data for the
  oxides and substrates that matter for coherence.
- Therefore the values in use are **inputs, not results**: the numbers of the chip file or
  the preset, qpuforge's default where a chip file gives none, or numbers typed into a
  materials file by a person. A materials file states a provenance tag for each number
  (`assumed`, `literature`, `measured`, `dft-loss-tangent` or `participation-weighted`).
  The tag is the claim of whoever wrote the file; nothing here checks it. Reports show the
  tags and where each value in use comes from, and they say plainly when a materials file
  changed nothing ("0 applied, 3 skipped").
- Any other number that is missing from a chip file, or whose name is misspelt there, is
  replaced by qpuforge's default without a message. Compare a new chip file with the
  device table in its report.
- `EmulatedChip::substrate_cell()` builds an atomforge unit cell, but it **does not
  feed any qubit parameter**. Today there is no link from atomistic results to qubit
  behaviour.

## 3. One chip-wide dielectric quality factor

qpuforge models dielectric loss with a single quality factor for the whole chip
(decay rate = 2πf / Q). Consequences:

- no participation ratios, so no distinction between surfaces, interfaces and
  bulk;
- no two-level-system spectra, and no frequency or temperature dependence of the
  loss;
- T1 has two parts only, this loss and Purcell decay into the readout resonator. Any
  other loss channel of a real qubit is missing;
- Q = 1/tanδ holds only under a uniform-loss assumption. It is used only when asked for in
  the library (`MaterialsPolicy::use_loss_tangent`) and when the materials file gives no
  quality factor. The command-line tool always skips a loss tangent.

Any future atomforge loss value can only mean "one effective number for the
whole chip".

## 4. Markovian, qubit-level noise

In the runs of a circuit (trajectories and density matrix share one noise model) the
noise is memoryless, and each source acts on one qubit or on one pair of qubits:

- exponential energy relaxation and dephasing per time step, residual thermal
  population, static ZZ coupling and near-resonant exchange;
- Pauli-type control errors sized from an assumed gate infidelity, and a simple
  readout and reset error. These assumed errors are numbers of the chip file or qpuforge's
  defaults. They can be the larger part of a gate or readout error, and the report does not
  list them;
- single-qubit gates are not pulse-simulated.

It does **not** include: 1/f or other time-correlated noise, coherent miscalibration,
drive, flux or readout crosstalk, measurement-induced dephasing, two-level-system defects,
quasiparticle bursts, or leakage out of the qubit subspace. The flux-noise amplitude of the
chip file enters only through constant rates and error probabilities.

For a chip with tunable couplers, the coupling strength during a CZ is an assumed number,
and so is the idle ZZ unless the chip file asks for the coupler model.

The surface-code memory uses another model, qpuforge's Pauli-frame sampler:

- It handles Clifford circuits only and turns all noise into random Pauli errors. qpuforge
  states that this under-counts strong static ZZ coupling (tens of kHz and more). The
  preset `gen0_surface17` has fixed couplings with a ZZ of that order, so its logical error
  rate may be too low. The state-vector version, `qpuforge::run_memory_statevector`, is
  slow, and the command-line tool does not offer it.
- Near-resonant exchange is left out. Leakage is simulated, but leakage caused by CZ gates
  only after a pulse-level calibration, so never by the command-line tool.
- The decoder takes its weights from the same noise model that makes the errors. A real
  decoder would know less, so the logical error rate is a best case.

## 5. Scale limits

- Ideal evaluation (`EmulatedChip`, `Emulator::ideal_state`) allows up to 24 qubits
  and its memory use grows as 2^n.
- The exact density-matrix backend that qpuforge provides is limited upstream to
  10 active qubits.
- Trajectory (state-vector) runs are expected to be practical to roughly 20 to 25
  active qubits. This is an estimate and has not been measured in this repo. qpuforge
  refuses more than 28.
- Active qubits are those that the compiled circuit uses, including any that only take
  part in a SWAP.

## 6. What the benchmarks do not cover

- **The command-line tool runs fixed experiments**: randomized benchmarking on the first
  qubit of the chip only, GHZ on at most five qubits, and memory in the Z basis at 1 and 3
  rounds with 20000 shots each. Other qubits, sizes, bases and shot counts need the library
  (`single_qubit_rb`, `ghz_schedule` with `Emulator::run`, `surface_memory`).
- **Randomized benchmarking** simulates one qubit alone: ZZ coupling to its
  neighbours, exchange with them and crosstalk are not in the error per Clifford.
  Two-qubit randomized benchmarking does not exist here.
- **GHZ fidelity** is the overlap of the state before measurement with the ideal GHZ state,
  its phase included. The always-on ZZ coupling between the qubits of the circuit disturbs
  the state and also turns that phase by a fixed angle. Both count as errors, although an
  experiment could measure the phase and correct for it. Nothing in the compiled circuit
  cancels ZZ (there are no echo pulses), so on a chip with strong fixed couplings the number
  can be far below what decoherence alone gives. Readout error does not lower it; it shows
  only in the counts of a trajectory run, and the GHZ run of a report takes no counts.
  The number also depends on where the compiler places the circuit on the chip: every SWAP
  adds gates and time. A report compiles the circuit with qpuforge's default layout and
  with the trivial one (qubit k of the circuit on qubit k of the chip). It uses the trivial
  one where that needs fewer SWAPs and its schedule is not the longer one. A layout that
  cannot be routed, or whose schedule takes 50 microseconds or more, as across a dead
  coupler, does not count; if that leaves only the trivial one, it is used with at most two
  active qubits more than the circuit has. In every other case the default layout stays,
  with its result or its error. It looks no further, so a better placement may exist.
  The report states `n_swaps`, `n_cz` and `duration_ns` of that schedule beside the
  fidelity, and `ghz_schedule` returns it. `Emulator::run` on the circuit itself uses the
  default layout alone: for five qubits on the preset `line5` that schedule has SWAPs, and
  its fidelity is far below the report's.
- **Surface-code memory** needs a chip that is a surface code, and uses a few round counts.
  A run in which no logical error was seen gives a logical error rate of 0; that says only
  that the rate is probably below 3/shots, not that it is zero. Its `sem` is then a fixed
  small number, not an uncertainty. `eps_per_round` is one fit over all round counts,
  repeated on every point. Points without a logical error are left out of it, and it has no
  error bar. All points use the same seed, so their errors are correlated.
- **The dielectric-Q sweep** compares three assumed values. It is not an uncertainty
  range of the other results. The GHZ fidelity of a row is the `density_fidelity` of the
  `ghz` benchmark at that Q, with the full noise model and the same schedule; a report says
  so in its `assumptions`. A row at the chip's own Q repeats the benchmark. The fidelity
  rises with Q on both presets, but it need not on every chip: where the always-on ZZ
  coupling sets the number, a longer T1 changes it little and can lower it.
- **A circuit with a measurement or reset before its end** has no single ideal final state:
  `Emulator::run` gives NaN as its fidelity, and each trajectory gives one shot.
- By default the CZ gates have the timing and error of qpuforge's abstract CZ model.
  The pulse-level calibration must be asked for in the library; the command-line tool
  does not offer it, and no circuit is simulated at pulse level.
- A pair of qubits that the device table flags as unable to do a CZ (`CZ-INFEASIBLE`,
  `CZ-NEEDS-TUNABLE`) or as colliding in frequency is still used for CZ gates, with the
  normal error. The benchmarks do not repeat the warning: read `warnings` in `device`
  first.

## 7. Provenance policy

- Every report must carry the banner "model-based estimate, not a measurement".
- Every report must name the atomforge and qpuforge commits it was built with,
  and the content hashes of the chip description and materials file used. It names the
  version of quantumn_emulator but not its commit. Two reports with the same seed, chip and
  library commits can differ when this repository changed in between, so note its commit
  yourself.
- Every materials value must show where it comes from: a value from a materials file with
  the provenance tag of that file, any other value with its source (chip file, preset or
  qpuforge's default). Every value of a sweep is labelled `assumed`.
- Fixtures use generated chips, qpuforge's built-in presets and copies of qpuforge's
  hand-written materials test files only. The repository is public: no data that
  identifies a real device, organisation, site or supplier belongs in code, fixtures, docs
  or outputs. The `docs_banner` test checks the banner and scans `README.md` and
  `docs/*.md` for a denylist of such words. Code, fixtures, reports and other Markdown files
  are not scanned: it is a guard against accidents, not a complete audit.
