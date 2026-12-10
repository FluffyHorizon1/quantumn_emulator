# Limitations: what quantumn_emulator is not

> **Status: model-based estimate, not a measurement.** Every number this project
> produces, now or in the planned MVP, comes from a simplified model that is run
> on **assumed** input values. None of it has been compared with a physical device.

This page is the short list of reasons not to over-read a result. It applies to
the current scaffold (v0.1.0) and to the planned MVP described in
[DESIGN.md](DESIGN.md). Anything listed under "not implemented" does not exist
yet.

## 1. Not validated against hardware

- No output has been compared with data from a physical chip. The project makes
  no claim about the accuracy of its estimates, and nothing here should be read
  as a performance, yield or reliability prediction for any real device.
- qpuforge has a characterisation interface intended for a future comparison
  against measured data. It is outside the MVP, so no comparison is planned in
  this repository yet.
- The planned benchmark numbers (state fidelity, randomized-benchmarking error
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
- Therefore the MVP uses **assumed** values: numbers typed in by a person, with a
  stated range and a provenance tag of `assumed` or `literature`. Reports must
  show those tags. The emulator will not invent a materials value, and it must
  say plainly when a materials file changed nothing.
- The scaffold's `EmulatedChip::substrate_cell()` builds an atomforge unit cell,
  but it **does not feed any qubit parameter**. Today there is no link from
  atomistic results to qubit behaviour.

## 3. One chip-wide dielectric quality factor

qpuforge models dielectric loss with a single quality factor for the whole chip
(decay rate = 2πf / Q). Consequences:

- no participation ratios, so no distinction between surfaces, interfaces and
  bulk;
- no two-level-system spectra, and no frequency or temperature dependence of the
  loss;
- Q = 1/tanδ holds only under a uniform-loss assumption, and only when that
  option is chosen explicitly.

Any future atomforge loss value can only mean "one effective number for the
whole chip".

## 4. Markovian, qubit-level noise

In the state-vector path the noise is memoryless and acts per qubit:

- exponential energy relaxation and dephasing per time step, residual thermal
  population, static ZZ coupling and near-resonant exchange;
- Pauli-type control errors sized from an assumed gate infidelity, and a simple
  readout and reset error;
- single-qubit gates are not pulse-simulated.

It does **not** include: 1/f or other time-correlated noise, coherent
miscalibration, drive crosstalk, two-level-system defects, quasiparticle bursts
(a simplified version exists only in the error-correction frame model), or
leakage out of the qubit subspace in the state-vector emulator.

## 5. Scale limits

- The scaffold's ideal evaluation allows up to 24 qubits and its memory use
  grows as 2^n.
- The exact density-matrix backend that qpuforge provides is limited upstream to
  10 active qubits.
- Trajectory (state-vector) runs are expected to be practical to roughly 20 to 25
  active qubits. This is an estimate and has not been measured in this repo.
- Error-correction memory experiments use a Pauli-frame model, which handles
  Clifford circuits only.

## 6. Scaffold status

Version 0.1.0 evaluates ideal (noise-free) circuits and builds a substrate unit
cell. It has no noise or calibration model, no pulse-level control, no
benchmarks and no report format. Results from it are idealised.

## 7. Provenance policy

- Every report must carry the banner "model-based estimate, not a measurement".
- Every report must name the atomforge and qpuforge commits it was built with,
  and the content hashes of the chip description and materials file used.
- Every materials value must show its provenance tag (`assumed`, `literature` or
  `placeholder`) and the range that was swept.
- Fixtures use generated chips and qpuforge's built-in presets only. The
  repository is public: no data that identifies a real device, organisation,
  site or supplier belongs in code, fixtures, docs or outputs. The
  `docs_banner` test checks the banner and scans the Markdown for a denylist of
  such words; it is a guard against accidents, not a complete audit.
