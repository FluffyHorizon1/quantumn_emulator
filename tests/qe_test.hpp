// Small helpers shared by the quantumn_emulator tests: CHECK macros, file helpers, tolerances.
#pragma once

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <fstream>
#include <limits>
#include <sstream>
#include <stdexcept>
#include <string>

namespace qe_test {

inline int& failures() {
    static int n = 0;
    return n;
}

// |a - b| <= tol * max(|a|, |b|) for finite values; a value that is not finite (inf, nan) is close only to itself.
inline bool rel_close(double a, double b, double tol) {
    if (!std::isfinite(a) || !std::isfinite(b)) return a == b;
    return std::abs(a - b) <= tol * std::max(std::abs(a), std::abs(b));
}
inline double rel_diff(double a, double b) {
    if (!std::isfinite(a) || !std::isfinite(b)) return a == b ? 0.0 : std::numeric_limits<double>::infinity();
    const double m = std::max(std::abs(a), std::abs(b));
    return m == 0 ? 0.0 : std::abs(a - b) / m;
}

inline std::string slurp(const std::string& path) {
    std::ifstream f(path, std::ios::binary);
    if (!f) throw std::runtime_error("test: cannot open " + path);
    std::stringstream ss;
    ss << f.rdbuf();
    return ss.str();
}
inline void write_file(const std::string& path, const std::string& text) {
    std::ofstream f(path, std::ios::binary);
    f << text;
    if (!f) throw std::runtime_error("test: cannot write " + path);
}

#ifdef QE_TEST_DATA_DIR
inline std::string data_path(const std::string& name) { return std::string(QE_TEST_DATA_DIR) + "/" + name; }
#endif
#ifdef QE_TEST_TMPDIR
inline std::string tmp_path(const std::string& name) { return std::string(QE_TEST_TMPDIR) + "/" + name; }
#endif

// Runs f; returns true if it threw std::exception (message stored in *msg).
template <class F>
bool throws(F&& f, std::string* msg = nullptr) {
    try {
        f();
    } catch (const std::exception& e) {
        if (msg) *msg = e.what();
        return true;
    }
    return false;
}

inline bool contains(const std::string& s, const std::string& sub) { return s.find(sub) != std::string::npos; }

inline int finish(const char* name) {
    if (failures() == 0) std::printf("%s: OK\n", name);
    else std::printf("%s: %d failure(s)\n", name, failures());
    return failures() == 0 ? 0 : 1;
}

} // namespace qe_test

#define CHECK(cond)                                                                      \
    do {                                                                                 \
        if (!(cond)) {                                                                   \
            std::printf("FAIL %s:%d: %s\n", __FILE__, __LINE__, #cond);                  \
            ++qe_test::failures();                                                       \
        }                                                                                \
    } while (0)

// CHECK with a printf-style explanation, printed only on failure.
#define CHECKF(cond, ...)                                                                \
    do {                                                                                 \
        if (!(cond)) {                                                                   \
            std::printf("FAIL %s:%d: %s: ", __FILE__, __LINE__, #cond);                  \
            std::printf(__VA_ARGS__);                                                    \
            std::printf("\n");                                                           \
            ++qe_test::failures();                                                       \
        }                                                                                \
    } while (0)
