// tasks.h: task priorities (DESIGN.md §4.2) and start-up.
//
// Every task is created with xTaskCreateStatic: stack and control block are
// static arrays inside each task's .cpp file.
#pragma once

#include "FreeRTOS.h"
#include "task.h"

namespace ov::tasks {

// Priorities, high -> low (DESIGN.md §4.2). Phase 4 adds Watchdog (7),
// FaultMgr (6), CmdHandler (6), Payload (3), Comms (3).
inline constexpr UBaseType_t kPrioModeMgr = 5;
inline constexpr UBaseType_t kPrioSensor = 5;
inline constexpr UBaseType_t kPrioEps = 4;
inline constexpr UBaseType_t kPrioTcs = 4;
inline constexpr UBaseType_t kPrioAdcs = 4;
inline constexpr UBaseType_t kPrioTelemetry = 2;

// Stack per task, in words. Generous for the POSIX port (each task is a
// pthread and printf needs room); trimmed for the STM32 in Phase 13.
inline constexpr uint32_t kStackWords = configMINIMAL_STACK_SIZE;

// Each returns the created task's handle, or nullptr on failure.
TaskHandle_t start_sensor_task();
TaskHandle_t start_mode_mgr_task();
TaskHandle_t start_eps_task();
TaskHandle_t start_tcs_task();
TaskHandle_t start_adcs_task();
TaskHandle_t start_telemetry_task();

// Create every task and register the 1 s tasks for sat-second wake-ups.
bool start_all();

}  // namespace ov::tasks
