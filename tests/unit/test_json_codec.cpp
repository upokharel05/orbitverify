// Unit tests for fsw/core/json_codec: decoders (SENSOR, COMMAND) and
// encoders (ACTUATOR, TELEMETRY, EVENT, COMMAND_ACK).
//
// Every successfully encoded packet is also written to <build>/encoded/ and
// checked against interfaces/*.schema.json by the next ctest step.
#include <gtest/gtest.h>

#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <map>
#include <string>
#include <vector>

#include "core/json_codec.h"
#include "test_support.h"

using namespace ov;
using ovtest::JsonDoc;

namespace {

// ---------------------------------------------------------------------------
// Builders for hand-made (often broken) input packets
// ---------------------------------------------------------------------------

using Fields = std::vector<std::pair<std::string, std::string>>;  // key -> raw JSON value

std::string to_json(const Fields& fields) {
    std::string s = "{";
    for (size_t i = 0; i < fields.size(); ++i) {
        if (i) s += ",";
        s += "\"" + fields[i].first + "\":" + fields[i].second;
    }
    return s + "}";
}

Fields sensor_fields() {
    return {{"type", "\"SENSOR\""},      {"apid", "1"},
            {"seq", "5"},                {"sat_time", "100.5"},
            {"battery_pct", "75.5"},     {"solar_current_a", "0.5"},
            {"temp1_c", "20.25"},        {"temp2_c", "20.5"},
            {"in_sunlight", "true"},     {"ground_in_view", "false"},
            {"over_target", "null"},     {"speed_factor", "60"}};
}

Fields command_fields() {
    return {{"type", "\"COMMAND\""}, {"apid", "200"},       {"seq", "1"},
            {"sat_time", "10"},      {"cmd_seq", "3"},      {"name", "\"NOOP\""},
            {"args", "{}"}};
}

Fields with(Fields f, const std::string& key, const std::string& value) {
    for (auto& kv : f) {
        if (kv.first == key) {
            kv.second = value;
            return f;
        }
    }
    f.emplace_back(key, value);
    return f;
}

Fields without(Fields f, const std::string& key) {
    for (auto it = f.begin(); it != f.end(); ++it) {
        if (it->first == key) {
            f.erase(it);
            break;
        }
    }
    return f;
}

bool sensor_ok(const std::string& js) {
    SensorFrame f;
    return decode_sensor(js.data(), js.size(), f);
}
bool command_ok(const std::string& js) {
    CommandFrame f;
    return decode_command(js.data(), js.size(), f);
}

// ---------------------------------------------------------------------------
// Typical frames for the encoders
// ---------------------------------------------------------------------------

TelemetryFrame nominal_telemetry() {
    TelemetryFrame t;
    t.hdr.seq = 4182;
    t.hdr.sat_time = 3600.0;
    t.mode = Mode::Normal;
    t.battery_pct = 81.25f;
    t.temp1_c = 24.5f;
    t.temp2_c = 24.75f;
    t.temp_trusted_c = 24.625f;
    t.heater_on = false;
    t.camera_on = false;
    t.radio_on = true;
    t.pointing = Pointing::Sun;
    t.images_stored = 3;
    t.storage_used_mb = 34.5f;
    t.fault_counters[static_cast<size_t>(FaultId::TempCold)] = 2;
    t.has_last_cmd = true;
    t.last_cmd_seq = 17;
    t.contact_age_s = 1234.5;
    return t;
}

void set_datum(EventDatum& d, const char* key) {
    std::strncpy(d.key, key, sizeof(d.key) - 1);
}

// Encode into a big buffer, check it isn't empty, dump it for schema validation.
template <typename Frame, typename Enc>
std::string encode_and_dump(const Frame& f, Enc enc, const std::string& dump_name) {
    char buf[kMaxPacketBytes + 1];
    const size_t n = enc(f, buf, sizeof(buf));
    EXPECT_GT(n, 0u) << dump_name << " failed to encode";
    EXPECT_LE(n, kMaxPacketBytes);
    EXPECT_EQ(std::strlen(buf), n);
    if (n > 0) ovtest::dump_encoded(dump_name, buf, n);
    return std::string(buf, n);
}

}  // namespace

