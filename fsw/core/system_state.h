// system_state.h: the contents of the data store (DESIGN.md §4.3).
//
// One plain struct with everything tasks share: latest sensors, mode, each
// subsystem's requests, the actuators actually commanded, faults and
// commands. The FreeRTOS mutex around it lives in tasks/data_store.h. This file
// has no RTOS dependency, so the pure logic in core/ and the unit tests can use it.
//
// Tasks copy the whole struct under the lock, work on the copy, then write back
// only the fields they own. Who owns what:
//   SensorTask    sensors, sensors_valid, sensor_count, sat_time, boot_sat_time, speed_factor
//   ModeMgrTask   mode                      (the ONLY writer of mode)
//   TcsTask       temp_trusted_*, heater_request
//   AdcsTask      pointing_request
//   EpsTask       actuators                 (what was really sent to the hardware)
//   Phase 4       camera/radio requests, storage, faults, commands
#pragma once

#include <array>
#include <cstdint>

#include "core/packets.h"

namespace ov {

struct SystemState {
    // ---- Time and sensors (SensorTask) ----
    bool sensors_valid = false;     // at least one SENSOR received
    SensorFrame sensors{};
    uint32_t sensor_count = 0;
    double sat_time = 0.0;          // sat_time of the latest SENSOR: the fsw's only clock
    double boot_sat_time = -1.0;    // sat_time of the first SENSOR after boot
    float speed_factor = 0.0f;

    // ---- Mode (ModeMgrTask only) ----
    Mode mode = Mode::Startup;

    // ---- TCS ----
    std::array<bool, 2> temp_ok{{true, true}};  // sensor health (FDIR marks FAILED in Phase 4)
    bool temp_trusted_valid = false;
    float temp_trusted_c = 0.0f;
    bool heater_request = false;

    // ---- ADCS ----
    Pointing pointing_request = Pointing::Sun;

    // ---- Payload / Comms requests (Phase 4) ----
    bool camera_request = false;
    bool take_image_request = false;
    bool radio_on_request = true;
    bool radio_tx_request = false;

    // ---- What EPS actually commanded last ----
    ActuatorFrame actuators{};

    // ---- Payload bookkeeping (Phase 4) ----
    uint16_t images_stored = 0;
    float storage_used_mb = 0.0f;

    // ---- FDIR (Phase 4) ----
    std::array<bool, kFaultCount> fault_active{};
    std::array<uint32_t, kFaultCount> fault_counters{};
    std::array<TaskHealth, kTaskCount> task_health{};

    // ---- Commands / contact (Phase 4) ----
    bool has_last_cmd = false;
    int32_t last_cmd_seq = 0;
    double last_contact_sat_time = -1.0;  // < 0: no valid command since boot
};

}  // namespace ov
