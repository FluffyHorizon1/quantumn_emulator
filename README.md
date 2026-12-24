# quantumn_emulator

A C++17 library and command-line tool for emulating quantum chips in software, so
that designs and the code that drives them can be developed and tested before (and
alongside) real hardware.

It is built on two Secured Cyber Solutions libraries:

- **[qpuforge](https://github.com/FluffyHorizon1/qpuforge)**: qubit and QPU
  modelling (circuits, compilation to native gates, noise and whole-processor
  emulation).
- **[atomforge](https://github.com/FluffyHorizon1/atomforge)**: atomic and
  materials physics (crystal structures, interatomic potentials, relaxation).

## Status

> **Every result from this project is a model-based estimate, not a measurement.**
> It is computed from simplified models using assumed input values and has not been
> validated against hardware. See [docs/LIMITATIONS.md](docs/LIMITATIONS.md) and the
> [design note](docs/DESIGN.md).

**Early version (v0.1.0).** What exists today:

- **Chips** (`Chip`): a qpuforge chip file, a generated chip or a preset, with an
  optional materials file (`forge.materials.v0`). Content hashes and the source of
  each materials value are kept with the chip.
- **Device parameters** (`DeviceModel`): frequencies, anharmonicities, couplings, idle
  ZZ, T1, T2, and gate and readout errors, from qpuforge's lumped-element model and the
  control errors given in the chip file, as a JSON table. A pulse-level calibration of the
  CZ gates is available on request for chips with a physical coupler model.
- **Noisy runs** (`NoiseSpec`, `Emulator`): a circuit is compiled for the chip and run
  as state-vector trajectories or, up to 10 active qubits, exactly on a density matrix.
  Noise sources can be switched off by name.
- **Benchmarks**: GHZ state fidelity, single-qubit Clifford randomized benchmarking and
  surface-code memory.
- **Reports** (`run_report` and the `quantumn_emulator` command): one JSON file with the
  device table, the benchmarks, a sweep over assumed dielectric quality factors, the
  commits of both libraries and the content hashes.
- **Ideal probabilities** (`EmulatedChip`, the first scaffold): noise-free basis-state
  probabilities of a logical circuit of gates with up to 24 qubits; measurements and
  resets in the circuit are ignored. Its `substrate_cell()` builds an atomforge unit
  cell, which does not feed any qubit parameter.

Not there yet: a link from atomistic results to qubit behaviour (atomforge supplies no
materials values today), pulse-level simulation of whole circuits, and leakage or
time-correlated noise in the runs of circuits.

## Building

Requires CMake 3.18+, Git and a C++17 compiler; CI builds and tests with GCC and Clang on
Linux. atomforge and qpuforge are header-only. The first configure step downloads them
from GitHub (CMake `FetchContent`) at the commits pinned in `CMakeLists.txt`; only their
headers are used.

```sh
cmake -S . -B build -DCMAKE_BUILD_TYPE=Release
cmake --build build --parallel
(cd build && ctest --output-on-failure)
```

The build also makes the command-line tool, `build/quantumn_emulator`. The tests are
`smoke`, `pins` (dependency pins and versions match `CMakeLists.txt`), `docs_banner`
(the provenance policy of these documents), `chip`, `device`, `emulate`, `idle`, `rb`,
`memory`, `report` and `tool_without_tests` (with the tests switched off the tool is still
built). Three slower cross-checks (`chip_atomforge_roundtrip`,
`device_pulse_level_cz`, `memory_statevector`) are registered only when configured with
`-DQUANTUMN_EMULATOR_SLOW_TESTS=ON`; `ctest -L slow` selects them.
[Section 5 of the design note](docs/DESIGN.md#5-numerical-checks) says what is compared
with what, and how closely. Two more options are on by default:
`QUANTUMN_EMULATOR_BUILD_TESTS` (build the tests) and `QUANTUMN_EMULATOR_OPENMP` (use
OpenMP if it is found; the results do not depend on the number of threads).

On Windows the library, the tool and the test programs build with MinGW-w64 (GCC 13), and
the test programs pass under Wine. MSVC has not been tried, and CI does not cover Windows.

## Usage

### Command line

```sh
./build/quantumn_emulator run --preset gen0_surface17 --bench ghz,rb1q,memory --out report.json
```

| Option | Meaning |
|---|---|
| `--chip <file>` | a qpuforge chip file; give either this or `--preset` |
| `--preset <name>` | `line5` (a line of 5 qubits) or `gen0_surface17` (a distance-3 surface-code chip); both have fixed couplings |
| `--materials <file>` | apply a `forge.materials.v0` materials file to the chip. A quality factor changes T1; a gap changes the frequency of every qubit, because the junction resistances stay as they are |
| `--bench <list>` | any of `ghz`, `rb1q`, `memory`, separated by commas; default `ghz,rb1q`. `memory` needs a surface-code chip. The dielectric-Q sweep always runs. `ghz` and the sweep need up to five connected qubits; on a chip in separate pieces the run can end with "chip graph is disconnected" although one piece has five |
| `--seed <n>` | seed of the random numbers, default 1; with the same chip, options and build, the same seed gives the same report |
| `--out <file>` | where to write the report; default: standard output |

The tool runs these built-in experiments only. A circuit of your own, written in C++ or
read with `qpuforge::load_qasm` (a subset of OpenQASM 2.0), is run with the library.
`quantumn_emulator --help` prints the options.

The exit status is 0 when the report was made, 1 when the run fails (for example, a chip
file that cannot be read, an unknown preset, or `memory` on a chip that is not a surface
code) and 2 for a wrong command line (an unknown option or benchmark, a missing value, a
bad seed). Status 0 does not mean that every benchmark gave a number: when the decay fit
of `rb1q` fails, `fit` says why and the error per Clifford is `null`.

The report holds, in this order: the schema name and the banner; the seed; the commits of
both libraries (`pins`); where the chip and the materials values come from, with their
hashes (`provenance`; a preset is an "in-memory design" there, and `device` holds the
design's own name, "5-qubit line" for `line5`, not the name given to `--preset`);
how many values of the materials file were applied (`materials`); the parameter table
(`device`); the results (`benchmarks`); the dielectric-Q sweep (`sweep_Q_dielectric`); and
the `assumptions`.

### Library

Another CMake project adds this repository and links its target:

```cmake
set(QUANTUMN_EMULATOR_BUILD_TESTS OFF CACHE BOOL "" FORCE)
add_subdirectory(quantumn_emulator)
target_link_libraries(my_program PRIVATE quantumn_emulator::quantumn_emulator)
```

```cpp
#include <quantumn_emulator/quantumn_emulator.hpp>
#include <iostream>

int main() {
    using namespace quantumn_emulator;
    const Chip chip = Chip::from_design(preset_design("gen0_surface17"));
    const DeviceModel device = DeviceModel::build(chip);   // frequencies, T1, T2, gate errors
    NoiseSpec noise = NoiseSpec::from(chip, device);       // the noise model of this chip
    noise.off("zz");                                       // switch a source off by name
    const Emulator emulator(chip, device, noise);

    RunConfig exact;
    exact.backend = Backend::Density;                      // the default is Trajectories
    const Result r = emulator.run(qpuforge::ghz(5), exact);
    std::cout << "GHZ-5 fidelity (a model-based estimate): " << r.fidelity << "\n";
}
```

For ideal, noise-free probabilities no chip design is needed:

```cpp
quantumn_emulator::EmulatedChip chip({"demo", 2, "A1 (fcc)", 4.05});
auto c = chip.new_circuit("bell");
c.h(0);
c.cx(0, 1);
auto p = chip.ideal_probabilities(c);   // {0.5, 0, 0, 0.5}
auto cell = chip.substrate_cell();      // 4-atom fcc cell, a = 4.05 Å
```

## Licence

Proprietary. Copyright (c) 2026 Secured Cyber Solutions Ltd. See
[LICENSE](LICENSE) and [NOTICE](NOTICE). Being able to view this repository
on GitHub does not grant any right to use, copy, modify or distribute it.