// =============================================================================
// SENSOR decoding
// =============================================================================

TEST(DecodeSensor, NominalFixture) {
    const std::string js = ovtest::load_fixture("sensor_nominal.json");
    SensorFrame f;
    ASSERT_TRUE(decode_sensor(js.data(), js.size(), f));
    EXPECT_EQ(f.hdr.type, PacketType::Sensor);
    EXPECT_EQ(f.hdr.apid, kApidSim);
    EXPECT_EQ(f.hdr.seq, 42);
    EXPECT_DOUBLE_EQ(f.hdr.sat_time, 3600.0);
    EXPECT_FLOAT_EQ(f.battery_pct, 81.37f);
    EXPECT_FLOAT_EQ(f.solar_current_a, 0.842f);
    EXPECT_FLOAT_EQ(f.temp1_c, 24.81f);
    EXPECT_FLOAT_EQ(f.temp2_c, 25.02f);
    EXPECT_TRUE(f.in_sunlight);
    EXPECT_FALSE(f.ground_in_view);
    EXPECT_STREQ(f.over_target, "");  // null -> empty
    EXPECT_FLOAT_EQ(f.speed_factor, 60.0f);
}

TEST(DecodeSensor, OverTargetPrettyPrintedFixture) {
    const std::string js = ovtest::load_fixture("sensor_over_target.json");
    SensorFrame f;
    ASSERT_TRUE(decode_sensor(js.data(), js.size(), f));
    EXPECT_EQ(f.hdr.seq, 16383);  // highest legal seq
    EXPECT_STREQ(f.over_target, "Sacramento Valley");
    EXPECT_TRUE(f.ground_in_view);
    EXPECT_FLOAT_EQ(f.speed_factor, 600.0f);  // integer literal is fine for a float field
}

TEST(DecodeSensor, DeadSensorReadsMinus999) {
    const std::string js = ovtest::load_fixture("sensor_dead_sensor.json");
    SensorFrame f;
    ASSERT_TRUE(decode_sensor(js.data(), js.size(), f));
    EXPECT_FLOAT_EQ(f.temp1_c, -999.0f);
    EXPECT_FLOAT_EQ(f.temp2_c, -12.75f);
    EXPECT_DOUBLE_EQ(f.hdr.sat_time, 0.0);
}

TEST(DecodeSensor, UnknownKeysAreIgnored) {
    EXPECT_TRUE(sensor_ok(to_json(with(sensor_fields(), "link", "\"egse\""))));
    EXPECT_TRUE(sensor_ok(to_json(with(sensor_fields(), "future", "{\"a\":[1,2,{\"b\":3}]}"))));
}

TEST(DecodeSensor, EveryFieldIsRequired) {
    ASSERT_TRUE(sensor_ok(to_json(sensor_fields())));
    for (const auto& kv : sensor_fields()) {
        EXPECT_FALSE(sensor_ok(to_json(without(sensor_fields(), kv.first))))
            << "accepted a SENSOR without " << kv.first;
    }
}

TEST(DecodeSensor, RejectsWrongTypesAndRanges) {
    const std::vector<std::pair<std::string, std::string>> bad = {
        {"type", "\"COMMAND\""},     // wrong packet type
        {"type", "\"NOPE\""},
        {"apid", "100"},             // SENSOR must come from the sim
        {"seq", "16384"},            // 14-bit counter
        {"seq", "-1"},
        {"seq", "1.5"},              // integers must be integers
        {"sat_time", "-0.5"},
        {"sat_time", "\"100\""},
        {"battery_pct", "\"75\""},
        {"battery_pct", "true"},
        {"battery_pct", "null"},
        {"battery_pct", "1e999"},    // overflows to infinity
        {"temp1_c", "1e300"},        // fine as double, infinite as float
        {"in_sunlight", "1"},
        {"in_sunlight", "\"true\""},
        {"over_target", "5"},
        {"over_target", "\"\""},     // empty name would look like null
        {"over_target", "\"Sacramento \\\"Valley\\\"\""},  // escapes not supported
        {"over_target", "\"" + std::string(40, 'x') + "\""},  // too long
        {"speed_factor", "0"},
        {"speed_factor", "-60"},
    };
    for (const auto& kv : bad) {
        EXPECT_FALSE(sensor_ok(to_json(with(sensor_fields(), kv.first, kv.second))))
            << "accepted " << kv.first << "=" << kv.second;
    }
}

