// tasks.cpp: create every task (see tasks.h).
#include "tasks/tasks.h"

#include "tasks/rtos.h"

namespace ov::tasks {

bool start_all() {
    // SensorTask is the clock source; everything else waits for its ticks.
    if (start_sensor_task() == nullptr) return false;
    const TaskHandle_t periodic[] = {
        start_mode_mgr_task(), start_eps_task(), start_tcs_task(),
        start_adcs_task(),     start_telemetry_task(),
    };
    for (TaskHandle_t h : periodic) {
        if (h == nullptr) return false;
        rtos::subscribe_sat_second(h);  // before the scheduler starts: no races
    }
    return true;
}

}  // namespace ov::tasks
