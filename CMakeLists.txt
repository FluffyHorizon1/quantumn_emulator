cmake_minimum_required(VERSION 3.18)
project(quantumn_emulator VERSION 0.1.0 LANGUAGES CXX)
set(CMAKE_CXX_STANDARD 17)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)
if(NOT CMAKE_BUILD_TYPE AND NOT CMAKE_CONFIGURATION_TYPES)
  set(CMAKE_BUILD_TYPE Release)
endif()

option(QUANTUMN_EMULATOR_BUILD_TESTS "Build the tests/ CTest suite" ON)
# Tests labelled "slow" (an in-process atomforge search, state-vector QEC cross-checks, ...) are registered only when
# this is ON, so a plain `ctest` stays fast. Configure with it ON for a full run (`ctest -L slow` selects them).
option(QUANTUMN_EMULATOR_SLOW_TESTS "Also register the tests labelled slow" OFF)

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

# --- Pin and version checks (QE-1) ------------------------------------------------------------
# The fetched checkout must be at the pinned commit. Skipped with a warning when the sources carry no git metadata
# (e.g. a FETCHCONTENT_SOURCE_DIR_<NAME> override pointing at an export).
find_package(Git QUIET)
foreach(dep atomforge qpuforge)
  string(TOUPPER ${dep} DEP)
  set(_pin ${QUANTUMN_EMULATOR_${DEP}_COMMIT})
  if(GIT_FOUND AND EXISTS ${${dep}_SOURCE_DIR}/.git)
    execute_process(COMMAND ${GIT_EXECUTABLE} rev-parse HEAD WORKING_DIRECTORY ${${dep}_SOURCE_DIR}
                    OUTPUT_VARIABLE _head OUTPUT_STRIP_TRAILING_WHITESPACE RESULT_VARIABLE _rc ERROR_QUIET)
    if(NOT _rc EQUAL 0 OR NOT _head STREQUAL _pin)
      message(FATAL_ERROR "${dep}: fetched checkout is at '${_head}', but the pin is ${_pin}")
    endif()
  else()
    message(WARNING "${dep}: no git metadata in ${${dep}_SOURCE_DIR}; cannot check the pin ${_pin}")
  endif()
  # The libraries carry their version only in project(... VERSION ...); read it from there.
  file(STRINGS ${${dep}_SOURCE_DIR}/CMakeLists.txt _proj REGEX "^project\\(${dep} VERSION [0-9]+\\.[0-9]+\\.[0-9]+")
  string(REGEX MATCH "[0-9]+\\.[0-9]+\\.[0-9]+" QUANTUMN_EMULATOR_${DEP}_VERSION "${_proj}")
  if(NOT QUANTUMN_EMULATOR_${DEP}_VERSION)
    message(FATAL_ERROR "${dep}: could not read project(${dep} VERSION x.y.z) from its CMakeLists.txt")
  endif()
endforeach()
# Headers only: none of the libraries' own targets may exist in this build.
foreach(t atomforge atomforge_cli test_atomforge qpuforge qpuforge_cli test_qpuforge)
  if(TARGET ${t})
    message(FATAL_ERROR "target '${t}' exists: atomforge/qpuforge must be used as headers only (SOURCE_SUBDIR)")
  endif()
endforeach()

add_library(qe_atomforge INTERFACE)
target_include_directories(qe_atomforge SYSTEM INTERFACE ${atomforge_SOURCE_DIR}/include)
target_compile_definitions(qe_atomforge INTERFACE ATOMFORGE_GIT_COMMIT="${QUANTUMN_EMULATOR_ATOMFORGE_COMMIT}")

add_library(qe_qpuforge INTERFACE)
target_include_directories(qe_qpuforge SYSTEM INTERFACE ${qpuforge_SOURCE_DIR}/include)
# qpuforge parallelises trajectories with OpenMP (its own CMake links it when found). Results do not depend on the
# thread count: each trajectory is seeded from (seed, index).
option(QUANTUMN_EMULATOR_OPENMP "Link OpenMP for qpuforge's parallel loops when available" ON)
if(QUANTUMN_EMULATOR_OPENMP)
  find_package(OpenMP)
endif()
if(QUANTUMN_EMULATOR_OPENMP AND OpenMP_CXX_FOUND)
  target_link_libraries(qe_qpuforge INTERFACE OpenMP::OpenMP_CXX)
endif()