TEST(DecodeSensor, RejectsMalformedJson) {
    const std::string good = to_json(sensor_fields());
    EXPECT_FALSE(sensor_ok(""));
    EXPECT_FALSE(sensor_ok("[]"));
    EXPECT_FALSE(sensor_ok("null"));
    EXPECT_FALSE(sensor_ok(good.substr(0, good.size() - 1)));  // truncated
    EXPECT_FALSE(sensor_ok(good + "x"));                        // trailing garbage
    EXPECT_FALSE(sensor_ok(good + good));                       // two objects
    EXPECT_FALSE(sensor_ok(to_json(with(sensor_fields(), "battery_pct", "NaN"))));
    // duplicate key: append a second battery_pct
    Fields dup = sensor_fields();
    dup.emplace_back("battery_pct", "10");
    EXPECT_FALSE(sensor_ok(to_json(dup)));
    // Whitespace after the object is fine.
    EXPECT_TRUE(sensor_ok(good + " \n"));
}

TEST(DecodeSensor, RejectsOversizeAndTooManyTokens) {
    // > 2048 bytes
    const std::string big = to_json(with(sensor_fields(), "pad", "\"" + std::string(2100, 'a') + "\""));
    EXPECT_FALSE(sensor_ok(big));
    // < 2048 bytes but more tokens than the fixed token array holds
    std::string many = "[";
    for (int i = 0; i < 80; ++i) many += (i ? ",0" : "0");
    many += "]";
    EXPECT_FALSE(sensor_ok(to_json(with(sensor_fields(), "pad", many))));
}

TEST(DecodeSensor, NullOrZeroLengthInputIsRejected) {
    SensorFrame f;
    EXPECT_FALSE(decode_sensor(nullptr, 10, f));
    EXPECT_FALSE(decode_sensor("{}", 0, f));
}

TEST(DecodeSensor, OutputUntouchedOnFailure) {
    SensorFrame f;
    f.battery_pct = 12.5f;
    f.hdr.seq = 99;
    const std::string js = to_json(without(sensor_fields(), "temp2_c"));  // valid fields first, then missing one
    EXPECT_FALSE(decode_sensor(js.data(), js.size(), f));
    EXPECT_FLOAT_EQ(f.battery_pct, 12.5f);
    EXPECT_EQ(f.hdr.seq, 99);
}

// =============================================================================
// COMMAND decoding
// =============================================================================

TEST(DecodeCommand, NoopFixture) {
    const std::string js = ovtest::load_fixture("command_noop.json");
    CommandFrame c;
    ASSERT_TRUE(decode_command(js.data(), js.size(), c));
    EXPECT_EQ(c.hdr.type, PacketType::Command);
    EXPECT_EQ(c.hdr.apid, kApidGround);
    EXPECT_EQ(c.hdr.seq, 7);
    EXPECT_DOUBLE_EQ(c.hdr.sat_time, 4021.25);
    EXPECT_EQ(c.cmd_seq, 12);
    EXPECT_STREQ(c.name, "NOOP");
}

TEST(DecodeCommand, ForwardedWithLinkTag) {
    const std::string js = ovtest::load_fixture("command_forwarded_radio.json");
    CommandFrame c;
    ASSERT_TRUE(decode_command(js.data(), js.size(), c));
    EXPECT_STREQ(c.name, "RESUME_NORMAL");
    EXPECT_EQ(c.cmd_seq, 13);
}

TEST(DecodeCommand, UnknownNameStillDecodes) {
    // Whether a name is known is the command handler's call (it must answer
    // REJECTED/UNKNOWN_COMMAND), not the codec's.
    CommandFrame c;
    const std::string js = to_json(with(command_fields(), "name", "\"SELF_DESTRUCT\""));
    ASSERT_TRUE(decode_command(js.data(), js.size(), c));
    EXPECT_STREQ(c.name, "SELF_DESTRUCT");
}

