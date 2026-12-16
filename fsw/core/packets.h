// packets.h: C++ view of the OV-1 interface contracts (DESIGN.md §6).
//
// Plain fixed-size structs: no heap, no std::string, safe to copy into a
// FreeRTOS queue. The JSON schemas in interfaces/ are the source of truth;
// if you change anything here, the schema must match (the unit tests check
// every encoded packet against its schema).
#pragma once

#include <array>
#include <cstddef>
#include <cstdint>

namespace ov {

// ---- Protocol constants ------------------------------------------------------
constexpr std::size_t kMaxPacketBytes = 2048;  // §6.1
constexpr uint16_t kSeqModulo = 16384;         // seq is 14-bit: 0..16383, then wraps

constexpr uint16_t kApidSim = 1;
constexpr uint16_t kApidFsw = 100;
constexpr uint16_t kApidGround = 200;

// ---- Enumerations (each has a to_string matching the schema's text) --------
enum class PacketType : uint8_t { Sensor, Actuator, Telemetry, Event, Command, CommandAck };
enum class Mode : uint8_t { Startup, Normal, Imaging, Downlink, Safe };
enum class Pointing : uint8_t { Sun, Target };
enum class Severity : uint8_t { Info, Warn, Crit };
enum class AckStatus : uint8_t { Accepted, Rejected, Executed };
enum class AckReason : uint8_t {
    None,  // no reason (only allowed when status != Rejected)
    UnknownCommand,
    DuplicateSeq,
    InvalidInMode,
    CriticalFaultActive,
};
enum class TaskHealth : uint8_t { Ok, Missed, Restarted };

// Fault IDs from the FDIR table (§5.2). `Count` must stay last.
enum class FaultId : uint8_t {
    BattLow, BattCrit, TempSensor1, TempSensor2, TempBlind,
    TempCold, TempHot, CommsLost, CommsLostSafe, TaskFrozen,
    Count
};
// Tasks from §4.2, in priority order. `Count` must stay last.
enum class TaskId : uint8_t {
    Watchdog, FaultMgr, CmdHandler, ModeMgr, Sensor,
    Eps, Tcs, Adcs, Payload, Comms, Telemetry,
    Count
};
constexpr std::size_t kFaultCount = static_cast<std::size_t>(FaultId::Count);
constexpr std::size_t kTaskCount = static_cast<std::size_t>(TaskId::Count);

// Return the wire text ("SAFE", "F_BATT_LOW", ...), or nullptr for an
// out-of-range value. Encoders treat nullptr as an error.
const char* to_string(PacketType v);
const char* to_string(Mode v);
const char* to_string(Pointing v);
const char* to_string(Severity v);
const char* to_string(AckStatus v);
const char* to_string(AckReason v);  // None -> nullptr
const char* to_string(TaskHealth v);
const char* to_string(FaultId v);
const char* to_string(TaskId v);

// Parse a packet type name of length `len` (not NUL-terminated).
bool packet_type_from_string(const char* s, std::size_t len, PacketType& out);

// ---- Packets -----------------------------------------------------------------
struct PacketHeader {
    PacketType type = PacketType::Sensor;
    uint16_t apid = 0;
    uint16_t seq = 0;       // 0..16383
    double sat_time = 0.0;  // satellite seconds since epoch; double keeps ms resolution for years
};

constexpr std::size_t kTargetNameLen = 32;   // incl. NUL (schema maxLength 31)
constexpr std::size_t kCommandNameLen = 24;  // incl. NUL (schema maxLength 23)
constexpr std::size_t kEventIdLen = 32;      // incl. NUL (schema maxLength 31)
constexpr std::size_t kEventMessageLen = 128;
constexpr std::size_t kEventDataMax = 4;     // key/value pairs per EVENT
constexpr std::size_t kEventKeyLen = 16;
constexpr std::size_t kEventStrLen = 32;

// SENSOR (sim -> fsw), §6.2
struct SensorFrame {
    PacketHeader hdr{PacketType::Sensor, kApidSim, 0, 0.0};
    float battery_pct = 0.0f;
    float solar_current_a = 0.0f;
    float temp1_c = 0.0f;
    float temp2_c = 0.0f;
    bool in_sunlight = false;
    bool ground_in_view = false;
    char over_target[kTargetNameLen] = {};  // empty string means JSON null
    float speed_factor = 1.0f;
};

// ACTUATOR (fsw -> sim), §6.3
struct ActuatorFrame {
    PacketHeader hdr{PacketType::Actuator, kApidFsw, 0, 0.0};
    bool heater_on = false;
    bool camera_on = false;
    bool radio_on = false;
    bool radio_tx = false;
    Pointing pointing = Pointing::Sun;
    bool take_image = false;  // one-shot
};

// TELEMETRY (fsw -> ground), §6.4
struct TelemetryFrame {
    PacketHeader hdr{PacketType::Telemetry, kApidFsw, 0, 0.0};
    Mode mode = Mode::Startup;
    float battery_pct = 0.0f;
    float temp1_c = 0.0f;
    float temp2_c = 0.0f;
    bool temp1_ok = true;
    bool temp2_ok = true;
    bool temp_trusted_valid = true;  // false -> temp_trusted_c is sent as null
    float temp_trusted_c = 0.0f;
    bool heater_on = false;
    bool camera_on = false;
    bool radio_on = false;
    Pointing pointing = Pointing::Sun;
    uint16_t images_stored = 0;
    float storage_used_mb = 0.0f;
    std::array<bool, kFaultCount> fault_active{};        // -> "active_faults": [names]
    std::array<uint32_t, kFaultCount> fault_counters{};  // -> "fault_counters": {name: n}
    std::array<TaskHealth, kTaskCount> task_health{};    // -> "task_health": {task: status}
    bool has_last_cmd = false;  // false -> last_cmd_seq is sent as null
    int32_t last_cmd_seq = 0;
    double contact_age_s = 0.0;
};

// EVENT (fsw -> ground), §6.5. `data` is a small fixed list of key/values.
struct EventDatum {
    enum class Kind : uint8_t { Int, Float, Bool, String };
    char key[kEventKeyLen] = {};
    Kind kind = Kind::Int;
    int64_t i = 0;
    double f = 0.0;
    bool b = false;
    char s[kEventStrLen] = {};
};
struct EventFrame {
    PacketHeader hdr{PacketType::Event, kApidFsw, 0, 0.0};
    char event_id[kEventIdLen] = {};
    Severity severity = Severity::Info;
    char message[kEventMessageLen] = {};
    std::array<EventDatum, kEventDataMax> data{};
    uint8_t data_count = 0;
};

// COMMAND (ground -> sim -> fsw), §6.6. No v1 command takes arguments, so
// `args` is checked to be an object and otherwise ignored.
struct CommandFrame {
    PacketHeader hdr{PacketType::Command, kApidGround, 0, 0.0};
    int32_t cmd_seq = 0;
    char name[kCommandNameLen] = {};
};

// COMMAND_ACK (fsw -> ground), §6.7
struct CommandAckFrame {
    PacketHeader hdr{PacketType::CommandAck, kApidFsw, 0, 0.0};
    int32_t cmd_seq = 0;
    AckStatus status = AckStatus::Accepted;
    AckReason reason = AckReason::None;  // required when status == Rejected
};

}  // namespace ov
