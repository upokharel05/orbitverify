// control_laws.cpp: see control_laws.h.
#include "core/control_laws.h"

#include <cmath>

#include "config/params.h"

namespace ov {

using namespace params;

// ---- TCS ---------------------------------------------------------------------

TempVote vote_temperature(float t1_c, bool t1_ok, float t2_c, bool t2_ok) {
    t1_ok = t1_ok && std::isfinite(t1_c);  // a non-finite reading is never trusted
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
    if (!vote.valid) return heater_on_now;
    if (vote.trusted_c < kHeaterOnBelowC) return true;
    if (vote.trusted_c > kHeaterOffAboveC) return false;
    return heater_on_now;  // inside the dead band: no change
}

bool blind_heater_on(double now, double blind_since) {
    const double elapsed = std::fmax(0.0, now - blind_since);
    return std::fmod(elapsed, kBlindHeaterPeriodS) < kBlindHeaterOnS;
}

bool tcs_heater(const TcsInputs& in) {
    if (in.force_off) return false;  // F_TEMP_HOT: heater off
    if (in.force_on) return true;    // F_TEMP_COLD: heater forced on
    if (in.blind) return blind_heater_on(in.now, in.blind_since);
    return heater_command(in.heater_on_now, in.vote);
}

// ---- ADCS --------------------------------------------------------------------

Pointing pointing_for_mode(Mode mode) {
    return mode == Mode::Imaging ? Pointing::Target : Pointing::Sun;
}

// ---- EPS ---------------------------------------------------------------------

ActuatorFrame apply_load_switching(const LoadRequests& req, Mode mode) {
    ActuatorFrame a;
    a.heater_on = req.heater;  // thermal survival: allowed in every mode
    a.camera_on = req.camera && !req.camera_inhibit && mode == Mode::Imaging;
    a.take_image = req.take_image && a.camera_on;
    a.radio_on = req.radio_on;
    a.radio_tx = req.radio_tx && a.radio_on && mode == Mode::Downlink;
    a.pointing = (mode == Mode::Safe) ? Pointing::Sun : req.pointing;
    return a;
}

// ---- PAYLOAD -------------------------------------------------------------------

PayloadLogic::Out PayloadLogic::step(Mode mode, double now, bool camera_inhibit,
                                     uint32_t images_triggered, double downlinked_mb_total) {
    // Book keeping from what really happened: images EPS actually triggered,
    // data Comms actually sent.
    used_mb_ += static_cast<float>(images_triggered - seen_triggered_) * kImageSizeWorstMb;
    seen_triggered_ = images_triggered;
    used_mb_ -= static_cast<float>(downlinked_mb_total - seen_downlinked_);
    seen_downlinked_ = downlinked_mb_total;
    if (used_mb_ < 0.0f) used_mb_ = 0.0f;

    Out o;
    o.storage_used_mb = used_mb_;
    o.images_stored = static_cast<uint16_t>(std::ceil(used_mb_ / kImageSizeWorstMb - 1e-6f));
    o.storage_free = used_mb_ + kImageSizeWorstMb <= kStorageCapacityMb;
    o.camera_request = mode == Mode::Imaging && !camera_inhibit;

    if (now < last_image_time_) last_image_time_ = -1e18;  // time jumped back (reset)
    if (o.camera_request && o.storage_free && now - last_image_time_ >= kImageIntervalS) {
        o.new_image_request = true;
        last_image_time_ = now;
    }
    if (mode != Mode::Imaging) last_image_time_ = -1e18;  // first image right on entry
    return o;
}

// ---- COMMS -----------------------------------------------------------------------

CommsLogic::Out CommsLogic::step(double now, uint32_t radio_reset_count, Mode mode,
                                 bool ground_in_view, bool tx_was_on) {
    Out o;
    if (radio_reset_count != seen_reset_) {
        seen_reset_ = radio_reset_count;
        radio_off_until_ = now + kRadioResetOffS;  // tier-1 response to F_COMMS_LOST
        o.reset_started = true;
    }
    if (radio_off_until_ >= 0.0 && (now >= radio_off_until_ || now < radio_off_until_ - kRadioResetOffS)) {
        radio_off_until_ = -1.0;  // 10 s over (or time jumped back): radio on again
        o.reset_ended = true;
    }
    o.radio_on = radio_off_until_ < 0.0;
    o.radio_tx = mode == Mode::Downlink && ground_in_view && o.radio_on;

    // Downlink accounting: 2 MB per sat-second while the transmitter was on and
    // the ground could hear it. Elapsed-time based (cycles can be skipped), capped.
    if (last_time_ >= 0.0 && tx_was_on && ground_in_view) {
        double dt = now - last_time_;
        if (dt < 0.0) dt = 0.0;
        if (dt > kMaxDownlinkStepS) dt = kMaxDownlinkStepS;
        o.downlinked_mb_delta = kDownlinkMbPerS * dt;
    }
    last_time_ = now;
    return o;
}

}  // namespace ov
