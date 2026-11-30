// Smoke test: both sibling libraries compile together and the minimal interface behaves.
#include <quantumn_emulator/quantumn_emulator.hpp>

#include <cmath>
#include <cstdio>
#include <stdexcept>

static int failures = 0;
#define CHECK(cond)                                                     \
    do {                                                                \
        if (!(cond)) { std::printf("FAIL %s:%d: %s\n", __FILE__, __LINE__, #cond); ++failures; } \
    } while (0)

int main() {
    using namespace quantumn_emulator;

    EmulatedChip chip(ChipSpec{"smoke", 2, "A1 (fcc)", 4.05});

    // Logical side (qpuforge): a Bell pair gives 1/2 on |00> and |11>.
    qpuforge::Circuit bell = chip.new_circuit("bell");
    bell.h(0);
    bell.cx(0, 1);
    const auto p = chip.ideal_probabilities(bell);
    CHECK(p.size() == 4);
    CHECK(std::abs(p[0] - 0.5) < 1e-12);
    CHECK(std::abs(p[3] - 0.5) < 1e-12);
    CHECK(std::abs(p[1]) < 1e-12 && std::abs(p[2]) < 1e-12);

    // Substrate side (atomforge): conventional fcc cell, 4 atoms, volume a^3.
    const atomforge::Structure cell = chip.substrate_cell();
    CHECK(cell.size() == 4);
    CHECK(std::abs(cell.volume() - 4.05 * 4.05 * 4.05) < 1e-9);

    // Guards.
    bool threw = false;
    try { EmulatedChip bad(ChipSpec{"bad", 0, "A1 (fcc)", 4.05}); } catch (const std::invalid_argument&) { threw = true; }
    CHECK(threw);
    threw = false;
    try { EmulatedChip(ChipSpec{"bad", 2, "no-such-prototype", 4.05}).substrate_cell(); } catch (const std::invalid_argument&) { threw = true; }
    CHECK(threw);

    if (failures == 0) std::printf("quantumn_emulator %s smoke: OK\n", version());
    return failures == 0 ? 0 : 1;
}
