# Phase 4: Remaining flight software logic

## What was built (plain English)

OV-1 can now protect itself and take orders. The flight software has all 11 tasks of DESIGN §4.2, and the simulator can break things on purpose and models the radio link.

**Flight software** (pure logic in `fsw/core/`, unit-tested without the RTOS; thin tasks in `fsw/tasks/`):

| Piece | What it does |
|---|---|
| `core/fdir` + FaultMgrTask (prio 6) | All §5.2 monitors: battery low/critical, temp sensor out-of-range / frozen / disagreeing, blind, cold, hot, comms lost (8 h / 12 h), task frozen. Time-based persistence, separate set/clear thresholds, tiered responses, an EVENT + counter + log entry for every set / escalate / clear. 32-entry in-memory fault log. |
| `core/mode_manager` + ModeMgrTask (5) | The full §4.4 machine: STARTUP, NORMAL, IMAGING, DOWNLINK, SAFE. Priority SAFE > DOWNLINK > IMAGING. Only an accepted RESUME_NORMAL leaves SAFE. |
| `core/commands` + CmdHandlerTask (6) | NOOP, ENTER_SAFE, RESUME_NORMAL, RESET_FAULTS, REQUEST_DOWNLINK. Duplicate/old `cmd_seq` rejected. Exactly one ACK per command, with a reason when REJECTED. |
| PayloadTask (3) | IMAGING: camera on, one image every 30 s while storage has room. Storage estimate books every image at the worst case (15 MB). |
| CommsTask (3) | DOWNLINK transmission and accounting at 2 MB/s. F_COMMS_LOST tier 1: radio off 10 s, then on. |
| WatchdogTask (7) | Every task checks in each cycle. 3 missed judgements → delete + re-create the task in its static memory. |
| Test hook (`-DOV_TEST_HOOKS` only) | UDP 5003 `{"hook":"freeze_task",...}`. Verified absent from the normal binary: `nm` finds 0 hook symbols in the normal build and 6 in the test build. |

**Simulator** (`sim/ovsim/`):
- **`/faults`:** inject or clear `battery_drain`, `solar_failure`, `temp_sensor_stuck` / `dead` / `offset`, `env_hot`, `env_cold`, `comms_blackout`.
- **Radio rules:** traffic crosses the radio only if a station sees OV-1, the fsw radio is on, and there's no `comms_blackout`.
  - Uplink: ground COMMANDs arrive on :6002 and are forwarded to the fsw only then.
  - Downlink: TELEMETRY/EVENT/ACK go to ground :6001, tagged `link: radio`.
  - EGSE: a copy of all fsw output always goes to :6003, tagged `link: egse`.
- **`/recording`:** every fsw packet plus every ground command, in order, with a monotonic `rec_seq`.

**Tools:** `tools/ovctl.py`, a stdlib-only CLI for driving the stack: state, faults, commands with ACK, events, wait-mode.

