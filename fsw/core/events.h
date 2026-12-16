// events.h: build EVENT frames (DESIGN.md §6.5) without heap or printf
// surprises. Strings are truncated to fit the fixed fields, never overflowed.
#pragma once

#include <cstdint>

#include "core/packets.h"

namespace ov {

EventFrame make_event(const char* event_id, Severity sev, const char* message, double sat_time);

// Append a key/value to e.data. Returns false (and changes nothing) if full.
bool event_add_string(EventFrame& e, const char* key, const char* value);
bool event_add_int(EventFrame& e, const char* key, int64_t value);
bool event_add_float(EventFrame& e, const char* key, double value);

}  // namespace ov
