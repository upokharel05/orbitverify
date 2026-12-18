// Unit tests for Phase 4 flight logic: FDIR monitors, command validation,
// the full mode machine, payload and comms logic. Pure functions/classes:
// no FreeRTOS, no network. Phase 5 extends these.
#include <gtest/gtest.h>

#include "requirement.h"

#include <cstring>
#include <string>

#include "config/params.h"
#include "core/commands.h"
#include "core/control_laws.h"
#include "core/fdir.h"
#include "core/mode_manager.h"

using namespace ov;
using namespace ov::params;

namespace {

constexpr std::size_t F(FaultId f) { return static_cast<std::size_t>(f); }

FdirInputs nominal(double now) {
    FdirInputs in;
    in.now = now;
    in.sensors_valid = true;
    in.battery_pct = 80.0f;
    in.solar_current_a = 0.8f;
    in.in_sunlight = true;
    // Slightly different, slowly changing temperatures: healthy sensors.
    in.temp1_c = 20.0f + 0.05f * static_cast<float>(static_cast<int>(now) % 20);
    in.temp2_c = in.temp1_c + 0.1f;
    in.contact_age_s = 100.0;
    return in;
}

bool has_event(const FdirOutputs& o, const char* id) {
    for (std::size_t i = 0; i < o.n_events; ++i) {
        if (std::strcmp(o.events[i].event_id, id) == 0) return true;
    }
    return false;
}

// Run the manager from t0 to t1 (inclusive) feeding `mut(in)`; returns the last outputs.
template <typename Mut>
FdirOutputs run(FaultManager& fm, double t0, double t1, Mut mut, double* set_time = nullptr,
                const char* watch = nullptr) {
    FdirOutputs out;
    for (double t = t0; t <= t1; t += 1.0) {
        FdirInputs in = nominal(t);
        mut(in);
        fm.step(in, out);
        if (set_time && watch && *set_time < 0 && has_event(out, watch)) *set_time = t;
    }
    return out;
}

}  // namespace

// ============================================================================
// Persistence is time-based
// ============================================================================

TEST(Persistence, CountsSatSecondsNotCycles) {
    Persistence p;
    EXPECT_FALSE(p.update(true, 100.0, 10.0));
    EXPECT_FALSE(p.update(true, 105.0, 10.0));  // cycles skipped: still time-based
    EXPECT_TRUE(p.update(true, 110.0, 10.0));
    EXPECT_FALSE(p.update(false, 111.0, 10.0));  // condition broke: window restarts
    EXPECT_FALSE(p.update(true, 112.0, 10.0));
    EXPECT_FALSE(p.update(true, 50.0, 10.0));    // time jumped back: restart, no false trigger
}

// ============================================================================
// Battery (REQ-PWR-001/002)
// ============================================================================

TEST(FdirBattery, LowSetsAfter10sAndClearsAbove40) {
    OV_REQUIREMENT("REQ-PWR-001");
    FaultManager fm;
    double set_at = -1;
    FdirOutputs o = run(fm, 0, 30, [](FdirInputs& in) { if (in.now >= 5) in.battery_pct = 29.0f; },
                        &set_at, "F_BATT_LOW_SET");
    EXPECT_EQ(set_at, 15.0);  // below 30 % from t=5, persisted 10 s
    EXPECT_TRUE(o.active[F(FaultId::BattLow)]);
    EXPECT_TRUE(o.camera_inhibit);
    EXPECT_FALSE(o.request_safe);

    o = run(fm, 31, 40, [](FdirInputs& in) { in.battery_pct = 39.0f; });  // hysteresis band
    EXPECT_TRUE(o.active[F(FaultId::BattLow)]);
    o = run(fm, 41, 41, [](FdirInputs& in) { in.battery_pct = 41.0f; });
    EXPECT_FALSE(o.active[F(FaultId::BattLow)]);
    EXPECT_TRUE(has_event(o, "F_BATT_LOW_CLEAR"));
    EXPECT_EQ(o.counters[F(FaultId::BattLow)], 1u);
}

