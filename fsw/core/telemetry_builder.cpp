// telemetry_builder.cpp: see telemetry_builder.h.
#include "core/telemetry_builder.h"

#include <atomic>

namespace ov {

TelemetryFrame build_telemetry(const SystemState& s) {
    TelemetryFrame t;
    t.hdr.sat_time = s.sat_time;
    t.mode = s.mode;
    t.battery_pct = s.sensors.battery_pct;
    t.temp1_c = s.sensors.temp1_c;
    t.temp2_c = s.sensors.temp2_c;
    t.temp1_ok = s.temp_ok[0];
    t.temp2_ok = s.temp_ok[1];
    t.temp_trusted_valid = s.temp_trusted_valid;
    t.temp_trusted_c = s.temp_trusted_c;
    // Report what EPS really commanded, not what was requested.
    t.heater_on = s.actuators.heater_on;
    t.camera_on = s.actuators.camera_on;
    t.radio_on = s.actuators.radio_on;
    t.pointing = s.actuators.pointing;
    t.images_stored = s.images_stored;
    t.storage_used_mb = s.storage_used_mb;
    t.fault_active = s.fault_active;
    t.fault_counters = s.fault_counters;
    t.task_health = s.task_health;
    t.has_last_cmd = s.has_last_cmd;
    t.last_cmd_seq = s.last_cmd_seq;
    t.contact_age_s = contact_age_s(s);
    return t;
}

double contact_age_s(const SystemState& s) {
    // Since the last valid command, or since boot if there was none. A "last
    // contact" in the future means sat_time jumped back (scenario reset): it
    // belongs to the old timeline, so fall back to boot. Clamped at 0.
    const bool contact_valid = s.last_contact_sat_time >= 0.0 && s.last_contact_sat_time <= s.sat_time;
    const double ref = contact_valid ? s.last_contact_sat_time : s.boot_sat_time;
    const double age = (ref >= 0.0) ? s.sat_time - ref : 0.0;
    return age > 0.0 ? age : 0.0;
}

uint16_t next_fsw_seq() {
    // A 32-bit counter wraps at 2^32, which is a multiple of 16384, so taking
    // it modulo 16384 gives a seamless 14-bit sequence forever.
    static std::atomic<uint32_t> counter{0};
    return static_cast<uint16_t>(counter.fetch_add(1, std::memory_order_relaxed) % kSeqModulo);
}

}  // namespace ov