# --- quantumn_emulator (header-only) ----------------------------------------------------------
add_library(quantumn_emulator INTERFACE)
add_library(quantumn_emulator::quantumn_emulator ALIAS quantumn_emulator)
target_include_directories(quantumn_emulator INTERFACE ${CMAKE_CURRENT_SOURCE_DIR}/include)
target_link_libraries(quantumn_emulator INTERFACE qe_atomforge qe_qpuforge)
target_compile_definitions(quantumn_emulator INTERFACE
  QUANTUMN_EMULATOR_VERSION="${PROJECT_VERSION}"
  QUANTUMN_EMULATOR_ATOMFORGE_COMMIT="${QUANTUMN_EMULATOR_ATOMFORGE_COMMIT}"
  QUANTUMN_EMULATOR_QPUFORGE_COMMIT="${QUANTUMN_EMULATOR_QPUFORGE_COMMIT}"
  QUANTUMN_EMULATOR_ATOMFORGE_VERSION="${QUANTUMN_EMULATOR_ATOMFORGE_VERSION}"
  QUANTUMN_EMULATOR_QPUFORGE_VERSION="${QUANTUMN_EMULATOR_QPUFORGE_VERSION}")

if(MSVC)
  set(QUANTUMN_EMULATOR_COMPILE_OPTIONS /W4 /permissive- /EHsc)
else()
  # -ffp-contract=off matches qpuforge: results must not depend on FMA contraction.
  set(QUANTUMN_EMULATOR_COMPILE_OPTIONS -Wall -Wextra -O2 -ffp-contract=off)
  if(NOT (QUANTUMN_EMULATOR_OPENMP AND OpenMP_CXX_FOUND))
    list(APPEND QUANTUMN_EMULATOR_COMPILE_OPTIONS -Wno-unknown-pragmas)   # serial build: '#pragma omp' is ignored
  endif()
endif()

# --- The command-line tool (QE-9): quantumn_emulator run ... -> report.json -----------------------
option(QUANTUMN_EMULATOR_BUILD_CLI "Build the quantumn_emulator command-line tool" ON)
if(QUANTUMN_EMULATOR_BUILD_CLI)
  add_executable(quantumn_emulator_cli apps/quantumn_emulator.cpp)
  set_target_properties(quantumn_emulator_cli PROPERTIES OUTPUT_NAME quantumn_emulator)
  target_link_libraries(quantumn_emulator_cli PRIVATE quantumn_emulator)
  target_compile_options(quantumn_emulator_cli PRIVATE ${QUANTUMN_EMULATOR_COMPILE_OPTIONS})
endif()

