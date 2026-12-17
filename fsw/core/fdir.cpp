// fdir.cpp: the fault monitors of DESIGN.md §5.2. See fdir.h.
#include "core/fdir.h"

#include <cmath>
#include <cstdio>

#include "config/params.h"
#include "core/control_laws.h"
#include "core/events.h"

namespace ov {
namespace {

using namespace params;

constexpr std::size_t idx(FaultId f) { return static_cast<std::size_t>(f); }

// "F_BATT_LOW" + "_SET" -> "F_BATT_LOW_SET" (fits kEventIdLen: longest is 23 chars).
void event_id(char* out, std::size_t cap, FaultId f, const char* suffix) {
    std::snprintf(out, cap, "%s_%s", to_string(f), suffix);
}

}  // namespace

// ============================================================================
// TempHistory
// ============================================================================

void TempHistory::add(double t, float v) {
    t_[head_] = t;
    v_[head_] = v;
    head_ = (head_ + 1) % kTempHistoryLen;
    if (count_ < kTempHistoryLen) ++count_;
    latest_ = v;
    // "Frozen" = no change of at least kTempFrozenDeltaC since the reference.
    if (ref_time_ < 0.0 || std::fabs(v - ref_value_) >= kTempFrozenDeltaC || t < ref_time_) {
        ref_value_ = v;
        ref_time_ = t;
    }
}

void TempHistory::clear() { *this = TempHistory{}; }

double TempHistory::unchanged_for(double now) const {
    return ref_time_ < 0.0 ? 0.0 : std::fmax(0.0, now - ref_time_);
}

float TempHistory::range(double now, double window_s) const {
    float lo = 0.0f, hi = 0.0f;
    bool any = false;
    for (std::size_t i = 0; i < count_; ++i) {  // bounded by kTempHistoryLen
        if (now - t_[i] > window_s || t_[i] > now) continue;
        lo = any ? std::fmin(lo, v_[i]) : v_[i];
        hi = any ? std::fmax(hi, v_[i]) : v_[i];
        any = true;
    }
    return any ? hi - lo : 0.0f;
}

float TempHistory::mean(double now, double window_s) const {
    double sum = 0.0;
    int n = 0;
    for (std::size_t i = 0; i < count_; ++i) {
        if (now - t_[i] > window_s || t_[i] > now) continue;
        sum += v_[i];
        ++n;
    }
    return n > 0 ? static_cast<float>(sum / n) : latest_;
}

// ============================================================================
// Reporting helpers: every set / escalate / clear -> event + counter + log
// ============================================================================

void FaultManager::emit(const char* id, Severity sev, const char* msg, double now,
                        FdirOutputs& out, const char* key, const char* sval, double fval,
                        bool has_f) {
    if (out.n_events >= kFdirMaxEvents) {
        ++out.events_dropped;  // counters + log still record it
        return;
    }
    EventFrame e = make_event(id, sev, msg, now);
    if (key != nullptr && sval != nullptr) event_add_string(e, key, sval);
    if (has_f) event_add_float(e, "value", fval);
    out.events[out.n_events++] = e;
}

void FaultManager::log(FaultId f, FaultLogKind kind, double now) {
    log_[log_head_] = FaultLogEntry{now, f, kind};
    log_head_ = (log_head_ + 1) % kFaultLogLen;
    if (log_count_ < kFaultLogLen) ++log_count_;
}

const FaultLogEntry& FaultManager::log_entry(std::size_t i) const {
    const std::size_t oldest = (log_head_ + kFaultLogLen - log_count_) % kFaultLogLen;
    return log_[(oldest + (i < log_count_ ? i : 0)) % kFaultLogLen];
}

void FaultManager::set_fault(FaultId f, double now, Severity sev, const char* msg,
                             FdirOutputs& out, const char* key, const char* sval, double fval,
                             bool has_f) {
    active(f) = true;
    ++counters_[idx(f)];
    log(f, FaultLogKind::Set, now);
    char id[kEventIdLen];
    event_id(id, sizeof(id), f, "SET");
    emit(id, sev, msg, now, out, key, sval, fval, has_f);
}

void FaultManager::escalate(FaultId f, double now, const char* msg, FdirOutputs& out) {
    log(f, FaultLogKind::Escalate, now);
    char id[kEventIdLen];
    event_id(id, sizeof(id), f, "SAFE");
    emit(id, Severity::Crit, msg, now, out, nullptr, nullptr, 0.0, false);
    out.request_safe = true;
}

void FaultManager::clear_fault(FaultId f, double now, const char* msg, FdirOutputs& out) {
    active(f) = false;
    log(f, FaultLogKind::Clear, now);
    char id[kEventIdLen];
    event_id(id, sizeof(id), f, "CLEAR");
    emit(id, Severity::Info, msg, now, out, nullptr, nullptr, 0.0, false);
}

// ============================================================================
// The cycle
// ============================================================================

void FaultManager::step(const FdirInputs& in, FdirOutputs& out) {
    out.n_events = 0;
    out.events_dropped = 0;
    out.request_safe = false;
    out.request_radio_reset = false;

    if (in.sensors_valid) {
        check_commands(in, out);      // RESET_FAULTS / RESUME_NORMAL effects first
        check_temp_sensors(in, out);  // sensor health before anything trusts a temperature
        check_battery(in, out);
        check_temp_limits(in, out);
        check_comms(in, out);
        check_tasks(in, out);
    }

    out.temp_ok = sensor_ok_;
    out.active = active_;
    out.counters = counters_;
    out.temp_blind = active_[idx(FaultId::TempBlind)];
    out.blind_since = blind_since_;
    out.heater_force_on = active_[idx(FaultId::TempCold)];
    out.heater_force_off = active_[idx(FaultId::TempHot)];
    out.camera_inhibit = active_[idx(FaultId::BattLow)] || active_[idx(FaultId::BattCrit)] ||
                         active_[idx(FaultId::TempCold)] || active_[idx(FaultId::TempHot)];
    // "Critical" = a fault whose SAFE-level response is still in force. These
    // block RESUME_NORMAL (§4.4). COMMS_LOST_SAFE is not listed: the very
    // command that asks to resume proves contact, which clears it.
    out.resume_blocked =
        (active_[idx(FaultId::BattCrit)] && in.battery_pct <= kBattCritResumeMinPct) ||
        active_[idx(FaultId::TempBlind)] || cold_safe_ || hot_safe_ || frozen_safe_;
}

// ---- Ground command effects --------------------------------------------------

void FaultManager::check_commands(const FdirInputs& in, FdirOutputs& out) {
    if (in.reset_faults_count != seen_reset_) {
        seen_reset_ = in.reset_faults_count;
        // RESET_FAULTS: mark both sensors healthy "for re-check". If one is
        // still bad, its monitor catches it again within its detection time.
        for (int n = 0; n < 2; ++n) {
            sensor_ok_[n] = true;
            hist_[n].clear();
            const FaultId f = n == 0 ? FaultId::TempSensor1 : FaultId::TempSensor2;
            if (active(f)) clear_fault(f, in.now, "RESET_FAULTS: sensor re-check", out);
        }
        disagree_p_.reset();
        // F_TEMP_BLIND is NOT cleared here: check_temp_sensors() clears it once
        // it sees a healthy sensor (§5.2 "RESET_FAULTS + a sensor healthy"). If
        // both sensors are still dead they fail again in the same cycle, and
        // BLIND simply stays active instead of flapping clear -> set.
    }
    if (in.resume_count != seen_resume_) {
        seen_resume_ = in.resume_count;
        // F_BATT_CRIT clears only on an accepted RESUME_NORMAL with battery > 40 %.
        if (active(FaultId::BattCrit) && in.battery_pct > kBattCritResumeMinPct) {
            clear_fault(FaultId::BattCrit, in.now, "RESUME_NORMAL with battery > 40%", out);
            batt_crit_p_.reset();
        }
    }
}

// ---- F_TEMP_SENSOR_n, F_TEMP_BLIND -----------------------------------------

void FaultManager::fail_sensor(int n, const char* reason, float value, double now,
                               FdirOutputs& out) {
    sensor_ok_[n] = false;
    char msg[64];
    std::snprintf(msg, sizeof(msg), "temp sensor %d failed (%s), using the other", n + 1, reason);
    set_fault(n == 0 ? FaultId::TempSensor1 : FaultId::TempSensor2, now, Severity::Warn, msg, out,
              "reason", reason, value, true);
}

void FaultManager::check_temp_sensors(const FdirInputs& in, FdirOutputs& out) {
    const float v[2] = {in.temp1_c, in.temp2_c};
    for (int n = 0; n < 2; ++n) hist_[n].add(in.now, v[n]);

    // 1. Impossible value: instant.
    for (int n = 0; n < 2; ++n) {
        if (sensor_ok_[n] && (!std::isfinite(v[n]) || v[n] < kTempSensorMinValidC ||
                              v[n] > kTempSensorMaxValidC)) {
            fail_sensor(n, "OUT_OF_RANGE", v[n], in.now, out);
        }
    }
    // 2. Frozen: no change >= 0.01 C for 60 s while the other moved > 0.5 C.
    for (int n = 0; n < 2; ++n) {
        const int o = 1 - n;
        if (sensor_ok_[n] && hist_[n].unchanged_for(in.now) >= kTempFrozenS &&
            hist_[o].range(in.now, kTempFrozenS) > kTempOtherChangeC) {
            fail_sensor(n, "FROZEN", v[n], in.now, out);
        }
    }
    // 3. Disagreement > 5 C for 10 s (only meaningful while both are trusted).
    const bool both_ok = sensor_ok_[0] && sensor_ok_[1];
    if (disagree_p_.update(both_ok && std::fabs(v[0] - v[1]) > kTempDisagreeC, in.now,
                           kTempDisagreePersistS)) {
        // Blame the stuck one if exactly one hasn't moved for the whole window.
        const bool stuck0 = hist_[0].unchanged_for(in.now) >= kTempDisagreePersistS;
        const bool stuck1 = hist_[1].unchanged_for(in.now) >= kTempDisagreePersistS;
        int blame;
        if (stuck0 != stuck1) {
            blame = stuck0 ? 0 : 1;
        } else {
            // Otherwise the one further from its own 60 s moving average. A sensor
            // that suddenly jumped (offset fault) is far from its own recent past.
            const float d0 = std::fabs(v[0] - hist_[0].mean(in.now, kTempMovingAvgS));
            const float d1 = std::fabs(v[1] - hist_[1].mean(in.now, kTempMovingAvgS));
            blame = d0 >= d1 ? 0 : 1;
        }
        fail_sensor(blame, "DISAGREE", v[blame], in.now, out);
        disagree_p_.reset();
    }

    // F_TEMP_BLIND: both FAILED -> SAFE + fixed heater timer. Clears when a sensor
    // is healthy again (only RESET_FAULTS can make one healthy).
    const bool blind = !sensor_ok_[0] && !sensor_ok_[1];
    if (blind && !active(FaultId::TempBlind)) {
        blind_since_ = in.now;
        set_fault(FaultId::TempBlind, in.now, Severity::Crit,
                  "both temp sensors failed: SAFE, heater on 10/20 min timer", out);
        out.request_safe = true;
    } else if (!blind && active(FaultId::TempBlind)) {
        clear_fault(FaultId::TempBlind, in.now, "a temp sensor is healthy again", out);
    }
}

// ---- F_BATT_LOW, F_BATT_CRIT --------------------------------------------------

void FaultManager::check_battery(const FdirInputs& in, FdirOutputs& out) {
    // Isolation: is the solar current consistent with sunlight? If not, the
    // array (not the load) is the likely cause. Reported in the event.
    const bool solar_ok = in.in_sunlight ? in.solar_current_a > kSolarCurrentSunMinA
                                         : in.solar_current_a <= kSolarCurrentSunMinA;
    const char* isolation = solar_ok ? "LOAD_OR_BATTERY" : "SOLAR_INCONSISTENT";

    if (batt_low_p_.update(in.battery_pct < kBattLowSetPct, in.now, kBattPersistS) &&
        !active(FaultId::BattLow)) {
        set_fault(FaultId::BattLow, in.now, Severity::Warn, "battery < 30% for 10 s: imaging stopped",
                  out, "isolation", isolation, in.battery_pct, true);
    } else if (active(FaultId::BattLow) && in.battery_pct > kBattLowClearPct) {
        clear_fault(FaultId::BattLow, in.now, "battery > 40%", out);
    }

    if (batt_crit_p_.update(in.battery_pct < kBattCritSetPct, in.now, kBattPersistS) &&
        !active(FaultId::BattCrit)) {
        set_fault(FaultId::BattCrit, in.now, Severity::Crit, "battery < 20% for 10 s: SAFE", out,
                  "isolation", isolation, in.battery_pct, true);
        out.request_safe = true;
    }
    // F_BATT_CRIT clears only via RESUME_NORMAL (check_commands).
}

// ---- F_TEMP_COLD, F_TEMP_HOT ------------------------------------------------------

void FaultManager::check_temp_limits(const FdirInputs& in, FdirOutputs& out) {
    const TempVote vote = vote_temperature(in.temp1_c, sensor_ok_[0], in.temp2_c, sensor_ok_[1]);
    if (!vote.valid) {  // blind: nothing trusted to judge by
        cold_p_.reset(); cold_safe_p_.reset(); hot_p_.reset(); hot_safe_p_.reset();
        return;
    }
    const float t = vote.trusted_c;

    // COLD: tier 1 heater forced on + camera off; tier 2 SAFE. Clears > -5 C.
    if (cold_p_.update(t < kTempColdSetC, in.now, kTempPersistS) && !active(FaultId::TempCold)) {
        set_fault(FaultId::TempCold, in.now, Severity::Warn, "trusted temp < -10 C for 10 s: heater forced on",
                  out, nullptr, nullptr, t, true);
    }
    if (cold_safe_p_.update(t < kTempColdSafeC, in.now, kTempPersistS) && active(FaultId::TempCold) &&
        !cold_safe_) {
        cold_safe_ = true;
        escalate(FaultId::TempCold, in.now, "trusted temp < -20 C for 10 s: SAFE", out);
    }
    if (active(FaultId::TempCold) && t > kTempColdClearC) {
        cold_safe_ = false;
        clear_fault(FaultId::TempCold, in.now, "trusted temp > -5 C", out);
    }

    // HOT: tier 1 camera + heater off; tier 2 SAFE. Clears < 40 C.
    if (hot_p_.update(t > kTempHotSetC, in.now, kTempPersistS) && !active(FaultId::TempHot)) {
        set_fault(FaultId::TempHot, in.now, Severity::Warn,
                  "trusted temp > 45 C for 10 s: camera and heater off", out, nullptr, nullptr, t, true);
    }
    if (hot_safe_p_.update(t > kTempHotSafeC, in.now, kTempPersistS) && active(FaultId::TempHot) &&
        !hot_safe_) {
        hot_safe_ = true;
        escalate(FaultId::TempHot, in.now, "trusted temp > 60 C for 10 s: SAFE", out);
    }
    if (active(FaultId::TempHot) && t < kTempHotClearC) {
        hot_safe_ = false;
        clear_fault(FaultId::TempHot, in.now, "trusted temp < 40 C", out);
    }
}

// ---- F_COMMS_LOST, F_COMMS_LOST_SAFE ---------------------------------------------

void FaultManager::check_comms(const FdirInputs& in, FdirOutputs& out) {
    const double age = in.contact_age_s;
    if (age >= kCommsLostS && !active(FaultId::CommsLost)) {
        set_fault(FaultId::CommsLost, in.now, Severity::Warn, "no valid command for 8 h: radio reset",
                  out, nullptr, nullptr, age, true);
        out.request_radio_reset = true;
    } else if (active(FaultId::CommsLost) && age < kCommsLostS) {
        clear_fault(FaultId::CommsLost, in.now, "valid command received", out);
    }
    if (age >= kCommsLostSafeS && !active(FaultId::CommsLostSafe)) {
        set_fault(FaultId::CommsLostSafe, in.now, Severity::Crit, "no valid command for 12 h: SAFE",
                  out, nullptr, nullptr, age, true);
        out.request_safe = true;
    } else if (active(FaultId::CommsLostSafe) && age < kCommsLostSafeS) {
        clear_fault(FaultId::CommsLostSafe, in.now, "valid command received", out);
    }
}

// ---- F_TASK_FROZEN ---------------------------------------------------------------

void FaultManager::check_tasks(const FdirInputs& in, FdirOutputs& out) {
    // The watchdog detects and restarts (response tier 1); FDIR reports it and
    // escalates: 3 restarts of any task within 1 h -> SAFE.
    if (in.restart_total != seen_restarts_) {
        // Several tasks may have been restarted in one watchdog cycle: count each.
        const uint32_t new_restarts = in.restart_total - seen_restarts_;
        seen_restarts_ = in.restart_total;
        last_restart_time_ = in.now;
        // Re-SET on every restart batch, so each is counted, logged and reported.
        set_fault(FaultId::TaskFrozen, in.now, Severity::Warn, "task missed 3 check-ins: restarted",
                  out, "task", to_string(in.last_restarted_task), 0.0, false);
        counters_[idx(FaultId::TaskFrozen)] += new_restarts - 1;  // set_fault added one

        int recent = 0;
        const std::size_t n = in.restart_total < kRestartRingLen ? in.restart_total : kRestartRingLen;
        for (std::size_t i = 0; i < n; ++i) {
            const double dt = in.now - in.restart_times[i];
            if (dt >= 0.0 && dt < kTaskFrozenWindowS) ++recent;
        }
        if (recent >= kTaskFrozenSafeRestarts && !frozen_safe_) {
            frozen_safe_ = true;
            escalate(FaultId::TaskFrozen, in.now, "3 task restarts within 1 h: SAFE", out);
        }
    }
    if (last_restart_time_ > in.now) last_restart_time_ = in.now;  // time jumped back: restart the hour
    if (active(FaultId::TaskFrozen) && last_restart_time_ >= 0.0 &&
        in.now - last_restart_time_ >= kTaskFrozenWindowS) {
        frozen_safe_ = false;
        clear_fault(FaultId::TaskFrozen, in.now, "1 h without a task restart", out);
    }
}

}  // namespace ov
