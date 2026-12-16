// telemetry_builder.h: turn the data store into a TELEMETRY frame (DESIGN.md §6.4),
// and hand out the fsw's packet sequence numbers.
#pragma once

#include <cstdint>

#include "core/packets.h"
#include "core/system_state.h"

namespace ov {

// Pure mapping from state to packet; the caller sets hdr.seq.
TelemetryFrame build_telemetry(const SystemState& s);

// Next value of the fsw's (APID 100) packet counter, shared by ACTUATOR,
// TELEMETRY, EVENT and COMMAND_ACK. Thread-safe (lock-free atomic), wraps
// 16383 -> 0. "Per source" in §6.1 means one counter for all packets from
// this source.
uint16_t next_fsw_seq();

}  // namespace ov
