// test_hooks.cpp: freeze-task hook for watchdog tests (DESIGN.md §5.6).
// Compiled ONLY when CMake option OV_TEST_HOOKS=ON (see test_hooks.h).
#ifndef OV_TEST_HOOKS
#error "test_hooks.cpp must only be built with OV_TEST_HOOKS"
#endif

#include "tasks/test_hooks.h"

#include <atomic>
#include <cstdio>
#include <cstring>

#include "core/events.h"
#include "hal/hal.h"
#include "tasks/rtos.h"

namespace ov::test_hooks {
namespace {
std::atomic<int> g_target{-1};       // TaskId to freeze, -1 = none
std::atomic<double> g_duration_s{0.0};
}  // namespace

void poll() {
    HalTestHook h;
    while (hal_poll_test_hook(h)) {  // bounded by what's queued on the socket
        int id = -1;
        for (std::size_t i = 0; i < kTaskCount; ++i) {
            if (std::strcmp(h.task, to_string(static_cast<TaskId>(i))) == 0) id = static_cast<int>(i);
        }
        if (id < 0 || static_cast<TaskId>(id) == TaskId::Watchdog) continue;
        g_duration_s.store(h.duration_s);
        g_target.store(id);
        char msg[80];
        std::snprintf(msg, sizeof(msg), "TEST HOOK: freeze %s for %.0f s", h.task, h.duration_s);
        EventFrame e = make_event("TEST_HOOK_FREEZE", Severity::Warn, msg, 0.0);
        event_add_string(e, "task", h.task);
        SystemState s;
        if (rtos::ds_read(s)) e.hdr.sat_time = s.sat_time;
        rtos::post_event(e);
    }
}

void maybe_freeze(TaskId id) {
    if (g_target.load() != static_cast<int>(id)) return;
    g_target.store(-1);  // one-shot: a restarted task must not freeze again
    // "Frozen" = blocked without checking in. Blocking (not spinning) keeps the
    // task outside any lock, so the watchdog can delete it safely.
    vTaskDelay(rtos::sat_seconds_to_ticks(g_duration_s.load()));
}

}  // namespace ov::test_hooks