TEST(DecodeCommand, ArgsObjectContentsIgnored) {
    EXPECT_TRUE(command_ok(to_json(with(command_fields(), "args", "{\"x\":1,\"y\":[true]}"))));
}

TEST(DecodeCommand, EveryFieldIsRequired) {
    ASSERT_TRUE(command_ok(to_json(command_fields())));
    for (const auto& kv : command_fields()) {
        EXPECT_FALSE(command_ok(to_json(without(command_fields(), kv.first))))
            << "accepted a COMMAND without " << kv.first;
    }
}

TEST(DecodeCommand, RejectsBadFields) {
    const std::vector<std::pair<std::string, std::string>> bad = {
        {"type", "\"SENSOR\""},
        {"apid", "1"},              // commands come from the ground
        {"cmd_seq", "-1"},
        {"cmd_seq", "2.0"},
        {"cmd_seq", "2147483648"},  // > INT32_MAX
        {"cmd_seq", "\"3\""},
        {"name", "\"\""},
        {"name", "\"" + std::string(24, 'A') + "\""},  // too long for the 24-byte buffer
        {"name", "7"},
        {"args", "[]"},
        {"args", "null"},
    };
    for (const auto& kv : bad) {
        EXPECT_FALSE(command_ok(to_json(with(command_fields(), kv.first, kv.second))))
            << "accepted " << kv.first << "=" << kv.second;
    }
}

// =============================================================================
// peek_packet_type
// =============================================================================

TEST(PeekType, FindsTypeAnywhereInObject) {
    PacketType t;
    const std::string s = to_json(sensor_fields());
    ASSERT_TRUE(peek_packet_type(s.data(), s.size(), t));
    EXPECT_EQ(t, PacketType::Sensor);

    // "type" is not the first key here
    const std::string c = "{\"apid\":200,\"type\":\"COMMAND\"}";
    ASSERT_TRUE(peek_packet_type(c.data(), c.size(), t));
    EXPECT_EQ(t, PacketType::Command);
}

TEST(PeekType, RejectsMissingUnknownOrDuplicateType) {
    PacketType t;
    for (const std::string js : {"{}", "{\"type\":\"BOGUS\"}", "{\"type\":5}",
                                 "{\"type\":\"SENSOR\",\"type\":\"COMMAND\"}", "not json"}) {
        EXPECT_FALSE(peek_packet_type(js.data(), js.size(), t)) << js;
    }
}

// =============================================================================
// ACTUATOR encoding
// =============================================================================

TEST(EncodeActuator, RoundTripsAllFields) {
    ActuatorFrame a;
    a.hdr.seq = 321;
    a.hdr.sat_time = 7200.125;
    a.heater_on = true;
    a.camera_on = true;
    a.radio_on = true;
    a.radio_tx = false;
    a.pointing = Pointing::Target;
    a.take_image = true;

    JsonDoc d(encode_and_dump(a, encode_actuator, "actuator_imaging"));
    ASSERT_TRUE(d.ok());
    EXPECT_EQ(d.str("type"), "ACTUATOR");
    EXPECT_EQ(d.num("apid"), 100);
    EXPECT_EQ(d.num("seq"), 321);
    EXPECT_DOUBLE_EQ(d.num("sat_time"), 7200.125);
    EXPECT_TRUE(d.boolean("heater_on"));
    EXPECT_TRUE(d.boolean("camera_on"));
    EXPECT_TRUE(d.boolean("radio_on"));
    EXPECT_FALSE(d.boolean("radio_tx"));
    EXPECT_EQ(d.str("pointing"), "TARGET");
    EXPECT_TRUE(d.boolean("take_image"));
}

TEST(EncodeActuator, SafeModeDefaults) {
    ActuatorFrame a;  // all off, SUN pointing
    JsonDoc d(encode_and_dump(a, encode_actuator, "actuator_safe"));
    EXPECT_EQ(d.str("pointing"), "SUN");
    EXPECT_FALSE(d.boolean("camera_on"));
}

