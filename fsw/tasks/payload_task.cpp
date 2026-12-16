// PayloadTask: camera and storage (DESIGN.md §3, §4.4; priority 3).
// In IMAGING: camera on, one image every 30 s while storage has room.
// Keeps the fsw's storage estimate: +15 MB (worst case) per image EPS really
// triggered, minus what Comms really downlinked.
#include "core/control_laws.h"
#include "tasks/rtos.h"
#include "tasks/tasks.h"

namespace ov::tasks {
namespace {

StackType_t g_stack[kStackWords];
StaticTask_t g_tcb;

void run(void* /*params*/) {
    static PayloadLogic logic;  // static: storage estimate survives a watchdog restart
    for (;;) {
        rtos::wait_for_sat_second();
        cycle_start(TaskId::Payload);
        SystemState s;
        if (!rtos::ds_read(s) || !s.sensors_valid) continue;

        const PayloadLogic::Out o = logic.step(s.mode, s.sat_time, s.camera_inhibit,
                                               s.images_triggered, s.downlinked_mb_total);
        rtos::ds_update([&](SystemState& st) {
            st.camera_request = o.camera_request;
            if (o.new_image_request) ++st.image_request_count;
            st.images_stored = o.images_stored;
            st.storage_used_mb = o.storage_used_mb;
        });
    }
}

}  // namespace

TaskHandle_t start_payload_task() {
    return xTaskCreateStatic(run, "PayloadTask", kStackWords, nullptr, kPrioPayload, g_stack, &g_tcb);
}

}  // namespace ov::tasks
