// OV-1 flight software entry point.
//
// Start-up order matters:
//   1. RTOS objects (mutex, queues)       static, before anything can use them
//   2. HAL                                may block (e.g. wait for "sim" DNS); allowed
//                                         because the scheduler isn't running yet
//   3. Tasks                              created statically, 1 s tasks subscribed
//   4. Scheduler                          never returns
#include <cstdio>
#include <cstdlib>

#include "FreeRTOS.h"
#include "task.h"
#include "config/params.h"
#include "hal/hal.h"
#include "tasks/rtos.h"
#include "tasks/tasks.h"

namespace {

// Docker gives us a pipe, not a terminal: make stdout line-buffered with a
// static buffer (no libc malloc) so log lines appear immediately.
char g_stdout_buf[1024];

int fatal(const char* what) {
    std::printf("[fsw] FATAL: %s\n", what);
    return 1;
}

}  // namespace

int main() {
    std::setvbuf(stdout, g_stdout_buf, _IOLBF, sizeof(g_stdout_buf));
    std::printf("[fsw] OV-1 flight software starting (FreeRTOS %s, POSIX port)\n",
                tskKERNEL_VERSION_NUMBER);

    if (!ov::rtos::init()) return fatal("RTOS object creation");
    if (!hal_init()) return fatal("HAL init");

    // Initial speed guess, only used for the stale-sensor timeout until the
    // first SENSOR packet reports the real speed_factor.
    const char* speed = std::getenv("OV_SPEED");
    ov::rtos::set_speed_factor(speed != nullptr ? static_cast<float>(std::atof(speed))
                                                : ov::params::kDefaultSpeedFactor);

    if (!ov::tasks::start_all()) return fatal("task creation");
    std::printf("[fsw] tasks created, starting scheduler\n");
    vTaskStartScheduler();  // never returns if the scheduler starts
    return fatal("scheduler returned");
}
