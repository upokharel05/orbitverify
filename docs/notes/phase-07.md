# Phase 7: CI (GitHub Actions)

## What was built (plain English)

Automation that re-verifies all of OV-1 on every push, plus a nightly "fly a whole day with random failures" test.

| File | What it does |
|---|---|
| `.github/workflows/ci.yml` | Every push and PR, two jobs. **unit:** build the fsw with `-Werror`, 116 ctest tests (JUnit + GoogleTest XML with requirement tags), coverage of `fsw/core` (report only), a check that the flight-like binary contains **no test-hook code**, and 57 simulator tests. **system:** the full 18-test campaign against a freshly built stack. Both upload `results/` as artifacts; the system job writes the traceability table into the job summary. |
| `.github/workflows/nightly.yml` | 09:00 UTC daily, plus a manual trigger with an optional seed: the 24 h mission run. |
| `tests/system/mission.py` + `test_nightly.py` | DESIGN §9.4: one simulated day, every fault kind injected once at a random time with random parameters, **seeded by the date**. The harness plays the ground segment: NOOP each pass, RESET_FAULTS after a sensor fault is removed, RESUME_NORMAL when SAFE and healthy. |
| `tools/ci_summary.py` | Requirement traceability: per requirement, unit evidence (GoogleTest XML properties) + system evidence (results JSON) → verdict, plus coverage. A requirement whose required verification method has no tests shows FAIL, not a silent pass. |
| `README.md` | Minimal, with CI and nightly badges. The full README is Phase 14. |

**The nightly run fits CLAUDE.md's "exactly one @requirement per test" rule.** The day is flown **once** (a module-scoped fixture), then five checks run against that one recording, each tagged with the requirement its fault exercises:

| Check | Requirement | What it asserts over the day |
|---|---|---|
| battery drain | REQ-PWR-002 | F_BATT_CRIT → SAFE ≤ 5 s; the battery never truly empties; no battery alarm before the drain |
| sensor faults (dead, stuck, offset) | REQ-SEN-001 | each detected ≤ 61 s after injection; every declared sensor failure has an injected cause |
| hot environment | REQ-THM-002 | each F_TEMP_HOT episode clears; camera off during it; no HOT before or after; no COLD |
| task freeze | REQ-WDG-001 | the frozen task is restarted; **no other** restart all day; telemetry for ≥ 99.9 % of the day's sat-seconds (the fsw never stopped) |
| comms blackout | REQ-COM-001 | no command crosses the blackout; F_COMMS_LOST fires **exactly** when the time since the last real contact reaches 8 h, computed from the recording |

## Done-when check

**Local rehearsal** of everything CI runs (exact commands, final code):
```
unit job:   116/116 ctest; coverage lines 99.2 %, branches 89.4 %; "no test-hook symbols: OK"; 57/57 sim tests
system job: 18 passed in 327 s
nightly:    seed 20261217: 86400 sat-s flown in 182 s, 5 passed
            seed 20270101: 86400 sat-s flown in 181 s, 5 passed
summary:    all 12 requirements ✅ PASS (see results/summary.md)
```

**On GitHub** (the owner approved pushing `main` and the demo branch):

