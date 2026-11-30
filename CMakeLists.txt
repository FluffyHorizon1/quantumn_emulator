cmake_minimum_required(VERSION 3.18)
project(quantumn_emulator VERSION 0.1.0 LANGUAGES CXX)
set(CMAKE_CXX_STANDARD 17)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)
if(NOT CMAKE_BUILD_TYPE AND NOT CMAKE_CONFIGURATION_TYPES)
  set(CMAKE_BUILD_TYPE Release)
endif()

option(QUANTUMN_EMULATOR_BUILD_TESTS "Build the tests/ CTest suite" ON)

# --- Sibling libraries, pinned to exact commits ------------------------------------------------
# Both are header-only. SOURCE_SUBDIR points at a directory with no CMakeLists.txt, so
# FetchContent_MakeAvailable downloads the sources but does not add_subdirectory() them: their
# CLIs, examples and test suites are not built here. We define our own INTERFACE targets over
# their include/ directories instead. Bump a pin by editing the GIT_TAG and re-running CI.
include(FetchContent)
set(QUANTUMN_EMULATOR_ATOMFORGE_COMMIT 2b5be7a9013592d5c0cda67aa1a3468697b66d1c)
set(QUANTUMN_EMULATOR_QPUFORGE_COMMIT  e4f82d4fa6e16313e31e42bd2b7b79867645991f)
FetchContent_Declare(atomforge
  GIT_REPOSITORY https://github.com/FluffyHorizon1/atomforge.git
  GIT_TAG        ${QUANTUMN_EMULATOR_ATOMFORGE_COMMIT}
  SOURCE_SUBDIR  _header_only_no_cmake)
FetchContent_Declare(qpuforge
  GIT_REPOSITORY https://github.com/FluffyHorizon1/qpuforge.git
  GIT_TAG        ${QUANTUMN_EMULATOR_QPUFORGE_COMMIT}
  SOURCE_SUBDIR  _header_only_no_cmake)
FetchContent_MakeAvailable(atomforge qpuforge)

add_library(qe_atomforge INTERFACE)
target_include_directories(qe_atomforge SYSTEM INTERFACE ${atomforge_SOURCE_DIR}/include)
target_compile_definitions(qe_atomforge INTERFACE ATOMFORGE_GIT_COMMIT="${QUANTUMN_EMULATOR_ATOMFORGE_COMMIT}")

add_library(qe_qpuforge INTERFACE)
target_include_directories(qe_qpuforge SYSTEM INTERFACE ${qpuforge_SOURCE_DIR}/include)

# --- quantumn_emulator (header-only) ----------------------------------------------------------
add_library(quantumn_emulator INTERFACE)
add_library(quantumn_emulator::quantumn_emulator ALIAS quantumn_emulator)
target_include_directories(quantumn_emulator INTERFACE ${CMAKE_CURRENT_SOURCE_DIR}/include)
target_link_libraries(quantumn_emulator INTERFACE qe_atomforge qe_qpuforge)
target_compile_definitions(quantumn_emulator INTERFACE QUANTUMN_EMULATOR_VERSION="${PROJECT_VERSION}")

if(MSVC)
  set(QUANTUMN_EMULATOR_COMPILE_OPTIONS /W4 /permissive- /EHsc)
else()
  # -ffp-contract=off matches qpuforge: results must not depend on FMA contraction.
  set(QUANTUMN_EMULATOR_COMPILE_OPTIONS -Wall -Wextra -O2 -ffp-contract=off -Wno-unknown-pragmas)
endif()

enable_testing()
if(QUANTUMN_EMULATOR_BUILD_TESTS)
  add_executable(test_quantumn_emulator tests/test_smoke.cpp)
  target_link_libraries(test_quantumn_emulator PRIVATE quantumn_emulator)
  target_compile_options(test_quantumn_emulator PRIVATE ${QUANTUMN_EMULATOR_COMPILE_OPTIONS})
  add_test(NAME smoke COMMAND test_quantumn_emulator)
  set_tests_properties(smoke PROPERTIES LABELS "unit;smoke" TIMEOUT 120)
endif()
