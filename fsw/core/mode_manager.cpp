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

bool imaging_allowed(const ModeInputs& in) {
    return in.over_target && in.battery_pct > params::kImagingMinBattPct && in.temps_ok &&
           in.storage_free && !in.any_fault_active;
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
    // Highest priority: SAFE, from any mode (survival beats mission).
    if (mode_ != Mode::Safe && (in.req_safe_fdir || in.req_safe_cmd)) {
        return go(Mode::Safe, in.req_safe_fdir ? "FDIR" : "ENTER_SAFE_CMD");
    }

    switch (mode_) {
        case Mode::Startup:
            if (!in.sensors_valid) return {};
            return self_check_passes(in) ? go(Mode::Normal, "SELF_CHECK_PASS")
                                         : go(Mode::Safe, "SELF_CHECK_FAIL");

        case Mode::Safe:
            // Only an accepted RESUME_NORMAL leaves SAFE (REQ-MODE-002), and
            // not if a new SAFE request arrived in the same cycle: SAFE beats
            // everything, and FDIR's request is edge-triggered, so resuming
            // here would silently lose it (found by the Phase 5 mode table).
            if (in.req_resume && !in.req_safe_fdir && !in.req_safe_cmd) {
                return go(Mode::Normal, "RESUME_NORMAL");
            }
            return {};

        case Mode::Normal:
            // DOWNLINK before IMAGING (priority rule).
            if (in.ground_in_view && in.images_stored) {
                return go(Mode::Downlink, in.req_downlink ? "REQUEST_DOWNLINK" : "PASS_WITH_DATA");
            }
            if (imaging_allowed(in)) return go(Mode::Imaging, "OVER_TARGET");
            return {};

        case Mode::Imaging:
            if (!in.over_target) return go(Mode::Normal, "TARGET_PASSED");
            if (!imaging_allowed(in)) return go(Mode::Normal, "IMAGING_CONDITION_FAILED");
            return {};

        case Mode::Downlink:
            if (!in.ground_in_view) return go(Mode::Normal, "PASS_ENDED");
            if (!in.images_stored) return go(Mode::Normal, "STORAGE_EMPTY");
            return {};
    }
    return {};
}

}  // namespace ov
