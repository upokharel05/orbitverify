// tasks.cpp: the task table, start-up and restart (see tasks.h).
#include "tasks/tasks.h"

#include "tasks/rtos.h"

namespace ov::tasks {
namespace {

struct TaskEntry {
    TaskId id;
    TaskHandle_t (*start)();
    bool sat_second;  // woken once per sat-second by SensorTask
};

// Indexed by TaskId (same order as the enum, checked below).
constexpr TaskEntry kTable[] = {
    {TaskId::Watchdog, start_watchdog_task, true},
    {TaskId::FaultMgr, start_fault_mgr_task, true},
    {TaskId::CmdHandler, start_cmd_handler_task, true},   // + woken at once when a command arrives
    {TaskId::ModeMgr, start_mode_mgr_task, true},
    {TaskId::Sensor, start_sensor_task, false},           // the clock source: polls
    {TaskId::Eps, start_eps_task, true},
    {TaskId::Tcs, start_tcs_task, true},
    {TaskId::Adcs, start_adcs_task, true},
    {TaskId::Payload, start_payload_task, true},
    {TaskId::Comms, start_comms_task, true},
    {TaskId::Telemetry, start_telemetry_task, true},
};
static_assert(sizeof(kTable) / sizeof(kTable[0]) == kTaskCount, "one entry per TaskId");

TaskHandle_t g_handles[kTaskCount] = {};

}  // namespace

bool start_all() {
    for (std::size_t i = 0; i < kTaskCount; ++i) {
        if (kTable[i].id != static_cast<TaskId>(i)) return false;  // table order guard
        g_handles[i] = kTable[i].start();
        if (g_handles[i] == nullptr) return false;
        if (kTable[i].sat_second) rtos::subscribe_sat_second(kTable[i].id, g_handles[i]);
    }
    return true;
}

bool restart(TaskId id) {
    const auto i = static_cast<std::size_t>(id);
    if (i >= kTaskCount || id == TaskId::Watchdog || g_handles[i] == nullptr) return false;
    // Unsubscribe first so SensorTask never notifies the handle being deleted.
    if (kTable[i].sat_second) rtos::subscribe_sat_second(id, nullptr);
    // Deleting ANOTHER task frees its slot immediately (POSIX port: the pthread
    // is cancelled and joined), so its static stack/TCB can be reused at once.
    // Limitation: a task deleted while holding the data-store mutex would
    // leave it locked. Critical sections are only struct copies, and the
    // test-hook freeze happens outside the lock.
    vTaskDelete(g_handles[i]);
    g_handles[i] = kTable[i].start();
    if (g_handles[i] == nullptr) return false;
    if (kTable[i].sat_second) rtos::subscribe_sat_second(id, g_handles[i]);
    return true;
}

}  // namespace ov::tasks
