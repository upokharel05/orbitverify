// OV-1 flight software entry point.
//
// Phase 0 "walking skeleton": prove the toolchain end to end (CMake ->
// FreeRTOS POSIX port -> Docker) by running one statically allocated task
// that prints a heartbeat every second.
//
// Phase 3 replaces the heartbeat with the real tasks (DESIGN.md §4.2).

#include <cstdio>

#include "FreeRTOS.h"
#include "task.h"

namespace {

// --- Static task memory --------------------------------------------------
// The flight rule is "no heap after init", and we go further: no FreeRTOS heap
// at all (configSUPPORT_DYNAMIC_ALLOCATION = 0). The task's stack and its
// control block (TCB) are plain global arrays, so their size is known at
// link time and can never fail at runtime.
constexpr UBaseType_t kHeartbeatPriority = 1;  // lowest real priority; test task only
constexpr uint32_t kHeartbeatStackWords = configMINIMAL_STACK_SIZE;

StackType_t g_heartbeat_stack[kHeartbeatStackWords];
StaticTask_t g_heartbeat_tcb;

// stdout buffer: Docker gives the process a pipe, not a terminal, so stdout
// would be fully buffered and the heartbeat would appear in bursts. We make it
// line-buffered, using a static buffer so libc doesn't malloc one.
char g_stdout_buf[512];

// NOTE: this heartbeat uses the RTOS tick (real time) on purpose. It is a
// toolchain check, not flight logic. Real flight timing uses sat_time from
// SENSOR packets (CLAUDE.md), which doesn't exist until Phase 2/3.
void heartbeat_task(void* /*params*/) {
    const TickType_t period = pdMS_TO_TICKS(1000);
    TickType_t last_wake = xTaskGetTickCount();
    unsigned long beat = 0;

    for (;;) {  // task loop: bounded per iteration by xTaskDelayUntil
        ++beat;
        std::printf("[fsw] heartbeat %lu (tick=%lu)\n", beat,
                    static_cast<unsigned long>(xTaskGetTickCount()));
        // DelayUntil (not Delay) keeps a fixed period: printing time doesn't
        // accumulate as drift.
        xTaskDelayUntil(&last_wake, period);
    }
}

}  // namespace

int main() {
    std::setvbuf(stdout, g_stdout_buf, _IOLBF, sizeof(g_stdout_buf));
    std::printf("[fsw] OV-1 flight software starting (FreeRTOS %s, POSIX port)\n",
                tskKERNEL_VERSION_NUMBER);

    TaskHandle_t h = xTaskCreateStatic(heartbeat_task, "Heartbeat", kHeartbeatStackWords,
                                       nullptr, kHeartbeatPriority, g_heartbeat_stack,
                                       &g_heartbeat_tcb);
    if (h == nullptr) {
        std::printf("[fsw] FATAL: could not create heartbeat task\n");
        return 1;
    }

    vTaskStartScheduler();  // never returns if the scheduler starts

    std::printf("[fsw] FATAL: scheduler returned\n");
    return 1;
}
