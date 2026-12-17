// Unit tests for the Phase 3 flight logic in fsw/core: mode manager (startup),
// TCS voting + heater hysteresis, ADCS pointing, EPS load switching, the
// telemetry builder, events and the packet sequence counter.
// No FreeRTOS, no network: the logic is pure functions and small classes.
#include <gtest/gtest.h>

#include "requirement.h"

#include <cmath>
#include <cstring>
#include <set>
#include <string>

#include "config/params.h"
#include "core/control_laws.h"
#include "core/events.h"
#include "core/mode_manager.h"
#include "core/telemetry_builder.h"

using namespace ov;

namespace {

ModeInputs healthy() {
    ModeInputs in;
    in.sensors_valid = true;
    in.battery_pct = 80.0f;
    in.temp1_c = 15.0f;
    in.temp2_c = 15.2f;
    return in;
}

}  // namespace

// ============================================================================
// Mode manager: STARTUP self-check (DESIGN.md §4.4, REQ-MODE-001)
// ============================================================================

TEST(ModeManager, WaitsInStartupUntilFirstSensorPacket) {
    ModeManager mm;
    ModeInputs in = healthy();
    in.sensors_valid = false;
    for (int i = 0; i < 10; ++i) {
        EXPECT_FALSE(mm.step(in).changed);
    }
    EXPECT_EQ(mm.mode(), Mode::Startup);
}

TEST(ModeManager, SelfCheckPassGoesToNormalOnFirstCycle) {
    OV_REQUIREMENT("REQ-MODE-001");
    ModeManager mm;
    const ModeTransition t = mm.step(healthy());
    EXPECT_TRUE(t.changed);
    EXPECT_EQ(t.from, Mode::Startup);
    EXPECT_EQ(t.to, Mode::Normal);
    EXPECT_STREQ(t.reason, "SELF_CHECK_PASS");
    EXPECT_FALSE(mm.step(healthy()).changed);  // reported once, not every cycle
}

TEST(ModeManager, SelfCheckFailuresGoToSafe) {
    ModeInputs low_batt = healthy();
    low_batt.battery_pct = params::kSelfCheckMinBattPct;  // must be strictly above 25 %
    ModeInputs dead_sensor = healthy();
    dead_sensor.temp1_c = -999.0f;
    ModeInputs hot_sensor = healthy();
    hot_sensor.temp2_c = 101.0f;
    ModeInputs nan_sensor = healthy();
    nan_sensor.temp1_c = std::nanf("");

    for (const ModeInputs& in : {low_batt, dead_sensor, hot_sensor, nan_sensor}) {
        ModeManager mm;
        const ModeTransition t = mm.step(in);
        EXPECT_EQ(t.to, Mode::Safe);
        EXPECT_STREQ(t.reason, "SELF_CHECK_FAIL");
    }
}

TEST(ModeManager, SelfCheckBoundaries) {
    ModeInputs in = healthy();
    in.battery_pct = 25.01f;
    in.temp1_c = params::kTempSensorMinValidC;  // limits themselves are in range
    in.temp2_c = params::kTempSensorMaxValidC;
    EXPECT_TRUE(self_check_passes(in));
}

// ============================================================================
// TCS: sensor voting + heater hysteresis (REQ-THM-001)
// ============================================================================

TEST(Tcs, VoteUsesMeanOfHealthySensors) {
    OV_REQUIREMENT("REQ-SEN-001");
    TempVote v = vote_temperature(10.0f, true, 12.0f, true);
    EXPECT_TRUE(v.valid);
    EXPECT_FLOAT_EQ(v.trusted_c, 11.0f);

    v = vote_temperature(10.0f, false, 12.0f, true);  // sensor 1 FAILED
    EXPECT_FLOAT_EQ(v.trusted_c, 12.0f);

    v = vote_temperature(-999.0f, true, std::nanf(""), true);  // NaN never trusted
    EXPECT_TRUE(v.valid);
    EXPECT_FLOAT_EQ(v.trusted_c, -999.0f);  // (FDIR, not voting, rejects -999 in Phase 4)

    v = vote_temperature(10.0f, false, 12.0f, false);
    EXPECT_FALSE(v.valid);
}

