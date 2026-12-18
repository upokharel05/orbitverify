// Phase 5: one block of tests per FDIR fault monitor (DESIGN.md §5.2).
// For each: does it set at the right time, NOT set on look-alikes (noise,
// short spikes, healthy-but-steady sensors), apply its response, and clear
// only by its own rule? Pure logic: no RTOS, no network.
#include <gtest/gtest.h>

#include <cmath>
#include <cstring>
#include <string>

#include "config/params.h"
#include "core/control_laws.h"
#include "core/fdir.h"
#include "requirement.h"

using namespace ov;
using namespace ov::params;

namespace {

constexpr std::size_t F(FaultId f) { return static_cast<std::size_t>(f); }

// A healthy spacecraft at time t: both temperature sensors alive (slowly
// changing, 0.1 C apart), battery fine, sunlit, recent contact.
FdirInputs nominal(double t) {
    FdirInputs in;
    in.now = t;
    in.sensors_valid = true;
    in.battery_pct = 80.0f;
    in.solar_current_a = 0.8f;
    in.in_sunlight = true;
    in.temp1_c = 20.0f + 0.05f * static_cast<float>(static_cast<int>(t) % 20);
    in.temp2_c = in.temp1_c + 0.1f;
    in.contact_age_s = 100.0;
    return in;
}

const EventFrame* find_event(const FdirOutputs& o, const char* id) {
    for (std::size_t i = 0; i < o.n_events; ++i) {
        if (std::strcmp(o.events[i].event_id, id) == 0) return &o.events[i];
    }
    return nullptr;
}

std::string datum(const EventFrame* e, const char* key) {
    if (e == nullptr) return "<no event>";
    for (std::size_t i = 0; i < e->data_count; ++i) {
        if (std::strcmp(e->data[i].key, key) == 0) return e->data[i].s;
    }
    return "<no key>";
}

// Drive t0..t1 (1 s steps) with `mut` applied to the nominal inputs. Returns
// the last outputs; *first_seen gets the time `watch` event first appeared.
template <typename Mut>
FdirOutputs run(FaultManager& fm, double t0, double t1, Mut mut, const char* watch = nullptr,
                double* first_seen = nullptr) {
    FdirOutputs out;
    for (double t = t0; t <= t1; t += 1.0) {
        FdirInputs in = nominal(t);
        mut(in);
        fm.step(in, out);
        if (watch && first_seen && *first_seen < 0 && find_event(out, watch)) *first_seen = t;
    }
    return out;
}

void set_temps(FdirInputs& in, float c) {
    in.temp1_c = c + 0.05f * static_cast<float>(static_cast<int>(in.now) % 3);
    in.temp2_c = in.temp1_c + 0.1f;
}

}  // namespace

// ============================================================================
// F_BATT_LOW / F_BATT_CRIT (REQ-PWR-001/002; system-verified, logic here)
// ============================================================================

TEST(MonBattery, IsolationTellsSolarProblemFromLoadProblem) {
    OV_REQUIREMENT("REQ-PWR-001");
    struct Case { bool sun; float amps; const char* expect; };
    const Case cases[] = {
        {true, 0.8f, "LOAD_OR_BATTERY"},     // sun + current: array fine, the load is draining
        {true, 0.0f, "SOLAR_INCONSISTENT"},  // sun but no current: suspect the array
        {false, 0.0f, "LOAD_OR_BATTERY"},    // eclipse, no current: expected
        {false, 0.6f, "SOLAR_INCONSISTENT"}, // current in eclipse: a sensor is lying
    };
    for (const Case& c : cases) {
        FaultManager fm;
        FdirOutputs o = run(fm, 0, 10, [&](FdirInputs& in) {
            in.battery_pct = 25.0f;
            in.in_sunlight = c.sun;
            in.solar_current_a = c.amps;
        });
        EXPECT_EQ(datum(find_event(o, "F_BATT_LOW_SET"), "isolation"), c.expect)
            << "sun=" << c.sun << " amps=" << c.amps;
    }
}

TEST(MonBattery, DeepDischargeSetsLowAndCritAndOneSafeRequest) {
    OV_REQUIREMENT("REQ-PWR-002");
    FaultManager fm;
    int safe = 0;
    FdirOutputs o;
    for (double t = 0; t <= 30; ++t) {
        FdirInputs in = nominal(t);
        in.battery_pct = 15.0f;
        fm.step(in, o);
        safe += o.request_safe;
    }
    EXPECT_TRUE(o.active[F(FaultId::BattLow)]);
    EXPECT_TRUE(o.active[F(FaultId::BattCrit)]);
    EXPECT_TRUE(o.camera_inhibit);
    EXPECT_EQ(safe, 1);
}

