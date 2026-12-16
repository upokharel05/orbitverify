// mode_manager.h: the mode state machine (DESIGN.md §4.4), as pure logic.
//
//   STARTUP  --self-check pass-->  NORMAL      (fail -> SAFE)
//   NORMAL   --over target, battery > 50 %, temps OK, storage free, no faults-->  IMAGING
//   IMAGING  --target passed or any imaging condition fails-->  NORMAL
//   NORMAL   --ground in view and images stored (or REQUEST_DOWNLINK)-->  DOWNLINK
//   DOWNLINK --pass ends or storage empty-->  NORMAL
//   ANY      --FDIR safe request or ENTER_SAFE-->  SAFE
//   SAFE     --accepted RESUME_NORMAL-->  NORMAL      (the ONLY way out, REQ-MODE-002)
//
// When several transitions apply: SAFE > DOWNLINK > IMAGING.
// ModeMgrTask feeds it inputs once per sat-second and applies the result.
#pragma once

#include "core/packets.h"

namespace ov {

struct ModeInputs {
    bool sensors_valid = false;
    float battery_pct = 0.0f;
    float temp1_c = 0.0f;
    float temp2_c = 0.0f;
    bool over_target = false;
    bool ground_in_view = false;
    bool temps_ok = false;        // trusted temp valid and inside the imaging limits
    bool storage_free = false;    // room for one more (worst-case) image
    bool images_stored = false;
    bool any_fault_active = false;
    // Requests drained from modeRequestQueue this cycle:
    bool req_safe_fdir = false;
    bool req_safe_cmd = false;
    bool req_resume = false;      // RESUME_NORMAL, already validated by CmdHandler
    bool req_downlink = false;    // REQUEST_DOWNLINK, already validated by CmdHandler
};

struct ModeTransition {
    bool changed = false;
    Mode from = Mode::Startup;
    Mode to = Mode::Startup;
    const char* reason = "";  // short machine-readable cause, e.g. "SELF_CHECK_PASS"
};

bool self_check_passes(const ModeInputs& in);
bool imaging_allowed(const ModeInputs& in);  // all IMAGING entry conditions (REQ-PAY-001)

class ModeManager {
public:
    Mode mode() const { return mode_; }
    ModeTransition step(const ModeInputs& in);

private:
    ModeTransition go(Mode to, const char* reason);
    Mode mode_ = Mode::Startup;
};

}  // namespace ov
