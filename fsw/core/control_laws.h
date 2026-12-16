// control_laws.h: the subsystem decisions, as pure functions (DESIGN.md §3).
//
//   TCS      vote_temperature(), heater_command(), tcs_heater()
//   ADCS     pointing_for_mode()
//   EPS      apply_load_switching()
//   PAYLOAD  PayloadLogic
//   COMMS    CommsLogic
//
// Tasks call these with a copy of the data store; nothing here touches the
// RTOS or hardware, so each rule is unit-tested on its own.
#pragma once

#include <cstdint>

#include "core/packets.h"

namespace ov {

// ---- TCS ---------------------------------------------------------------------

struct TempVote {
    bool valid = false;     // false when no sensor is trusted (both FAILED)
    float trusted_c = 0.0f;
};

// The mean of the healthy sensors; one healthy -> it alone; none -> invalid.
TempVote vote_temperature(float t1_c, bool t1_ok, float t2_c, bool t2_ok);

// Normal heater hysteresis: on below 0 C, off above 5 C, else unchanged.
bool heater_command(bool heater_on_now, const TempVote& vote);

// F_TEMP_BLIND fixed timer: on for the first 10 min of every 30 min since blind.
bool blind_heater_on(double now, double blind_since);

struct TcsInputs {
    bool heater_on_now = false;
    TempVote vote{};
    bool force_off = false;  // F_TEMP_HOT
    bool force_on = false;   // F_TEMP_COLD
    bool blind = false;      // F_TEMP_BLIND
    double now = 0.0;
    double blind_since = 0.0;
};
// The whole TCS decision, in priority order: HOT off > COLD on > blind timer > hysteresis.
bool tcs_heater(const TcsInputs& in);

// ---- ADCS --------------------------------------------------------------------

Pointing pointing_for_mode(Mode mode);

// ---- EPS ---------------------------------------------------------------------

struct LoadRequests {
    bool heater = false;
    bool camera = false;
    bool camera_inhibit = false;  // FDIR: battery or thermal fault
    bool take_image = false;
    bool radio_on = true;
    bool radio_tx = false;
    Pointing pointing = Pointing::Sun;
};

// EPS owns the load switches. Mode rules:
//   * camera only in IMAGING and not inhibited by FDIR; take_image only with camera on
//   * transmit only in DOWNLINK, and only with the radio on
//   * SAFE: SUN pointing, radio idle (still receives), heater per TCS
ActuatorFrame apply_load_switching(const LoadRequests& req, Mode mode);

// ---- PAYLOAD -------------------------------------------------------------------

// Imaging cadence and the fsw's own storage estimate. Every image is booked at
// the worst-case size because the fsw never learns the real one.
class PayloadLogic {
public:
    struct Out {
        bool camera_request = false;
        bool new_image_request = false;  // ask EPS for one take_image pulse
        uint16_t images_stored = 0;
        float storage_used_mb = 0.0f;
        bool storage_free = false;       // room for one more worst-case image
    };
    Out step(Mode mode, double now, bool camera_inhibit, uint32_t images_triggered,
             double downlinked_mb_total);

private:
    double last_image_time_ = -1e18;
    uint32_t seen_triggered_ = 0;
    double seen_downlinked_ = 0.0;
    float used_mb_ = 0.0f;
};

// ---- COMMS -----------------------------------------------------------------------

class CommsLogic {
public:
    struct Out {
        bool radio_on = true;
        bool radio_tx = false;
        double downlinked_mb_delta = 0.0;  // data sent since the previous step
        bool reset_started = false;        // edges, for events
        bool reset_ended = false;
    };
    // `tx_was_on`: whether EPS really had the transmitter on since the last step.
    Out step(double now, uint32_t radio_reset_count, Mode mode, bool ground_in_view, bool tx_was_on);

private:
    uint32_t seen_reset_ = 0;
    double radio_off_until_ = -1.0;
    double last_time_ = -1.0;
};

}  // namespace ov