TEST(MonBattery, EachNewOccurrenceIsCounted) {
    OV_REQUIREMENT("REQ-PWR-001");
    FaultManager fm;
    run(fm, 0, 10, [](FdirInputs& in) { in.battery_pct = 25.0f; });   // set #1
    run(fm, 11, 11, [](FdirInputs& in) { in.battery_pct = 45.0f; });  // clear
    FdirOutputs o = run(fm, 12, 22, [](FdirInputs& in) { in.battery_pct = 25.0f; });  // set #2
    EXPECT_EQ(o.counters[F(FaultId::BattLow)], 2u);
}

TEST(MonBattery, ResumeAtExactly40PercentDoesNotClearCrit) {
    OV_REQUIREMENT("REQ-PWR-002");
    FaultManager fm;
    run(fm, 0, 10, [](FdirInputs& in) { in.battery_pct = 15.0f; });
    FdirOutputs o = run(fm, 11, 11, [](FdirInputs& in) {
        in.battery_pct = kBattCritResumeMinPct;  // "only if > 40 %"
        in.resume_count = 1;
    });
    EXPECT_TRUE(o.active[F(FaultId::BattCrit)]);
    EXPECT_TRUE(o.resume_blocked);
}

// ============================================================================
// F_TEMP_SENSOR_n (REQ-SEN-001)
// ============================================================================

TEST(MonTempSensor, ImpossibleHighOrNaNFailsInstantly) {
    OV_REQUIREMENT("REQ-SEN-001");
    FaultManager a;
    FdirOutputs o = run(a, 0, 0, [](FdirInputs& in) { in.temp1_c = kTempSensorMaxValidC + 1.0f; });
    EXPECT_FALSE(o.temp_ok[0]);
    EXPECT_EQ(datum(find_event(o, "F_TEMP_SENSOR_1_SET"), "reason"), "OUT_OF_RANGE");

    FaultManager b;
    o = run(b, 0, 0, [](FdirInputs& in) { in.temp2_c = std::nanf(""); });
    EXPECT_FALSE(o.temp_ok[1]);
    EXPECT_TRUE(o.temp_ok[0]);
}

TEST(MonTempSensor, FailureIsLatchedUntilResetFaults) {
    FaultManager fm;
    run(fm, 0, 0, [](FdirInputs& in) { in.temp1_c = -999.0f; });
    FdirOutputs o = run(fm, 1, 30, [](FdirInputs&) {});  // readings look fine again
    EXPECT_FALSE(o.temp_ok[0]) << "a failed sensor must stay failed until the ground says so";
    o = run(fm, 31, 31, [](FdirInputs& in) { in.reset_faults_count = 1; });
    EXPECT_TRUE(o.temp_ok[0]);
    EXPECT_NE(find_event(o, "F_TEMP_SENSOR_1_CLEAR"), nullptr);
}

TEST(MonTempSensor, ResetFaultsReDetectsAStillBrokenSensor) {
    FaultManager fm;
    run(fm, 0, 0, [](FdirInputs& in) { in.temp1_c = -999.0f; });
    FdirOutputs o = run(fm, 1, 1, [](FdirInputs& in) {
        in.temp1_c = -999.0f;  // still dead
        in.reset_faults_count = 1;
    });
    EXPECT_NE(find_event(o, "F_TEMP_SENSOR_1_CLEAR"), nullptr);  // re-check...
    EXPECT_NE(find_event(o, "F_TEMP_SENSOR_1_SET"), nullptr);    // ...fails again at once
    EXPECT_FALSE(o.temp_ok[0]);
    EXPECT_EQ(o.counters[F(FaultId::TempSensor1)], 2u);
}

TEST(MonTempSensor, SteadyHealthySensorsAreNotCalledFrozen) {
    // In thermal equilibrium both sensors can sit still. "Frozen" needs the
    // OTHER sensor to move > 0.5 C; otherwise there's no evidence.
    FaultManager fm;
    FdirOutputs o = run(fm, 0, 300, [](FdirInputs& in) { in.temp1_c = 20.0f; in.temp2_c = 20.05f; });
    EXPECT_TRUE(o.temp_ok[0]);
    EXPECT_TRUE(o.temp_ok[1]);
}

