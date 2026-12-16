// fdir.h: Fault Detection, Isolation and Recovery (DESIGN.md §5), as pure logic.
//
// FaultMgrTask builds an FdirInputs from the data store once per sat-second,
// calls FaultManager::step(), and applies FdirOutputs. Nothing here touches the
// RTOS, so each monitor is unit-tested directly.
//
// Principles (§5.1), and how they're implemented:
//   * Persistence  a condition must hold N sat-seconds (Persistence, time-based)
//   * Hysteresis   separate set and clear thresholds (e.g. battery 30 % / 40 %)
//   * Tiers        gentlest response first; SAFE last (e.g. COLD -10 C: heater; -20 C: SAFE)
//   * Reporting    every set / escalate / clear -> EVENT + counter + fault log entry
#pragma once

#include <array>
#include <cstdint>

#include "core/packets.h"
#include "core/persistence.h"
#include "core/system_state.h"

namespace ov {

inline constexpr std::size_t kFdirMaxEvents = 12;   // per cycle
inline constexpr std::size_t kFaultLogLen = 32;     // §5.1 in-memory ring buffer
inline constexpr std::size_t kTempHistoryLen = 128; // > 60 s of 1 Hz samples

struct FdirInputs {
    double now = 0.0;
    bool sensors_valid = false;
    float battery_pct = 0.0f;
    float solar_current_a = 0.0f;
    float temp1_c = 0.0f;
    float temp2_c = 0.0f;
    bool in_sunlight = false;
    double contact_age_s = 0.0;
    uint32_t reset_faults_count = 0;  // RESET_FAULTS commands so far
    uint32_t resume_count = 0;        // accepted RESUME_NORMAL commands so far
    uint32_t restart_total = 0;       // watchdog task restarts so far
    std::array<double, kRestartRingLen> restart_times{};
    TaskId last_restarted_task = TaskId::Watchdog;
};

struct FdirOutputs {
    std::array<bool, 2> temp_ok{{true, true}};
    std::array<bool, kFaultCount> active{};
    std::array<uint32_t, kFaultCount> counters{};
    bool resume_blocked = false;
    bool heater_force_on = false;
    bool heater_force_off = false;
    bool camera_inhibit = false;
    bool temp_blind = false;
    double blind_since = 0.0;
    bool request_safe = false;         // edge: ask ModeMgr for SAFE this cycle
    bool request_radio_reset = false;  // edge: ask Comms for a radio reset this cycle
    std::array<EventFrame, kFdirMaxEvents> events{};
    std::size_t n_events = 0;
    uint32_t events_dropped = 0;       // more than kFdirMaxEvents in one cycle
};

enum class FaultLogKind : uint8_t { Set, Escalate, Clear };

struct FaultLogEntry {
    double sat_time = 0.0;
    FaultId id = FaultId::BattLow;
    FaultLogKind kind = FaultLogKind::Set;
};

// 60 s of samples for one temperature sensor, with what the monitors ask.
class TempHistory {
public:
    void add(double t, float v);
    void clear();
    double unchanged_for(double now) const;        // sat-s since the value last moved >= 0.01 C
    float range(double now, double window_s) const;  // max - min over the window
    float mean(double now, double window_s) const;
    float latest() const { return latest_; }

private:
    std::array<double, kTempHistoryLen> t_{};
    std::array<float, kTempHistoryLen> v_{};
    std::size_t head_ = 0;   // next write
    std::size_t count_ = 0;
    float latest_ = 0.0f;
    float ref_value_ = 0.0f;  // value at the last "real" change
    double ref_time_ = -1.0;
};

class FaultManager {
public:
    void step(const FdirInputs& in, FdirOutputs& out);

    // The fault log (§5.1): last kFaultLogLen entries, oldest first. Not
    // telemetered: the ground rebuilds it from EVENT packets (owner decision).
    std::size_t log_size() const { return log_count_; }
    const FaultLogEntry& log_entry(std::size_t i) const;  // 0 = oldest

private:
    void set_fault(FaultId f, double now, Severity sev, const char* msg, FdirOutputs& out,
                   const char* key = nullptr, const char* sval = nullptr, double fval = 0.0,
                   bool has_f = false);
    void escalate(FaultId f, double now, const char* msg, FdirOutputs& out);
    void clear_fault(FaultId f, double now, const char* msg, FdirOutputs& out);
    void emit(const char* event_id, Severity sev, const char* msg, double now, FdirOutputs& out,
              const char* key, const char* sval, double fval, bool has_f);
    void log(FaultId f, FaultLogKind kind, double now);
    bool& active(FaultId f) { return active_[static_cast<std::size_t>(f)]; }

    void check_commands(const FdirInputs& in, FdirOutputs& out);
    void check_temp_sensors(const FdirInputs& in, FdirOutputs& out);
    void fail_sensor(int n, const char* reason, float value, double now, FdirOutputs& out);
    void check_battery(const FdirInputs& in, FdirOutputs& out);
    void check_temp_limits(const FdirInputs& in, FdirOutputs& out);
    void check_comms(const FdirInputs& in, FdirOutputs& out);
    void check_tasks(const FdirInputs& in, FdirOutputs& out);

    std::array<bool, kFaultCount> active_{};
    std::array<uint32_t, kFaultCount> counters_{};
    bool cold_safe_ = false;   // escalated tiers
    bool hot_safe_ = false;
    bool frozen_safe_ = false;
    std::array<bool, 2> sensor_ok_{{true, true}};
    std::array<TempHistory, 2> hist_{};
    double blind_since_ = 0.0;

    Persistence batt_low_p_, batt_crit_p_, disagree_p_;
    Persistence cold_p_, cold_safe_p_, hot_p_, hot_safe_p_;

    uint32_t seen_reset_ = 0, seen_resume_ = 0, seen_restarts_ = 0;
    double last_restart_time_ = -1.0;

    std::array<FaultLogEntry, kFaultLogLen> log_{};
    std::size_t log_head_ = 0, log_count_ = 0;
};

}  // namespace ov
