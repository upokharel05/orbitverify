// events.cpp: see events.h.
#include "core/events.h"

#include <cstring>

namespace ov {
namespace {

// Bounded copy that always NUL-terminates (strncpy doesn't guarantee that).
void copy_str(char* dst, std::size_t cap, const char* src) {
    if (cap == 0) return;
    if (src == nullptr) src = "";
    std::size_t i = 0;
    for (; i + 1 < cap && src[i] != '\0'; ++i) dst[i] = src[i];
    dst[i] = '\0';
}

EventDatum* next_slot(EventFrame& e, const char* key) {
    if (e.data_count >= kEventDataMax || key == nullptr || key[0] == '\0') return nullptr;
    EventDatum& d = e.data[e.data_count];
    d = EventDatum{};
    copy_str(d.key, sizeof(d.key), key);
    return &d;
}

}  // namespace

EventFrame make_event(const char* event_id, Severity sev, const char* message, double sat_time) {
    EventFrame e;
    e.hdr.sat_time = sat_time;
    e.severity = sev;
    copy_str(e.event_id, sizeof(e.event_id), event_id);
    copy_str(e.message, sizeof(e.message), message);
    return e;
}

bool event_add_string(EventFrame& e, const char* key, const char* value) {
    EventDatum* d = next_slot(e, key);
    if (d == nullptr) return false;
    d->kind = EventDatum::Kind::String;
    copy_str(d->s, sizeof(d->s), value);
    ++e.data_count;
    return true;
}

bool event_add_int(EventFrame& e, const char* key, int64_t value) {
    EventDatum* d = next_slot(e, key);
    if (d == nullptr) return false;
    d->kind = EventDatum::Kind::Int;
    d->i = value;
    ++e.data_count;
    return true;
}

bool event_add_float(EventFrame& e, const char* key, double value) {
    EventDatum* d = next_slot(e, key);
    if (d == nullptr) return false;
    d->kind = EventDatum::Kind::Float;
    d->f = value;
    ++e.data_count;
    return true;
}

}  // namespace ov