TEST(EncodeActuator, RejectsInvalidFrames) {
    char buf[512];
    ActuatorFrame a;
    a.hdr.type = PacketType::Telemetry;
    EXPECT_EQ(encode_actuator(a, buf, sizeof(buf)), 0u);  // header type mismatch

    a = ActuatorFrame{};
    a.hdr.apid = kApidSim;
    EXPECT_EQ(encode_actuator(a, buf, sizeof(buf)), 0u);  // fsw packets have apid 100

    a = ActuatorFrame{};
    a.hdr.seq = kSeqModulo;
    EXPECT_EQ(encode_actuator(a, buf, sizeof(buf)), 0u);

    a = ActuatorFrame{};
    a.pointing = static_cast<Pointing>(7);
    EXPECT_EQ(encode_actuator(a, buf, sizeof(buf)), 0u);  // out-of-range enum

    a = ActuatorFrame{};
    a.hdr.sat_time = -1.0;
    EXPECT_EQ(encode_actuator(a, buf, sizeof(buf)), 0u);

    EXPECT_EQ(encode_actuator(ActuatorFrame{}, nullptr, 100), 0u);
}

TEST(EncodeActuator, NeverWritesPastCapacity) {
    ActuatorFrame a;
    char full[512];
    const size_t n = encode_actuator(a, full, sizeof(full));
    ASSERT_GT(n, 0u);

    // Every buffer too small by even one byte (room for the NUL is needed)
    // must fail cleanly, without touching the byte after `cap`.
    for (size_t cap = 0; cap <= n; ++cap) {
        char buf[512];
        std::memset(buf, '#', sizeof(buf));
        EXPECT_EQ(encode_actuator(a, buf, cap), 0u) << "cap=" << cap;
        EXPECT_EQ(buf[cap], '#') << "overflow at cap=" << cap;
    }
    char exact[512];
    EXPECT_EQ(encode_actuator(a, exact, n + 1), n);
    EXPECT_STREQ(exact, full);
}

// =============================================================================
// TELEMETRY encoding
// =============================================================================

TEST(EncodeTelemetry, RoundTripsNominal) {
    const TelemetryFrame t = nominal_telemetry();
    JsonDoc d(encode_and_dump(t, encode_telemetry, "telemetry_nominal"));
    ASSERT_TRUE(d.ok());
    EXPECT_EQ(d.str("type"), "TELEMETRY");
    EXPECT_EQ(d.num("seq"), 4182);
    EXPECT_EQ(d.str("mode"), "NORMAL");
    EXPECT_DOUBLE_EQ(d.num("battery_pct"), 81.25);
    EXPECT_DOUBLE_EQ(d.num("temp1_c"), 24.5);
    EXPECT_DOUBLE_EQ(d.num("temp2_c"), 24.75);
    EXPECT_TRUE(d.boolean("temp1_ok"));
    EXPECT_TRUE(d.boolean("temp2_ok"));
    EXPECT_NEAR(d.num("temp_trusted_c"), 24.625, 0.005);  // printed with 2 decimals
    EXPECT_FALSE(d.boolean("heater_on"));
    EXPECT_TRUE(d.boolean("radio_on"));
    EXPECT_EQ(d.str("pointing"), "SUN");
    EXPECT_EQ(d.num("images_stored"), 3);
    EXPECT_DOUBLE_EQ(d.num("storage_used_mb"), 34.5);
    EXPECT_TRUE(d.str_array("active_faults").empty());
    EXPECT_EQ(d.num("last_cmd_seq"), 17);
    EXPECT_DOUBLE_EQ(d.num("contact_age_s"), 1234.5);

    const auto counters = d.object("fault_counters");
    EXPECT_EQ(counters.size(), kFaultCount);  // every fault always reported
    EXPECT_EQ(counters.at("F_TEMP_COLD"), "2");
    EXPECT_EQ(counters.at("F_BATT_LOW"), "0");

    const auto health = d.object("task_health");
    EXPECT_EQ(health.size(), kTaskCount);
    EXPECT_EQ(health.at("TcsTask"), "OK");
}

