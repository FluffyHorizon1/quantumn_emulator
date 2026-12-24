// quantumn_emulator — EmulatedChip, the ideal-only interface of the first scaffold, and the dependency pins
//
// An EmulatedChip holds two models side by side:
//   * the substrate: an atomistic unit cell built with atomforge from a prototype name and a lattice constant (no
//     element is set);
//   * the logical processor: qubit circuits evaluated with qpuforge.
//
// It gives ideal (noise-free) state-vector probabilities of a logical circuit of gates (measurements and resets in the
// circuit are ignored) and builds the substrate cell. Nothing links the two: the cell feeds no qubit parameter. For a
// chip with device parameters and noise, use Chip (chip.hpp), DeviceModel (device.hpp) and Emulator (emulate.hpp).
#pragma once

#include <atomforge/atomforge.hpp>
#include <qpuforge/qpuforge.hpp>

#include <cmath>
#include <cstddef>
#include <stdexcept>
#include <string>
#include <utility>
#include <vector>

namespace quantumn_emulator {

inline const char* version() {
#ifdef QUANTUMN_EMULATOR_VERSION
    return QUANTUMN_EMULATOR_VERSION;
#else
    return "unknown";
#endif
}

// The atomforge / qpuforge commits and versions this build was configured with (CMakeLists.txt pins).
struct DependencyPins { const char *atomforge_commit, *atomforge_version, *qpuforge_commit, *qpuforge_version; };
inline DependencyPins dependency_pins() {
#if defined(QUANTUMN_EMULATOR_ATOMFORGE_COMMIT) && defined(QUANTUMN_EMULATOR_QPUFORGE_COMMIT) && \
    defined(QUANTUMN_EMULATOR_ATOMFORGE_VERSION) && defined(QUANTUMN_EMULATOR_QPUFORGE_VERSION)
    return {QUANTUMN_EMULATOR_ATOMFORGE_COMMIT, QUANTUMN_EMULATOR_ATOMFORGE_VERSION, QUANTUMN_EMULATOR_QPUFORGE_COMMIT,
            QUANTUMN_EMULATOR_QPUFORGE_VERSION};
#else
    return {"unknown", "unknown", "unknown", "unknown"};
#endif
}

// What to emulate. Kept deliberately small for v0.1.
struct ChipSpec {
    std::string name{"chip"};
    int qubits{2};                              // logical qubits the chip exposes
    std::string substrate_prototype{"A1 (fcc)"};  // atomforge prototype name for the substrate cell
    double lattice_constant_angstrom{4.05};     // cubic edge used to scale the substrate unit cell
};

class EmulatedChip {
public:
    explicit EmulatedChip(ChipSpec spec) : spec_(std::move(spec)) {
        if (spec_.qubits < 1 || spec_.qubits > 24)
            throw std::invalid_argument("quantumn_emulator: qubits must be in [1, 24] for the state-vector backend");
        if (!(spec_.lattice_constant_angstrom > 0))
            throw std::invalid_argument("quantumn_emulator: lattice constant must be positive");
    }

    const ChipSpec& spec() const { return spec_; }

    // Substrate unit cell from atomforge, scaled to the requested lattice constant (Angstrom).
    atomforge::Structure substrate_cell(int species_a = 0, int species_b = 1) const {
        for (const auto& p : atomforge::prototypes()) {
            if (p.name == spec_.substrate_prototype) {
                atomforge::Structure s = p.build(species_a, species_b);
                const double a = spec_.lattice_constant_angstrom;
                s.deform(atomforge::Mat3::diag(a, a, a));
                return s;
            }
        }
        throw std::invalid_argument("quantumn_emulator: unknown atomforge prototype '" + spec_.substrate_prototype + "'");
    }

    // An empty circuit sized to this chip.
    qpuforge::Circuit new_circuit(const std::string& name = "circuit") const {
        qpuforge::Circuit c;
        c.n = spec_.qubits;
        c.name = name;
        return c;
    }

    // Ideal (noise-free) basis-state probabilities of a logical circuit, via qpuforge.
    // Index i is the computational basis state with qubit k in bit k.
    std::vector<double> ideal_probabilities(const qpuforge::Circuit& c) const {
        if (c.n != spec_.qubits)
            throw std::invalid_argument("quantumn_emulator: circuit width does not match the chip");
        const qpuforge::StateVector psi = qpuforge::simulate_logical(c);
        const auto& amps = psi.amps();
        std::vector<double> p(amps.size());
        for (std::size_t i = 0; i < amps.size(); ++i) p[i] = std::norm(amps[i]);
        return p;
    }

private:
    ChipSpec spec_;
};

} // namespace quantumn_emulator
