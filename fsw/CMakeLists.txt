# OV-1 flight software build.
#
#   cmake -S fsw -B build -DOV_TARGET=sim     (default; FreeRTOS POSIX port, runs in Docker)
#   cmake -S fsw -B build -DOV_TARGET=stm32   (Phase 13; real Cortex-M port)
#
# Our own code is built with the strict flight-style flags (DESIGN.md §4.6).
# The FreeRTOS kernel is third-party code, so it gets normal flags: we don't
# want a warning inside someone else's code to break our build.

cmake_minimum_required(VERSION 3.16)
project(ov1_fsw LANGUAGES C CXX)

set(CMAKE_CXX_STANDARD 17)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)

set(OV_TARGET "sim" CACHE STRING "Build target: sim | stm32")
set_property(CACHE OV_TARGET PROPERTY STRINGS sim stm32)

if(NOT OV_TARGET STREQUAL "sim")
  message(FATAL_ERROR "OV_TARGET=${OV_TARGET} is not implemented yet (STM32 comes in Phase 13).")
endif()

# ---------------------------------------------------------------------------
# FreeRTOS kernel (git submodule), POSIX port.
# The kernel's CMake asks us for a `freertos_config` target that points at
# the folder holding our FreeRTOSConfig.h.
# ---------------------------------------------------------------------------
add_library(freertos_config INTERFACE)
target_include_directories(freertos_config SYSTEM INTERFACE
  ${CMAKE_CURRENT_SOURCE_DIR}/config/sim)

set(FREERTOS_PORT GCC_POSIX CACHE STRING "FreeRTOS port")
# No FREERTOS_HEAP: we turn dynamic allocation off in FreeRTOSConfig.h, so no
# heap_N.c file is needed. Every task/queue/mutex is created statically.
add_subdirectory(third_party/FreeRTOS-Kernel)

# ---------------------------------------------------------------------------
# Strict flags for OUR code only.
# ---------------------------------------------------------------------------
add_library(ov_flight_flags INTERFACE)
target_compile_options(ov_flight_flags INTERFACE
  -Wall -Wextra -Werror
  $<$<COMPILE_LANGUAGE:CXX>:-fno-exceptions -fno-rtti>)

# ---------------------------------------------------------------------------
# ov_core: pure flight logic (packets, JSON codec, later mode manager/FDIR).
# It does NOT link FreeRTOS, so unit tests can run it on the host directly.
# ---------------------------------------------------------------------------
add_library(ov_core STATIC
  core/packets.cpp
  core/json_codec.cpp
  core/mode_manager.cpp
  core/control_laws.cpp
  core/telemetry_builder.cpp
  core/events.cpp
  core/fdir.cpp
  core/commands.cpp
)
target_include_directories(ov_core PUBLIC ${CMAKE_CURRENT_SOURCE_DIR})
target_include_directories(ov_core SYSTEM PRIVATE ${CMAKE_CURRENT_SOURCE_DIR}/third_party/jsmn)
target_link_libraries(ov_core PRIVATE ov_flight_flags)

# Coverage (DESIGN.md §10): instrument the pure flight logic with gcov.
# Only ov_core is measured: tasks/ and hal/ need the RTOS and the network, so
# the system tests (Phase 6) cover them, not the unit tests.
option(OV_COVERAGE "Instrument ov_core for gcov coverage" OFF)
if(OV_COVERAGE)
  target_compile_options(ov_core PRIVATE --coverage -O0 -g)
  target_link_options(ov_core PUBLIC --coverage)  # propagates to the test binary
endif()

# ---------------------------------------------------------------------------
# Flight software executable: tasks (FreeRTOS) + HAL for the chosen target.
# ---------------------------------------------------------------------------
add_executable(ov1_fsw
  main.cpp
  tasks/rtos.cpp
  tasks/tasks.cpp
  tasks/watchdog_task.cpp
  tasks/fault_mgr_task.cpp
  tasks/cmd_handler_task.cpp
  tasks/mode_mgr_task.cpp
  tasks/sensor_task.cpp
  tasks/eps_task.cpp
  tasks/tcs_task.cpp
  tasks/adcs_task.cpp
  tasks/payload_task.cpp
  tasks/comms_task.cpp
  tasks/telemetry_task.cpp
  hal/${OV_TARGET}/hal_${OV_TARGET}.cpp
)
target_include_directories(ov1_fsw PRIVATE ${CMAKE_CURRENT_SOURCE_DIR})
target_link_libraries(ov1_fsw PRIVATE ov_flight_flags ov_core freertos_kernel)

# ---------------------------------------------------------------------------
# Test hooks (DESIGN.md §5.6): ONLY for system-test builds of the sim target.
# OFF by default; the code doesn't exist in normal or STM32 binaries.
# ---------------------------------------------------------------------------
option(OV_TEST_HOOKS "Build the UDP 5003 freeze-task test hook (system tests only)" OFF)
if(OV_TEST_HOOKS)
  if(NOT OV_TARGET STREQUAL "sim")
    message(FATAL_ERROR "OV_TEST_HOOKS is only allowed for OV_TARGET=sim")
  endif()
  message(WARNING "OV_TEST_HOOKS=ON: this is a TEST build, not a flight build")
  target_compile_definitions(ov_core PUBLIC OV_TEST_HOOKS)
  target_sources(ov1_fsw PRIVATE tasks/test_hooks.cpp)
endif()

# ---------------------------------------------------------------------------
# Unit tests (host only; need GoogleTest + Python, see tests/unit/CMakeLists.txt).
# They live in tests/unit (DESIGN.md §14), outside this folder, so we give
# CMake an explicit build directory for them.
# ---------------------------------------------------------------------------
option(OV_BUILD_TESTS "Build unit tests" ON)
if(OV_BUILD_TESTS)
  enable_testing()
  add_subdirectory(${CMAKE_CURRENT_SOURCE_DIR}/../tests/unit ${CMAKE_BINARY_DIR}/tests/unit)
endif()
