// control_laws.h: the subsystem decisions, as pure functions (DESIGN.md §3).
//
//   TCS   vote_temperature(), heater_command()
//   ADCS  pointing_for_mode()
//   EPS   apply_load_switching()
//
// Tasks call these with a copy of the data store; nothing here touches the
// RTOS or hardware, so each rule is unit-tested on its own.
#pragma once

#include "core/packets.h"

namespace ov {

// ---- TCS ---------------------------------------------------------------------

struct TempVote {
    bool valid = false;     // false when no sensor is trusted (both FAILED)
    float trusted_c = 0.0f;
};

// Combine the two redundant sensors: the mean of the healthy ones. With one
// healthy sensor, use it alone; with none, the result is invalid.
TempVote vote_temperature(float t1_c, bool t1_ok, float t2_c, bool t2_ok);

// Heater hysteresis: on below kHeaterOnBelowC, off above kHeaterOffAboveC,
// otherwise keep the current state. With no trusted temperature the state is
// kept (Phase 4 adds the F_TEMP_BLIND fixed timer).
bool heater_command(bool heater_on_now, const TempVote& vote);

// ---- ADCS --------------------------------------------------------------------

// TARGET while imaging, SUN otherwise (to charge).
Pointing pointing_for_mode(Mode mode);

// ---- EPS ---------------------------------------------------------------------

// What the other subsystems ask for.
struct LoadRequests {
    bool heater = false;
    bool camera = false;
    bool take_image = false;
    bool radio_on = true;
    bool radio_tx = false;
    Pointing pointing = Pointing::Sun;
};

// EPS owns the load switches: it turns requests into the actuator command,
// applying the mode rules:
//   * camera only in IMAGING (5 W is the biggest load), take_image only with camera on
//   * transmit only in DOWNLINK, and only with the radio on
//   * SAFE: camera off, SUN pointing, radio idle (still receives), heater per TCS
// The header (seq, sat_time) is left for the caller to fill.
ActuatorFrame apply_load_switching(const LoadRequests& req, Mode mode);

}  // namespace ov
