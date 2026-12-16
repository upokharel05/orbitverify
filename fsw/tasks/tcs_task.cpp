// TcsTask: thermal control (DESIGN.md §3, priority 4).
// Votes a trusted temperature from the two sensors and decides the heater
// request with hysteresis (REQ-THM-001). EPS turns the request into the
// actual switch command.
#include "core/control_laws.h"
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
        if (!rtos::ds_read(s) || !s.sensors_valid) continue;

        const TempVote vote = vote_temperature(s.sensors.temp1_c, s.temp_ok[0],
                                               s.sensors.temp2_c, s.temp_ok[1]);
        const bool heater = heater_command(s.heater_request, vote);

        rtos::ds_update([&](SystemState& st) {
            st.temp_trusted_valid = vote.valid;
            st.temp_trusted_c = vote.trusted_c;
            st.heater_request = heater;
        });
    }
}

}  // namespace

TaskHandle_t start_tcs_task() {
    return xTaskCreateStatic(run, "TcsTask", kStackWords, nullptr, kPrioTcs, g_stack, &g_tcb);
}

}  // namespace ov::tasks
