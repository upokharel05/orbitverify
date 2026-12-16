// tasks.h: task priorities (DESIGN.md §4.2), start-up and restart.
//
// Every task is created with xTaskCreateStatic: stack and control block are
// static arrays inside each task's .cpp file, so the watchdog can delete a
// frozen task and re-create it in the same memory.
#pragma once

#include "FreeRTOS.h"
#include "task.h"
#include "core/packets.h"
#include "tasks/test_hooks.h"
#include "tasks/watchdog.h"

namespace ov::tasks {

// Priorities, high -> low (DESIGN.md §4.2).
inline constexpr UBaseType_t kPrioWatchdog = 7;
inline constexpr UBaseType_t kPrioFaultMgr = 6;
inline constexpr UBaseType_t kPrioCmdHandler = 6;
inline constexpr UBaseType_t kPrioModeMgr = 5;
inline constexpr UBaseType_t kPrioSensor = 5;
inline constexpr UBaseType_t kPrioEps = 4;
inline constexpr UBaseType_t kPrioTcs = 4;
inline constexpr UBaseType_t kPrioAdcs = 4;
inline constexpr UBaseType_t kPrioPayload = 3;
inline constexpr UBaseType_t kPrioComms = 3;
inline constexpr UBaseType_t kPrioTelemetry = 2;

// Stack per task, in words. Generous for the POSIX port (each task is a
// pthread and printf needs room); trimmed for the STM32 in Phase 13.
inline constexpr uint32_t kStackWords = configMINIMAL_STACK_SIZE;

// Each creates its task (static memory) and returns the handle, or nullptr.
TaskHandle_t start_watchdog_task();
TaskHandle_t start_fault_mgr_task();
TaskHandle_t start_cmd_handler_task();
TaskHandle_t start_mode_mgr_task();
TaskHandle_t start_sensor_task();
TaskHandle_t start_eps_task();
TaskHandle_t start_tcs_task();
TaskHandle_t start_adcs_task();
TaskHandle_t start_payload_task();
TaskHandle_t start_comms_task();
TaskHandle_t start_telemetry_task();

// Create every task and register the 1 s tasks for sat-second wake-ups.
bool start_all();

// Watchdog only: delete a (frozen) task and create it again in the same static
// memory. Task-local state kept in `static` objects survives (a warm restart:
// e.g. FDIR doesn't forget active faults); the task's loop starts from the top.
bool restart(TaskId id);

// Start of every cycle: test-hook freeze point (test builds only), then check in.
inline void cycle_start(TaskId id) {
    OV_TEST_HOOK_POINT(id);
    wdg::checkin(id);
}

}  // namespace ov::tasks
