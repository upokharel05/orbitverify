# Unit tests: pure logic, no FreeRTOS, no network (CLAUDE.md testing rules).
# Included from fsw/CMakeLists.txt when OV_BUILD_TESTS=ON.
#
# ctest runs, in order:
#   1. encoded_dir_clean            delete old encoded packets (so stale files can't pass)
#   2. GoogleTest cases             C++ codec tests; each encoded packet is saved
#                                   to <build>/encoded/
#   3. schema_validate_cpp_encoded  every saved packet must match its JSON schema
#   4. schema_validate_fixtures     the decoder test inputs must match too
#   5. python_interfaces            pytest for the Python helper module
# The ordering is done with ctest "fixtures", so it holds even with ctest -j.

find_package(GTest REQUIRED)
find_package(Python3 REQUIRED COMPONENTS Interpreter)
include(GoogleTest)

set(OV_REPO_ROOT ${CMAKE_CURRENT_SOURCE_DIR}/../..)
set(OV_ENCODED_DIR ${CMAKE_BINARY_DIR}/encoded)
set(OV_PY_ENV "PYTHONPATH=${OV_REPO_ROOT}/interfaces")

add_executable(ov_unit_tests
  test_packets.cpp
  test_json_codec.cpp
  test_flight_logic.cpp
  test_fdir.cpp
  test_fdir_monitors.cpp
  test_mode_commands.cpp
)
target_include_directories(ov_unit_tests PRIVATE ${CMAKE_CURRENT_SOURCE_DIR})
target_include_directories(ov_unit_tests SYSTEM PRIVATE ${OV_REPO_ROOT}/fsw/third_party/jsmn)
# Tests keep -Werror but may use exceptions/RTTI/heap (GoogleTest needs them).
target_compile_options(ov_unit_tests PRIVATE -Wall -Wextra -Werror)
target_compile_definitions(ov_unit_tests PRIVATE
  OV_FIXTURE_DIR="${CMAKE_CURRENT_SOURCE_DIR}/fixtures"
  OV_ENCODED_DIR="${OV_ENCODED_DIR}")
target_link_libraries(ov_unit_tests PRIVATE ov_core GTest::gtest_main)
if(OV_COVERAGE)
  # Instrument the tests too, so header-only logic (e.g. persistence.h) that is
  # inlined into test code is counted.
  target_compile_options(ov_unit_tests PRIVATE --coverage -O0)
endif()

add_test(NAME encoded_dir_clean COMMAND ${CMAKE_COMMAND} -E rm -rf ${OV_ENCODED_DIR})
set_tests_properties(encoded_dir_clean PROPERTIES FIXTURES_SETUP encoded_clean)

gtest_discover_tests(ov_unit_tests
  PROPERTIES FIXTURES_REQUIRED encoded_clean FIXTURES_SETUP encoded_packets)

add_test(NAME schema_validate_cpp_encoded
  COMMAND ${Python3_EXECUTABLE} ${CMAKE_CURRENT_SOURCE_DIR}/validate_packets.py
          ${OV_ENCODED_DIR} --require-types ACTUATOR,TELEMETRY,EVENT,COMMAND_ACK)
set_tests_properties(schema_validate_cpp_encoded PROPERTIES
  FIXTURES_REQUIRED encoded_packets ENVIRONMENT "${OV_PY_ENV}")

add_test(NAME schema_validate_fixtures
  COMMAND ${Python3_EXECUTABLE} ${CMAKE_CURRENT_SOURCE_DIR}/validate_packets.py
          ${CMAKE_CURRENT_SOURCE_DIR}/fixtures --require-types SENSOR,COMMAND)
set_tests_properties(schema_validate_fixtures PROPERTIES ENVIRONMENT "${OV_PY_ENV}")

add_test(NAME python_interfaces
  COMMAND ${Python3_EXECUTABLE} -m pytest -q -p no:cacheprovider ${CMAKE_CURRENT_SOURCE_DIR}/python)
set_tests_properties(python_interfaces PROPERTIES ENVIRONMENT "${OV_PY_ENV}")
