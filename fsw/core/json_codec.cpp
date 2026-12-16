// json_codec.cpp: see json_codec.h.
#include "core/json_codec.h"

#include <climits>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>

// jsmn is a single header. JSMN_STATIC keeps its functions private to this
// file; JSMN_STRICT rejects sloppy JSON (unquoted keys, bare words).
#define JSMN_STATIC
#define JSMN_STRICT
#include "jsmn.h"

namespace ov {
namespace {

// Decimal places used when printing floats. Chosen to be finer than the
// sensor noise (DESIGN.md §8.3) so encoding never loses meaningful information.
constexpr int kDecSatTime = 3;   // ms
constexpr int kDecPct = 2;
constexpr int kDecTempC = 2;
constexpr int kDecMb = 2;
constexpr int kDecAgeS = 1;
constexpr int kDecEventNum = 3;

// =============================================================================
// Encoding
// =============================================================================

// Tiny streaming JSON writer over a fixed buffer. It inserts commas itself and
// latches the first error (overflow, NaN, nullptr string, nesting too deep), so
// encoders can write every field and check once at the end.
class JsonWriter {
public:
    JsonWriter(char* buf, std::size_t cap) : buf_(buf), cap_(cap) {
        // Never produce more than kMaxPacketBytes, even if the buffer is bigger.
        if (cap_ > kMaxPacketBytes + 1) {
            cap_ = kMaxPacketBytes + 1;
        }
        if (buf_ == nullptr || cap_ == 0) {
            ok_ = false;
        } else {
            buf_[0] = '\0';
        }
    }

    void begin_object() { before_value(); put('{'); push(); }
    void end_object() { pop(); put('}'); }
    void begin_array() { before_value(); put('['); push(); }
    void end_array() { pop(); put(']'); }

    void key(const char* k) {
        separator();
        put_string(k);
        put(':');
        after_key_ = true;  // the next value must not get a comma
    }

    void value_bool(bool b) { before_value(); put_raw(b ? "true" : "false"); }
    void value_null() { before_value(); put_raw("null"); }
    void value_string(const char* s) { before_value(); put_string(s); }

    void value_int(long long v) {
        before_value();
        char tmp[24];
        std::snprintf(tmp, sizeof(tmp), "%lld", v);
        put_raw(tmp);
    }

    void value_float(double v, int decimals) {
        before_value();
        if (!std::isfinite(v)) {  // NaN/Inf are not valid JSON
            ok_ = false;
            return;
        }
        char tmp[48];
        const int n = std::snprintf(tmp, sizeof(tmp), "%.*f", decimals, v);
        if (n < 0 || static_cast<std::size_t>(n) >= sizeof(tmp)) {
            ok_ = false;  // absurdly large number
            return;
        }
        put_raw(tmp);
    }

    // Bytes written, or 0 if anything went wrong or an object/array is still open.
    std::size_t finish() const { return (ok_ && depth_ == 0) ? len_ : 0; }

private:
    static constexpr int kMaxDepth = 4;  // our packets nest at most 2 deep

    void put(char c) {
        if (!ok_) return;
        if (len_ + 1 >= cap_) {  // keep room for the NUL
            ok_ = false;
            return;
        }
        buf_[len_++] = c;
        buf_[len_] = '\0';
    }

    void put_raw(const char* s) {
        for (std::size_t i = 0; ok_ && s[i] != '\0' && i < kMaxPacketBytes; ++i) {
            put(s[i]);
        }
    }

    // Quoted, escaped string. Only " \ and control characters need escaping.
    void put_string(const char* s) {
        if (s == nullptr) {
            ok_ = false;
            return;
        }
        put('"');
        for (std::size_t i = 0; ok_ && s[i] != '\0' && i < kMaxPacketBytes; ++i) {
            const auto c = static_cast<unsigned char>(s[i]);
            if (c == '"' || c == '\\') {
                put('\\');
                put(static_cast<char>(c));
            } else if (c < 0x20) {
                char esc[8];
                std::snprintf(esc, sizeof(esc), "\\u%04x", c);
                put_raw(esc);
            } else {
                put(static_cast<char>(c));
            }
        }
        put('"');
    }

