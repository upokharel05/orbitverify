// mode_manager.h: the mode state machine (DESIGN.md §4.4), as pure logic.
//
// ModeMgrTask feeds it inputs once per sat-second and applies the result. It
// knows nothing about FreeRTOS, so unit tests drive it directly.
//
// Phase 3 implements STARTUP -> NORMAL (self-check pass) / SAFE (fail).
// Phase 4 adds IMAGING, DOWNLINK and SAFE requests from FDIR and commands.
#pragma once

#include "core/packets.h"

namespace ov {

struct ModeInputs {
    bool sensors_valid = false;  // at least one SENSOR packet received
    float battery_pct = 0.0f;
    float temp1_c = 0.0f;
    float temp2_c = 0.0f;
};

struct ModeTransition {
    bool changed = false;
    Mode from = Mode::Startup;
    Mode to = Mode::Startup;
    const char* reason = "";  // short machine-readable cause, e.g. "SELF_CHECK_PASS"
};

// Startup self-check: both temperature sensors in range, battery above the
// minimum, at least one SENSOR packet received.
bool self_check_passes(const ModeInputs& in);

class ModeManager {
public:
    Mode mode() const { return mode_; }

    // Evaluate one cycle. Returns what changed (if anything).
    ModeTransition step(const ModeInputs& in);

private:
    ModeTransition go(Mode to, const char* reason);
    Mode mode_ = Mode::Startup;
};

}  // namespace ov
