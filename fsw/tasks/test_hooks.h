// test_hooks.h: the ONE place system tests reach into the flight software
// (DESIGN.md §5.6).
//
// Only with -DOV_TEST_HOOKS (system-test builds): the fsw listens on UDP 5003 for
//     {"hook":"freeze_task","task":"TcsTask","duration_s":20}
// and the named task stops checking in for that long, so the watchdog
// (F_TASK_FROZEN, REQ-WDG-001) can be tested.
//
// In normal and STM32 builds the macros below expand to nothing, test_hooks.cpp
// isn't compiled, and the HAL has no port 5003. The hook code does not exist in
// those binaries at all (checked with `nm` in the Phase 4 notes).
#pragma once

#include "core/packets.h"

#ifdef OV_TEST_HOOKS
namespace ov::test_hooks {
void poll();                  // SensorTask: read pending hook packets from the HAL
void maybe_freeze(TaskId id); // every task, at the start of its cycle
}  // namespace ov::test_hooks
#define OV_TEST_HOOK_POLL() ::ov::test_hooks::poll()
#define OV_TEST_HOOK_POINT(id) ::ov::test_hooks::maybe_freeze(id)
#else
#define OV_TEST_HOOK_POLL() ((void)0)
#define OV_TEST_HOOK_POINT(id) ((void)0)
#endif
