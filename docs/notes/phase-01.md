# Phase 1: Interfaces

## What was built (plain English)

The "language" every component speaks, in three forms that are checked against each other:

1. **JSON schemas** (`interfaces/*.schema.json`): one for the common header plus one per packet type: SENSOR, ACTUATOR, TELEMETRY, EVENT, COMMAND, COMMAND_ACK. They are the machine-readable form of DESIGN.md §6 and the single source of truth.
2. **C++ codec** for the flight software (`fsw/core/packets.h`, `json_codec.{h,cpp}`):
   - plain fixed-size structs for each packet;
   - **decoders** for what the fsw receives (SENSOR, COMMAND), built on jsmn;
   - **encoders** for what it sends (ACTUATOR, TELEMETRY, EVENT, COMMAND_ACK), writing with snprintf into a fixed buffer.
   - No heap anywhere. It lives in a new `ov_core` library that does **not** link FreeRTOS, so it runs in unit tests on the host.
3. **Python helper** (`interfaces/ovinterfaces/`): `sensor()`, `command()`, `build()`, `encode()`, `decode()`, `validate()` and `SeqCounter`. The simulator, ground segment and tests will all use it, so every Python component validates against the same schemas.

**Tests.** `docker compose run --rm --build fsw-build ctest` runs 42 tests in about 1.5 s:
- **39 GoogleTest cases.**
  - Decoder tests use valid fixtures and around 40 kinds of broken input: missing fields, wrong types, bad ranges, duplicate keys, truncated JSON, oversize packets, too many tokens.
  - Encoder tests re-parse the output and compare every field value, and check overflow safety at every buffer size.
  - Each encoded packet is saved to `build/encoded/`.
- **`schema_validate_cpp_encoded`** validates all saved packets against the schemas. This is the Phase 1 "done when".
- **`schema_validate_fixtures`** checks that the decoder test inputs are themselves valid packets.
- **`python_interfaces`** runs the pytest suite for the helper.

## Done-when check

```
ok   ack_accepted.json                        COMMAND_ACK     91 bytes
ok   ack_rejected_CRITICAL_FAULT_ACTIVE.json  COMMAND_ACK    123 bytes
ok   actuator_imaging.json                    ACTUATOR       165 bytes
ok   event_escapes.json                       EVENT          161 bytes
ok   telemetry_worst_case.json                TELEMETRY     1126 bytes
...
15/15 packets valid; by type: {'COMMAND_ACK': 6, 'ACTUATOR': 2, 'EVENT': 3, 'TELEMETRY': 4}
100% tests passed, 0 tests failed out of 42
```

**Proof that the check can fail.** In a throwaway container, `"RESTARTED"` was changed to `"RESTART"` in the C++ name table. All 39 C++ tests still passed, but `schema_validate_cpp_encoded` failed with `task_health/AdcsTask: 'RESTART' is not one of ['OK', 'MISSED', 'RESTARTED']`. The C++ tests check values and the schema check checks the contract, and they catch different bugs.

## Key design decisions and why

1. **Schemas are strict for producers, the fsw decoder is lenient on extra keys.**
   - Schemas use `unevaluatedProperties: false`, so an encoder typo like `"heatr_on"` fails validation.
   - The fsw decoders ignore unknown keys, so the simulator can add `"link": "radio"`, and future fields don't break old flight code.
   - The decoders are **strict about everything they do read**: every required field must appear exactly once with the right JSON type, integers must be written as integers, and NaN and Inf are rejected.
2. **Validation happens in Python, not in C++.**
   - A C++ JSON Schema library would need nlohmann/json plus a validator (both heap-heavy) just for tests.
   - Python's `jsonschema` is the reference implementation, and the sim and ground segment use it anyway.
   - ctest "fixtures" force the order: clean → C++ tests → validate. The validator also fails if a required packet type is missing, so an empty folder can't pass.
