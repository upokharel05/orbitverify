// TcsTask: thermal control (DESIGN.md §3, §5.2; priority 4).
// Votes a trusted temperature from the sensors FDIR still trusts, then decides
// the heater: HOT forces off > COLD forces on > blind fixed timer > normal
// 0/5 C hysteresis. EPS turns the request into the actual switch command.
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
        cycle_start(TaskId::Tcs);
        SystemState s;
        if (!rtos::ds_read(s) || !s.sensors_valid) continue;

        TcsInputs in;
        in.vote = vote_temperature(s.sensors.temp1_c, s.temp_ok[0], s.sensors.temp2_c, s.temp_ok[1]);
        in.heater_on_now = s.heater_request;
        in.force_off = s.heater_force_off;
        in.force_on = s.heater_force_on;
        in.blind = s.temp_blind;
        in.now = s.sat_time;
        in.blind_since = s.blind_since;
        const bool heater = tcs_heater(in);

        rtos::ds_update([&](SystemState& st) {
            st.temp_trusted_valid = in.vote.valid;
            st.temp_trusted_c = in.vote.trusted_c;
            st.heater_request = heater;
        });
    }
}

}  // namespace

TaskHandle_t start_tcs_task() {
    return xTaskCreateStatic(run, "TcsTask", kStackWords, nullptr, kPrioTcs, g_stack, &g_tcb);
}

}  // namespace ov::tasks
