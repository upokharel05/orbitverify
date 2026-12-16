// WatchdogTask: detect and restart frozen tasks (DESIGN.md §4.2, §5.2;
// priority 7, the highest, so a busy lower-priority task can't starve it).
//
// Once per sat-second, for every other task: has its check-in counter moved
// since the last look? kWdgMaxMissed looks in a row without a check-in ->
// restart it (REQ-WDG-001: "restart a frozen task within 5 s"). FDIR turns the
// restarts into F_TASK_FROZEN and the SAFE escalation.
#include "tasks/watchdog.h"

#include <array>
#include <atomic>
#include <cstdio>

#include "config/params.h"
#include "core/events.h"
#include "tasks/rtos.h"
#include "tasks/tasks.h"

namespace ov::wdg {
namespace {
std::array<std::atomic<uint32_t>, kTaskCount> g_checkins{};
}  // namespace

void checkin(TaskId id) {
    const auto i = static_cast<std::size_t>(id);
    if (i < kTaskCount) g_checkins[i].fetch_add(1, std::memory_order_relaxed);
}

uint32_t checkins(TaskId id) {
    const auto i = static_cast<std::size_t>(id);
    return i < kTaskCount ? g_checkins[i].load(std::memory_order_relaxed) : 0;
}

}  // namespace ov::wdg

namespace ov::tasks {
namespace {

StackType_t g_stack[kStackWords];
StaticTask_t g_tcb;

void run(void* /*params*/) {
    std::array<uint32_t, kTaskCount> last{};
    std::array<int, kTaskCount> missed{};
    std::array<double, kTaskCount> restarted_at{};
    restarted_at.fill(-1e18);
    bool armed = false;
    TickType_t last_eval = 0;

    for (;;) {
        rtos::wait_for_sat_second();
        wdg::checkin(TaskId::Watchdog);

        // Judge at most once per nominal period of REAL time. A watchdog checks
        // that tasks get CPU, and CPU is a real-time resource: if sat-seconds
        // briefly arrive faster than that (the simulator catching up after a
        // hiccup), counting each one as a "missed period" would flag healthy
        // low-priority tasks that simply haven't been scheduled yet (Phase 4
        // finding). A truly frozen task never checks in, so it's still
        // restarted after kWdgMaxMissed judgements (~3 sat-s at the set speed).
        const TickType_t now_ticks = xTaskGetTickCount();
        if (armed && (now_ticks - last_eval) < rtos::sat_seconds_to_ticks(1.0)) continue;
        last_eval = now_ticks;

        SystemState s;
        if (!rtos::ds_read(s)) continue;

        // Not armed until the system is really running (first SENSOR): before
        // that, nothing is late, the whole system is just waiting.
        if (!armed) {
            for (std::size_t i = 0; i < kTaskCount; ++i) last[i] = wdg::checkins(static_cast<TaskId>(i));
            armed = s.sensors_valid;
            continue;
        }

        std::array<TaskHealth, kTaskCount> health{};
        uint32_t restarts = 0;
        double restart_time = 0.0;
        TaskId restarted_task = TaskId::Watchdog;

        for (std::size_t i = 0; i < kTaskCount; ++i) {
            const auto id = static_cast<TaskId>(i);
            if (id == TaskId::Watchdog) continue;  // can't watch itself (a hardware watchdog would)
            const uint32_t c = wdg::checkins(id);
            if (c != last[i]) {
                missed[i] = 0;
                last[i] = c;
            } else {
                ++missed[i];
            }

            if (missed[i] >= params::kWdgMaxMissed) {
                char msg[64];
                std::snprintf(msg, sizeof(msg), "%s missed %d check-ins: restarting", to_string(id),
                              missed[i]);
                const bool ok = restart(id);
                EventFrame e = make_event("TASK_RESTART", Severity::Warn, msg, s.sat_time);
                event_add_string(e, "task", to_string(id));
                event_add_string(e, "result", ok ? "OK" : "FAILED");
                rtos::post_event(e);
                missed[i] = 0;
                last[i] = wdg::checkins(id);
                restarted_at[i] = s.sat_time;
                ++restarts;
                restart_time = s.sat_time;
                restarted_task = id;
            }

            // RESTARTED wins for a while after a restart (the fresh instance may
            // not have run yet); otherwise MISSED if behind, else OK.
            const bool recently_restarted = s.sat_time >= restarted_at[i] &&
                                            s.sat_time - restarted_at[i] < params::kTaskRestartedShowS;
            if (recently_restarted) {
                health[i] = TaskHealth::Restarted;
            } else if (missed[i] > 0) {
                health[i] = TaskHealth::Missed;
            } else {
                health[i] = TaskHealth::Ok;
            }
        }

        rtos::ds_update([&](SystemState& st) {
            st.task_health = health;
            for (uint32_t k = 0; k < restarts; ++k) {
                st.restart_times[st.restart_total % kRestartRingLen] = restart_time;
                ++st.restart_total;
            }
            if (restarts > 0) st.last_restarted_task = restarted_task;
        });
    }
}

}  // namespace

TaskHandle_t start_watchdog_task() {
    return xTaskCreateStatic(run, "WatchdogTask", kStackWords, nullptr, kPrioWatchdog, g_stack,
                             &g_tcb);
}

}  // namespace ov::tasks