TEST(FdirBattery, NoiseDipShorterThanPersistenceIsIgnored) {
    OV_REQUIREMENT("REQ-PWR-001");
    FaultManager fm;
    FdirOutputs o = run(fm, 0, 60, [](FdirInputs& in) {
        if (static_cast<int>(in.now) % 9 == 0) in.battery_pct = 29.5f;  // brief dips
        else in.battery_pct = 30.5f;
    });
    EXPECT_FALSE(o.active[F(FaultId::BattLow)]);
}

TEST(FdirBattery, CritRequestsSafeAndOnlyResumeAbove40Clears) {
    OV_REQUIREMENT("REQ-PWR-002");
    FaultManager fm;
    double safe_at = -1;
    run(fm, 0, 20, [](FdirInputs& in) { in.battery_pct = 19.0f; }, &safe_at, "F_BATT_CRIT_SET");
    EXPECT_EQ(safe_at, 10.0);
    FdirOutputs o;
    FdirInputs in = nominal(21);
    in.battery_pct = 45.0f;  // battery recovered, but no RESUME_NORMAL yet
    fm.step(in, o);
    EXPECT_TRUE(o.active[F(FaultId::BattCrit)]);   // latched
    EXPECT_FALSE(o.resume_blocked);                // above 40 %: RESUME may be accepted

    in = nominal(22);
    in.battery_pct = 35.0f;
    fm.step(in, o);
    EXPECT_TRUE(o.resume_blocked);  // 35 % <= 40 %: RESUME_NORMAL must be rejected

    in = nominal(23);
    in.battery_pct = 45.0f;
    in.resume_count = 1;  // accepted RESUME_NORMAL
    fm.step(in, o);
    EXPECT_FALSE(o.active[F(FaultId::BattCrit)]);
    EXPECT_TRUE(has_event(o, "F_BATT_CRIT_CLEAR"));
}

TEST(FdirBattery, SafeRequestIsAnEdgeNotEveryCycle) {
    OV_REQUIREMENT("REQ-PWR-002");
    FaultManager fm;
    int safe_requests = 0;
    FdirOutputs o;
    for (double t = 0; t < 60; ++t) {
        FdirInputs in = nominal(t);
        in.battery_pct = 15.0f;
        fm.step(in, o);
        safe_requests += o.request_safe;
    }
    EXPECT_EQ(safe_requests, 1);  // otherwise RESUME_NORMAL could never stick
}

// ============================================================================
// Temperature sensors (REQ-SEN-001/002)
// ============================================================================

TEST(FdirSensors, DeadSensorFailsInstantlyAndTheOtherIsUsed) {
    OV_REQUIREMENT("REQ-SEN-001");
    FaultManager fm;
    FdirOutputs o = run(fm, 0, 0, [](FdirInputs& in) { in.temp2_c = -999.0f; });
    EXPECT_FALSE(o.temp_ok[1]);
    EXPECT_TRUE(o.temp_ok[0]);
    EXPECT_TRUE(has_event(o, "F_TEMP_SENSOR_2_SET"));
    const TempVote v = vote_temperature(20.0f, o.temp_ok[0], -999.0f, o.temp_ok[1]);
    EXPECT_FLOAT_EQ(v.trusted_c, 20.0f);
}

TEST(FdirSensors, FrozenSensorDetectedWithin60s) {
    OV_REQUIREMENT("REQ-SEN-001");
    FaultManager fm;
    double set_at = -1;
    run(fm, 0, 100, [](FdirInputs& in) {
        in.temp1_c = 18.0f;  // stuck from t=0
        in.temp2_c = 18.0f + 0.3f * static_cast<float>(static_cast<int>(in.now) % 7);  // moving
    }, &set_at, "F_TEMP_SENSOR_1_SET");
    EXPECT_GE(set_at, 0.0);
    EXPECT_LE(set_at, 60.0);  // REQ-SEN-001
}

TEST(FdirSensors, OffsetSensorBlamedByMovingAverage) {
    FaultManager fm;
    run(fm, 0, 59, [](FdirInputs&) {});  // 60 s of healthy history
    double set_at = -1;
    FdirOutputs o = run(fm, 60, 80, [](FdirInputs& in) { in.temp1_c += 8.0f; },  // sensor 1 jumps
                        &set_at, "F_TEMP_SENSOR_1_SET");
    EXPECT_EQ(set_at, 70.0);  // disagreement > 5 C for 10 s
    EXPECT_FALSE(o.temp_ok[0]);
    EXPECT_TRUE(o.temp_ok[1]);  // the healthy one was not blamed
}

