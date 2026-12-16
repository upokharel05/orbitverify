// control_laws.cpp: see control_laws.h.
#include "core/control_laws.h"

#include <cmath>

#include "config/params.h"

namespace ov {

TempVote vote_temperature(float t1_c, bool t1_ok, float t2_c, bool t2_ok) {
    // A non-finite reading is never trusted, whatever its health flag says.
    t1_ok = t1_ok && std::isfinite(t1_c);
    t2_ok = t2_ok && std::isfinite(t2_c);
    TempVote v;
    if (t1_ok && t2_ok) {
        v.valid = true;
        v.trusted_c = 0.5f * (t1_c + t2_c);
    } else if (t1_ok) {
        v.valid = true;
        v.trusted_c = t1_c;
    } else if (t2_ok) {
        v.valid = true;
        v.trusted_c = t2_c;
    }
    return v;
}

bool heater_command(bool heater_on_now, const TempVote& vote) {
    if (!vote.valid) {
        return heater_on_now;
    }
    if (vote.trusted_c < params::kHeaterOnBelowC) {
        return true;
    }
    if (vote.trusted_c > params::kHeaterOffAboveC) {
        return false;
    }
    return heater_on_now;  // inside the dead band: no change
}

Pointing pointing_for_mode(Mode mode) {
    return mode == Mode::Imaging ? Pointing::Target : Pointing::Sun;
}

ActuatorFrame apply_load_switching(const LoadRequests& req, Mode mode) {
    ActuatorFrame a;
    a.heater_on = req.heater;  // thermal survival: allowed in every mode
    a.camera_on = req.camera && mode == Mode::Imaging;
    a.take_image = req.take_image && a.camera_on;
    a.radio_on = req.radio_on;
    a.radio_tx = req.radio_tx && a.radio_on && mode == Mode::Downlink;
    a.pointing = (mode == Mode::Safe) ? Pointing::Sun : req.pointing;
    return a;
}

}  // namespace ov