3. **Decoders only for inputs, encoders only for outputs.** The fsw never sends SENSOR or receives TELEMETRY, so that code would be dead weight on the STM32. The encoder "round trip" re-parses the output with a test-only JSON reader.
4. **The COMMAND `name` is any string in the schema, not an enum.** REQ-CMD-001 needs the fsw to answer `REJECTED / UNKNOWN_COMMAND`. If the schema rejected unknown names, tests couldn't send one through the normal path.
5. **Every fault and task always appears in `fault_counters` and `task_health`.** The packet shape doesn't change from second to second, which makes the dashboard and tests simpler. Worst case it is 1126 of the 2048 bytes.
6. **Float precision is chosen deliberately**: sat_time 3 decimals (ms), percentages and temperatures 2. That's finer than the sensor noise (σ = 0.3 %, 0.2 °C), so encoding never hides real information.
7. **Strings with escape characters are rejected by the fsw decoder.** None of the fsw's inputs (target names, command names) need them, and not unescaping keeps the parser tiny. The encoder *does* escape `"`, `\` and control characters, because event messages could contain them.

## ⚠️ Decisions the owner should confirm

> **Update (Phase 2 start):** the owner confirmed A and B as chosen. C is still open and must be decided before Phase 4.

These fill in gaps where DESIGN.md §6 lists a field but not its exact type. They're easy to change now, harder after Phase 3.

| # | Gap | What I chose | Alternative |
|---|---|---|---|
| A | `temp_trusted_c` when both sensors have failed (F_TEMP_BLIND) | `null` | send the last good value, or -999 |
| B | `last_cmd_seq` before any command has been received | `null` | -1 |
| C | **Fault log.** §5.1 says the 32-entry fault log is "included in telemetry", but the §6.4 TELEMETRY field list has no such field. **Not implemented.** | `TELEMETRY` follows §6.4 exactly | see below |

**C needs your decision before Phase 4.** 32 entries at about 45 bytes each is ~1.4 KB, and worst-case telemetry is already 1126 bytes, so it **would exceed the 2048-byte limit**. Options:
- (a) include only the last ~8 entries;
- (b) add a `fault_log` field sent at a lower rate, or a separate packet;
- (c) leave it out of telemetry, since every log entry is already sent as an EVENT and the ground can rebuild the log.

## Interview questions

1. **Why jsmn instead of a "normal" JSON library?**
   jsmn never allocates and never copies. It fills a fixed array of tokens (start/end offsets into the original text), and we read values straight from the buffer. Memory use is known at compile time (64 tokens), and anything bigger is rejected instead of growing a heap. Libraries like nlohmann/json build a DOM on the heap, which breaks the "no heap after init" rule.
2. **How do you know the C++ and Python sides agree?**
   Both are checked against the same JSON schemas. Every packet the C++ encoder produces in tests is validated by Python's jsonschema in the same ctest run, and the C++ decoder's test inputs are validated too. I proved the check works by planting a typo: C++ tests passed and the schema check failed.
3. **What happens if a corrupted or malicious packet arrives?**
   The decoder rejects it and leaves the output struct untouched. That covers oversize packets (> 2048 bytes), too many tokens, wrong types, out-of-range seq, NaN/Inf, duplicate keys and trailing garbage. There's a test for each. The fsw then just keeps using the last good SENSOR frame. Nothing can overflow a buffer: an encoder test tries every buffer size from 0 up and checks the byte after the end is never touched.
4. **Why is `seq` 14-bit?**
   It mirrors the CCSDS space packet header, where the sequence count is 14 bits and wraps from 16383 to 0. The ground uses it to spot dropped or duplicated packets. It is per source (sim, fsw, ground), not global.
5. **Why does the fsw ignore unknown JSON keys but the schema forbids them?**
   This is the robustness principle: strict in what you send, tolerant in what you accept. The schema catches *our* mistakes when producing packets. The flight decoder must not fail just because the simulator added a harmless tag like `link`. For the fields the fsw actually uses, the decoder is strict.
