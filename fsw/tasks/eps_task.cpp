// EpsTask: power / load switching (DESIGN.md §3, priority 4).
// Combines every subsystem's request with the mode rules into ONE actuator
// command, and sends it every sat-second (DESIGN.md §6.3). Because it runs at
// the same priority as TCS and ADCS, a new request may go out one sat-second
// later. That's well inside the 5 s response windows in the requirements.
#include "core/control_laws.h"
#include "core/telemetry_builder.h"
#include "hal/hal.h"
#include "tasks/rtos.h"
#include "tasks/tasks.h"

namespace ov::tasks {
namespace {

StackType_t g_stack[kStackWords];
StaticTask_t g_tcb;

void run(void* /*params*/) {
    for (;;) {
        rtos::wait_for_sat_second();
        SystemState s;
        // No actuator commands before the first SENSOR: without sat_time there
        // is nothing to stamp them with, and the sim keeps safe defaults.
        if (!rtos::ds_read(s) || !s.sensors_valid) continue;

        LoadRequests req;
        req.heater = s.heater_request;
        req.camera = s.camera_request;
        req.take_image = s.take_image_request;
        req.radio_on = s.radio_on_request;
        req.radio_tx = s.radio_tx_request;
        req.pointing = s.pointing_request;

        ActuatorFrame a = apply_load_switching(req, s.mode);
        a.hdr.seq = next_fsw_seq();
        a.hdr.sat_time = s.sat_time;

        if (hal_set_actuators(a)) {
            rtos::ds_update([&](SystemState& st) {
                st.actuators = a;
                st.take_image_request = false;  // one-shot: consumed once sent
            });
        }
    }
}

}  // namespace

TaskHandle_t start_eps_task() {
    return xTaskCreateStatic(run, "EpsTask", kStackWords, nullptr, kPrioEps, g_stack, &g_tcb);
}

}  // namespace ov::tasks