TEST(MonTempSensor, FrozenNeedsTheOtherToMoveMoreThanHalfADegree) {
    auto other_moves = [](float swing) {
        FaultManager fm;
        return run(fm, 0, 120, [swing](FdirInputs& in) {
            in.temp1_c = 20.0f;  // stuck
            in.temp2_c = 20.0f + ((static_cast<int>(in.now) % 2) ? swing : 0.0f);
        }).temp_ok[0];
    };
    EXPECT_TRUE(other_moves(0.4f));   // other changes only 0.4 C: no evidence
    EXPECT_FALSE(other_moves(0.6f));  // other changes 0.6 C: sensor 1 is frozen
}

TEST(MonTempSensor, DisagreementBlamesTheStuckSensor) {
    // Sensor 2 is stuck at 20 C while sensor 1 follows a warming trend. The
    // moving-average rule alone would blame the RAMPING sensor (far from its
    // own average); the stuck check must win.
    OV_REQUIREMENT("REQ-SEN-001");
    FaultManager fm;
    double seen = -1;
    FdirOutputs o = run(fm, 0, 40, [](FdirInputs& in) {
        in.temp1_c = 20.0f + 0.6f * static_cast<float>(in.now);
        in.temp2_c = 20.0f;
    }, "F_TEMP_SENSOR_2_SET", &seen);
    EXPECT_EQ(seen, 19.0);  // |diff| > 5 from t=9, persisted 10 s
    EXPECT_FALSE(o.temp_ok[1]);
    EXPECT_TRUE(o.temp_ok[0]);
}

TEST(MonTempSensor, BriefDisagreementIsIgnored) {
    FaultManager fm;
    FdirOutputs o = run(fm, 0, 60, [](FdirInputs& in) {
        if (in.now >= 10 && in.now < 19) in.temp1_c += 7.0f;  // 9 s, just under persistence
    });
    EXPECT_TRUE(o.temp_ok[0] && o.temp_ok[1]);
}

TEST(MonTempSensor, OperationContinuesOnTheHealthySensor) {
    // REQ-SEN-001: detect within 60 s AND keep working on the healthy sensor.
    OV_REQUIREMENT("REQ-SEN-001");
    FaultManager fm;
    run(fm, 0, 59, [](FdirInputs& in) { set_temps(in, -2.0f); });  // history
    double seen = -1;
    FdirOutputs o = run(fm, 60, 120, [](FdirInputs& in) {
        set_temps(in, -2.0f);
        in.temp1_c += 9.0f;  // sensor 1 develops a +9 C offset: it would say 7 C
    }, "F_TEMP_SENSOR_1_SET", &seen);
    ASSERT_GE(seen, 60.0);
    EXPECT_LE(seen - 60.0, 60.0);
    // TCS now trusts sensor 2 only: -2 C -> heater ON. With the offset sensor
    // in the vote (mean ~2.5 C) the heater would have stayed off.
    const TempVote v = vote_temperature(7.0f, o.temp_ok[0], -2.0f, o.temp_ok[1]);
    EXPECT_FLOAT_EQ(v.trusted_c, -2.0f);
    EXPECT_TRUE(heater_command(false, v));
}

// ============================================================================
// F_TEMP_BLIND (REQ-SEN-002)
// ============================================================================

TEST(MonTempBlind, StaysActiveThroughResetWhileBothStillDead) {
    OV_REQUIREMENT("REQ-SEN-002");
    FaultManager fm;
    run(fm, 0, 0, [](FdirInputs& in) { in.temp1_c = -999.0f; in.temp2_c = -999.0f; });
    FdirOutputs o = run(fm, 5, 5, [](FdirInputs& in) {
        in.temp1_c = -999.0f;
        in.temp2_c = -999.0f;
        in.reset_faults_count = 1;
    });
    EXPECT_TRUE(o.active[F(FaultId::TempBlind)]);
    EXPECT_EQ(find_event(o, "F_TEMP_BLIND_CLEAR"), nullptr);  // no clear->set flapping
    EXPECT_FALSE(o.request_safe);                             // no second SAFE request
    EXPECT_DOUBLE_EQ(o.blind_since, 0.0);                     // heater timer keeps its phase
}