enable_testing()
if(QUANTUMN_EMULATOR_BUILD_TESTS)
  add_executable(test_quantumn_emulator tests/test_smoke.cpp)
  target_link_libraries(test_quantumn_emulator PRIVATE quantumn_emulator)
  target_compile_options(test_quantumn_emulator PRIVATE ${QUANTUMN_EMULATOR_COMPILE_OPTIONS})
  add_test(NAME smoke COMMAND test_quantumn_emulator)
  set_tests_properties(smoke PROPERTIES LABELS "unit;smoke" TIMEOUT 120)
  # The expected pins reach the test by a separate route (a definition on the test only), so a header or interface
  # definition that drifts from CMakeLists.txt fails here.
  add_executable(test_pins tests/test_pins.cpp)
  target_link_libraries(test_pins PRIVATE quantumn_emulator)
  target_compile_options(test_pins PRIVATE ${QUANTUMN_EMULATOR_COMPILE_OPTIONS})
  target_compile_definitions(test_pins PRIVATE
    EXPECT_ATOMFORGE_COMMIT="${QUANTUMN_EMULATOR_ATOMFORGE_COMMIT}" EXPECT_QPUFORGE_COMMIT="${QUANTUMN_EMULATOR_QPUFORGE_COMMIT}")
  add_test(NAME pins COMMAND test_pins)
  set_tests_properties(pins PROPERTIES LABELS "unit" TIMEOUT 60)

  # Test executables of the MVP: tests/<name>.cpp, with the shared helpers in tests/qe_test.hpp.
  set(QE_TEST_TMPDIR ${CMAKE_CURRENT_BINARY_DIR}/test_tmp)
  file(MAKE_DIRECTORY ${QE_TEST_TMPDIR})
  function(qe_add_test_exe name)
    add_executable(${name} tests/${name}.cpp)
    target_link_libraries(${name} PRIVATE quantumn_emulator)
    target_compile_options(${name} PRIVATE ${QUANTUMN_EMULATOR_COMPILE_OPTIONS})
    target_compile_definitions(${name} PRIVATE QE_TEST_DATA_DIR="${CMAKE_CURRENT_SOURCE_DIR}/tests/data"
                                               QE_TEST_TMPDIR="${QE_TEST_TMPDIR}")
    if(CMAKE_CXX_FLAGS MATCHES "-fsanitize")
      target_compile_definitions(${name} PRIVATE QE_SANITIZED=1)   # wall-clock limits do not apply under sanitizers
    endif()
  endfunction()
  # qe_add_ctest(<test name> <executable> [args...]): a fast unit test.
  function(qe_add_ctest tname exe)
    add_test(NAME ${tname} COMMAND ${exe} ${ARGN})
    set_tests_properties(${tname} PROPERTIES LABELS "unit" TIMEOUT 300)
  endfunction()
  # qe_add_slow_ctest(<test name> <executable> [args...]): registered only with QUANTUMN_EMULATOR_SLOW_TESTS=ON.
  function(qe_add_slow_ctest tname exe)
    if(QUANTUMN_EMULATOR_SLOW_TESTS)
      add_test(NAME ${tname} COMMAND ${exe} ${ARGN})
      set_tests_properties(${tname} PROPERTIES LABELS "slow" TIMEOUT 1800)
    endif()
  endfunction()

  # QE-3: Chip (chip design + forge.materials.v0 sidecar) with provenance
  qe_add_test_exe(test_chip)
  qe_add_ctest(chip test_chip)
  qe_add_slow_ctest(chip_atomforge_roundtrip test_chip slow)

  # QE-4: DeviceModel and the device parameter table
  qe_add_test_exe(test_device)
  qe_add_ctest(device test_device)
  qe_add_slow_ctest(device_pulse_level_cz test_device slow)

  # QE-5: Emulator and NoiseSpec over qpuforge (trajectory and density-matrix backends)
  qe_add_test_exe(test_emulate)
  qe_add_ctest(emulate test_emulate)

  # QE-6: idle schedules and analytic T1 / T2 / thermal checks
  qe_add_test_exe(test_idle)
  qe_add_ctest(idle test_idle)

  # QE-7: single-qubit Clifford randomized benchmarking
  qe_add_test_exe(test_rb)
  qe_add_ctest(rb test_rb)

  # QE-8: surface-code memory over qpuforge QEC
  qe_add_test_exe(test_memory)
  qe_add_ctest(memory test_memory)
  qe_add_slow_ctest(memory_frame_vs_statevector test_memory slow)

  # QE-9: report.json, the CLI and the dielectric-Q sweep
  qe_add_test_exe(test_report)
  qe_add_ctest(report test_report)
  if(QUANTUMN_EMULATOR_BUILD_CLI)
    # The installed tool itself: exit status and messages of the guards, and an end-to-end report.
    set(_cli_check ${CMAKE_COMMAND} -DEXE=$<TARGET_FILE:quantumn_emulator_cli>)
    add_test(NAME cli_usage COMMAND ${_cli_check} -DEXPECT_RC=2 "-DEXPECT_ERR=usage:"
             -P ${CMAKE_CURRENT_SOURCE_DIR}/tests/cli_expect.cmake)
    add_test(NAME cli_unknown_option COMMAND ${_cli_check} "-DARGS=run|--preset|line5|--frobnicate" -DEXPECT_RC=2
             "-DEXPECT_ERR=unknown option '--frobnicate'" -P ${CMAKE_CURRENT_SOURCE_DIR}/tests/cli_expect.cmake)
    add_test(NAME cli_missing_file COMMAND ${_cli_check} "-DARGS=run|--chip|${QE_TEST_TMPDIR}/no-such-chip.json" -DEXPECT_RC=1
             "-DEXPECT_ERR=cannot open" -P ${CMAKE_CURRENT_SOURCE_DIR}/tests/cli_expect.cmake)
    add_test(NAME cli_line5 COMMAND ${_cli_check}
             "-DARGS=run|--preset|line5|--materials|${CMAKE_CURRENT_SOURCE_DIR}/tests/data/materials-contract-CuAu.json|--out|${QE_TEST_TMPDIR}/cli-report-line5.json"
             -DEXPECT_RC=0 "-DEXPECT_ERR=0 applied" "-DOUT_FILE=${QE_TEST_TMPDIR}/cli-report-line5.json"
             "-DOUT_CONTAINS=model-based estimate, not a measurement|${QUANTUMN_EMULATOR_ATOMFORGE_COMMIT}|${QUANTUMN_EMULATOR_QPUFORGE_COMMIT}|0 applied, 3 skipped"
             -P ${CMAKE_CURRENT_SOURCE_DIR}/tests/cli_expect.cmake)
    set_tests_properties(cli_usage cli_unknown_option cli_missing_file cli_line5 PROPERTIES LABELS "unit;cli" TIMEOUT 300)
  endif()
endif()