TEST(Tcs, HeaterHysteresisOnBelow0OffAbove5) {
    OV_REQUIREMENT("REQ-THM-001");
    auto at = [](float t) { return TempVote{true, t}; };
    // Cooling through the band: stays off until strictly below 0.
    EXPECT_FALSE(heater_command(false, at(3.0f)));
    EXPECT_FALSE(heater_command(false, at(0.0f)));
    EXPECT_TRUE(heater_command(false, at(-0.01f)));
    // Warming through the band: stays on until strictly above 5.
    EXPECT_TRUE(heater_command(true, at(2.0f)));
    EXPECT_TRUE(heater_command(true, at(5.0f)));
    EXPECT_FALSE(heater_command(true, at(5.01f)));
}

TEST(Tcs, HeaterDoesNotChatterOnNoise) {
    OV_REQUIREMENT("REQ-THM-001");
    // Noisy readings around 0 C (sigma ~0.2 C): after switching on, the heater
    // must stay on and not flip every second.
    bool heater = false;
    int switches = 0;
    const float readings[] = {0.3f, 0.1f, -0.2f, 0.15f, -0.1f, 0.25f, 0.05f, -0.3f, 0.2f};
    for (float t : readings) {
        const bool next = heater_command(heater, TempVote{true, t});
        switches += (next != heater);
        heater = next;
    }
    EXPECT_EQ(switches, 1);
    EXPECT_TRUE(heater);
}

TEST(Tcs, NoTrustedTemperatureKeepsHeaterState) {
    EXPECT_TRUE(heater_command(true, TempVote{false, 50.0f}));
    EXPECT_FALSE(heater_command(false, TempVote{false, -50.0f}));
}

// ============================================================================
// ADCS + EPS
// ============================================================================

TEST(Adcs, TargetOnlyWhileImaging) {
    EXPECT_EQ(pointing_for_mode(Mode::Imaging), Pointing::Target);
    for (Mode m : {Mode::Startup, Mode::Normal, Mode::Downlink, Mode::Safe}) {
        EXPECT_EQ(pointing_for_mode(m), Pointing::Sun);
    }
}

TEST(Eps, CameraOnlyInImagingAndTakeImageNeedsCamera) {
    LoadRequests r;
    r.camera = true;
    r.take_image = true;
    EXPECT_FALSE(apply_load_switching(r, Mode::Normal).camera_on);
    EXPECT_FALSE(apply_load_switching(r, Mode::Normal).take_image);
    const ActuatorFrame a = apply_load_switching(r, Mode::Imaging);
    EXPECT_TRUE(a.camera_on);
    EXPECT_TRUE(a.take_image);

    r.camera = false;  // trigger without camera power is ignored
    EXPECT_FALSE(apply_load_switching(r, Mode::Imaging).take_image);
}

TEST(Eps, TransmitOnlyInDownlinkWithRadioOn) {
    LoadRequests r;
    r.radio_tx = true;
    EXPECT_FALSE(apply_load_switching(r, Mode::Normal).radio_tx);
    EXPECT_TRUE(apply_load_switching(r, Mode::Downlink).radio_tx);
    r.radio_on = false;
    EXPECT_FALSE(apply_load_switching(r, Mode::Downlink).radio_tx);
}

TEST(Eps, SafeModeForcesSunAndKeepsHeaterAndRadioReceive) {
    LoadRequests r;
    r.heater = true;
    r.camera = true;
    r.pointing = Pointing::Target;
    const ActuatorFrame a = apply_load_switching(r, Mode::Safe);
    EXPECT_EQ(a.pointing, Pointing::Sun);
    EXPECT_FALSE(a.camera_on);
    EXPECT_TRUE(a.heater_on);  // thermal survival in every mode
    EXPECT_TRUE(a.radio_on);   // SAFE still listens for the ground
    EXPECT_FALSE(a.radio_tx);
}

