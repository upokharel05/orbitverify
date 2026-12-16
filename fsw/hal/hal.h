// hal.h: Hardware Abstraction Layer (DESIGN.md §4.5).
//
// The ONLY way flight logic touches the outside world. Two implementations,
// picked by CMake option OV_TARGET:
//   hal/sim/    UDP sockets to the simulator (Linux / Docker)
//   hal/stm32/  USB-CDC serial + LED (Phase 13)
// Tasks and core/ never include sockets or serial headers, so the same flight
// code builds for both.
#pragma once

#include <cstddef>

#include "core/packets.h"

// Set up I/O. Called once from main() BEFORE the scheduler starts, so it may
// block (e.g. waiting for the simulator's hostname to resolve).
bool hal_init();

// Latest SENSOR data, including sat_time. Returns true and fills `out` only if
// a NEW frame arrived since the previous call. Non-blocking.
// Sim note: this call also receives incoming COMMAND packets (they share UDP
// port 5001) into a small queue read by hal_poll_command(), so SensorTask must
// call it regularly.
bool hal_get_sensors(ov::SensorFrame& out);

// Send an actuator command (the caller fills hdr.seq and hdr.sat_time).
bool hal_set_actuators(const ov::ActuatorFrame& frame);

// Send an already-encoded TELEMETRY, EVENT or COMMAND_ACK packet.
bool hal_send_packet(const char* json, size_t len);

// Next received command, if any. Non-blocking.
bool hal_poll_command(ov::CommandFrame& out);

// Show the mode on an LED (STM32). No-op in the simulation.
void hal_led_set_mode(ov::Mode m);

#ifdef OV_TEST_HOOKS
// ---- Test builds only (DESIGN.md §5.6): NOT part of the flight HAL ----------
struct HalTestHook {
    char task[24];       // task name, e.g. "TcsTask"
    double duration_s;   // satellite seconds to freeze
};
// Next freeze request received on UDP 5003, if any. Non-blocking.
bool hal_poll_test_hook(HalTestHook& out);
#endif
