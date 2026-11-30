// The dependency pins and versions are visible from code and match CMakeLists.txt.
#include <quantumn_emulator/quantumn_emulator.hpp>

#include <cstdio>
#include <cstring>
#include <regex>
#include <string>

static int failures = 0;
#define CHECK(cond)                                                     \
    do {                                                                \
        if (!(cond)) { std::printf("FAIL %s:%d: %s\n", __FILE__, __LINE__, #cond); ++failures; } \
    } while (0)

static bool is_sha(const std::string& s) { return std::regex_match(s, std::regex("^[0-9a-f]{40}$")); }
static bool is_semver(const std::string& s) { return std::regex_match(s, std::regex("^[0-9]+\\.[0-9]+\\.[0-9]+$")); }

int main() {
    const auto p = quantumn_emulator::dependency_pins();
    CHECK(is_sha(p.atomforge_commit));
    CHECK(is_sha(p.qpuforge_commit));
    CHECK(is_semver(p.atomforge_version));
    CHECK(is_semver(p.qpuforge_version));
    CHECK(std::strcmp(p.atomforge_commit, EXPECT_ATOMFORGE_COMMIT) == 0);
    CHECK(std::strcmp(p.qpuforge_commit, EXPECT_QPUFORGE_COMMIT) == 0);
    // atomforge's sidecar writer records the commit it was built from; here that is the pin.
    CHECK(std::strcmp(ATOMFORGE_GIT_COMMIT, EXPECT_ATOMFORGE_COMMIT) == 0);
    std::printf("atomforge %s @ %s\nqpuforge  %s @ %s\n", p.atomforge_version, p.atomforge_commit, p.qpuforge_version,
                p.qpuforge_commit);
    return failures == 0 ? 0 : 1;
}
