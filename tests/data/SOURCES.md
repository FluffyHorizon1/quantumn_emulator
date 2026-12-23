# Test data: sources

The sidecar files are byte-for-byte copies of qpuforge test fixtures, taken at the qpuforge commit pinned in
`CMakeLists.txt` (`e4f82d4fa6e16313e31e42bd2b7b79867645991f`). They are not edited here; the tests check their
content hashes so that an accidental edit fails.

| File | Copied from | What it is |
|---|---|---|
| `materials-contract-CuAu.json` | qpuforge `tests/data/materials-contract-CuAu.json` | A `forge.materials.v0` sidecar in the layout atomforge's writer produces for a Cu-Au search. All three quantities are `null` placeholders (provenance `placeholder`): atomforge does not compute them. Its `produced_by.commit` is a dummy value in the fixture. |
| `materials-loss-tangent.json` | qpuforge `tests/data/materials-loss-tangent.json` | A hand-written sidecar with an **assumed** `loss_tangent` of 2.5e-7 (provenance `assumed`); `Q_dielectric` is null and `junction_gap_ueV` is a null placeholder. Used to check that the Q = 1 / loss_tangent conversion is applied only when the caller opts in. |
| `materials-values.json` | qpuforge `tests/data/materials-values.json` | A hand-written sidecar with **assumed** values (provenance `assumed`): `Q_dielectric` = 1e6 and `junction_gap_ueV` = 190; `loss_tangent` is null. These are typed-in numbers for testing the plumbing, not materials results. |

The chip designs used by the tests are generated in-process with `qpuforge::generate` or built from qpuforge's
presets; no chip file is stored here.

## Golden files

Written by a test's own `write-golden` mode from the code of the commit that adds them, and reviewed before
committing. They pin the numbers so that a change in the model, the pins or the code shows up as a failing test; the
file is then regenerated on purpose and the diff reviewed. They are model-based estimates, not measurements.

| File | Written by | Compared |
|---|---|---|
| `golden-device-line3.json` | `test_device write-golden <path>` (QE-4) | every number to 1e-9 relative, other values exactly |
| `golden-report-line5.json` | `test_report write-golden <path>` (QE-9) | key structure; benchmark values within 4 standard errors; other numbers to 1e-9 relative |
