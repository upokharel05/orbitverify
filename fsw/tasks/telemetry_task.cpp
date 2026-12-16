// TelemetryTask: send queued EVENTs, then one TELEMETRY packet per sat-second
// (DESIGN.md §6.4, §6.5; priority 2, the lowest). Running last means it reports
// the state after every other task has finished this second.
#include "core/json_codec.h"
#include "core/telemetry_builder.h"
#include "hal/hal.h"
#include "tasks/rtos.h"
#include "tasks/tasks.h"

namespace ov::tasks {
namespace {

constexpr int kMaxEventsPerCycle = 8;  // bound the loop; the rest go next second

StackType_t g_stack[kStackWords];
StaticTask_t g_tcb;
char g_buf[kMaxPacketBytes + 1];  // only this task uses it

void send_events() {
    for (int i = 0; i < kMaxEventsPerCycle; ++i) {
        EventFrame e;
        if (!rtos::take_event(e)) return;
        e.hdr.seq = next_fsw_seq();  // seq is assigned at send time, so it increases on the wire
        const std::size_t n = encode_event(e, g_buf, sizeof(g_buf));
        if (n > 0) hal_send_packet(g_buf, n);
    }
}

void run(void* /*params*/) {
    double last_sent_sat_time = -1.0;
    for (;;) {
        rtos::wait_for_sat_second();
        cycle_start(TaskId::Telemetry);
        send_events();  // events go out even when time is stale

        SystemState s;
        if (!rtos::ds_read(s) || !s.sensors_valid) continue;
        // One TELEMETRY per sat-second: if we were woken by the stale timeout
        // and sat_time hasn't moved, don't repeat the same snapshot.
        if (s.sat_time == last_sent_sat_time) continue;
        last_sent_sat_time = s.sat_time;
        TelemetryFrame t = build_telemetry(s);
        t.hdr.seq = next_fsw_seq();
        const std::size_t n = encode_telemetry(t, g_buf, sizeof(g_buf));
        if (n > 0) hal_send_packet(g_buf, n);
    }
}

}  // namespace

TaskHandle_t start_telemetry_task() {
    return xTaskCreateStatic(run, "TelemetryTask", kStackWords, nullptr, kPrioTelemetry, g_stack,
                             &g_tcb);
}

}  // namespace ov::tasks