// ============================================================================
// Telemetry builder, events, sequence counter
// ============================================================================

TEST(TelemetryBuilder, ReportsCommandedActuatorsAndContactAge) {
    SystemState s;
    s.sensors_valid = true;
    s.sat_time = 1000.0;
    s.boot_sat_time = 400.0;
    s.mode = Mode::Normal;
    s.sensors.battery_pct = 77.5f;
    s.heater_request = true;        // requested...
    s.actuators.heater_on = false;  // ...but not (yet) commanded
    s.temp_trusted_valid = false;

    TelemetryFrame t = build_telemetry(s);
    EXPECT_DOUBLE_EQ(t.hdr.sat_time, 1000.0);
    EXPECT_EQ(t.mode, Mode::Normal);
    EXPECT_FLOAT_EQ(t.battery_pct, 77.5f);
    EXPECT_FALSE(t.heater_on);              // telemetry shows the truth of the switch
    EXPECT_FALSE(t.temp_trusted_valid);
    EXPECT_FALSE(t.has_last_cmd);
    EXPECT_DOUBLE_EQ(t.contact_age_s, 600.0);  // since boot: no command yet

    s.last_contact_sat_time = 900.0;
    EXPECT_DOUBLE_EQ(build_telemetry(s).contact_age_s, 100.0);

    s.sat_time = 10.0;  // sat_time jumped backwards (scenario reset): clamp, never negative
    EXPECT_DOUBLE_EQ(build_telemetry(s).contact_age_s, 0.0);

    s.boot_sat_time = 5.0;  // SensorTask re-baselined boot on the jump; old contact is "future"
    EXPECT_DOUBLE_EQ(build_telemetry(s).contact_age_s, 5.0);
}

TEST(Events, ModeChangeEventIsBoundedAndComplete) {
    EventFrame e = make_event("MODE_CHANGE", Severity::Warn, "NORMAL -> SAFE", 42.0);
    EXPECT_TRUE(event_add_string(e, "from", "NORMAL"));
    EXPECT_TRUE(event_add_string(e, "to", "SAFE"));
    EXPECT_TRUE(event_add_int(e, "n", 3));
    EXPECT_TRUE(event_add_float(e, "batt", 19.5));
    EXPECT_FALSE(event_add_string(e, "fifth", "x"));  // kEventDataMax = 4
    EXPECT_EQ(e.data_count, 4);
    EXPECT_FALSE(event_add_string(e, "", "x"));
    EXPECT_STREQ(e.event_id, "MODE_CHANGE");
    EXPECT_DOUBLE_EQ(e.hdr.sat_time, 42.0);

    // Over-long strings are truncated and stay NUL-terminated.
    const std::string longmsg(500, 'm');
    EventFrame big = make_event(std::string(100, 'E').c_str(), Severity::Info, longmsg.c_str(), 0.0);
    EXPECT_EQ(std::strlen(big.event_id), kEventIdLen - 1);
    EXPECT_EQ(std::strlen(big.message), kEventMessageLen - 1);
}

TEST(Sequence, FswSeqIncrementsAndWrapsAt16383) {
    // The counter is global; check 20000 consecutive values form one
    // continuous 14-bit sequence, wherever it starts.
    uint16_t prev = next_fsw_seq();
    bool wrapped = false;
    for (int i = 0; i < 20000; ++i) {
        const uint16_t cur = next_fsw_seq();
        ASSERT_LT(cur, kSeqModulo);
        if (prev == kSeqModulo - 1) {
            ASSERT_EQ(cur, 0);
            wrapped = true;
        } else {
            ASSERT_EQ(cur, prev + 1);
        }
        prev = cur;
    }
    EXPECT_TRUE(wrapped);
}