TEST(FdirSensors, BothFailedGoesBlindAndSafeUntilResetFaults) {
    OV_REQUIREMENT("REQ-SEN-002");
    FaultManager fm;
    FdirOutputs o = run(fm, 0, 0, [](FdirInputs& in) { in.temp1_c = -999.0f; in.temp2_c = 150.0f; });
    EXPECT_TRUE(o.active[F(FaultId::TempBlind)]);
    EXPECT_TRUE(o.temp_blind);
    EXPECT_TRUE(o.request_safe);
    EXPECT_TRUE(o.resume_blocked);
    EXPECT_DOUBLE_EQ(o.blind_since, 0.0);

    FdirInputs in = nominal(5);  // sensors repaired + RESET_FAULTS
    in.reset_faults_count = 1;
    fm.step(in, o);
    EXPECT_FALSE(o.active[F(FaultId::TempBlind)]);
    EXPECT_TRUE(o.temp_ok[0] && o.temp_ok[1]);
}

TEST(Tcs, BlindHeaterTimer10On20Off) {
    EXPECT_TRUE(blind_heater_on(100.0, 100.0));
    EXPECT_TRUE(blind_heater_on(100.0 + 599.0, 100.0));
    EXPECT_FALSE(blind_heater_on(100.0 + 600.0, 100.0));
    EXPECT_FALSE(blind_heater_on(100.0 + 1799.0, 100.0));
    EXPECT_TRUE(blind_heater_on(100.0 + 1800.0, 100.0));
    TcsInputs in;
    in.blind = true;
    in.now = 700.0;
    in.blind_since = 0.0;
    in.vote = TempVote{true, -30.0f};  // ignored while blind
    EXPECT_FALSE(tcs_heater(in));
    in.force_on = true;                // COLD outranks the timer
    EXPECT_TRUE(tcs_heater(in));
    in.force_off = true;               // HOT outranks everything
    EXPECT_FALSE(tcs_heater(in));
}

// ============================================================================
// Temperature limits (REQ-THM-002)
// ============================================================================

TEST(FdirThermal, HotTier1ThenSafeAndClearBelow40) {
    OV_REQUIREMENT("REQ-THM-002");
    FaultManager fm;
    double set_at = -1, safe_at = -1;
    FdirOutputs o;
    for (double t = 0; t <= 30; ++t) {
        FdirInputs in = nominal(t);
        in.temp1_c = in.temp2_c = (t < 15 ? 50.0f : 62.0f) + 0.02f * static_cast<float>(static_cast<int>(t) % 3);
        in.temp2_c += 0.1f;
        fm.step(in, o);
        if (set_at < 0 && has_event(o, "F_TEMP_HOT_SET")) set_at = t;
        if (safe_at < 0 && has_event(o, "F_TEMP_HOT_SAFE")) safe_at = t;
    }
    EXPECT_EQ(set_at, 10.0);
    EXPECT_EQ(safe_at, 25.0);
    EXPECT_TRUE(o.heater_force_off);
    EXPECT_TRUE(o.camera_inhibit);
    EXPECT_TRUE(o.resume_blocked);
    o = run(fm, 31, 31, [](FdirInputs& in) { in.temp1_c = 39.0f; in.temp2_c = 39.1f; });
    EXPECT_FALSE(o.active[F(FaultId::TempHot)]);
    EXPECT_FALSE(o.resume_blocked);
}

TEST(FdirThermal, ColdForcesHeaterOn) {
    FaultManager fm;
    FdirOutputs o = run(fm, 0, 12, [](FdirInputs& in) { in.temp1_c -= 32.0f; in.temp2_c -= 32.0f; });
    EXPECT_TRUE(o.active[F(FaultId::TempCold)]);
    EXPECT_TRUE(o.heater_force_on);
    EXPECT_FALSE(o.request_safe);  // -12 C: tier 1 only
}

