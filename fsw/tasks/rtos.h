// rtos.h: shared FreeRTOS objects (DESIGN.md §4.3) and task plumbing.
//
//   * Data store: one SystemState behind a mutex. Copy in, work on the copy,
//     write back your own fields. Never hold the lock while doing I/O.
//   * Queues: eventQueue (any -> TelemetryTask), modeRequestQueue (-> ModeMgrTask),
//     cmdQueue (HAL -> CmdHandlerTask; used from Phase 4).
//   * Sat-second ticks: SensorTask calls notify_new_sat_second() when a SENSOR
//     with a new sat_time arrives; every 1 s task blocks in wait_for_sat_second().
//
// Everything is created statically in rtos_init(), before the scheduler starts.
#pragma once

#include <cstdint>

#include "FreeRTOS.h"
#include "queue.h"
#include "task.h"
#include "core/packets.h"
#include "core/system_state.h"

namespace ov::rtos {

// Mode change requests (DESIGN.md §4.3). Only ModeMgrTask changes the mode;
// everyone else asks through modeRequestQueue. Phase 4 adds the senders.
enum class ModeRequest : uint8_t { EnterSafe, ResumeNormal, EnterDownlink };

bool init();  // create mutex + queues; call once before the scheduler starts

// ---- Data store ------------------------------------------------------------
// Both return false if the lock can't be taken within a few ticks (then the
// caller skips this cycle rather than blocking forever).
bool ds_read(SystemState& out);

template <typename Fn>
bool ds_update(Fn&& fn);  // fn(SystemState&) runs under the lock

// ---- Queues ------------------------------------------------------------------
// Non-blocking. If the queue is full the event is dropped and counted (a
// flight task must never stall because telemetry is behind).
bool post_event(const EventFrame& e);
bool take_event(EventFrame& out);     // non-blocking
uint32_t events_dropped();

QueueHandle_t mode_request_queue();
QueueHandle_t cmd_queue();

// ---- Sat-second scheduling ---------------------------------------------------
// Register the calling task to be woken once per new sat-second.
void subscribe_sat_second(TaskHandle_t task);
// SensorTask: wake every subscriber.
void notify_new_sat_second();
// 1 s tasks: block until the next sat-second, or until the stale timeout
// (params::kSensorStaleSatS at the current speed). Returns true if woken by a
// new sat-second, false on timeout.
bool wait_for_sat_second();
// SensorTask updates this from each SENSOR's speed_factor.
void set_speed_factor(float speed);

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
