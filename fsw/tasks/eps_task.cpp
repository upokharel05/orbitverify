// EpsTask: power / load switching (DESIGN.md §3, priority 4).
// Combines every subsystem's request with the mode rules and FDIR inhibits
// into ONE actuator command, sent every sat-second (DESIGN.md §6.3). It also
// counts the take_image pulses it really sends (PAYLOAD's storage bookkeeping
// is based on those, not on requests).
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
        cycle_start(TaskId::Eps);
        SystemState s;
        if (!rtos::ds_read(s) || !s.sensors_valid) continue;

        LoadRequests req;
        req.heater = s.heater_request;
        req.camera = s.camera_request;
        req.camera_inhibit = s.camera_inhibit;
        req.take_image = s.image_request_count != s.image_requests_served;  // one pending pulse
        req.radio_on = s.radio_on_request;
        req.radio_tx = s.radio_tx_request;
        req.pointing = s.pointing_request;

        ActuatorFrame a = apply_load_switching(req, s.mode);
        a.hdr.seq = next_fsw_seq();
        a.hdr.sat_time = s.sat_time;

        if (hal_set_actuators(a)) {
            rtos::ds_update([&](SystemState& st) {
                st.actuators = a;
                // The request is served either way: if the camera was
                // inhibited, that image is simply not taken.
                st.image_requests_served = s.image_request_count;
                if (a.take_image) ++st.images_triggered;
            });
        }
    }
}

}  // namespace

TaskHandle_t start_eps_task() {
    return xTaskCreateStatic(run, "EpsTask", kStackWords, nullptr, kPrioEps, g_stack, &g_tcb);
}

}  // namespace ov::tasks
