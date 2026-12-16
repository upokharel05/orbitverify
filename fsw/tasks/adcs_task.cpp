// AdcsTask: ADCS-lite pointing (DESIGN.md §3, priority 4).
// SUN to charge, TARGET while imaging. No attitude physics in v1.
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
        cycle_start(TaskId::Adcs);
        SystemState s;
        if (!rtos::ds_read(s)) continue;
        const Pointing p = pointing_for_mode(s.mode);
        rtos::ds_update([p](SystemState& st) { st.pointing_request = p; });
    }
}

}  // namespace

TaskHandle_t start_adcs_task() {
    return xTaskCreateStatic(run, "AdcsTask", kStackWords, nullptr, kPrioAdcs, g_stack, &g_tcb);
}

}  // namespace ov::tasks
