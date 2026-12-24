# tool_without_tests: a build configured without the tests still has the command-line tool (target qe_cli).
#   cmake -DSOURCE_DIR=<repo root> -DBINARY_DIR=<scratch directory> -DGENERATOR=<Ninja or Unix Makefiles>
#         -DCXX_COMPILER=<compiler> -DATOMFORGE_DIR=<checkout> -DQPUFORGE_DIR=<checkout> -P tests/tool_without_tests.cmake
# Configures the project with QUANTUMN_EMULATOR_BUILD_TESTS=OFF, then asks the build tool for qe_cli in a dry run (-n):
# nothing is compiled.
cmake_minimum_required(VERSION 3.18)

foreach(v SOURCE_DIR BINARY_DIR GENERATOR CXX_COMPILER ATOMFORGE_DIR QPUFORGE_DIR)
  if(NOT ${v})
    message(FATAL_ERROR "tool_without_tests: pass -D${v}=...")
  endif()
endforeach()

file(REMOVE_RECURSE ${BINARY_DIR})
execute_process(COMMAND ${CMAKE_COMMAND} -S ${SOURCE_DIR} -B ${BINARY_DIR} -G ${GENERATOR} -DCMAKE_CXX_COMPILER=${CXX_COMPILER}
                        -DQUANTUMN_EMULATOR_BUILD_TESTS=OFF -DFETCHCONTENT_SOURCE_DIR_ATOMFORGE=${ATOMFORGE_DIR}
                        -DFETCHCONTENT_SOURCE_DIR_QPUFORGE=${QPUFORGE_DIR}
                RESULT_VARIABLE rc OUTPUT_VARIABLE out ERROR_VARIABLE out)
if(NOT rc EQUAL 0)
  message(FATAL_ERROR "tool_without_tests: configuring without the tests failed:\n${out}")
endif()
execute_process(COMMAND ${CMAKE_COMMAND} --build ${BINARY_DIR} --target qe_cli -- -n RESULT_VARIABLE rc OUTPUT_VARIABLE out ERROR_VARIABLE out)
if(NOT rc EQUAL 0)
  message(FATAL_ERROR "tool_without_tests: a build without the tests has no qe_cli:\n${out}")
endif()
file(REMOVE_RECURSE ${BINARY_DIR})
message(STATUS "tool_without_tests: ok")
