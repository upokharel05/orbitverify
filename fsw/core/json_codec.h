// json_codec.h: JSON <-> packet structs, with zero heap allocation.
//
// Decoding uses jsmn: it splits the text into a fixed array of tokens
// (start/end offsets) without copying or allocating, and we read fields
// straight from those offsets.
// Encoding uses snprintf into the caller's fixed buffer.
//
// The fsw only ever RECEIVES SENSOR and COMMAND and only SENDS ACTUATOR,
// TELEMETRY, EVENT and COMMAND_ACK, so those are the functions provided.
//
// All functions validate their inputs and never write past `cap`. On any
// error, decoders return false and leave `out` untouched, and encoders
// return 0.
#pragma once

#include <cstddef>

#include "core/packets.h"

namespace ov {

// Read the "type" field without decoding the whole packet, so the receiver can
// decide which decoder to call (port 5001 carries both SENSOR and COMMAND).
bool peek_packet_type(const char* json, std::size_t len, PacketType& out);

// Strict decoding: every required field must be present exactly once with the
// right JSON type, and the header must say the right type and apid. Unknown
// extra keys are ignored (e.g. "link", added by the simulator).
bool decode_sensor(const char* json, std::size_t len, SensorFrame& out);
bool decode_command(const char* json, std::size_t len, CommandFrame& out);

// Encoders return the number of bytes written (excluding the trailing NUL),
// or 0 if the frame is invalid (bad enum, NaN, wrong header type, missing
// reject reason) or doesn't fit in min(cap - 1, kMaxPacketBytes).
std::size_t encode_actuator(const ActuatorFrame& f, char* buf, std::size_t cap);
std::size_t encode_telemetry(const TelemetryFrame& f, char* buf, std::size_t cap);
std::size_t encode_event(const EventFrame& f, char* buf, std::size_t cap);
std::size_t encode_command_ack(const CommandAckFrame& f, char* buf, std::size_t cap);

#ifdef OV_TEST_HOOKS
// Test builds only (DESIGN.md §5.6):
//   {"hook":"freeze_task","task":"TcsTask","duration_s":20}
bool decode_freeze_hook(const char* json, std::size_t len, char* task, std::size_t task_cap,
                        double& duration_s);
#endif

}  // namespace ov