TEST(EncodeTelemetry, FieldOrderMatchesDesign) {
    // Not required by JSON, but keeps packets easy to read in logs.
    JsonDoc d(encode_and_dump(nominal_telemetry(), encode_telemetry, "telemetry_order"));
    const std::vector<std::string> expected = {
        "type", "apid", "seq", "sat_time", "mode", "battery_pct", "temp1_c", "temp2_c",
        "temp1_ok", "temp2_ok", "temp_trusted_c", "heater_on", "camera_on", "radio_on",
        "pointing", "images_stored", "storage_used_mb", "active_faults", "fault_counters",
        "task_health", "last_cmd_seq", "contact_age_s"};
    EXPECT_EQ(d.keys(), expected);
}

TEST(EncodeTelemetry, BlindAndNoCommandUseNull) {
    TelemetryFrame t = nominal_telemetry();
    t.mode = Mode::Safe;
    t.temp1_ok = false;
    t.temp2_ok = false;
    t.temp_trusted_valid = false;  // F_TEMP_BLIND: nothing to trust
    t.has_last_cmd = false;        // no command received yet
    t.fault_active[static_cast<size_t>(FaultId::TempSensor1)] = true;
    t.fault_active[static_cast<size_t>(FaultId::TempSensor2)] = true;
    t.fault_active[static_cast<size_t>(FaultId::TempBlind)] = true;

    JsonDoc d(encode_and_dump(t, encode_telemetry, "telemetry_blind"));
    EXPECT_TRUE(d.is_null("temp_trusted_c"));
    EXPECT_TRUE(d.is_null("last_cmd_seq"));
    const std::vector<std::string> faults = {"F_TEMP_SENSOR_1", "F_TEMP_SENSOR_2", "F_TEMP_BLIND"};
    EXPECT_EQ(d.str_array("active_faults"), faults);
    EXPECT_EQ(d.str("mode"), "SAFE");
}

TEST(EncodeTelemetry, WorstCaseFitsIn2048Bytes) {
    // Every field at its longest: all faults active, huge counters, long
    // numbers, every task RESTARTED, longest mode name.
    TelemetryFrame t = nominal_telemetry();
    t.hdr.seq = kSeqModulo - 1;
    t.hdr.sat_time = 9999999.999;
    t.mode = Mode::Downlink;
    t.battery_pct = -100.0f;
    t.temp1_c = -999.99f;
    t.temp2_c = -999.99f;
    t.temp_trusted_c = -999.99f;
    t.pointing = Pointing::Target;
    t.images_stored = UINT16_MAX;
    t.storage_used_mb = 99999.99f;
    t.fault_active.fill(true);
    t.fault_counters.fill(UINT32_MAX);
    t.task_health.fill(TaskHealth::Restarted);
    t.last_cmd_seq = INT32_MAX;
    t.contact_age_s = 9999999.9;

    const std::string js = encode_and_dump(t, encode_telemetry, "telemetry_worst_case");
    EXPECT_LE(js.size(), kMaxPacketBytes);
    std::printf("[ info ] worst-case TELEMETRY = %zu bytes (limit %zu)\n", js.size(), kMaxPacketBytes);
    JsonDoc d(js);
    EXPECT_EQ(d.str_array("active_faults").size(), kFaultCount);
}

TEST(EncodeTelemetry, RejectsNonFiniteAndBadValues) {
    char buf[kMaxPacketBytes + 1];
    TelemetryFrame t = nominal_telemetry();
    t.battery_pct = std::nanf("");
    EXPECT_EQ(encode_telemetry(t, buf, sizeof(buf)), 0u);

    t = nominal_telemetry();
    t.temp1_c = INFINITY;
    EXPECT_EQ(encode_telemetry(t, buf, sizeof(buf)), 0u);

    t = nominal_telemetry();
    t.task_health[0] = static_cast<TaskHealth>(9);
    EXPECT_EQ(encode_telemetry(t, buf, sizeof(buf)), 0u);

    t = nominal_telemetry();
    t.mode = static_cast<Mode>(9);
    EXPECT_EQ(encode_telemetry(t, buf, sizeof(buf)), 0u);

    t = nominal_telemetry();
    t.storage_used_mb = -1.0f;
    EXPECT_EQ(encode_telemetry(t, buf, sizeof(buf)), 0u);

    t = nominal_telemetry();
    t.last_cmd_seq = -5;
    EXPECT_EQ(encode_telemetry(t, buf, sizeof(buf)), 0u);

    // A NaN is fine in a field that is sent as null anyway.
    t = nominal_telemetry();
    t.temp_trusted_valid = false;
    t.temp_trusted_c = std::nanf("");
    EXPECT_GT(encode_telemetry(t, buf, sizeof(buf)), 0u);
}