1. **Push → green.** `main` @ `a84d21d`, run [50219364926](https://github.com/upokharel05/orbitverify/actions/runs/50219364926): unit job ✅, system job ✅. (The first green run was `a67a387`: unit 2.5 min, system 5.6 min.)
2. **Deliberately broken commit → red on the right requirement.** Branch `ci-demo/broken-threshold` changed only `kBattCritSetPct` 20 → 15. Run [50219385552](https://github.com/upokharel05/orbitverify/actions/runs/50219385552) failed, and the annotations name **only REQ-PWR-002**:
   ```
   == Build + unit tests + coverage: failure
      [Requirement not verified] REQ-PWR-002: see the job summary table
   == System tests (requirements): failure
      [Requirement not verified] REQ-PWR-002: see the job summary table
      [REQ-PWR-002 test_critical_battery_enters_safe_within_5s] tests/system/test_power.py:50: AssertionError
      last fsw events: ... t=10 F_BATT_LOW_SET ... | t=432 F_BATT_CRIT_SET ... | t=432 MODE_CHANGE NORMAL -> SAFE
   ```
   The demo branch was deleted afterwards (owner's choice); the red run stays in the Actions history.

### What the GitHub runs taught us (fixed in follow-up commits)

- **A red unit job hid the system picture.** The first demo run turned red in the unit job and skipped the system job, so CI didn't say which requirement broke. Fixes:
  - FDIR unit tests are tagged with the requirement they exercise;
  - each job writes a requirement summary;
  - the system job runs unless the run is cancelled;
  - the summary's verdict logic: any failing evidence → FAIL; required-but-missing → FAIL; a method not run in this job → PENDING, never a false "all verified".
- **Failures need to be readable without the raw logs** (GitHub only serves logs to signed-in users). Each failed system test now emits an `::error` annotation with its requirement, assertion and last fsw events, and each unverified requirement gets one too.
- **Test isolation.** The first demo also failed REQ-MODE-002: its negative test created a critical fault by starting at 18 % battery, which isn't critical with the threshold broken to 15 %. It now starts at 10 %, so it depends only on MODE-002's own rule.
- **Actions moved to current majors** (checkout/setup-python/upload-artifact v7, download-artifact v8) to clear the Node.js 20 deprecation warnings.
- **My own process slip:** one commit was pushed with a syntax error in `conftest.py`. A shell heredoc mangled ``/`
` escapes, and my check's output went through a pipe that hid the failing exit code. It was fixed within minutes, and commits are now gated on `py_compile` + `pytest --collect-only` exit codes.

### Open item

- **One unexplained CI failure.** Run [50202630427](https://github.com/upokharel05/orbitverify/actions/runs/50202630427) (`9f3ac16`) failed in the system job. The same test code passed on GitHub before and after, and many times locally. Its logs need a GitHub login and the annotations didn't exist yet, so the failing test is unknown. With annotations in place, the next occurrence will name it. Owner can check: open that run's *System tests* job (signed in), or download its `system-results` artifact (`results/failures/` holds the evidence).
- **The nightly workflow hasn't run on GitHub yet.** It's scheduled for 09:00 UTC and can be started now from the Actions tab → *Nightly mission* → *Run workflow*. Locally it passed with two seeds.

## Problems found and fixed

1. **`/recording` didn't scale to a full day.**
   - *Symptom:* the first 24 h run died with HTTP timeouts, and the simulator was left flying alone with 1 GB of memory.
   - *Cause:* every packet was stored as a Python dict, and every "since N" query scanned the whole buffer. All of it ran on the single event loop, so the clock and API stalled as the day grew.
   - *Fix:* store each packet's raw JSON text (~5× smaller) in a list indexed by `rec_seq`, so "since N" is O(1) to find. Serve `/recording` by joining the stored strings, with no re-encoding.
   - A unit test now checks 200 000 records polled in < 5 ms.
2. **The mission harness hammered the API.** Polling `/state` plus the recording 20 times a second meant the wrong data at the wrong rate. `/state` now carries the fsw's latest telemetry, so the loop polls one small endpoint and pulls the recording every 5 s.
3. **Occasional 15 s HTTP hangs on Windows.**
   - *Diagnosis:* I added diagnostics to the sim (slow-request middleware, stalled-tick warning). The sim logged *nothing* slow, so the hang was in transit: a new TCP connection per request through Docker Desktop's port forwarder, about 20 times a second.
   - *Fix:* one persistent keep-alive connection; reconnect when idle > 2 s (uvicorn closes at 5 s); retry **GETs only** once with a printed warning. POSTs (faults, commands) are never resent, because they could apply twice.
4. **A latent harness bug the faster connection exposed.** `Sat.command()` found "the ACK for cmd_seq N" across all records, so a deliberate *replay* of cmd_seq 1 could pick up the first command's old EXECUTED ACK. It now only looks at records that arrived after sending.
5. **A wrong check in the mission.** I assumed F_TEMP_HOT clears only after the hot environment is removed. With a +45 °C sink, eclipses cool OV-1 below 40 °C while the fault is still injected, so several set/clear episodes are correct hysteresis. The check now verifies every episode.
6. **Small ones:**
   - a YAML syntax error (`: ` inside an unquoted scalar), caught by validating locally before any push;
   - the summary tool couldn't print emoji on a Windows console;
   - an empty `OV_MISSION_SEED` (the CI default) wasn't treated as "today".

## Key design decisions and why

1. **Two CI jobs, unit then system.** Unit results arrive in ~5 min, and a compile or logic error fails fast without spending the system job. The system job reuses the unit artifacts for the traceability table.
2. **CI runs exactly what developers run.** Same compose files, same `pytest` command, same `tools/coverage.sh`. Nothing is CI-only, so a red CI reproduces locally with one command.
3. **The test-hook check is a CI step.** "Hooks must not exist in normal builds" (CLAUDE.md) is enforced on every push with `nm`, not just stated.
4. **The nightly seed is the date, and replayable.** A failing night can be re-flown bit-for-bit with `OV_MISSION_SEED=YYYYMMDD` (locally or via the manual trigger).
5. **The nightly checks look for *absence* too.** Every alarm must have a cause (no restarts or sensor failures that weren't injected; F_COMMS_LOST exactly when due, computed from real contacts). A mission run that only checked "the expected events happened" would miss false alarms.
6. **The job summary is the traceability matrix.** Each CI run states, per requirement, the evidence and verdict, linked to a commit SHA. That's what a verification lead wants to see, and it's the seed of the Phase 9/10 dashboard.

## Interview questions

1. **What happens when you push a commit?**
   GitHub Actions runs two jobs:
   - **unit:** builds the flight software with warnings as errors, runs 116 unit tests, reports coverage, proves the test hooks aren't in the flight build, and runs 57 simulator tests;
   - **system:** builds the whole stack and runs the 18 system tests in about 5 minutes.

   The job summary then shows a table of all 12 requirements with unit evidence, system evidence and a verdict. If I broke a threshold, the matching requirement shows red.
2. **What does the nightly test add that per-push CI doesn't?**
   Interaction and endurance. Per-push tests isolate one fault each, from a clean boot. The nightly run flies 24 h with every fault kind at random, date-seeded times. Faults overlap with eclipses, passes, SAFE periods and each other, and the harness acts as the ground (NOOPs, resets, resumes). It checks that each fault was handled, that the battery never emptied, and that nothing else went wrong.
3. **How do you debug a nightly failure?**
   - Download the run's artifacts: results JSON, JUnit, and the full packet recording for any failed test.
   - Re-fly the identical day locally with `OV_MISSION_SEED=<that date>`: the faults, their times and parameters are a pure function of the seed, and lock-step makes the fsw process every second exactly once.
4. **Your first 24 h run crashed. Why?**
   The simulator's packet recording scanned its entire buffer on every "what's new since N" query, and stored each packet as a Python dict. That's fine for a 5-minute test; at 180 000 packets it ate 1 GB and stalled the event loop. I changed it to raw JSON strings in a list indexed by sequence number, so each query is O(1) to find and the response needs no re-encoding, and added a scaling unit test. A short-test-only campaign would never have found it; that's why a long endurance run is worth having.
5. **How do you stop a test harness from hiding real problems when you add retries?**
   I retried only what is provably safe (idempotent GETs, once) and printed a warning every time. POSTs that change state (inject a fault, send a command) are never resent. Before adding the retry, I made the server log slow requests, so I could show the sim was healthy and the hang was in the transport. If the sim really stalls, the retry times out too and the test fails.