TEST(MonTempBlind, ClearsOnceOneSensorIsHealthyAfterReset) {
    FaultManager fm;
    run(fm, 0, 0, [](FdirInputs& in) { in.temp1_c = -999.0f; in.temp2_c = -999.0f; });
    FdirOutputs o = run(fm, 5, 5, [](FdirInputs& in) {
        in.temp2_c = -999.0f;  // sensor 1 repaired, sensor 2 still dead
        in.reset_faults_count = 1;
    });
    EXPECT_FALSE(o.active[F(FaultId::TempBlind)]);
    EXPECT_NE(find_event(o, "F_TEMP_BLIND_CLEAR"), nullptr);
    EXPECT_TRUE(o.temp_ok[0]);
    EXPECT_FALSE(o.temp_ok[1]);
    EXPECT_FALSE(o.resume_blocked);
}

TEST(MonTempBlind, NoColdOrHotJudgementWithoutATrustedTemperature) {
    FaultManager fm;
    FdirOutputs o = run(fm, 0, 30, [](FdirInputs& in) { in.temp1_c = -999.0f; in.temp2_c = 150.0f; });
    EXPECT_FALSE(o.active[F(FaultId::TempCold)]);
    EXPECT_FALSE(o.active[F(FaultId::TempHot)]);
}

// ============================================================================
// F_TEMP_COLD
// ============================================================================

TEST(MonTempCold, BelowMinus20For10sEscalatesToSafeAndBlocksResume) {
    FaultManager fm;
    double set = -1, safe = -1;
    FdirOutputs o;
    for (double t = 0; t <= 20; ++t) {
        FdirInputs in = nominal(t);
        set_temps(in, -25.0f);
        fm.step(in, o);
        if (set < 0 && find_event(o, "F_TEMP_COLD_SET")) set = t;
        if (safe < 0 && find_event(o, "F_TEMP_COLD_SAFE")) {
            safe = t;
            EXPECT_TRUE(o.request_safe);
        }
    }
    EXPECT_EQ(set, 10.0);
    EXPECT_EQ(safe, 10.0);  // both windows started at t=0
    EXPECT_TRUE(o.heater_force_on);
    EXPECT_TRUE(o.camera_inhibit);
    EXPECT_TRUE(o.resume_blocked);
}

TEST(MonTempCold, HysteresisClearsOnlyAboveMinus5AndEndsTheSafeTier) {
    FaultManager fm;
    run(fm, 0, 10, [](FdirInputs& in) { set_temps(in, -25.0f); });
    FdirOutputs o = run(fm, 11, 30, [](FdirInputs& in) { set_temps(in, -7.0f); });  // between -10 and -5
    EXPECT_TRUE(o.active[F(FaultId::TempCold)]);
    EXPECT_TRUE(o.resume_blocked);
    o = run(fm, 31, 31, [](FdirInputs& in) { set_temps(in, -4.0f); });
    EXPECT_FALSE(o.active[F(FaultId::TempCold)]);
    EXPECT_NE(find_event(o, "F_TEMP_COLD_CLEAR"), nullptr);
    EXPECT_FALSE(o.heater_force_on);
    EXPECT_FALSE(o.resume_blocked);
}

TEST(MonTempCold, Tier1AloneDoesNotRequestSafe) {
    FaultManager fm;
    int safe = 0;
    FdirOutputs o;
    for (double t = 0; t <= 60; ++t) {
        FdirInputs in = nominal(t);
        set_temps(in, -15.0f);
        fm.step(in, o);
        safe += o.request_safe;
    }
    EXPECT_TRUE(o.active[F(FaultId::TempCold)]);
    EXPECT_EQ(safe, 0);
    EXPECT_FALSE(o.resume_blocked);
}

// ============================================================================
// F_TEMP_HOT (REQ-THM-002)
// ============================================================================

TEST(MonTempHot, SpikeShorterThan10sIgnored) {
    OV_REQUIREMENT("REQ-THM-002");
    FaultManager fm;
    FdirOutputs o = run(fm, 0, 30, [](FdirInputs& in) {
        if (in.now >= 5 && in.now < 14) set_temps(in, 50.0f);  // 9 s
    });
    EXPECT_FALSE(o.active[F(FaultId::TempHot)]);
}