TEST(EncodeTelemetry, SmallBufferFailsCleanly) {
    char buf[100];
    EXPECT_EQ(encode_telemetry(nominal_telemetry(), buf, sizeof(buf)), 0u);
}

// =============================================================================
// EVENT encoding
// =============================================================================

TEST(EncodeEvent, ModeChangeWithAllDataKinds) {
    EventFrame e;
    e.hdr.seq = 10;
    e.hdr.sat_time = 812.0;
    std::strcpy(e.event_id, "MODE_CHANGE");
    e.severity = Severity::Warn;
    std::strcpy(e.message, "NORMAL -> SAFE");
    set_datum(e.data[0], "from");
    e.data[0].kind = EventDatum::Kind::String;
    std::strcpy(e.data[0].s, "NORMAL");
    set_datum(e.data[1], "battery_pct");
    e.data[1].kind = EventDatum::Kind::Float;
    e.data[1].f = 19.5;
    set_datum(e.data[2], "count");
    e.data[2].kind = EventDatum::Kind::Int;
    e.data[2].i = -3;
    set_datum(e.data[3], "commanded");
    e.data[3].kind = EventDatum::Kind::Bool;
    e.data[3].b = false;
    e.data_count = 4;

    JsonDoc d(encode_and_dump(e, encode_event, "event_mode_change"));
    ASSERT_TRUE(d.ok());
    EXPECT_EQ(d.str("type"), "EVENT");
    EXPECT_EQ(d.str("event_id"), "MODE_CHANGE");
    EXPECT_EQ(d.str("severity"), "WARN");
    EXPECT_EQ(d.str("message"), "NORMAL -> SAFE");
    const auto data = d.object("data");
    EXPECT_EQ(data.at("from"), "NORMAL");
    EXPECT_EQ(std::strtod(data.at("battery_pct").c_str(), nullptr), 19.5);
    EXPECT_EQ(data.at("count"), "-3");
    EXPECT_EQ(data.at("commanded"), "false");
}

TEST(EncodeEvent, EmptyDataAndCritSeverity) {
    EventFrame e;
    std::strcpy(e.event_id, "F_BATT_CRIT_SET");
    e.severity = Severity::Crit;
    std::strcpy(e.message, "battery below 20% for 10 s");
    JsonDoc d(encode_and_dump(e, encode_event, "event_batt_crit"));
    EXPECT_TRUE(d.object("data").empty());
    EXPECT_EQ(d.str("severity"), "CRIT");
}

TEST(EncodeEvent, EscapesSpecialCharacters) {
    EventFrame e;
    std::strcpy(e.event_id, "TEST_ESCAPE");
    std::strcpy(e.message, "quote\" backslash\\ newline\n tab\t");
    JsonDoc d(encode_and_dump(e, encode_event, "event_escapes"));
    ASSERT_TRUE(d.ok());
    // Raw JSON text, escapes still in place
    EXPECT_EQ(d.str("message"), "quote\\\" backslash\\\\ newline\\u000a tab\\u0009");
}

TEST(EncodeEvent, RejectsInvalidFrames) {
    char buf[kMaxPacketBytes + 1];
    EventFrame e;
    EXPECT_EQ(encode_event(e, buf, sizeof(buf)), 0u);  // empty event_id

    std::strcpy(e.event_id, "X");
    e.data_count = kEventDataMax + 1;
    EXPECT_EQ(encode_event(e, buf, sizeof(buf)), 0u);  // too many data items

    e.data_count = 1;  // datum with empty key
    EXPECT_EQ(encode_event(e, buf, sizeof(buf)), 0u);

    e.data_count = 0;
    std::memset(e.message, 'a', sizeof(e.message));  // not NUL-terminated
    EXPECT_EQ(encode_event(e, buf, sizeof(buf)), 0u);
}

