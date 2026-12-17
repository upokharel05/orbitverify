# Phase 5: Unit tests (GoogleTest)

## What was built (plain English)

A unit-test suite that pins down the flight software's decision logic, plus a coverage report that shows what the tests actually exercise.

- **Coverage tooling** (`tools/coverage.sh`, CMake option `OV_COVERAGE`):
  - builds a separate instrumented tree (gcc `--coverage`, `-O0`) and runs `ctest`;
  - lcov produces a per-file summary plus an HTML report in `results/coverage/` (`coverage.info` for CI artifacts);
  - **report only, no threshold** (DESIGN §10);
  - only `fsw/core` is measured: the pure logic. `tasks/` and `hal/` need the RTOS and the network, so the system tests (Phase 6) cover them.
- **New tests**, all pure logic (no FreeRTOS, no network):
  - `test_fdir_monitors.cpp`: one block per fault monitor. Does it set at the right time, *not* set on look-alikes, apply its response, and clear only by its own rule?
  - `test_mode_commands.cpp`: **tables**. Every §4.4 transition is a row (31 rows). Every command in every mode is a row (36 rows), checked against §6.6/§6.7.
  - Robustness edges found by coverage: a buffer bigger than 2048, absurd numbers, a corrupt enum, bad COMMAND headers.
- **Requirement tags:** `OV_REQUIREMENT("REQ-…")` (`tests/unit/requirement.h`) records the ID as a GoogleTest property, so it appears in the JUnit XML that Phase 7's traceability matrix will read. All four requirements that `requirements.yaml` marks `unit` are covered:

| Requirement | Tagged unit tests |
|---|---|
| REQ-THM-001 heater hysteresis | 3 |
| REQ-SEN-001 sensor failure detection + continue on healthy | 6 |
| REQ-CMD-001 ACK + reject with reason | 4 |
| REQ-PAY-001 imaging conditions | 3 |
| (also) REQ-MODE-001, REQ-MODE-002, REQ-SEN-002 | 1 each |

## Done-when check

```
100% tests passed, 0 tests failed out of 116
Total Test time (real) =   1.43 sec            (limit: 5 s)

Summary coverage rate (fsw/core):
  lines......: 99.2% (842 of 849 lines)
  functions..: 100.0% (120 of 120 functions)
  branches...: 89.4% (775 of 867 branches)
HTML report: results/coverage/index.html
```

Progress during the phase: lines 96.6 % → 99.2 %, branches 84.2 % → 89.4 %.

The 7 lines still uncovered are all unreachable through the public API, kept on purpose as guards:
- the JSON writer's nesting overflow/underflow guards (our packets nest at most 2 deep);
- the FDIR event-budget overflow path. A test proves the worst realistic cycle uses 9 of the 12 event slots.
- a compiler-required `return` after an exhaustive `switch`.

## Bugs the tests found (and fixed)

1. **RESUME_NORMAL could cancel a brand-new SAFE request.**
   - *Found by:* one row of the mode table.
   - *Problem:* in SAFE, if an accepted RESUME_NORMAL and a new FDIR SAFE request arrived in the same cycle, OV-1 resumed. FDIR's request is edge-triggered (sent once), so it was lost and OV-1 stayed in NORMAL with a critical problem.
   - *Fix:* RESUME is honoured only if no SAFE request arrived that cycle. SAFE beats everything (§4.4).
2. **F_TEMP_BLIND was cleared in two places.**
   - *Found by:* coverage (one clear was unreachable).
   - *Problem:* RESET_FAULTS cleared it directly. With both sensors still dead, that made it flap clear → set in one cycle, with a misleading CLEAR event.
   - *Fix:* there's now one place: the sensor monitor clears BLIND when it sees a healthy sensor.
3. **Real gaps that had no test:** the F_TEMP_COLD SAFE tier and its clear, "blame the stuck sensor" in a disagreement, battery isolation in eclipse, and the plain path through the heater decision.

## Key design decisions and why

1. **Coverage measures `fsw/core` only.** Unit tests are for pure logic. Measuring tasks/HAL with unit tests would mean faking the RTOS and sockets, which tests the fakes, not the flight code. Those paths are covered end to end by the system tests.
2. **Tables for the mode machine and commands.** Each row is one sentence of DESIGN.md, so a reviewer (or an interviewer) can check the tests against the spec line by line, and a missing case is visible as a missing row. The table is what found bug 1.
3. **Test the look-alikes, not just the happy path.** A fault monitor that never fires is useless, but one that fires falsely puts the spacecraft in SAFE for nothing. Every monitor has a "must NOT trigger" test:
   - noise dips under 30 %;
   - a 9 s temperature spike;
   - a brief sensor disagreement;
   - **two steady, healthy sensors in thermal equilibrium** (they must not be called frozen);
   - restarts more than an hour apart.
4. **Requirement IDs live in the tests themselves**, via test properties. The link from requirement to test can't drift away from the code into a spreadsheet.
5. **No coverage threshold.** A threshold rewards writing tests for lines instead of behaviour. The report is used to *find* untested behaviour, which is how bugs 2 and 3 were found.

## Interview questions

1. **What's your unit-test coverage, and what does it not cover?**
   99.2 % of lines and 89.4 % of branches of the flight logic (`fsw/core`), with every function exercised. It doesn't cover the RTOS tasks and the HAL: those are tested by system tests against the simulator, because unit-testing them would mean testing fakes. The 7 uncovered lines are defensive guards that the public API can't reach. I documented each instead of contorting the code to hit them.
2. **Is 100 % coverage the goal?**
   No. Coverage tells you what *wasn't* run, not whether what *was* run is right. A line can be covered by a test with no useful assertion. I used it as a search tool: it pointed at the untested COLD SAFE tier and at dead code that turned out to be a design smell (BLIND cleared in two places). The behavioural tests, like the mode table, found the more serious bug.
3. **How do you test that a fault detector doesn't give false alarms?**
   By feeding it the look-alikes: noise around a threshold, spikes shorter than the persistence window, a hysteresis band, and for sensors, two healthy sensors that both sit still in equilibrium. The "frozen sensor" rule needs the *other* sensor to move > 0.5 °C as evidence; without that check, a quiet thermal environment would fail both sensors and blind the spacecraft.
4. **How do requirements connect to tests?**
   Each test that verifies a requirement calls `OV_REQUIREMENT("REQ-…")`. GoogleTest records it as a property in the JUnit XML, and CI will turn that into the traceability matrix (requirement → tests → pass/fail). System tests use the same IDs via a pytest marker. The ID lives next to the assertion, so it can't go stale in a separate document.
5. **Tell me about a bug your tests found.**
   The mode table had a row "RESUME_NORMAL and a new FDIR SAFE request in the same cycle → stay SAFE". It failed: the code resumed. FDIR sends SAFE requests once (edge-triggered, so a later resume can stick), so the request was simply lost, and the spacecraft would have stayed in NORMAL with a critical fault. The fix is one condition, and the row now guards it. It was found by writing the spec as a table, before anyone hit it in flight.
