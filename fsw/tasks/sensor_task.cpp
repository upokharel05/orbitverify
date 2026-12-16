// SensorTask: pull the latest SENSOR data from the HAL into the data store,
// and start each new satellite second (DESIGN.md §4.2, priority 5).
//
// It polls every RTOS tick (1 ms) so it never misses a sat-second, even at
// 600x (one sat-second = 1.7 ms of real time). When the sat_time changes, it
// wakes all the 1 s tasks. That keeps the fsw in lock-step with simulator
// time, whatever the speed and however much the RTOS tick drifts.
#include "core/packets.h"
#include "hal/hal.h"
#include "tasks/rtos.h"
#include "tasks/tasks.h"

namespace ov::tasks {
namespace {

StackType_t g_stack[kStackWords];
StaticTask_t g_tcb;

void run(void* /*params*/) {
    double last_sat_time = -1.0;
    for (;;) {
        SensorFrame f;
        // != rather than >: a scenario reset can move sat_time backwards, and
        // that is still a new sat-second (logic clamps negative time deltas).
        if (hal_get_sensors(f) && f.hdr.sat_time != last_sat_time) {
            rtos::set_speed_factor(f.speed_factor);
            const bool stored = rtos::ds_update([&](SystemState& s) {
                s.sensors = f;
                s.sensors_valid = true;
                ++s.sensor_count;
                s.sat_time = f.hdr.sat_time;
                s.speed_factor = f.speed_factor;
                if (s.boot_sat_time < 0.0) s.boot_sat_time = f.hdr.sat_time;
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
