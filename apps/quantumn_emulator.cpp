// quantumn_emulator — the command-line tool: `quantumn_emulator run ...` (see include/quantumn_emulator/cli.hpp).
#include <quantumn_emulator/cli.hpp>

#include <iostream>
#include <string>
#include <vector>

int main(int argc, char** argv) {
    std::vector<std::string> args(argv + 1, argv + argc);
    return quantumn_emulator::cli_main(args, std::cout, std::cerr);
}