// ============================================================================
// Comms (REQ-COM-001) and task freezes (REQ-WDG-001)
// ============================================================================

TEST(FdirComms, RadioResetAt8hSafeAt12hClearOnContact) {
    OV_REQUIREMENT("REQ-COM-001");
    FaultManager fm;
    FdirOutputs o = run(fm, 0, 0, [](FdirInputs& in) { in.contact_age_s = kCommsLostS - 1; });
    EXPECT_FALSE(o.active[F(FaultId::CommsLost)]);
    o = run(fm, 1, 1, [](FdirInputs& in) { in.contact_age_s = kCommsLostS; });
    EXPECT_TRUE(o.request_radio_reset);
    EXPECT_FALSE(o.request_safe);
    o = run(fm, 2, 2, [](FdirInputs& in) { in.contact_age_s = kCommsLostS + 1; });
    EXPECT_FALSE(o.request_radio_reset);  // once, not every cycle
    o = run(fm, 3, 3, [](FdirInputs& in) { in.contact_age_s = kCommsLostSafeS; });
    EXPECT_TRUE(o.request_safe);
    EXPECT_FALSE(o.resume_blocked);  // the RESUME command itself is contact
    o = run(fm, 4, 4, [](FdirInputs& in) { in.contact_age_s = 1.0; });
    EXPECT_FALSE(o.active[F(FaultId::CommsLost)]);
    EXPECT_FALSE(o.active[F(FaultId::CommsLostSafe)]);
}

TEST(FdirTasks, ThreeRestartsWithinAnHourEscalateToSafe) {
    OV_REQUIREMENT("REQ-WDG-001");
    FaultManager fm;
    FdirInputs in = nominal(100);
    FdirOutputs o;
    int safe = 0;
    for (uint32_t k = 1; k <= 3; ++k) {
        in.now = 100.0 + 600.0 * k;  // restarts 10 min apart
        in.restart_total = k;
        in.restart_times[k - 1] = in.now;
        in.last_restarted_task = TaskId::Tcs;
        fm.step(in, o);
        safe += o.request_safe;
        EXPECT_TRUE(has_event(o, "F_TASK_FROZEN_SET"));
    }
    EXPECT_EQ(safe, 1);
    EXPECT_TRUE(o.resume_blocked);
    EXPECT_EQ(o.counters[F(FaultId::TaskFrozen)], 3u);
    in.now += kTaskFrozenWindowS;  // an hour without restarts
    fm.step(in, o);
    EXPECT_FALSE(o.active[F(FaultId::TaskFrozen)]);
    EXPECT_FALSE(o.resume_blocked);
}

TEST(FdirLog, RingKeepsLast32) {
    FaultManager fm;
    FdirOutputs o;
    for (int i = 0; i < 40; ++i) {  // 20 set/clear pairs of F_COMMS_LOST
        FdirInputs in = nominal(i);
        in.contact_age_s = (i % 2 == 0) ? kCommsLostS : 0.0;
        fm.step(in, o);
    }
    EXPECT_EQ(fm.log_size(), kFaultLogLen);
    EXPECT_DOUBLE_EQ(fm.log_entry(0).sat_time, 8.0);   // oldest kept
    EXPECT_DOUBLE_EQ(fm.log_entry(31).sat_time, 39.0); // newest
}

// ============================================================================
// Commands (REQ-CMD-001)
// ============================================================================

namespace {
CommandFrame cmd(int32_t seq, const char* name) {
    CommandFrame c;
    c.cmd_seq = seq;
    std::strncpy(c.name, name, sizeof(c.name) - 1);
    return c;
}
}  // namespace

TEST(Commands, NoopExecutesAndCountsAsContact) {
    SystemState s;
    const CmdDecision d = decide_command(cmd(1, "NOOP"), s);
    EXPECT_EQ(d.status, AckStatus::Executed);
    EXPECT_TRUE(d.counts_as_contact);
    EXPECT_TRUE(d.consumes_seq);
}

