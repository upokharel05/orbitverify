// rtos.h: shared FreeRTOS objects (DESIGN.md §4.3) and task plumbing.
//
//   * Data store: one SystemState behind a mutex. Copy in, work on the copy,
//     write back your own fields. Never hold the lock while doing I/O.
//   * Queues: eventQueue (any -> TelemetryTask), modeRequestQueue (-> ModeMgrTask),
//     cmdQueue (SensorTask/HAL -> CmdHandlerTask).
//   * Sat-second ticks: SensorTask calls notify_new_sat_second() when a SENSOR
//     with a new sat_time arrives; every 1 s task blocks in wait_for_sat_second().
//
// Everything is created statically in init(), before the scheduler starts.
#pragma once

#include <cstdint>

#include "FreeRTOS.h"
#include "queue.h"
#include "task.h"
#include "core/packets.h"
#include "core/system_state.h"

namespace ov::rtos {

// Mode change requests (DESIGN.md §4.3). Only ModeMgrTask changes the mode;
// everyone else asks through modeRequestQueue.
enum class ModeRequest : uint8_t { EnterSafeFdir, EnterSafeCmd, ResumeNormal, EnterDownlink };

bool init();  // create mutex + queues; call once before the scheduler starts

// ---- Data store ------------------------------------------------------------
// Both return false if the lock can't be taken within a few ticks (then the
// caller skips this cycle rather than blocking forever).
bool ds_read(SystemState& out);
template <typename Fn>
bool ds_update(Fn&& fn);  // fn(SystemState&) runs under the lock

// ---- Queues (all non-blocking for senders) -----------------------------------
bool post_event(const EventFrame& e);   // dropped + counted if full
bool take_event(EventFrame& out);
uint32_t events_dropped();

bool post_mode_request(ModeRequest r);
bool take_mode_request(ModeRequest& out);

bool post_command(const CommandFrame& c);
bool take_command(CommandFrame& out);  // non-blocking (CmdHandlerTask)
// Wake one subscribed task now (SensorTask -> CmdHandlerTask when a command arrives).
void notify_task(TaskId id);

// ---- Sat-second scheduling ---------------------------------------------------
// Register `task` (identified by `id`) for sat-second wake-ups. Called again
// with the new handle when the watchdog restarts a task.
void subscribe_sat_second(TaskId id, TaskHandle_t task);
void notify_new_sat_second();          // SensorTask: wake every subscriber
bool wait_for_sat_second();            // true = new sat-second, false = stale timeout
void set_speed_factor(float speed);    // from each SENSOR's speed_factor
TickType_t sat_seconds_to_ticks(double sat_s);  // at the current speed, >= 1 tick

// ---- Internal: lock primitives used by ds_update ---------------------------
bool ds_lock();
void ds_unlock();
SystemState& ds_ref();

template <typename Fn>
bool ds_update(Fn&& fn) {
    if (!ds_lock()) return false;
    fn(ds_ref());
    ds_unlock();
    return true;
}

}  // namespace ov::rtos
