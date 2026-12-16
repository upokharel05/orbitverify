// params.h: every flight software threshold and timing constant, in one place.
//
// Rules (DESIGN.md §4.6):
//   * Named constants only; the unit is part of the name (kLowBattWarnPct, kPersistBattS).
//   * Times are SATELLITE seconds (from sat_time), never wall-clock seconds.
//   * Values come from DESIGN.md §4.4 / §5.2 / requirements.yaml. Changing one of
//     them changes verified behaviour, so it needs the owner's approval.
//     Constants marked [impl] are implementation choices DESIGN doesn't fix
//     (see docs/notes/phase-04.md).
#pragma once

namespace ov::params {

// ---- Startup self-check (DESIGN.md §4.4) ------------------------------------
inline constexpr float kSelfCheckMinBattPct = 25.0f;
// "In range" = physically plausible, the same limits F_TEMP_SENSOR_n uses.
inline constexpr float kTempSensorMinValidC = -60.0f;
inline constexpr float kTempSensorMaxValidC = 100.0f;

// ---- TCS heater (DESIGN.md §3, REQ-THM-001) ---------------------------------
inline constexpr float kHeaterOnBelowC = 0.0f;
inline constexpr float kHeaterOffAboveC = 5.0f;
// F_TEMP_BLIND fixed heater timer: 10 min on / 20 min off (REQ-SEN-002).
inline constexpr double kBlindHeaterOnS = 600.0;
inline constexpr double kBlindHeaterPeriodS = 1800.0;

// ---- Imaging (DESIGN.md §4.4, REQ-PAY-001) ----------------------------------
inline constexpr float kImagingMinBattPct = 50.0f;   // image only with battery above this
inline constexpr double kImageIntervalS = 30.0;      // one image every 30 s in IMAGING
// "Temps OK" for imaging = trusted temperature inside the F_TEMP_COLD/HOT set limits.
inline constexpr float kImagingMinTempC = -10.0f;
inline constexpr float kImagingMaxTempC = 45.0f;

// ---- Storage (DESIGN.md §3) -------------------------------------------------
// The fsw doesn't learn each image's real size (8-15 MB, decided by the
// payload), so it books every image at the worst case. It therefore never
// believes there's room when there isn't. [impl]
inline constexpr float kStorageCapacityMb = 512.0f;
inline constexpr float kImageSizeWorstMb = 15.0f;
inline constexpr float kDownlinkMbPerS = 2.0f;
inline constexpr double kMaxDownlinkStepS = 5.0;     // cap on one accounting step after a stall [impl]

// ---- FDIR: battery (DESIGN.md §5.2, REQ-PWR-001/002) ------------------------
inline constexpr float kBattLowSetPct = 30.0f;
inline constexpr float kBattLowClearPct = 40.0f;
inline constexpr float kBattCritSetPct = 20.0f;
inline constexpr float kBattCritResumeMinPct = 40.0f;  // RESUME_NORMAL clears F_BATT_CRIT only above this
inline constexpr double kBattPersistS = 10.0;
// Isolation: in sunlight a healthy array gives clearly more than this. [impl]
inline constexpr float kSolarCurrentSunMinA = 0.1f;

// ---- FDIR: temperature sensors (DESIGN.md §5.2, REQ-SEN-001) ----------------
inline constexpr float kTempFrozenDeltaC = 0.01f;     // "value frozen (delta < 0.01 C)"
inline constexpr double kTempFrozenS = 60.0;          // ... for 60 s
inline constexpr float kTempOtherChangeC = 0.5f;      // ... while the other changes > 0.5 C
inline constexpr float kTempDisagreeC = 5.0f;         // |t1 - t2| > 5 C
inline constexpr double kTempDisagreePersistS = 10.0; // ... for 10 s
inline constexpr double kTempMovingAvgS = 60.0;       // blame: distance from own 60 s average

// ---- FDIR: temperature limits (DESIGN.md §5.2, REQ-THM-002) -----------------
inline constexpr float kTempColdSetC = -10.0f;
inline constexpr float kTempColdSafeC = -20.0f;
inline constexpr float kTempColdClearC = -5.0f;
inline constexpr float kTempHotSetC = 45.0f;
inline constexpr float kTempHotSafeC = 60.0f;
inline constexpr float kTempHotClearC = 40.0f;
inline constexpr double kTempPersistS = 10.0;

// ---- FDIR: comms (DESIGN.md §5.2/§5.3, REQ-COM-001) -------------------------
inline constexpr double kCommsLostS = 8.0 * 3600.0;      // raised from 6 h (OPEN ITEM #1)
inline constexpr double kCommsLostSafeS = 12.0 * 3600.0;
inline constexpr double kRadioResetOffS = 10.0;          // "radio off 10 s, then on"

// ---- FDIR: watchdog (DESIGN.md §4.2/§5.2, REQ-WDG-001) ----------------------
inline constexpr int kWdgMaxMissed = 3;                  // 3 missed check-ins -> restart
inline constexpr int kTaskFrozenSafeRestarts = 3;        // 3 restarts ...
inline constexpr double kTaskFrozenWindowS = 3600.0;     // ... within 1 h -> SAFE; clears 1 h after last
inline constexpr double kTaskRestartedShowS = 60.0;      // telemetry shows RESTARTED this long [impl]

// ---- Scheduling ---------------------------------------------------------------
inline constexpr double kSensorStaleSatS = 3.0;
inline constexpr float kDefaultSpeedFactor = 60.0f;

}  // namespace ov::params
