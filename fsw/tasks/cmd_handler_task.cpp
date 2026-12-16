// CmdHandlerTask: validate and execute ground commands, ACK each one
// (DESIGN.md §6.6/§6.7, REQ-CMD-001; priority 6, event-driven).
//
// Blocks on cmdQueue. With priority 6 it runs as soon as SensorTask queues a
// command, so the ACK goes out in well under the 2 s limit. The queue wait has a
// short timeout so it still checks in with the watchdog when nothing arrives.
#include "core/commands.h"
#include "core/json_codec.h"
#include "core/telemetry_builder.h"
#include "hal/hal.h"
#include "tasks/rtos.h"
#include "tasks/tasks.h"

namespace ov::tasks {
namespace {

constexpr int kReadRetries = 3;

StackType_t g_stack[kStackWords];
StaticTask_t g_tcb;
char g_buf[kMaxPacketBytes + 1];

void send_ack(const CommandFrame& c, const CmdDecision& d, double sat_time) {
    CommandAckFrame ack;
    ack.hdr.seq = next_fsw_seq();
    ack.hdr.sat_time = sat_time;
    ack.cmd_seq = c.cmd_seq;
    ack.status = d.status;
    ack.reason = d.reason;
    const std::size_t n = encode_command_ack(ack, g_buf, sizeof(g_buf));
    if (n > 0) hal_send_packet(g_buf, n);
}

void run(void* /*params*/) {
    for (;;) {
        CommandFrame c;
        const bool got = rtos::wait_command(c, rtos::sat_seconds_to_ticks(0.5));
        cycle_start(TaskId::CmdHandler);
        if (!got) continue;

        SystemState s;
        bool have_state = false;
        for (int i = 0; i < kReadRetries && !have_state; ++i) have_state = rtos::ds_read(s);
        if (!have_state) continue;  // can't decide safely; the ground will retry

        const CmdDecision d = decide_command(c, s);

        rtos::ds_update([&](SystemState& st) {
            if (d.consumes_seq) {
                st.has_last_cmd = true;
                st.last_cmd_seq = c.cmd_seq;
            }
            if (d.counts_as_contact) st.last_contact_sat_time = st.sat_time;
            if (d.action == CmdAction::ResetFaults) ++st.reset_faults_count;
            if (d.action == CmdAction::ResumeNormal) ++st.resume_count;
        });

        switch (d.action) {
            case CmdAction::EnterSafe:
                rtos::post_mode_request(rtos::ModeRequest::EnterSafeCmd);
                break;
            case CmdAction::ResumeNormal:
                rtos::post_mode_request(rtos::ModeRequest::ResumeNormal);
                break;
            case CmdAction::EnterDownlink:
                rtos::post_mode_request(rtos::ModeRequest::EnterDownlink);
                break;
            case CmdAction::ResetFaults:  // FDIR acts on reset_faults_count
            case CmdAction::None:
                break;
        }
        send_ack(c, d, s.sat_time);
    }
}

}  // namespace

TaskHandle_t start_cmd_handler_task() {
    return xTaskCreateStatic(run, "CmdHandlerTask", kStackWords, nullptr, kPrioCmdHandler, g_stack,
                             &g_tcb);
}

}  // namespace ov::tasks
