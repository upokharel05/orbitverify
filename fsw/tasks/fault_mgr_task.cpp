// FaultMgrTask: run all FDIR monitors once per sat-second (DESIGN.md §5,
// priority 6). It runs before TCS/EPS/Payload in every cycle, so they act on
// this second's sensor health and fault state.
#include "core/fdir.h"
#include "core/telemetry_builder.h"
#include "tasks/rtos.h"
#include "tasks/tasks.h"

namespace ov::tasks {
namespace {

StackType_t g_stack[kStackWords];
StaticTask_t g_tcb;

void run(void* /*params*/) {
    // static: survives a watchdog restart, so active faults aren't forgotten.
    static FaultManager fm;
    static FdirOutputs out;  // ~6 KB of events: keep it off the stack
    for (;;) {
        rtos::wait_for_sat_second();
        cycle_start(TaskId::FaultMgr);
        SystemState s;
        if (!rtos::ds_read(s)) continue;

        FdirInputs in;
        in.now = s.sat_time;
        in.sensors_valid = s.sensors_valid;
        in.battery_pct = s.sensors.battery_pct;
        in.solar_current_a = s.sensors.solar_current_a;
        in.temp1_c = s.sensors.temp1_c;
        in.temp2_c = s.sensors.temp2_c;
        in.in_sunlight = s.sensors.in_sunlight;
        in.contact_age_s = contact_age_s(s);
        in.reset_faults_count = s.reset_faults_count;
        in.resume_count = s.resume_count;
        in.restart_total = s.restart_total;
        in.restart_times = s.restart_times;
        in.last_restarted_task = s.last_restarted_task;

        fm.step(in, out);

        rtos::ds_update([&](SystemState& st) {
            st.temp_ok = out.temp_ok;
            st.fault_active = out.active;
            st.fault_counters = out.counters;
            st.resume_blocked = out.resume_blocked;
            st.heater_force_on = out.heater_force_on;
            st.heater_force_off = out.heater_force_off;
            st.camera_inhibit = out.camera_inhibit;
            st.temp_blind = out.temp_blind;
            st.blind_since = out.blind_since;
            if (out.request_radio_reset) ++st.radio_reset_count;
        });
        for (std::size_t i = 0; i < out.n_events; ++i) rtos::post_event(out.events[i]);
        if (out.request_safe) rtos::post_mode_request(rtos::ModeRequest::EnterSafeFdir);
    }
}

}  // namespace

TaskHandle_t start_fault_mgr_task() {
    return xTaskCreateStatic(run, "FaultMgrTask", kStackWords, nullptr, kPrioFaultMgr, g_stack,
                             &g_tcb);
}

}  // namespace ov::tasks
