// mode_manager.cpp: see mode_manager.h.
#include "core/mode_manager.h"

#include <cmath>

#include "config/params.h"

namespace ov {
namespace {

bool temp_in_range(float t) {
    return std::isfinite(t) && t >= params::kTempSensorMinValidC &&
           t <= params::kTempSensorMaxValidC;
}

}  // namespace

bool self_check_passes(const ModeInputs& in) {
    return in.sensors_valid && temp_in_range(in.temp1_c) && temp_in_range(in.temp2_c) &&
           in.battery_pct > params::kSelfCheckMinBattPct;
}

ModeTransition ModeManager::go(Mode to, const char* reason) {
    ModeTransition t;
    t.changed = (to != mode_);
    t.from = mode_;
    t.to = to;
    t.reason = reason;
    mode_ = to;
    return t;
}

ModeTransition ModeManager::step(const ModeInputs& in) {
    switch (mode_) {
        case Mode::Startup:
            // Wait for the first SENSOR packet: no data, no decision.
            if (!in.sensors_valid) {
                return {};
            }
            // Survival beats mission: a failed self-check goes straight to SAFE.
            return self_check_passes(in) ? go(Mode::Normal, "SELF_CHECK_PASS")
                                         : go(Mode::Safe, "SELF_CHECK_FAIL");
        case Mode::Normal:
        case Mode::Imaging:
        case Mode::Downlink:
        case Mode::Safe:
            // Transitions out of these modes arrive in Phase 4.
            return {};
    }
    return {};
}

}  // namespace ov
