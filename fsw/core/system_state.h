// system_state.h: the contents of the data store (DESIGN.md §4.3).
//
// One plain struct with everything tasks share. The FreeRTOS mutex around it
// lives in tasks/rtos.h. This file has no RTOS dependency, so the pure logic in
// core/ and the unit tests can use it.
//
// RULE: every field has exactly ONE writer task (listed below). Others only
// read. When task A needs to ask task B for something, A increments a request
// counter it owns and B remembers the last value it served. That way no field
// is written by two tasks.
#pragma once

#include <array>
#include <cstdint>

#include "core/packets.h"

namespace ov {

inline constexpr std::size_t kRestartRingLen = 8;

struct SystemState {
    // ---- SensorTask ----
    bool sensors_valid = false;
    SensorFrame sensors{};
    uint32_t sensor_count = 0;
    double sat_time = 0.0;          // sat_time of the latest SENSOR: the fsw's only clock
    double boot_sat_time = -1.0;    // sat_time of the first SENSOR after boot
    float speed_factor = 0.0f;

    // ---- ModeMgrTask (the ONLY writer of mode) ----
    Mode mode = Mode::Startup;

    // ---- FaultMgrTask (FDIR) ----
    std::array<bool, 2> temp_ok{{true, true}};       // sensor health; false = FAILED
    std::array<bool, kFaultCount> fault_active{};
    std::array<uint32_t, kFaultCount> fault_counters{};
    bool resume_blocked = false;     // a critical fault forbids RESUME_NORMAL
    bool heater_force_on = false;    // F_TEMP_COLD
    bool heater_force_off = false;   // F_TEMP_HOT
    bool camera_inhibit = false;     // F_BATT_LOW/CRIT, F_TEMP_COLD/HOT
    bool temp_blind = false;         // F_TEMP_BLIND: heater on the fixed timer
    double blind_since = 0.0;
    uint32_t radio_reset_count = 0;  // request counter -> CommsTask

    // ---- TcsTask ----
    bool temp_trusted_valid = false;
    float temp_trusted_c = 0.0f;
    bool heater_request = false;

    // ---- AdcsTask ----
    Pointing pointing_request = Pointing::Sun;

    // ---- PayloadTask ----
    bool camera_request = false;
    uint32_t image_request_count = 0;  // request counter -> EpsTask
    uint16_t images_stored = 0;
    float storage_used_mb = 0.0f;

    // ---- CommsTask ----
    bool radio_on_request = true;
    bool radio_tx_request = false;
    double downlinked_mb_total = 0.0;

    // ---- EpsTask ----
    ActuatorFrame actuators{};         // what was really commanded last
    uint32_t image_requests_served = 0;
    uint32_t images_triggered = 0;     // take_image pulses actually sent

    // ---- CmdHandlerTask ----
    bool has_last_cmd = false;
    int32_t last_cmd_seq = 0;
    double last_contact_sat_time = -1.0;  // < 0: no valid command since boot
    uint32_t reset_faults_count = 0;      // request counter -> FaultMgrTask
    uint32_t resume_count = 0;            // request counter -> FaultMgrTask

    // ---- WatchdogTask ----
    std::array<TaskHealth, kTaskCount> task_health{};
    uint32_t restart_total = 0;
    std::array<double, kRestartRingLen> restart_times{};  // ring, newest at (restart_total-1) % len
    TaskId last_restarted_task = TaskId::Watchdog;
};

// Contact age (sat-s since the last valid command, or since boot if none),
// clamped at 0 because sat_time can jump backwards on a scenario reset.
double contact_age_s(const SystemState& s);

}  // namespace ov
