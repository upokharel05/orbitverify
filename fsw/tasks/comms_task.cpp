// CommsTask: radio (DESIGN.md §3, §5.2; priority 3).
//   * DOWNLINK mode: transmit while the ground is in view; count data sent
//   * F_COMMS_LOST tier 1: radio reset = radio off 10 s, then on again
// The contact timer itself is fed by CmdHandlerTask (any valid command) and
// watched by FDIR.
#include "core/control_laws.h"
#include "core/events.h"
#include "tasks/rtos.h"
#include "tasks/tasks.h"

namespace ov::tasks {
namespace {

StackType_t g_stack[kStackWords];
StaticTask_t g_tcb;

void run(void* /*params*/) {
    static CommsLogic logic;
    for (;;) {
        rtos::wait_for_sat_second();
        cycle_start(TaskId::Comms);
        SystemState s;
        if (!rtos::ds_read(s) || !s.sensors_valid) continue;

        const CommsLogic::Out o = logic.step(s.sat_time, s.radio_reset_count, s.mode,
                                             s.sensors.ground_in_view, s.actuators.radio_tx);
        rtos::ds_update([&](SystemState& st) {
            st.radio_on_request = o.radio_on;
            st.radio_tx_request = o.radio_tx;
            st.downlinked_mb_total += o.downlinked_mb_delta;
        });
        if (o.reset_started) {
            rtos::post_event(make_event("RADIO_RESET", Severity::Warn,
                                        "radio off for 10 s (F_COMMS_LOST tier 1)", s.sat_time));
        }
        if (o.reset_ended) {
            rtos::post_event(make_event("RADIO_ON", Severity::Info, "radio back on after reset", s.sat_time));
        }
    }
}

}  // namespace

TaskHandle_t start_comms_task() {
    return xTaskCreateStatic(run, "CommsTask", kStackWords, nullptr, kPrioComms, g_stack, &g_tcb);
}

}  // namespace ov::tasks
