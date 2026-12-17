# Phase 6: System tests (pytest)

## What was built (plain English)

An automated test campaign that flies the real flight software against the simulator and checks every requirement, the way a verification engineer would on a flatsat.

| Piece | What it does |
|---|---|
| `tests/system/conftest.py` | Starts the stack once (`docker compose up -d --build`, fsw built with `OV_TEST_HOOKS=ON`). Gives every test a fresh scenario and a freshly booted fsw. Enforces exactly one `@requirement` per test with an ID from `requirements.yaml`. Writes `results/run-<timestamp>.json` (DESIGN §9.3) and prints a requirement → verdict table. |
| `tests/system/ovtest.py` | The toolkit. `Sat.boot()`, faults, commands over the real radio uplink, the freeze hook, `/recording` reading, and waiting with **deadlines in sat_time** (the wall clock is only a safety net against a dead stack). |
| `tests/system/test_*.py` | 18 tests, one file per subsystem, covering all 12 requirements plus negative cases. |
| `pytest.ini` | Markers, JUnit to `results/junit-system.xml`, nightly excluded by default. |
| `sim/ovsim/events.py` | Tool listing pass and overflight windows (JSON), so tests can start just before a pass or an overflight instead of flying hours to reach one. |
| Small sim additions | Sensor faults accept `"sensor": "both"` (REQ-SEN-002). `/state` reports image truth (which target each image was taken over). |

**Every test boots the fsw from scratch:** stop the fsw → `/scenario/reset` (fixed seed 42) → start the fsw → wait for its self-check event. Because of that order, `/recording` only contains the new instance's packets, and no state leaks between tests.

## Done-when check

**All 12 requirements pass locally: three back-to-back full runs, 18/18 each** (final configuration: lock-step, 600x max):

```
== run 1: 18 passed in 324.23s (0:05:24)
== run 2: 18 passed in 307.57s (0:05:07)
== run 3: 18 passed in 285.39s (0:04:45)

=================== Requirement verification (system tests) ===================
  REQ-MODE-001   PASS (2 tests)     REQ-THM-002    PASS (1 test)     REQ-COM-001    PASS (1 test)
  REQ-MODE-002   PASS (2 tests)     REQ-SEN-001    PASS (3 tests)    REQ-CMD-001    PASS (1 test)
  REQ-PWR-001    PASS (1 test)      REQ-SEN-002    PASS (1 test)     REQ-WDG-001    PASS (2 tests)
  REQ-PWR-002    PASS (1 test)      REQ-THM-001    PASS (1 test)     REQ-PAY-001    PASS (2 tests)
```

**Breaking a threshold makes the matching test fail.** Temporary build, never committed: `kBattCritSetPct` 20 → 15 and `kHeaterOnBelowC` 0 → −2:
```
test_power.py:50:  AssertionError: SAFE at 432, deadline 277
test_thermal.py:30: AssertionError: heater off below 0 C at t=[769.0, 773.0, 774.0, ...]
  REQ-PWR-002    FAIL
  REQ-THM-001    FAIL
```
`params.h` was restored from git afterwards (0-line diff).

## How each requirement is verified

