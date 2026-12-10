# quantumn_emulator

A C++17 library for emulating quantum and atomic-scale chips in software, so that
designs and the code that drives them can be developed and tested before (and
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

**Early scaffold (v0.1.0).** What exists today:

- `quantumn_emulator::EmulatedChip`, configured by a `ChipSpec`
  (qubit count, substrate prototype, lattice constant);
- ideal (noise-free) basis-state probabilities of a logical circuit, evaluated
  with qpuforge's state-vector simulator (up to 24 qubits);
- the chip's substrate unit cell, built with atomforge. The scaffold's `substrate_cell()`
  does not feed any qubit parameter; there is no link from atomistic results to qubit behaviour yet;
- one smoke test.

Not yet implemented: noise and calibration models, pulse-level control, and
any link from material properties to qubit parameters. Results from this
version are idealised and are not predictions of real device behaviour.

## Building

Requires CMake 3.18+ and a C++17 compiler (GCC, Clang or MSVC). atomforge and
qpuforge are header-only and are downloaded by CMake `FetchContent` at the
commits pinned in `CMakeLists.txt`; only their headers are used.

```sh
cmake -S . -B build -DCMAKE_BUILD_TYPE=Release
cmake --build build --parallel
ctest --test-dir build --output-on-failure
```

On Windows, open the folder in Visual Studio (CMake project) or run the same
commands from a Developer Command Prompt.

## Usage

```cpp
#include <quantumn_emulator/quantumn_emulator.hpp>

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