**Tests:**
- fsw ctest: 83 tests (26 new: every FDIR monitor's main path, commands, the full mode machine, payload, comms).
- sim: 48 tests (11 new: faults, radio gating, recording).
- All pass.

## Done-when check

Normal (flight-like) build at 300×. A 30 W `battery_drain` injected by hand, cleared once SAFE, then the battery recovers and RESUME_NORMAL is sent:

```
t=    4186  WARN  F_BATT_LOW_SET           battery < 30% for 10 s: imaging stopped
t=    4744  CRIT  F_BATT_CRIT_SET          battery < 20% for 10 s: SAFE
t=    4744  WARN  MODE_CHANGE              NORMAL -> SAFE              (same sat-second; REQ-PWR-002 allows 5 s)
  RESUME_NORMAL at t=23131 (battery 29 %)   -> ACK REJECTED CRITICAL_FAULT_ACTIVE
  RESUME_NORMAL at t=35519 (battery 39.4 %) -> ACK REJECTED CRITICAL_FAULT_ACTIVE   (dipped below 40 % in eclipse)
t=   31650  INFO  F_BATT_LOW_CLEAR         battery > 40%
  RESUME_NORMAL at t=52564 (battery 56 %)   -> ACK ACCEPTED
t=   52565  INFO  F_BATT_CRIT_CLEAR        RESUME_NORMAL with battery > 40%
t=   52565  INFO  MODE_CHANGE              SAFE -> NORMAL
```

- **Command → ACK latency** (forwarded by the sim → ACK stamped): **0–1 sat-s** (REQ-CMD-001: ≤ 2 s).
- **Watchdog with the test-hook build:** three 20 s freezes of TcsTask. Each was restarted **4–5 sat-s** after the hook (REQ-WDG-001: within 5 s), and the third restart within an hour escalated to SAFE:
  ```
  t=1205 TEST_HOOK_FREEZE -> t=1209 TASK_RESTART TcsTask, F_TASK_FROZEN_SET
  t=2452 TEST_HOOK_FREEZE -> t=2457 TASK_RESTART ...
  t=3675 TEST_HOOK_FREEZE -> t=3679 TASK_RESTART ..., F_TASK_FROZEN_SAFE, MODE_CHANGE NORMAL -> SAFE
  ```
  The restarted TcsTask kept controlling the heater (4 more toggles).
- **A normal 2-minute run at 300×** also showed autonomous IMAGING → NORMAL → DOWNLINK → NORMAL.

## Problems found and fixed (the interesting part)

1. **False watchdog restarts → OV-1 went SAFE for no reason.**
   - *Symptom:* healthy priority 2–4 tasks were restarted in clusters, then escalated to SAFE.
   - *First guess, measured, wrong:* "the sim's catch-up sends SENSOR bursts". Limiting the catch-up didn't change the restart rate, and it capped the sim's pace, so it was reverted.
   - *Diagnosis with temporary instrumentation:* it measured notify spacing and the lowest-priority task's start latency. That found two real mechanisms:
     - **Trigger.** The watchdog judged once per *sat-second*, but CPU is a *real-time* resource. When sat-seconds briefly arrive faster than nominal, a lower-priority task can't run between judgements and looks frozen. **Fix:** the watchdog judges at most once per nominal period of real time (RTOS ticks). A really frozen task still gets restarted after 3 judgements.
     - **Storm.** The HAL `printf`'d EVENTs. The watchdog deletes a task with `pthread_cancel` (POSIX port); if that happens *inside printf*, glibc's stdout lock is never released, so every later printf hangs and the new instance gets restarted again and again. **Fix:** no stdio in tasks; the HAL logs with `snprintf` + one `write(2)`.
   - *Result at 300×:* 21 false restarts in 2 min → **0**.
2. **600× is too fast for the POSIX port on this host.** A sat-second is then 1.7 ms, under 2 RTOS ticks. Result: 109 false restarts in 2 min and the sim only reaches ~440×. As DESIGN §8.1 allows, **system tests run at ≤ 300×**. This is recorded in DESIGN §8.1.
3. **Time jumping backwards on `/scenario/reset`.** The fsw had a boot time from the old timeline, so contact age read 0 and F_TASK_FROZEN's 1 h clear clock stalled. Fixes:
   - SensorTask (owner of `boot_sat_time`) re-baselines it on a backward jump;
   - `contact_age_s()` ignores a "last contact" from the future;
   - FDIR restarts its 1 h window if the last restart is in the future.

   Phase 6 should still restart the fsw container after each reset, so every test starts from a real boot.
4. **Smaller fixes:**
   - F_TASK_FROZEN counted one restart per batch instead of each restart.
   - Health showed MISSED for one cycle right after a restart instead of RESTARTED.
   - My edit helper wrote cp1252 `§` and CRLF; the files were repaired.

## ⚠️ Interpretations for the owner to confirm

> **Update (Phase 5 start):** the owner confirmed all of these, including #6 (the watchdog's RTOS-tick pacing).

DESIGN §5.2 / §6 leave these open. Each was implemented the way listed, and is easy to change.

| # | Question | What I did | Why |
|---|---|---|---|
| 1 | Which faults are "critical" (block RESUME_NORMAL)? | F_BATT_CRIT while battery ≤ 40 %, F_TEMP_BLIND, F_TEMP_COLD/HOT at the SAFE tier, F_TASK_FROZEN at the SAFE tier. **Not** F_COMMS_LOST_SAFE. | Faults whose SAFE response is still in force. COMMS_LOST_SAFE is excluded because the RESUME command itself proves contact, which clears it. |
| 2 | What counts as "contact" (resets the 8 h/12 h timer)? | A **known** command with a **new** cmd_seq, even if refused for the mode (e.g. ENTER_SAFE while SAFE). Unknown names and duplicates don't count. | A refused-but-understood command proves the uplink works. |
| 3 | ACK statuses | One ACK per command: NOOP → EXECUTED; others → ACCEPTED (their effect happens in another task); REJECTED with a reason. | Simple, and meets "ACK within 2 s". No second "EXECUTED" ACK. |
| 4 | Does an UNKNOWN_COMMAND consume its cmd_seq? | Yes (a replay of it is DUPLICATE_SEQ). Duplicates don't move it. | cmd_seq must strictly increase. |
| 5 | Disagreement blame: what is "frozen"? | A sensor unchanged (< 0.01 °C) for the whole 10 s disagreement window; otherwise the one further from its own 60 s moving average. | §5.2 says "blame the frozen one" without defining frozen for this check. |
| 6 | Watchdog judging uses RTOS ticks | At most one judgement per nominal real-time period (see problem 1). | A watchdog monitors CPU scheduling, which is real-time. **This is the one place logic uses RTOS time; it's not the wall clock, and sat_time is still used for everything FDIR decides.** Please confirm this is acceptable under the "never the wall clock" rule. |
| 7 | Task restart = warm restart | Task state kept in `static` objects (FDIR faults, mode, storage estimate) survives a restart; the task loop starts again. | A restart shouldn't make FDIR forget active faults. |
| 8 | Radio downlink of TLM/EVENT/ACK | Needs a pass + radio on, not `radio_tx`. | `radio_tx` is the 4 W bulk-data transmitter (DOWNLINK mode); housekeeping telemetry needs no extra mode. |
| 9 | Fault defaults (when params are omitted) | battery_drain 10 W, env_hot/cold ±30 °C sink, offset +10 °C, sensor 1. | Strong enough to trigger the monitors. |
| 10 | fsw storage estimate | Books every image at 15 MB (worst case). | The fsw never learns real image sizes, so it errs on the safe side. |

Also, **the battery can truly reach 0 %** if a big drain is left on, as happened in an earlier manual run. That's the sim behaving correctly; the nightly test (§9.4) is what asserts it never happens in a nominal scenario.

## Interview questions

1. **Walk me through what happens when the battery drops below 20 %.**
   1. SENSOR packets keep arriving.
   2. FDIR's persistence timer for "battery < 20 %" starts.
   3. After 10 sat-seconds F_BATT_CRIT is set: CRIT EVENT, counter +1, fault-log entry, and **one** SAFE request on `modeRequestQueue` (edge-triggered, so a later RESUME can stick).
   4. ModeMgrTask, the only writer of the mode, switches to SAFE in the same sat-second.
   5. EPS applies SAFE rules (camera off, Sun pointing, radio idle).

   The fault is latched. It only clears on an accepted RESUME_NORMAL with battery > 40 %, and CmdHandler rejects RESUME with `CRITICAL_FAULT_ACTIVE` until then.
2. **Why is persistence time-based instead of "10 consecutive samples"?**
   Under load the fsw can skip a cycle. That happened at high sim speed, and a real processor can overrun too. A sample counter would then stretch "10 s" to 11, 12... A time-based window measures elapsed `sat_time`, so it's always 10 s. It also handles time jumping backwards (it restarts the window instead of triggering).
3. **How do you stop the heater or a fault flapping on noisy sensors?**
   With hysteresis (separate set and clear thresholds: battery low sets < 30 %, clears > 40 %; heater on < 0 °C, off > 5 °C) and persistence (the condition must hold N seconds). A dip under 30 % for a few seconds of noise does nothing; unit tests feed exactly that.
4. **Tell me about a hard bug you found.**
   False watchdog restarts put OV-1 into SAFE. My first hypothesis (simulator bursts) was wrong: I measured it and reverted the change. Then I added temporary timing instrumentation and found two real causes:
   - the watchdog judged per *sat-second* while CPU availability is *real time*;
   - deleting a task with `pthread_cancel` inside `printf` left glibc's stdout lock held, which caused restart storms.

   I fixed both and measured 21 → 0 false restarts. The lesson: a task you might kill must never hold a lock you don't control.
5. **How is the test hook kept out of flight builds?**
   It's a CMake option (`OV_TEST_HOOKS`, OFF by default, refused for the STM32 target). The hook source file is only compiled when it's ON, and the call sites are macros that expand to nothing otherwise. The HAL's port 5003 code is under the same `#ifdef`. I verified it with `nm`: 6 hook symbols in the test build, 0 in the normal build, and the "TEST HOOKS ENABLED" string is absent.
