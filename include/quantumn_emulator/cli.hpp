// quantumn_emulator — command-line interface (the `quantumn_emulator` executable is a thin main() over cli_main).
//
//   quantumn_emulator run (--chip <file> | --preset line5|gen0_surface17) [--materials <sidecar>]
//                         [--bench ghz,rb1q,memory] [--seed N] [--out report.json]
//                         [--sweep-q LO,NOMINAL,HI --sweep-reason TEXT]
//
// Exit status: 0 on success, 2 for a usage error (unknown option, missing argument), 1 when the run fails (for
// example a missing or malformed input file). Messages go to the error stream.
#pragma once

#include "report.hpp"

#include <algorithm>
#include <cmath>
#include <fstream>
#include <iostream>
#include <sstream>
#include <stdexcept>
#include <string>
#include <vector>

namespace quantumn_emulator {

inline const char* cli_usage() {
    return "usage: quantumn_emulator run (--chip <file> | --preset line5|gen0_surface17) [--materials <sidecar>]\n"
           "                             [--bench ghz,rb1q,memory] [--seed N] [--out report.json]\n"
           "                             [--sweep-q LO,NOMINAL,HI --sweep-reason TEXT]\n"
           "  --chip FILE        chip description (qpuforge chip JSON)\n"
           "  --preset NAME      line5 (generated 5-qubit line) or gen0_surface17 (qpuforge's d=3 surface-code preset)\n"
           "  --materials FILE   forge.materials.v0 sidecar applied to the chip before the device model\n"
           "  --bench LIST       benchmarks, comma-separated (default: ghz,rb1q, plus memory on a surface-code chip)\n"
           "  --seed N           random seed (default 1234)\n"
           "  --out FILE         write report.json there (default: standard output)\n"
           "  --sweep-q L,N,H    also report an assumed range of the dielectric quality factor (needs --sweep-reason)\n"
           "All numbers in the report are model-based estimates, not measurements.\n";
}

struct CliUsageError : std::runtime_error {
    using std::runtime_error::runtime_error;
};

struct CliOptions {
    ReportOptions report;
    std::string out;   // --out; empty: standard output
};

namespace cli_detail {
inline std::vector<std::string> split(const std::string& s, char sep) {
    std::vector<std::string> out;
    std::string cur;
    for (char c : s) {
        if (c == sep) { out.push_back(cur); cur.clear(); }
        else cur += c;
    }
    out.push_back(cur);
    return out;
}
inline double parse_number(const std::string& s, const std::string& opt) {
    std::size_t pos = 0;
    double v = 0;
    try {
        v = std::stod(s, &pos);
    } catch (const std::exception&) {
        throw CliUsageError(opt + ": '" + s + "' is not a number");
    }
    if (pos != s.size()) throw CliUsageError(opt + ": '" + s + "' is not a number");
    return v;
}
} // namespace cli_detail

inline CliOptions parse_cli(const std::vector<std::string>& args) {
    if (args.empty()) throw CliUsageError("no command given");
    if (args[0] != "run") throw CliUsageError("unknown command '" + args[0] + "' (the command is 'run')");
    CliOptions cli;
    ReportOptions& o = cli.report;
    std::string sweep, reason;
    auto value = [&](std::size_t& i) -> std::string {
        if (i + 1 >= args.size() || (args[i + 1].size() > 1 && args[i + 1].compare(0, 2, "--") == 0))
            throw CliUsageError(args[i] + " needs a value");
        return args[++i];
    };
    for (std::size_t i = 1; i < args.size(); ++i) {
        const std::string& a = args[i];
        if (a == "--chip") o.chip_file = value(i);
        else if (a == "--preset") o.preset = value(i);
        else if (a == "--materials") o.materials_file = value(i);
        else if (a == "--bench") {
            o.benches.clear();
            for (const auto& b : cli_detail::split(value(i), ',')) {
                if (std::find(known_benches().begin(), known_benches().end(), b) == known_benches().end())
                    throw CliUsageError("unknown benchmark '" + b + "' (known: ghz, rb1q, memory)");
                o.benches.push_back(b);
            }
        } else if (a == "--seed") {
            const double s = cli_detail::parse_number(value(i), "--seed");
            if (s < 0 || s > 4294967295.0 || s != std::floor(s)) throw CliUsageError("--seed must be an integer in [0, 2^32)");
            o.seed = unsigned(s);
        } else if (a == "--out") cli.out = value(i);
        else if (a == "--sweep-q") sweep = value(i);
        else if (a == "--sweep-reason") reason = value(i);
        else throw CliUsageError("unknown option '" + a + "'");
    }
    if (o.chip_file.empty() == o.preset.empty()) throw CliUsageError("give exactly one of --chip and --preset");
    if (!o.preset.empty() && std::find(known_presets().begin(), known_presets().end(), o.preset) == known_presets().end())
        throw CliUsageError("unknown preset '" + o.preset + "' (known: line5, gen0_surface17)");
    if (!sweep.empty()) {
        const auto parts = cli_detail::split(sweep, ',');
        if (parts.size() != 3) throw CliUsageError("--sweep-q needs three values LO,NOMINAL,HI");
        if (reason.empty()) throw CliUsageError("--sweep-q needs --sweep-reason (assumed values must say why)");
        o.sweep_Q = Range{cli_detail::parse_number(parts[0], "--sweep-q"), cli_detail::parse_number(parts[1], "--sweep-q"),
                          cli_detail::parse_number(parts[2], "--sweep-q"), reason};
    } else if (!reason.empty()) {
        throw CliUsageError("--sweep-reason without --sweep-q");
    }
    return cli;
}

// Runs the command line; returns the exit status. `out_path` of --out is written; otherwise the report goes to `out`.
inline int cli_main(const std::vector<std::string>& args, std::ostream& out, std::ostream& err) {
    CliOptions o;
    try {
        o = parse_cli(args);
    } catch (const CliUsageError& e) {
        err << "quantumn_emulator: " << e.what() << "\n" << cli_usage();
        return 2;
    }
    try {
        const qpuforge::Json report = make_report(o.report);
        if (o.out.empty()) {
            report.dump(out);
            out << "\n";
        } else {
            std::ofstream f(o.out);
            if (!f) throw std::runtime_error("cannot write " + o.out);
            report.dump(f);
            f << "\n";
            f.close();
            if (!f) throw std::runtime_error("cannot write " + o.out);
            err << "wrote " << chip_detail::base_name(o.out) << " (" << report["run"]["chip_name"].str() << "; materials "
                << report["run"]["materials_summary"].str() << "): " << kBanner << "\n";
        }
    } catch (const std::exception& e) {
        err << "quantumn_emulator: " << e.what() << "\n";
        return 1;
    }
    return 0;
}

} // namespace quantumn_emulator