TEST(Commands, DuplicateAndOldSeqRejected) {
    OV_REQUIREMENT("REQ-CMD-001");
    SystemState s;
    s.has_last_cmd = true;
    s.last_cmd_seq = 10;
    for (int32_t seq : {10, 9, 0}) {
        const CmdDecision d = decide_command(cmd(seq, "NOOP"), s);
        EXPECT_EQ(d.reason, AckReason::DuplicateSeq) << seq;
        EXPECT_FALSE(d.counts_as_contact);
        EXPECT_FALSE(d.consumes_seq);
    }
    EXPECT_EQ(decide_command(cmd(11, "NOOP"), s).status, AckStatus::Executed);
}

TEST(Commands, UnknownRejectedWithReason) {
    OV_REQUIREMENT("REQ-CMD-001");
    SystemState s;
    const CmdDecision d = decide_command(cmd(1, "SELF_DESTRUCT"), s);
    EXPECT_EQ(d.status, AckStatus::Rejected);
    EXPECT_EQ(d.reason, AckReason::UnknownCommand);
    EXPECT_FALSE(d.counts_as_contact);
}

TEST(Commands, ModeRules) {
    SystemState s;
    s.mode = Mode::Normal;
    EXPECT_EQ(decide_command(cmd(1, "ENTER_SAFE"), s).action, CmdAction::EnterSafe);
    EXPECT_EQ(decide_command(cmd(1, "RESUME_NORMAL"), s).reason, AckReason::InvalidInMode);
    EXPECT_EQ(decide_command(cmd(1, "REQUEST_DOWNLINK"), s).reason, AckReason::InvalidInMode);
    s.sensors.ground_in_view = true;
    s.images_stored = 2;
    EXPECT_EQ(decide_command(cmd(1, "REQUEST_DOWNLINK"), s).action, CmdAction::EnterDownlink);

    s.mode = Mode::Safe;
    EXPECT_EQ(decide_command(cmd(1, "ENTER_SAFE"), s).reason, AckReason::InvalidInMode);
    s.resume_blocked = true;
    EXPECT_EQ(decide_command(cmd(1, "RESUME_NORMAL"), s).reason, AckReason::CriticalFaultActive);
    s.resume_blocked = false;
    EXPECT_EQ(decide_command(cmd(1, "RESUME_NORMAL"), s).action, CmdAction::ResumeNormal);
    EXPECT_EQ(decide_command(cmd(1, "RESET_FAULTS"), s).action, CmdAction::ResetFaults);
    // Refused for the mode, but the uplink works: still contact.
    EXPECT_TRUE(decide_command(cmd(1, "ENTER_SAFE"), s).counts_as_contact);
}

// ============================================================================
// Mode machine (§4.4, REQ-MODE-002)
// ============================================================================

namespace {
ModeInputs normal_inputs() {
    ModeInputs in;
    in.sensors_valid = true;
    in.battery_pct = 80.0f;
    in.temp1_c = in.temp2_c = 20.0f;
    in.temps_ok = true;
    in.storage_free = true;
    return in;
}
ModeManager in_mode(Mode target) {
    ModeManager mm;
    mm.step(normal_inputs());  // STARTUP -> NORMAL
    ModeInputs in = normal_inputs();
    if (target == Mode::Safe) in.req_safe_cmd = true;
    if (target == Mode::Imaging) in.over_target = true;
    if (target == Mode::Downlink) { in.ground_in_view = true; in.images_stored = true; }
    if (target != Mode::Normal) mm.step(in);
    return mm;
}
}  // namespace

TEST(ModeMachine, ImagingNeedsEveryCondition) {
    OV_REQUIREMENT("REQ-PAY-001");
    ModeInputs in = normal_inputs();
    in.over_target = true;
    EXPECT_TRUE(imaging_allowed(in));
    for (int k = 0; k < 4; ++k) {
        ModeInputs bad = in;
        if (k == 0) bad.battery_pct = 50.0f;  // must be > 50
        if (k == 1) bad.temps_ok = false;
        if (k == 2) bad.storage_free = false;
        if (k == 3) bad.any_fault_active = true;
        EXPECT_FALSE(imaging_allowed(bad)) << k;
    }
}

