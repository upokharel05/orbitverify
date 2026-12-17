// SensorTask: pull the latest SENSOR data from the HAL into the data store,
// hand incoming commands to CmdHandlerTask, and start each new satellite
// second (DESIGN.md §4.2, priority 5).
//
// It polls every RTOS tick (1 ms) so it never misses a sat-second, even at
// 600x (one sat-second = 1.7 ms of real time). When sat_time changes it wakes
// all the 1 s tasks: the fsw runs in lock-step with simulator time.
#include "core/packets.h"
#include "hal/hal.h"
#include "tasks/rtos.h"
#include "tasks/tasks.h"

namespace ov::tasks {
namespace {

constexpr int kMaxCommandsPerPoll = 8;

StackType_t g_stack[kStackWords];
StaticTask_t g_tcb;

void run(void* /*params*/) {
    double last_sat_time = -1.0;
    for (;;) {
        cycle_start(TaskId::Sensor);
        OV_TEST_HOOK_POLL();  // test builds only: pick up freeze requests

        SensorFrame f;
        const bool fresh = hal_get_sensors(f);  // also receives commands (same UDP port)

        CommandFrame c;
        bool queued = false;
        for (int i = 0; i < kMaxCommandsPerPoll && hal_poll_command(c); ++i) {
            queued = rtos::post_command(c) || queued;
        }
        if (queued) rtos::notify_task(TaskId::CmdHandler);  // priority 6: runs right away

        // != rather than >: a scenario reset can move sat_time backwards, and
        // that is still a new sat-second (logic clamps negative time deltas).
        if (fresh && f.hdr.sat_time != last_sat_time) {
            rtos::set_speed_factor(f.speed_factor);
            const bool stored = rtos::ds_update([&](SystemState& s) {
                s.sensors = f;
                s.sensors_valid = true;
                ++s.sensor_count;
                // Time jumped backwards (simulator scenario reset): re-baseline
                // "boot", or every "time since boot" would read 0 until the new
                // timeline caught up with the old one.
                if (s.boot_sat_time < 0.0 || f.hdr.sat_time < s.boot_sat_time ||
                    f.hdr.sat_time < s.sat_time - 1.0) {
                    s.boot_sat_time = f.hdr.sat_time;
                }
                s.sat_time = f.hdr.sat_time;
                s.speed_factor = f.speed_factor;
            });
            if (stored) {
                last_sat_time = f.hdr.sat_time;
                rtos::notify_new_sat_second();
            }
        }
        vTaskDelay(1);
    }
}

}  // namespace

TaskHandle_t start_sensor_task() {
    return xTaskCreateStatic(run, "SensorTask", kStackWords, nullptr, kPrioSensor, g_stack, &g_tcb);
}

}  // namespace ov::tasks
