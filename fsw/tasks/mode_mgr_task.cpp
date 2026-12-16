// ModeMgrTask: runs the mode state machine once per sat-second
// (DESIGN.md §4.4, priority 5). The ONLY task that writes SystemState::mode.
// Everyone else asks via modeRequestQueue.
#include <cstdio>

#include "config/params.h"
#include "core/events.h"
#include "core/mode_manager.h"
#include "hal/hal.h"
#include "tasks/rtos.h"
#include "tasks/tasks.h"

namespace ov::tasks {
namespace {

constexpr int kMaxRequestsPerCycle = 8;

StackType_t g_stack[kStackWords];
StaticTask_t g_tcb;

void post_mode_change(const ModeTransition& t, double sat_time) {
    char msg[64];
    std::snprintf(msg, sizeof(msg), "%s -> %s", to_string(t.from), to_string(t.to));
    const Severity sev = (t.to == Mode::Safe) ? Severity::Warn : Severity::Info;
    EventFrame e = make_event("MODE_CHANGE", sev, msg, sat_time);
    event_add_string(e, "from", to_string(t.from));
    event_add_string(e, "to", to_string(t.to));
    event_add_string(e, "reason", t.reason);
    rtos::post_event(e);
}

ModeInputs make_inputs(const SystemState& s) {
    ModeInputs in;
    in.sensors_valid = s.sensors_valid;
    in.battery_pct = s.sensors.battery_pct;
    in.temp1_c = s.sensors.temp1_c;
    in.temp2_c = s.sensors.temp2_c;
    in.over_target = s.sensors.over_target[0] != '\0';
    in.ground_in_view = s.sensors.ground_in_view;
    in.temps_ok = s.temp_trusted_valid && s.temp_trusted_c >= params::kImagingMinTempC &&
                  s.temp_trusted_c <= params::kImagingMaxTempC;
    in.storage_free = s.storage_used_mb + params::kImageSizeWorstMb <= params::kStorageCapacityMb;
    in.images_stored = s.images_stored > 0;
    for (bool a : s.fault_active) in.any_fault_active = in.any_fault_active || a;
    return in;
}

void run(void* /*params*/) {
    static ModeManager mm;  // static: survives a watchdog restart
    for (;;) {
        rtos::wait_for_sat_second();
        cycle_start(TaskId::ModeMgr);
        SystemState s;
        if (!rtos::ds_read(s)) continue;

        ModeInputs in = make_inputs(s);
        rtos::ModeRequest r;
        for (int i = 0; i < kMaxRequestsPerCycle && rtos::take_mode_request(r); ++i) {
            switch (r) {
                case rtos::ModeRequest::EnterSafeFdir: in.req_safe_fdir = true; break;
                case rtos::ModeRequest::EnterSafeCmd: in.req_safe_cmd = true; break;
                case rtos::ModeRequest::ResumeNormal: in.req_resume = true; break;
                case rtos::ModeRequest::EnterDownlink: in.req_downlink = true; break;
            }
        }

        const ModeTransition t = mm.step(in);

        // The ModeManager is the source of truth; re-sync the store if an
        // earlier write failed (lock timeout).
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
