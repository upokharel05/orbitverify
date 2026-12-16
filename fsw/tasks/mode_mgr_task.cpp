// ModeMgrTask: runs the mode state machine once per sat-second
// (DESIGN.md §4.4, priority 5). The ONLY task that writes SystemState::mode.
#include <cstdio>

#include "core/events.h"
#include "core/mode_manager.h"
#include "hal/hal.h"
#include "tasks/rtos.h"
#include "tasks/tasks.h"

namespace ov::tasks {
namespace {

StackType_t g_stack[kStackWords];
StaticTask_t g_tcb;

void post_mode_change(const ModeTransition& t, double sat_time) {
    char msg[64];
    std::snprintf(msg, sizeof(msg), "%s -> %s", to_string(t.from), to_string(t.to));
    // Entering SAFE is something the ground must notice: WARN, not INFO.
    const Severity sev = (t.to == Mode::Safe) ? Severity::Warn : Severity::Info;
    EventFrame e = make_event("MODE_CHANGE", sev, msg, sat_time);
    event_add_string(e, "from", to_string(t.from));
    event_add_string(e, "to", to_string(t.to));
    event_add_string(e, "reason", t.reason);
    rtos::post_event(e);
}

void run(void* /*params*/) {
    static ModeManager mm;  // static: its state lives for the whole mission
    for (;;) {
        rtos::wait_for_sat_second();
        SystemState s;
        if (!rtos::ds_read(s)) continue;

        ModeInputs in;
        in.sensors_valid = s.sensors_valid;
        in.battery_pct = s.sensors.battery_pct;
        in.temp1_c = s.sensors.temp1_c;
        in.temp2_c = s.sensors.temp2_c;
        // Phase 4: also drain modeRequestQueue (FDIR / command requests) here.

        const ModeTransition t = mm.step(in);

        // The ModeManager is the source of truth. If an earlier write failed
        // (lock timeout), this re-syncs the data store on the next cycle.
        if (s.mode != mm.mode()) {
            const Mode m = mm.mode();
            rtos::ds_update([m](SystemState& st) { st.mode = m; });
        }
        if (t.changed) {
            hal_led_set_mode(t.to);
            post_mode_change(t, s.sat_time);
        }
    }
}

}  // namespace

TaskHandle_t start_mode_mgr_task() {
    return xTaskCreateStatic(run, "ModeMgrTask", kStackWords, nullptr, kPrioModeMgr, g_stack, &g_tcb);
}

}  // namespace ov::tasks