| Requirement | Test idea (all timing from packet sat_time) |
|---|---|
| MODE-001 | MODE_CHANGE STARTUP→NORMAL within 30 s of the fsw's first SENSOR (boot time derived from its own telemetry: `sat_time − contact_age`). Negative: battery 20 % → self-check fails → SAFE. |
| MODE-002 | ENTER_SAFE in a pass; fly to the next pass (opportunities don't release SAFE); RESUME_NORMAL → NORMAL. Negative: RESUME during a critical battery → REJECTED `CRITICAL_FAULT_ACTIVE`. |
| PWR-001 / PWR-002 | `battery_drain` → F_BATT_LOW / F_BATT_CRIT. Checks: never declared before 10 s of the condition, and camera off / SAFE by the requirement's deadline. |
| THM-001 | Two orbits from a cold start: no moment where trusted < 0 °C with the heater off (or > 5 °C with it on) for longer than the 2 s switching latency. The heater must toggle both ways, or the test didn't exercise anything. |
| THM-002 | `env_hot` → F_TEMP_HOT. Same persistence/deadline check; camera and heater off. |
| SEN-001 | Parametrized: **dead**, **stuck**, **offset** sensor → detected ≤ 60 s from when the fsw first saw the bad reading. Afterwards trusted temperature = the healthy sensor and no SAFE. |
| SEN-002 | Both sensors dead → BLIND + SAFE. The heater follows 600 s on / 1200 s off from the BLIND time (±3 s at edges). |
| COM-001 | One long test: a NOOP at a Davis pass, then silence. F_COMMS_LOST at NOOP + 8 h (±2 s, **not** boot + 8 h, which proves contact restarts the timer). Radio off for 10 s then on; F_COMMS_LOST_SAFE at NOOP + 12 h; SAFE. |
| CMD-001 | One pass, 9 commands (NOOP, unknown, replayed seq, wrong-mode ×3, ENTER_SAFE, RESET_FAULTS, RESUME). Each ACK ≤ 2 s after the sim forwarded it; the right status and reason; exactly one ACK per command. |
| WDG-001 | Freeze hook on TcsTask → restarted ≤ 5 s after it stopped checking in, and it works again (health OK, heater control). Three freezes → F_TASK_FROZEN_SAFE → SAFE. One freeze → no SAFE. |
| PAY-001 | Longest overflight (Amazon, 72 s): images exist, **all** taken over that target (sim truth), inside the window, with battery > 50 %, temps in limits and no faults. Negative: battery 45 % → no images, no IMAGING. |

## Problems found and fixed

1. **CmdHandlerTask was restarted ~5 s after every boot** (a flight software bug).
   - *Symptoms:* in the first run, `F_TASK_FROZEN` was active right after boot. That blocked IMAGING ("no active faults"), so PAY-001 got no images, and it changed the behaviour PWR-002/COM-001 expected.
   - *Cause:* CmdHandler blocked on its queue with a real-time timeout of "0.5 sat-s at the current speed", computed when the wait started. Boot runs at 5× (100 ms), then the test switches to 300×. The watchdog then judges every 3.3 ms while CmdHandler sleeps for what is now 30 sat-s.
   - *Fix:* CmdHandler is woken every sat-second like every other task, plus immediately by SensorTask when a command is queued. It drains the queue without blocking, so there's no real-time wait whose length depends on a speed that can change mid-wait.
   - *Proof:* 3 of 3 boots restarted it before the fix, 0 of 3 after.
2. **Asserting implementation details instead of the requirement** (a test bug).
   - *Symptom:* the persistence tests first checked "fault declared 9–11 s after the last OK reading". A repeat run failed PWR-002 with 12 s.
   - *Cause:* the fsw had skipped one sat-second at 300× (known since Phase 3). It never saw that reading, so its window started 1 s later, and SAFE was still within the requirement's deadline.
   - *Fix:* the tests now assert exactly what `requirements.yaml` defines: never declared before 10 s of the condition, and the response by (latest possible start) + 10 + 5. They also handle 2-decimal telemetry rounding (a reading of 19.996 % prints as 20.00).
   - *Proof:* this still fails on a broken threshold (`SAFE at 435, deadline 286`).
3. **Stuck-sensor test** compared the sim's 3-decimal stuck value to 2-decimal telemetry, so it never matched. It now looks for the moment sensor 1 starts reading a constant value.
4. **Intermittent false watchdog restarts → lock-step co-simulation** (an architecture change, decided by the owner).
   - *Symptom:* even after fixes 1–3, about 1 full run in 2 had 1–3 failures.
   - *Evidence:* new failure capture saves the whole recording to `results/failures/`. It showed TelemetryTask/CommsTask restarted 3× within an hour, then `F_TASK_FROZEN_SAFE`. In the same seconds EPS (priority 4) ran almost every second, while priority 2–3 tasks were silent for 8–18 sat-s: **priority starvation**.
   - *Root cause:* **sim time free-ran.** Each sat-second gave the fsw a fixed slice of real time (3.3 ms at 300×). Host stalls of ~70–150 ms (Docker Desktop/WSL2) starved the low-priority tasks for many sat-seconds, and the watchdog correctly called them frozen. A soak at 300×, 200× and 150× showed the stalls at every speed. Slowing down only made them rarer; it would take ~20× to be safe (suite > 1 h).
   - *Fix (owner's choice):* **lock-step co-simulation** (`sim/ovsim/server.py` `LockStep`, DESIGN §8.1). The sim sends SENSOR(t) and waits for the fsw's TELEMETRY(t), the last thing the fsw does each cycle, before stepping. Speed becomes a maximum. If the fsw is silent the clock steps after 0.5 s; after 3 misses it free-runs until the fsw is back.
   - *Result:* 100.00 % telemetry coverage (48 884 / 48 884 sat-seconds), 0 false restarts. 300× set → 299× achieved; 600× set → ~500× achieved, also with 0 restarts. That lifted the Phase 4 limit of 300×, so tests now default to 600×.

## Key design decisions and why

1. **Lock-step co-simulation** (problem 4). The fsw finishes every sat-second before time moves on, so tests see each second exactly once. The real-time behaviour of the flight code is still exercised by the RTOS. What lock-step removes is the *test-rig artefact* of a host stall stealing sat-seconds from the fsw. (Real-time margins on real hardware are a Phase 13 HIL question.)
2. **A fresh fsw boot per test** (stop → reset → start). Tests are independent and deterministic: fixed seed, fresh FDIR state, `/recording` holding only this instance. It costs ~3 s per test.
3. **Timing measured in the fsw's own time.** Docker takes ~1 s of real time to start a process, so "boot" means the fsw's first SENSOR, derived from its telemetry. Command latency is measured from when the sim forwarded the command.
4. **Start near the interesting moment.** `ovsim.events` gives pass and overflight windows, so a command test boots 2 minutes before a pass and an imaging test 10 minutes before an overflight. That avoids flying up to 8 h to reach one.
5. **Commands go through the real radio path** (UDP 6002 → sim radio gating → fsw), never a back door. Command tests run at 20–60× while in contact, so the pass doesn't end mid-session.
6. **Test the requirement, not the implementation** (problem 2). The persistence helper encodes the definition in `requirements.yaml`, once.
7. **Negative tests for each mode-related requirement**: a failed self-check, RESUME refused while critical, no imaging at low battery, a single freeze doesn't cause SAFE. Unit tests already cover look-alike false alarms in detail.

## Notes and limits

- **Speed:** 600× *maximum* by default (lock-step: the fsw sets the pace, ~500× here). A full run takes ~5 min. Command tests drop to 20–60× during their pass.
- **Failure evidence:** a failed test saves the full recording to `results/failures/<test>.json` and prints its last 40 events. CI should upload these as artifacts.
- **PWR-001 and THM-002 are satisfied twice over.** IMAGING already requires battery > 50 % and temperature ≤ 45 °C, so the camera is off before FDIR's 30 % / 45 °C response. The tests assert the requirement's observable outcome; the FDIR response itself (camera inhibit) is also unit-tested.
- **The test runner is host-side Python** (`.venv`, only pytest). CI (Phase 7) uses the same command on a Linux runner.

## Interview questions

1. **How do you make system tests deterministic when there are real processes and real-time scheduling?**
   - A fixed simulator seed and a fresh fsw boot per test.
   - All assertions in sat_time from packets, never the wall clock.
   - Tolerances derived from the requirement's own definition, not from what one run happened to show.

   The one real-time-dependent effect (a skipped sat-second under load) is handled by the persistence helper, which asserts the requirement's worst case.
2. **A test failed once in three runs. What did you do?**
   I didn't loosen a number or add a retry; I worked out which component was wrong, each time. I looked at the data: the fsw never received the sample for one second, so its 10 s window started a second later. Then I checked what the requirement actually says ("within 5 s of the condition having persisted 10 s"): the behaviour met it, and my assertion was stricter than the requirement. I rewrote the check to encode the requirement exactly, including 2-decimal rounding, and re-proved it still fails on a broken threshold.
3. **What's the difference between your unit and system tests?**
   Unit tests check pure logic in milliseconds: every monitor, every row of the mode table, every command in every mode. System tests check the integrated behaviour: real RTOS tasks, the UDP links, the radio gating, timing in sat_time. Each catches what the other can't. The CmdHandler restart bug only appears with real scheduling and a speed change, so no unit test could have found it.
4. **How do you prove your tests would catch a real regression?**
   Mutation: I broke two thresholds in `params.h` (critical battery 20 → 15 %, heater on below 0 → −2 °C) in a temporary build. Exactly the matching requirement tests failed, with messages pointing at the cause (`SAFE at 435, deadline 286`). Then I restored the file from git.
5. **How does a test reach a rare situation, like a pass, without flying for hours?**
   A tool computes pass and overflight windows from the same orbit model the simulator uses. The test resets the scenario to 2 minutes before a pass (or 10 before an overflight), boots the fsw there, then lowers the speed while in contact. The 12 h comms-loss test is the one deliberately long test (~2.5 min at 300×).

6. **Your tests were flaky about half the time. How did you fix that without just adding retries?**
   1. I made failures leave evidence: the whole packet recording is saved on failure.
   2. The evidence showed the low-priority tasks starved for several sat-seconds while higher ones ran, and the watchdog then (correctly) restarted them.
   3. The cause was the test rig, not the flight code: simulator time ran on its own clock, so a host stall stole CPU time from the fsw while sat-time kept moving.
   4. I measured that lower speeds only made it rarer, and proposed lock-step co-simulation: the sim waits for the fsw's last telemetry of each second before stepping.

   After the owner approved it, coverage went to 100 %, false restarts to 0, and three full runs passed in a row. As a bonus the suite could run faster, since speed became a maximum instead of a hard rate.
