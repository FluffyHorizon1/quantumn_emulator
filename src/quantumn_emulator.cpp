// quantumn_emulator run — chip and sidecar to report.json.
#include <quantumn_emulator/quantumn_emulator.hpp>

#include <cerrno>
#include <cstdlib>
#include <fstream>
#include <iostream>
#include <limits>
#include <sstream>
#include <string>
#include <vector>

namespace {

void usage(std::ostream& out) {
    out << "usage: quantumn_emulator run (--chip <file> | --preset line5|gen0_surface17)\n"
           "         [--materials <sidecar>] [--bench ghz,rb1q,memory] [--seed <n>] [--out <file>]\n"
           "Writes a report whose numbers are model-based estimates. A missing flag or an unknown\n"
           "option is an error.\n";
}

std::vector<std::string> split_commas(const std::string& s) {
    std::vector<std::string> out;
    std::string cur;
    for (char c : s) {
        if (c == ',') {
            if (!cur.empty()) out.push_back(cur);
            cur.clear();
        } else {
            cur.push_back(c);
        }
    }
    if (!cur.empty()) out.push_back(cur);
    return out;
}

} // namespace

int main(int argc, char** argv) {
    if (argc < 2) {
        usage(std::cerr);
        return 2;
    }
    const std::string cmd = argv[1];
    if (cmd == "--help" || cmd == "-h" || cmd == "help") {
        usage(std::cout);
        return 0;
    }
    if (cmd != "run") {
        std::cerr << "unknown command '" << cmd << "'\n";
        usage(std::cerr);
        return 2;
    }

    std::string chip_path, preset, materials, out_path, bench = "ghz,rb1q";
    unsigned seed = 1;
    for (int i = 2; i < argc; ++i) {
        const std::string a = argv[i];
        auto need = [&](const char* flag) -> std::string {
            if (i + 1 >= argc) {
                std::cerr << flag << " needs a value\n";
                std::exit(2);
            }
            return argv[++i];
        };
        if (a == "--chip") chip_path = need("--chip");
        else if (a == "--preset") preset = need("--preset");
        else if (a == "--materials") materials = need("--materials");
        else if (a == "--out") out_path = need("--out");
        else if (a == "--bench") bench = need("--bench");
        else if (a == "--seed") {
            const std::string v = need("--seed");
            // std::stoul accepts a leading '-' and wraps, and a value above UINT_MAX would be truncated by the
            // cast to unsigned. Digits only, and only what fits in unsigned.
            bool digits = !v.empty();
            for (char c : v)
                if (c < '0' || c > '9') digits = false;
            errno = 0;
            char* end = nullptr;
            const unsigned long long n = digits ? std::strtoull(v.c_str(), &end, 10) : 0;
            if (!digits || end != v.c_str() + v.size() || errno == ERANGE || n > std::numeric_limits<unsigned>::max()) {
                std::cerr << "seed is not an unsigned integer: " << v << "\n";
                return 2;
            }
            seed = static_cast<unsigned>(n);
        } else {
            std::cerr << "unknown option '" << a << "'\n";
            usage(std::cerr);
            return 2;
        }
    }
    if (chip_path.empty() == preset.empty()) {
        std::cerr << "pass exactly one of --chip and --preset\n";
        usage(std::cerr);
        return 2;
    }

    quantumn_emulator::ReportOptions opt;
    opt.seed = seed;
    opt.ghz = opt.rb1q = opt.memory = false;
    if (bench.empty()) {
        std::cerr << "--bench is empty\n";
        return 2;
    }
    bool any_bench = false;
    for (const auto& name : split_commas(bench)) {
        if (name == "ghz") opt.ghz = true;
        else if (name == "rb1q") opt.rb1q = true;
        else if (name == "memory") opt.memory = true;
        else {
            std::cerr << "unknown benchmark '" << name << "' (known: ghz, rb1q, memory)\n";
            return 2;
        }
        any_bench = true;
    }
    if (!any_bench) {
        std::cerr << "--bench names no benchmark\n";
        return 2;
    }

    try {
        quantumn_emulator::Chip chip = chip_path.empty()
                                            ? (materials.empty() ? quantumn_emulator::Chip::from_design(quantumn_emulator::preset_design(preset))
                                                                 : quantumn_emulator::Chip::from_design_and_sidecar_file(quantumn_emulator::preset_design(preset), materials))
                                            : quantumn_emulator::Chip::from_files(chip_path, materials);
        const qpuforge::Json report = quantumn_emulator::run_report(chip, opt);
        std::ostringstream text;
        report.dump(text);
        text << "\n";
        if (out_path.empty()) {
            std::cout << text.str() << std::flush;
            if (!std::cout) {
                std::cerr << "cannot write the report to standard output\n";
                return 1;
            }
        } else {
            std::ofstream f(out_path, std::ios::binary);
            if (!f) {
                std::cerr << "cannot write " << out_path << "\n";
                return 1;
            }
            f << text.str();
            f.close();   // a small report is still in the stream's buffer: write it now, so that a failure is seen
            if (!f) {
                std::cerr << "cannot write " << out_path << "\n";
                return 1;
            }
        }
    } catch (const std::exception& e) {
        std::cerr << e.what() << "\n";
        return 1;
    }
    return 0;
}