TEST(ModeMachine, ImagingEndsWhenTargetPassedOrConditionFails) {
    ModeManager mm = in_mode(Mode::Imaging);
    ASSERT_EQ(mm.mode(), Mode::Imaging);
    ModeInputs in = normal_inputs();
    in.over_target = true;
    in.battery_pct = 45.0f;
    EXPECT_STREQ(mm.step(in).reason, "IMAGING_CONDITION_FAILED");
    mm = in_mode(Mode::Imaging);
    EXPECT_STREQ(mm.step(normal_inputs()).reason, "TARGET_PASSED");
}

TEST(ModeMachine, DownlinkBeatsImagingAndEndsWithPassOrEmptyStorage) {
    ModeManager mm = in_mode(Mode::Normal);
    ModeInputs in = normal_inputs();
    in.over_target = true;
    in.ground_in_view = true;
    in.images_stored = true;
    EXPECT_EQ(mm.step(in).to, Mode::Downlink);  // SAFE > DOWNLINK > IMAGING
    in.images_stored = false;
    EXPECT_STREQ(mm.step(in).reason, "STORAGE_EMPTY");
}

TEST(ModeMachine, SafeFromAnyModeAndOnlyResumeLeaves) {
    for (Mode m : {Mode::Normal, Mode::Imaging, Mode::Downlink}) {
        ModeManager mm = in_mode(m);
        ModeInputs in = normal_inputs();
        in.req_safe_fdir = true;
        EXPECT_EQ(mm.step(in).to, Mode::Safe);
        EXPECT_STREQ(mm.step(normal_inputs()).reason, "");  // nothing else gets it out
        in = normal_inputs();
        in.over_target = in.ground_in_view = in.images_stored = true;
        EXPECT_FALSE(mm.step(in).changed);
        in.req_resume = true;
        EXPECT_EQ(mm.step(in).to, Mode::Normal);
    }
}

// ============================================================================
// Payload and Comms logic
// ============================================================================

TEST(Payload, OneImageEvery30sAndWorstCaseStorage) {
    OV_REQUIREMENT("REQ-PAY-001");
    PayloadLogic p;
    int requests = 0;
    uint32_t triggered = 0;
    PayloadLogic::Out o;
    for (double t = 0; t < 100; ++t) {
        o = p.step(Mode::Imaging, t, false, triggered, 0.0);
        if (o.new_image_request) {
            ++requests;
            ++triggered;  // EPS sends it
        }
    }
    EXPECT_EQ(requests, 4);  // t = 0, 30, 60, 90
    o = p.step(Mode::Normal, 100, false, triggered, 0.0);
    EXPECT_FLOAT_EQ(o.storage_used_mb, 4 * kImageSizeWorstMb);
    EXPECT_EQ(o.images_stored, 4);
    EXPECT_FALSE(o.camera_request);
    o = p.step(Mode::Normal, 101, false, triggered, 16.0);  // 16 MB downlinked
    EXPECT_EQ(o.images_stored, 3);
    EXPECT_FALSE(p.step(Mode::Imaging, 200, true, triggered, 16.0).camera_request);  // inhibited
}

TEST(Comms, RadioResetIsTenSecondsOff) {
    CommsLogic c;
    CommsLogic::Out o = c.step(0, 0, Mode::Normal, false, false);
    EXPECT_TRUE(o.radio_on);
    o = c.step(1, 1, Mode::Normal, false, false);  // FDIR asked for a reset
    EXPECT_TRUE(o.reset_started);
    EXPECT_FALSE(o.radio_on);
    EXPECT_FALSE(c.step(10, 1, Mode::Normal, false, false).radio_on);
    o = c.step(11, 1, Mode::Normal, false, false);
    EXPECT_TRUE(o.radio_on);
    EXPECT_TRUE(o.reset_ended);
}

TEST(Comms, DownlinkAccountsElapsedTimeWhileTransmitting) {
    CommsLogic c;
    c.step(0, 0, Mode::Downlink, true, false);
    EXPECT_TRUE(c.step(1, 0, Mode::Downlink, true, false).radio_tx);
    EXPECT_DOUBLE_EQ(c.step(4, 0, Mode::Downlink, true, true).downlinked_mb_delta, 6.0);  // 3 s x 2 MB/s
    EXPECT_DOUBLE_EQ(c.step(5, 0, Mode::Downlink, false, true).downlinked_mb_delta, 0.0);  // pass over
}