// =============================================================================
// COMMAND_ACK encoding
// =============================================================================

TEST(EncodeAck, AcceptedAndExecutedHaveNoReason) {
    CommandAckFrame a;
    a.cmd_seq = 12;
    a.status = AckStatus::Accepted;
    JsonDoc d1(encode_and_dump(a, encode_command_ack, "ack_accepted"));
    EXPECT_EQ(d1.str("type"), "COMMAND_ACK");
    EXPECT_EQ(d1.num("cmd_seq"), 12);
    EXPECT_EQ(d1.str("status"), "ACCEPTED");
    EXPECT_FALSE(d1.has("reason"));

    a.status = AckStatus::Executed;
    JsonDoc d2(encode_and_dump(a, encode_command_ack, "ack_executed"));
    EXPECT_EQ(d2.str("status"), "EXECUTED");
}

TEST(EncodeAck, RejectedCarriesEachReason) {
    const std::vector<std::pair<AckReason, std::string>> reasons = {
        {AckReason::UnknownCommand, "UNKNOWN_COMMAND"},
        {AckReason::DuplicateSeq, "DUPLICATE_SEQ"},
        {AckReason::InvalidInMode, "INVALID_IN_MODE"},
        {AckReason::CriticalFaultActive, "CRITICAL_FAULT_ACTIVE"},
    };
    for (const auto& r : reasons) {
        CommandAckFrame a;
        a.cmd_seq = 5;
        a.status = AckStatus::Rejected;
        a.reason = r.first;
        JsonDoc d(encode_and_dump(a, encode_command_ack, "ack_rejected_" + r.second));
        EXPECT_EQ(d.str("status"), "REJECTED");
        EXPECT_EQ(d.str("reason"), r.second);
    }
}

TEST(EncodeAck, RejectedWithoutReasonIsRefused) {
    char buf[256];
    CommandAckFrame a;
    a.status = AckStatus::Rejected;  // reason None
    EXPECT_EQ(encode_command_ack(a, buf, sizeof(buf)), 0u);

    a = CommandAckFrame{};
    a.cmd_seq = -1;
    EXPECT_EQ(encode_command_ack(a, buf, sizeof(buf)), 0u);
}

// =============================================================================
// Robustness edges (Phase 5, found by coverage)
// =============================================================================

TEST(EncodeRobustness, BiggerBufferStillCapsAt2048Bytes) {
    // A caller with a big buffer must still never get a packet over the limit.
    static char big[4096];
    TelemetryFrame t = nominal_telemetry();
    const size_t n = encode_telemetry(t, big, sizeof(big));
    ASSERT_GT(n, 0u);
    EXPECT_LE(n, kMaxPacketBytes);
}

TEST(EncodeRobustness, AbsurdlyLargeNumberFailsCleanly) {
    char buf[kMaxPacketBytes + 1];
    ActuatorFrame a;
    a.hdr.sat_time = 1e300;  // finite, but would print as a 300-digit number
    EXPECT_EQ(encode_actuator(a, buf, sizeof(buf)), 0u);
}

TEST(EncodeRobustness, CorruptEventDatumKindIsRefused) {
    char buf[kMaxPacketBytes + 1];
    EventFrame e;
    std::strcpy(e.event_id, "X");
    set_datum(e.data[0], "k");
    e.data[0].kind = static_cast<EventDatum::Kind>(9);  // memory corruption / bad cast
    e.data_count = 1;
    EXPECT_EQ(encode_event(e, buf, sizeof(buf)), 0u);
}

TEST(DecodeCommand, RejectsBadHeaderFields) {
    for (const auto& kv : std::vector<std::pair<std::string, std::string>>{
             {"seq", "16384"}, {"seq", "-1"}, {"sat_time", "-1"}, {"type", "5"}}) {
        EXPECT_FALSE(command_ok(to_json(with(command_fields(), kv.first, kv.second))))
            << "accepted " << kv.first << "=" << kv.second;
    }
}
