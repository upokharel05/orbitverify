// watchdog.h: software watchdog check-ins (DESIGN.md §4.2, §5.2 F_TASK_FROZEN).
//
// Every monitored task calls checkin() once per cycle. WatchdogTask (priority
// 7, the highest) looks once per sat-second. A task whose counter hasn't moved
// for kWdgMaxMissed looks in a row is restarted.
#pragma once

#include <cstdint>

#include "core/packets.h"

namespace ov::wdg {

void checkin(TaskId id);      // lock-free; safe from any task
uint32_t checkins(TaskId id);

}  // namespace ov::wdg
