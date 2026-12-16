// packets.cpp: enum <-> wire text tables. The strings must match the JSON
// schemas exactly; the schema-validation unit test catches any typo.
#include "core/packets.h"

#include <cstring>

namespace ov {
namespace {

// Look up `v` in a table of names; nullptr if out of range. Templated on the
// table size so a missing entry is a compile-time size mismatch, not a crash.
template <typename E, std::size_t N>
const char* lookup(const char* const (&table)[N], E v) {
    const auto i = static_cast<std::size_t>(v);
    return i < N ? table[i] : nullptr;
}

constexpr const char* kPacketTypeNames[] = {"SENSOR",  "ACTUATOR", "TELEMETRY",
                                            "EVENT",   "COMMAND",  "COMMAND_ACK"};
constexpr const char* kModeNames[] = {"STARTUP", "NORMAL", "IMAGING", "DOWNLINK", "SAFE"};
constexpr const char* kPointingNames[] = {"SUN", "TARGET"};
constexpr const char* kSeverityNames[] = {"INFO", "WARN", "CRIT"};
constexpr const char* kAckStatusNames[] = {"ACCEPTED", "REJECTED", "EXECUTED"};
constexpr const char* kAckReasonNames[] = {nullptr, "UNKNOWN_COMMAND", "DUPLICATE_SEQ",
                                           "INVALID_IN_MODE", "CRITICAL_FAULT_ACTIVE"};
constexpr const char* kTaskHealthNames[] = {"OK", "MISSED", "RESTARTED"};
constexpr const char* kFaultNames[] = {
    "F_BATT_LOW", "F_BATT_CRIT", "F_TEMP_SENSOR_1", "F_TEMP_SENSOR_2", "F_TEMP_BLIND",
    "F_TEMP_COLD", "F_TEMP_HOT", "F_COMMS_LOST", "F_COMMS_LOST_SAFE", "F_TASK_FROZEN"};
constexpr const char* kTaskNames[] = {
    "WatchdogTask", "FaultMgrTask", "CmdHandlerTask", "ModeMgrTask", "SensorTask", "EpsTask",
    "TcsTask",      "AdcsTask",     "PayloadTask",    "CommsTask",   "TelemetryTask"};

static_assert(sizeof(kFaultNames) / sizeof(kFaultNames[0]) == kFaultCount,
              "every FaultId needs a name");
static_assert(sizeof(kTaskNames) / sizeof(kTaskNames[0]) == kTaskCount,
              "every TaskId needs a name");

}  // namespace

const char* to_string(PacketType v) { return lookup(kPacketTypeNames, v); }
const char* to_string(Mode v) { return lookup(kModeNames, v); }
const char* to_string(Pointing v) { return lookup(kPointingNames, v); }
const char* to_string(Severity v) { return lookup(kSeverityNames, v); }
const char* to_string(AckStatus v) { return lookup(kAckStatusNames, v); }
const char* to_string(AckReason v) { return lookup(kAckReasonNames, v); }
const char* to_string(TaskHealth v) { return lookup(kTaskHealthNames, v); }
const char* to_string(FaultId v) { return lookup(kFaultNames, v); }
const char* to_string(TaskId v) { return lookup(kTaskNames, v); }

bool packet_type_from_string(const char* s, std::size_t len, PacketType& out) {
    if (s == nullptr) {
        return false;
    }
    for (std::size_t i = 0; i < sizeof(kPacketTypeNames) / sizeof(kPacketTypeNames[0]); ++i) {
        const char* name = kPacketTypeNames[i];
        if (std::strlen(name) == len && std::memcmp(name, s, len) == 0) {
            out = static_cast<PacketType>(i);
            return true;
        }
    }
    return false;
}

}  // namespace ov
