// params.h: every flight software threshold and timing constant, in one place.
//
// Rules (DESIGN.md §4.6):
//   * Named constants only; the unit is part of the name (kLowBattWarnPct, kPersistBattS).
//   * Times are SATELLITE seconds (from sat_time), never wall-clock seconds.
//   * Values come from DESIGN.md §4.4 / §5.2 / requirements.yaml. Changing one of
//     them changes verified behaviour, so it needs the owner's approval.
//
// Phase 3: startup self-check, TCS heater, scheduling. Phase 4 adds the FDIR table.
#pragma once

namespace ov::params {

// ---- Startup self-check (DESIGN.md §4.4) ------------------------------------
// "both temperature sensors in range, battery > 25%, at least one SENSOR packet"
inline constexpr float kSelfCheckMinBattPct = 25.0f;
// "In range" = physically plausible, the same limits F_TEMP_SENSOR_n uses for
// an impossible value (§5.2).
inline constexpr float kTempSensorMinValidC = -60.0f;
inline constexpr float kTempSensorMaxValidC = 100.0f;

// ---- TCS heater hysteresis (DESIGN.md §3, REQ-THM-001) ----------------------
// On below 0 C, off above 5 C, unchanged in between. The 5 C gap stops the
// heater chattering on/off every second around one threshold due to sensor noise.
inline constexpr float kHeaterOnBelowC = 0.0f;
inline constexpr float kHeaterOffAboveC = 5.0f;

// ---- Scheduling ---------------------------------------------------------------
// The 1 s tasks run once per new sat-second (woken by SensorTask). If no new
// SENSOR arrives for this long, they run anyway so the system never stalls.
inline constexpr double kSensorStaleSatS = 3.0;
// Speed factor assumed until the first SENSOR packet (overridden by OV_SPEED,
// then by speed_factor in every SENSOR packet).
inline constexpr float kDefaultSpeedFactor = 60.0f;

}  // namespace ov::params