    // Comma before the 2nd, 3rd, ... item of the current object/array.
    void separator() {
        if (depth_ > 0) {
            if (has_item_[depth_ - 1]) put(',');
            has_item_[depth_ - 1] = true;
        }
    }
    void before_value() {
        if (after_key_) {
            after_key_ = false;  // "key": value -- the key already placed the comma
        } else {
            separator();         // array element
        }
    }
    void push() {
        if (depth_ >= kMaxDepth) {
            ok_ = false;
            return;
        }
        has_item_[depth_++] = false;
    }
    void pop() {
        if (depth_ == 0) {
            ok_ = false;
            return;
        }
        --depth_;
    }

    char* buf_;
    std::size_t cap_;
    std::size_t len_ = 0;
    bool ok_ = true;
    bool after_key_ = false;
    int depth_ = 0;
    bool has_item_[kMaxDepth] = {};
};

bool header_ok(const PacketHeader& h, PacketType expected) {
    return h.type == expected && h.apid == kApidFsw && h.seq < kSeqModulo &&
           std::isfinite(h.sat_time) && h.sat_time >= 0.0;
}

void write_header(JsonWriter& w, const PacketHeader& h) {
    w.key("type");
    w.value_string(to_string(h.type));
    w.key("apid");
    w.value_int(h.apid);
    w.key("seq");
    w.value_int(h.seq);
    w.key("sat_time");
    w.value_float(h.sat_time, kDecSatTime);
}

// True if `s` has a NUL within `cap` bytes (i.e. it is a safe C string).
bool terminated(const char* s, std::size_t cap) {
    return std::memchr(s, '\0', cap) != nullptr;
}

// =============================================================================
// Decoding
// =============================================================================

// SENSOR has 12 top-level fields -> 25 tokens; COMMAND ~9 + args. 64 leaves
// room for small `args` objects and a "link" field; anything bigger is rejected.
constexpr unsigned kMaxTokens = 64;

struct Parsed {
    const char* js = nullptr;
    jsmntok_t tok[kMaxTokens];
    int count = 0;
};

bool parse(const char* js, std::size_t len, Parsed& p) {
    if (js == nullptr || len == 0 || len > kMaxPacketBytes) {
        return false;
    }
    jsmn_parser parser;
    jsmn_init(&parser);
    const int r = jsmn_parse(&parser, js, len, p.tok, kMaxTokens);
    if (r < 1 || p.tok[0].type != JSMN_OBJECT) {
        return false;  // error, too many tokens, or not an object
    }
    // Only whitespace may follow the top-level object.
    for (std::size_t i = static_cast<std::size_t>(p.tok[0].end); i < len; ++i) {
        const char c = js[i];
        if (c != ' ' && c != '\n' && c != '\r' && c != '\t') {
            return false;
        }
    }
    p.js = js;
    p.count = r;
    return true;
}

// jsmn gives tokens in document order, and `size` = number of direct children
// (keys for an object, elements for an array, 1 for a key). Walking forward
// until every announced child is consumed skips a whole value, however nested.
int skip_value(const Parsed& p, int idx) {
    int pending = 1;
    int i = idx;
    while (pending > 0) {
        if (i >= p.count) return -1;
        pending += p.tok[i].size - 1;
        ++i;
    }
    return i;
}

int tok_len(const jsmntok_t& t) { return t.end - t.start; }

bool key_is(const Parsed& p, const jsmntok_t& t, const char* name) {
    const std::size_t n = std::strlen(name);
    return t.type == JSMN_STRING && static_cast<std::size_t>(tok_len(t)) == n &&
           std::memcmp(p.js + t.start, name, n) == 0;
}

// Copy a primitive into a small NUL-terminated buffer so strtod/strtol can
// read it (the JSON text itself isn't NUL-terminated per token).
bool primitive_text(const Parsed& p, const jsmntok_t& t, char* out, std::size_t cap) {
    const int n = tok_len(t);
    if (t.type != JSMN_PRIMITIVE || n <= 0 || static_cast<std::size_t>(n) >= cap) {
        return false;
    }
    std::memcpy(out, p.js + t.start, static_cast<std::size_t>(n));
    out[n] = '\0';
    return true;
}

bool get_number(const Parsed& p, const jsmntok_t& t, double& out) {
    char tmp[40];
    if (!primitive_text(p, t, tmp, sizeof(tmp))) return false;
    if (tmp[0] != '-' && (tmp[0] < '0' || tmp[0] > '9')) return false;  // not true/false/null
    char* end = nullptr;
    const double v = std::strtod(tmp, &end);
    if (end == tmp || *end != '\0' || !std::isfinite(v)) return false;
    out = v;
    return true;
}

bool get_float(const Parsed& p, const jsmntok_t& t, float& out) {
    double d = 0.0;
    if (!get_number(p, t, d)) return false;
    const float f = static_cast<float>(d);
    if (!std::isfinite(f)) return false;  // e.g. 1e300 overflows float
    out = f;
    return true;
}

// Integers must be written as integers: "3.0" or "3e2" is rejected.
bool get_int(const Parsed& p, const jsmntok_t& t, long long& out) {
    char tmp[24];
    if (!primitive_text(p, t, tmp, sizeof(tmp))) return false;
    if (tmp[0] != '-' && (tmp[0] < '0' || tmp[0] > '9')) return false;
    char* end = nullptr;
    const long long v = std::strtoll(tmp, &end, 10);
    if (end == tmp || *end != '\0') return false;
    out = v;
    return true;
}

bool get_bool(const Parsed& p, const jsmntok_t& t, bool& out) {
    char tmp[8];
    if (!primitive_text(p, t, tmp, sizeof(tmp))) return false;
    if (std::strcmp(tmp, "true") == 0) { out = true; return true; }
    if (std::strcmp(tmp, "false") == 0) { out = false; return true; }
    return false;
}

bool is_null(const Parsed& p, const jsmntok_t& t) {
    char tmp[8];
    return primitive_text(p, t, tmp, sizeof(tmp)) && std::strcmp(tmp, "null") == 0;
}

// Copy a JSON string into `out`. Strings with escapes are rejected: no field
// the fsw receives ever needs them, and not unescaping keeps this simple.
bool get_string(const Parsed& p, const jsmntok_t& t, char* out, std::size_t cap) {
    const int n = tok_len(t);
    if (t.type != JSMN_STRING || n < 0 || static_cast<std::size_t>(n) >= cap) return false;
    if (std::memchr(p.js + t.start, '\\', static_cast<std::size_t>(n)) != nullptr) return false;
    std::memcpy(out, p.js + t.start, static_cast<std::size_t>(n));
    out[n] = '\0';
    return true;
}

// Call fn(key_token, value_index) for each top-level member. Stops and returns
// false if the structure is broken or fn returns false.
template <typename Fn>
bool for_each_member(const Parsed& p, Fn fn) {
    int i = 1;
    for (int k = 0; k < p.tok[0].size; ++k) {
        if (i + 1 >= p.count || p.tok[i].type != JSMN_STRING) return false;
        if (!fn(p.tok[i], i + 1)) return false;
        i = skip_value(p, i + 1);
        if (i < 0) return false;
    }
    return true;
}

// Field bookkeeping: each required field owns one bit. Seeing a field twice
// is an error (duplicate keys are ambiguous JSON).
struct Seen {
    uint32_t bits = 0;
    bool mark(int bit) {
        const uint32_t m = 1u << bit;
        if (bits & m) return false;
        bits |= m;
        return true;
    }
    bool all(int n) const { return bits == ((1u << n) - 1u); }
};

enum class Field { NotMine, Ok, Bad };

// Header bits are 0..3 in every packet.
constexpr int kHdrType = 0, kHdrApid = 1, kHdrSeq = 2, kHdrTime = 3, kHdrBits = 4;

Field header_field(const Parsed& p, const jsmntok_t& key, const jsmntok_t& val,
                   PacketHeader& h, Seen& seen) {
    long long n = 0;
    if (key_is(p, key, "type")) {
        return (seen.mark(kHdrType) && val.type == JSMN_STRING &&
                packet_type_from_string(p.js + val.start, static_cast<std::size_t>(tok_len(val)),
                                        h.type))
                   ? Field::Ok : Field::Bad;
    }
    if (key_is(p, key, "apid")) {
        if (!seen.mark(kHdrApid) || !get_int(p, val, n) || n < 0 || n > UINT16_MAX) return Field::Bad;
        h.apid = static_cast<uint16_t>(n);
        return Field::Ok;
    }
    if (key_is(p, key, "seq")) {
        if (!seen.mark(kHdrSeq) || !get_int(p, val, n) || n < 0 || n >= kSeqModulo) return Field::Bad;
        h.seq = static_cast<uint16_t>(n);
        return Field::Ok;
    }
    if (key_is(p, key, "sat_time")) {
        double t = 0.0;
        if (!seen.mark(kHdrTime) || !get_number(p, val, t) || t < 0.0) return Field::Bad;
        h.sat_time = t;
        return Field::Ok;
    }
    return Field::NotMine;
}

}  // namespace

// =============================================================================
// Public API
// =============================================================================

bool peek_packet_type(const char* json, std::size_t len, PacketType& out) {
    Parsed p;
    if (!parse(json, len, p)) return false;
    bool found = false;
    PacketType t = PacketType::Sensor;
    const bool ok = for_each_member(p, [&](const jsmntok_t& key, int v) {
        if (key_is(p, key, "type")) {
            const jsmntok_t& val = p.tok[v];
            if (found || val.type != JSMN_STRING) return false;
            found = packet_type_from_string(p.js + val.start,
                                            static_cast<std::size_t>(tok_len(val)), t);
            return found;
        }
        return true;
    });
    if (!ok || !found) return false;
    out = t;
    return true;
}

bool decode_sensor(const char* json, std::size_t len, SensorFrame& out) {
    Parsed p;
    if (!parse(json, len, p)) return false;

    enum { kBatt = kHdrBits, kSolar, kT1, kT2, kSun, kGround, kTarget, kSpeed, kAll };
    SensorFrame f;
    Seen seen;
    const bool ok = for_each_member(p, [&](const jsmntok_t& key, int v) {
        const jsmntok_t& val = p.tok[v];
        switch (header_field(p, key, val, f.hdr, seen)) {
            case Field::Ok: return true;
            case Field::Bad: return false;
            case Field::NotMine: break;
        }
        if (key_is(p, key, "battery_pct")) return seen.mark(kBatt) && get_float(p, val, f.battery_pct);
        if (key_is(p, key, "solar_current_a")) return seen.mark(kSolar) && get_float(p, val, f.solar_current_a);
        if (key_is(p, key, "temp1_c")) return seen.mark(kT1) && get_float(p, val, f.temp1_c);
        if (key_is(p, key, "temp2_c")) return seen.mark(kT2) && get_float(p, val, f.temp2_c);
        if (key_is(p, key, "in_sunlight")) return seen.mark(kSun) && get_bool(p, val, f.in_sunlight);
        if (key_is(p, key, "ground_in_view")) return seen.mark(kGround) && get_bool(p, val, f.ground_in_view);
        if (key_is(p, key, "over_target")) {
            if (!seen.mark(kTarget)) return false;
            if (is_null(p, val)) {
                f.over_target[0] = '\0';
                return true;
            }
            // An empty name would be indistinguishable from null, so reject it.
            return tok_len(val) > 0 && get_string(p, val, f.over_target, sizeof(f.over_target));
        }
        if (key_is(p, key, "speed_factor")) return seen.mark(kSpeed) && get_float(p, val, f.speed_factor);
        return true;  // unknown key (e.g. "link"): ignore
    });

    if (!ok || !seen.all(kAll)) return false;
    if (f.hdr.type != PacketType::Sensor || f.hdr.apid != kApidSim) return false;
    if (!(f.speed_factor > 0.0f)) return false;
    out = f;
    return true;
}

bool decode_command(const char* json, std::size_t len, CommandFrame& out) {
    Parsed p;
    if (!parse(json, len, p)) return false;

    enum { kSeq = kHdrBits, kName, kArgs, kAll };
    CommandFrame f;
    Seen seen;
    const bool ok = for_each_member(p, [&](const jsmntok_t& key, int v) {
        const jsmntok_t& val = p.tok[v];
        switch (header_field(p, key, val, f.hdr, seen)) {
            case Field::Ok: return true;
            case Field::Bad: return false;
            case Field::NotMine: break;
        }
        if (key_is(p, key, "cmd_seq")) {
            long long n = 0;
            if (!seen.mark(kSeq) || !get_int(p, val, n) || n < 0 || n > INT32_MAX) return false;
            f.cmd_seq = static_cast<int32_t>(n);
            return true;
        }
        if (key_is(p, key, "name")) {
            return seen.mark(kName) && tok_len(val) > 0 && get_string(p, val, f.name, sizeof(f.name));
        }
        if (key_is(p, key, "args")) {
            return seen.mark(kArgs) && val.type == JSMN_OBJECT;  // contents unused in v1
        }
        return true;  // unknown key: ignore
    });

    if (!ok || !seen.all(kAll)) return false;
    if (f.hdr.type != PacketType::Command || f.hdr.apid != kApidGround) return false;
    out = f;
    return true;
}

#ifdef OV_TEST_HOOKS
bool decode_freeze_hook(const char* json, std::size_t len, char* task, std::size_t task_cap,
                        double& duration_s) {
    Parsed p;
    if (task == nullptr || task_cap == 0 || !parse(json, len, p)) return false;
    bool is_freeze = false, has_task = false, has_dur = false;
    double dur = 0.0;
    const bool ok = for_each_member(p, [&](const jsmntok_t& key, int v) {
        const jsmntok_t& val = p.tok[v];
        if (key_is(p, key, "hook")) {
            is_freeze = val.type == JSMN_STRING && tok_len(val) == 11 &&
                        std::memcmp(p.js + val.start, "freeze_task", 11) == 0;
            return true;
        }
        if (key_is(p, key, "task")) return (has_task = get_string(p, val, task, task_cap));
        if (key_is(p, key, "duration_s")) return (has_dur = get_number(p, val, dur));
        return true;
    });
    if (!ok || !is_freeze || !has_task || !has_dur || !(dur > 0.0)) return false;
    duration_s = dur;
    return true;
}
#endif

std::size_t encode_actuator(const ActuatorFrame& f, char* buf, std::size_t cap) {
    if (!header_ok(f.hdr, PacketType::Actuator)) return 0;
    JsonWriter w(buf, cap);
    w.begin_object();
    write_header(w, f.hdr);
    w.key("heater_on");  w.value_bool(f.heater_on);
    w.key("camera_on");  w.value_bool(f.camera_on);
    w.key("radio_on");   w.value_bool(f.radio_on);
    w.key("radio_tx");   w.value_bool(f.radio_tx);
    w.key("pointing");   w.value_string(to_string(f.pointing));
    w.key("take_image"); w.value_bool(f.take_image);
    w.end_object();
    return w.finish();
}

std::size_t encode_telemetry(const TelemetryFrame& f, char* buf, std::size_t cap) {
    if (!header_ok(f.hdr, PacketType::Telemetry)) return 0;
    if (f.storage_used_mb < 0.0f || !(f.contact_age_s >= 0.0)) return 0;
    if (f.has_last_cmd && f.last_cmd_seq < 0) return 0;

    JsonWriter w(buf, cap);
    w.begin_object();
    write_header(w, f.hdr);
    w.key("mode");        w.value_string(to_string(f.mode));
    w.key("battery_pct"); w.value_float(f.battery_pct, kDecPct);
    w.key("temp1_c");     w.value_float(f.temp1_c, kDecTempC);
    w.key("temp2_c");     w.value_float(f.temp2_c, kDecTempC);
    w.key("temp1_ok");    w.value_bool(f.temp1_ok);
    w.key("temp2_ok");    w.value_bool(f.temp2_ok);
    w.key("temp_trusted_c");
    if (f.temp_trusted_valid) {
        w.value_float(f.temp_trusted_c, kDecTempC);
    } else {
        w.value_null();
    }
    w.key("heater_on");       w.value_bool(f.heater_on);
    w.key("camera_on");       w.value_bool(f.camera_on);
    w.key("radio_on");        w.value_bool(f.radio_on);
    w.key("pointing");        w.value_string(to_string(f.pointing));
    w.key("images_stored");   w.value_int(f.images_stored);
    w.key("storage_used_mb"); w.value_float(f.storage_used_mb, kDecMb);

    w.key("active_faults");
    w.begin_array();
    for (std::size_t i = 0; i < kFaultCount; ++i) {
        if (f.fault_active[i]) w.value_string(to_string(static_cast<FaultId>(i)));
    }
    w.end_array();

    w.key("fault_counters");
    w.begin_object();
    for (std::size_t i = 0; i < kFaultCount; ++i) {
        w.key(to_string(static_cast<FaultId>(i)));
        w.value_int(f.fault_counters[i]);
    }
    w.end_object();

    w.key("task_health");
    w.begin_object();
    for (std::size_t i = 0; i < kTaskCount; ++i) {
        w.key(to_string(static_cast<TaskId>(i)));
        w.value_string(to_string(f.task_health[i]));
    }
    w.end_object();

    w.key("last_cmd_seq");
    if (f.has_last_cmd) {
        w.value_int(f.last_cmd_seq);
    } else {
        w.value_null();
    }
    w.key("contact_age_s"); w.value_float(f.contact_age_s, kDecAgeS);
    w.end_object();
    return w.finish();
}

std::size_t encode_event(const EventFrame& f, char* buf, std::size_t cap) {
    if (!header_ok(f.hdr, PacketType::Event)) return 0;
    if (f.data_count > kEventDataMax) return 0;
    if (!terminated(f.event_id, sizeof(f.event_id)) || f.event_id[0] == '\0') return 0;
    if (!terminated(f.message, sizeof(f.message))) return 0;

    JsonWriter w(buf, cap);
    w.begin_object();
    write_header(w, f.hdr);
    w.key("event_id"); w.value_string(f.event_id);
    w.key("severity"); w.value_string(to_string(f.severity));
    w.key("message");  w.value_string(f.message);
    w.key("data");
    w.begin_object();
    for (std::size_t i = 0; i < f.data_count; ++i) {
        const EventDatum& d = f.data[i];
        if (!terminated(d.key, sizeof(d.key)) || d.key[0] == '\0' ||
            !terminated(d.s, sizeof(d.s))) {
            return 0;
        }
        w.key(d.key);
        switch (d.kind) {
            case EventDatum::Kind::Int: w.value_int(d.i); break;
            case EventDatum::Kind::Float: w.value_float(d.f, kDecEventNum); break;
            case EventDatum::Kind::Bool: w.value_bool(d.b); break;
            case EventDatum::Kind::String: w.value_string(d.s); break;
            default: return 0;
        }
    }
    w.end_object();
    w.end_object();
    return w.finish();
}

std::size_t encode_command_ack(const CommandAckFrame& f, char* buf, std::size_t cap) {
    if (!header_ok(f.hdr, PacketType::CommandAck) || f.cmd_seq < 0) return 0;
    // The contract (§6.7) requires a reason for every rejection.
    if (f.status == AckStatus::Rejected && f.reason == AckReason::None) return 0;

    JsonWriter w(buf, cap);
    w.begin_object();
    write_header(w, f.hdr);
    w.key("cmd_seq"); w.value_int(f.cmd_seq);
    w.key("status");  w.value_string(to_string(f.status));
    if (f.reason != AckReason::None) {
        w.key("reason");
        w.value_string(to_string(f.reason));
    }
    w.end_object();
    return w.finish();
}

}  // namespace ov