TEST(MonTempHot, HysteresisBandKeepsCameraOffUntilBelow40) {
    OV_REQUIREMENT("REQ-THM-002");
    FaultManager fm;
    run(fm, 0, 10, [](FdirInputs& in) { set_temps(in, 47.0f); });
    FdirOutputs o = run(fm, 11, 40, [](FdirInputs& in) { set_temps(in, 42.0f); });
    EXPECT_TRUE(o.active[F(FaultId::TempHot)]);
    EXPECT_TRUE(o.camera_inhibit);
    EXPECT_TRUE(o.heater_force_off);
    EXPECT_FALSE(o.request_safe);  // 47 C: tier 1 only
    o = run(fm, 41, 41, [](FdirInputs& in) { set_temps(in, 39.0f); });
    EXPECT_FALSE(o.active[F(FaultId::TempHot)]);
    EXPECT_FALSE(o.camera_inhibit);
}

// ============================================================================
// F_TASK_FROZEN (REQ-WDG-001; system-verified, logic here)
// ============================================================================

TEST(MonTaskFrozen, RestartsMoreThanAnHourApartDoNotEscalate) {
    OV_REQUIREMENT("REQ-WDG-001");
    FaultManager fm;
    FdirInputs in = nominal(0);
    FdirOutputs o;
    int safe = 0;
    for (uint32_t k = 1; k <= 3; ++k) {
        in.now = 4000.0 * k;  // 66 min apart
        in.restart_total = k;
        in.restart_times[k - 1] = in.now;
        fm.step(in, o);
        safe += o.request_safe;
    }
    EXPECT_EQ(safe, 0);
    EXPECT_EQ(o.counters[F(FaultId::TaskFrozen)], 3u);
}

TEST(MonTaskFrozen, SeveralRestartsInOneCycleAreEachCounted) {
    OV_REQUIREMENT("REQ-WDG-001");
    FaultManager fm;
    FdirInputs in = nominal(500);
    in.restart_total = 3;
    in.restart_times = {500.0, 500.0, 500.0};
    FdirOutputs o;
    fm.step(in, o);
    EXPECT_EQ(o.counters[F(FaultId::TaskFrozen)], 3u);
    EXPECT_TRUE(o.request_safe);
    EXPECT_NE(find_event(o, "F_TASK_FROZEN_SAFE"), nullptr);
}

TEST(MonTaskFrozen, TimeJumpingBackRestartsTheClearWindow) {
    FaultManager fm;
    FdirInputs in = nominal(10000);
    in.restart_total = 1;
    in.restart_times[0] = 10000;
    FdirOutputs o;
    fm.step(in, o);
    in.now = 100;  // scenario reset: time went backwards
    fm.step(in, o);
    EXPECT_TRUE(o.active[F(FaultId::TaskFrozen)]);
    in.now = 100 + kTaskFrozenWindowS;  // a full hour on the new timeline
    fm.step(in, o);
    EXPECT_FALSE(o.active[F(FaultId::TaskFrozen)]);
}

// ============================================================================
// Event budget
// ============================================================================

TEST(FdirBudget, WorstRealisticCycleFitsTheEventBudget) {
    // Everything at once in one cycle: battery low + crit, both sensors die
    // (+ blind), 12 h without contact (both tiers), three task restarts
    // (set + SAFE) = 9 events. Nothing may be dropped.
    FaultManager fm;
    run(fm, 0, 9, [](FdirInputs& in) { in.battery_pct = 15.0f; });
    FdirInputs in = nominal(10);
    in.battery_pct = 15.0f;
    in.temp1_c = in.temp2_c = -999.0f;
    in.contact_age_s = kCommsLostSafeS;
    in.restart_total = 3;
    in.restart_times = {10.0, 10.0, 10.0};
    FdirOutputs o;
    fm.step(in, o);
    EXPECT_EQ(o.n_events, 9u);
    EXPECT_EQ(o.events_dropped, 0u);
    EXPECT_LE(o.n_events, kFdirMaxEvents);
}

// ============================================================================
// TCS heater decision (REQ-THM-001)
// ============================================================================

TEST(TcsHeater, NoOverridesMeansPlainHysteresis) {
    OV_REQUIREMENT("REQ-THM-001");
    TcsInputs in;
    in.vote = TempVote{true, -0.5f};
    EXPECT_TRUE(tcs_heater(in));          // below 0 C: on
    in.heater_on_now = true;
    in.vote = TempVote{true, 3.0f};
    EXPECT_TRUE(tcs_heater(in));          // dead band: stays on
    in.vote = TempVote{true, 5.5f};
    EXPECT_FALSE(tcs_heater(in));         // above 5 C: off
}
