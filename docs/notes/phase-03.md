# Phase 3: Flight software tasks, end to end

## What was built (plain English)

The flight software now actually flies OV-1. Every satellite second it:
1. receives the simulator's SENSOR packet;
2. decides the mode;
3. controls the heater;
4. points at the Sun;
5. commands the load switches;
6. reports TELEMETRY.

| Layer | Files | Job |
|---|---|---|
| HAL (sim) | `hal/hal.h`, `hal/sim/hal_sim.cpp` | The exact §4.5 interface. Non-blocking UDP: receive on :5001, send to `sim:5002`. |
| RTOS plumbing | `tasks/rtos.{h,cpp}` | Data store (a `SystemState` struct behind a mutex), `eventQueue`, `modeRequestQueue`, `cmdQueue`, sat-second wake-ups. All static. |
| Tasks | `tasks/*_task.cpp` | SensorTask (5), ModeMgrTask (5), EpsTask / TcsTask / AdcsTask (4), TelemetryTask (2). One file each. |
| Pure logic | `core/mode_manager`, `core/control_laws`, `core/telemetry_builder`, `core/events` | Self-check, sensor voting, heater hysteresis, pointing, load switching, telemetry mapping. No RTOS, so it's unit-tested. |
| Sim support | `sim/ovsim/server.py`, `tools/analyze_fsw_log.py` | The sim log shows the fsw's view next to the truth. An optional JSON-lines log of every fsw packet (`OV_FSW_LOG`) plus an analysis script. |

**Tests:** 57 fsw ctest tests (15 new flight-logic tests) and 37 sim tests, all passing.

## Done-when check

Stack at 600× for ~44 700 sat-s (~8 orbits). Analysis of the fsw's **own telemetry** (`python tools/analyze_fsw_log.py`):
```
modes seen: {'NORMAL': 39483}      EVENT t=2 MODE_CHANGE STARTUP -> NORMAL
Battery per complete arc (fsw telemetry), 14 arcs:
  SUN     1390  60.0 min   76.22 ->  87.78  +11.56 ok
  SHADOW  4991  34.6 min   87.28 ->  82.44   -4.84 ok
  ...     (all 14 arcs ok; near-full battery tops out at ~99.5-100 %)
  => battery rises in every sun arc and falls in every shadow arc: True
Heater toggles: 24 (1.52 on/off cycles per orbit)
  t=  765  heater ON   trusted temp at switch  -0.03 C  (shadow)
  t= 1426  heater off  trusted temp at switch   5.18 C  (sun)
  ...
```
- **REQ-MODE-001** (NORMAL within 30 s of a successful self-check): NORMAL at sat_time 2, i.e. on the first sat-second with sensor data.
- In some eclipses the heater cycles twice: on at 0 °C, warms toward its +15 °C equilibrium, off above 5 °C, cools, on again. That's correct bang-bang behaviour with a 5 °C dead band.
- The "temp at switch" column is the telemetry sample when the switch is *seen*. That's up to a couple of seconds after the decision, and the trusted temperature is a noisy mean (σ ≈ 0.14 °C). So values like 0.42 °C (on) or 4.53 °C (off) appear even though each decision used a reading < 0 or > 5 °C. Near 5 °C in eclipse, the heater warms the electronics by only ~0.005 °C/s, so noise decides the exact second.

## Key design decisions and why

1. **The tasks run in lock-step with simulator time.** (⚠️ Owner, please confirm; see the bottom of this note.)
   - DESIGN §4.2 gives each task a 1 *satellite*-second period. A real-time `vTaskDelayUntil(1000/speed ms)` would drift, because the FreeRTOS POSIX tick runs ~10% slow under Docker (Phase 0).
   - Instead, SensorTask polls every RTOS tick. When a SENSOR with a new `sat_time` arrives, it wakes the 1 s tasks with FreeRTOS **task notifications**.
   - Each task also has a timeout of 3 sat-seconds at the current speed, so if sensors stop, tasks still run (later: watchdog check-ins).
   - The task set, priorities, queues and data store are exactly as designed.
2. **Non-blocking HAL.** In the POSIX port, every task is a pthread, but FreeRTOS lets only one run at a time. A task blocked in `recv()` would hold that slot and freeze the whole RTOS. So the HAL never blocks after init. `hal_init()` may block (DNS for `sim`) because it runs before the scheduler starts.
3. **Copy in, work, write back own fields.** Tasks copy the whole `SystemState` under the mutex (a fast struct copy), release it, compute, then write back only the fields they own (listed in `system_state.h`). The lock is never held during I/O or computation, which keeps priority inversion short. The lock has a 5 ms timeout: on failure the task skips one cycle instead of blocking forever.
4. **Only ModeMgrTask writes `mode`.** The `ModeManager` object is the source of truth. If a write to the data store fails, the next cycle re-syncs it.
5. **EPS is the single place that sends actuator commands.** It combines the TCS, ADCS (and later Payload/Comms) requests with mode rules:
   - camera only in IMAGING;
   - transmit only in DOWNLINK;
   - SAFE forces SUN pointing, with the heater and radio receive still allowed.

   Because EPS, TCS and ADCS share priority 4, a new request can take one extra sat-second to reach the hardware. That's well inside the 5 s requirement windows.
6. **One packet counter for the whole fsw.** `seq` is "per source" (§6.1), and APID 100 is one source. A lock-free `std::atomic` counter is shared by ACTUATOR, TELEMETRY, EVENT and ACK, and it wraps cleanly at 16383.
7. **Telemetry reports what was *commanded*, not what was *requested*.** If the heater is requested but not yet switched, telemetry says off. That's the truth of the switch.
8. **No packets before the first SENSOR.** Without `sat_time` there's nothing to stamp them with. The sim keeps safe default actuator states until the fsw speaks.

## Problems found and fixed along the way

1. **The sim couldn't keep up at 600×: Python schema validation was too slow.**
   - Measured cost: 1.9 ms per TELEMETRY packet, against a 1.7 ms budget per tick.
   - Fix: `ovinterfaces.validate()` now uses **jsonschema-rs** (Rust, MIT) for the yes/no check (0.006 ms, ~300× faster). The Python `jsonschema` library is used only to explain *why* a packet is invalid.
   - A new test checks the two validators agree on 16 good and bad packets.
   - Added to DESIGN §0.
2. **The sim dropped fsw packets: line-buffered logging on a Windows bind mount.**
   - One `write()` per packet through Docker Desktop's file sharing pulled the sim down to ~430×. The fsw packets then backed up in the UDP receive buffer, so they were read ~128 sat-s late and some were dropped.
   - Profiling showed the sim's own work is only 0.12 ms per tick, which ruled out the code.
   - Fix: a 64 KB buffer, flushed every status line. Pace went back to ~600×.
3. **Duplicate telemetry on the stale timeout.** TelemetryTask now sends only when `sat_time` has advanced, so there is at most one TELEMETRY per sat-second. EVENTs still go out on every wake-up.

## ⚠️ Known issue for Phase 6: real-time stalls of ~70 ms

Telemetry coverage (sat-seconds with exactly one TELEMETRY):

| Speed | Coverage | Longest gap |
|---|---|---|
| 60× | 99.9 % | 4 sat-s |
| 300× | 97.0 % | 24 sat-s |
| 600× | 88.3 % | 40 sat-s |

The longest gap is about the same **real** time at every speed: ~70–80 ms. Something occasionally stalls for that long. Candidates: the FreeRTOS POSIX port (each tick is a signal plus pthread switches; the fsw uses ~1 CPU core), Docker Desktop/WSL2 scheduling, or the sim's event loop. The faster the sim, the more sat-seconds a stall covers.

Consequences:
- **Flight logic must measure elapsed `sat_time`, never count cycles.** A skipped cycle must not stretch a "10 s persistence" window. This is a rule for Phase 4 FDIR.
- **Phase 6** must root-cause the stall, and/or pick the test speed (DESIGN §8.1 already allows 300×) and margins from data. A 40 sat-s stall would break a "within 2 s" ACK test at 600×.

## Interview questions

1. **Why can't a FreeRTOS task on the POSIX port just call a blocking `recv()`?**
   Each FreeRTOS task is a Linux thread, but the FreeRTOS scheduler lets only one run at a time, by holding the others in a wait. If the running task blocks inside a Linux syscall, FreeRTOS doesn't know, so no other task runs until the syscall returns. So the HAL uses non-blocking sockets and SensorTask polls. On the STM32, a UART interrupt would fill a buffer instead.
2. **How do tasks share data safely?**
   One struct (the data store) is protected by a FreeRTOS mutex. Each task copies the whole struct under the lock, releases it immediately, computes on its copy, then takes the lock again to write back only its own fields. The lock is never held during I/O. A FreeRTOS mutex (not a binary semaphore) has priority inheritance, which bounds priority inversion. Lock waits time out after 5 ms, and the task skips a cycle instead of deadlocking.
3. **What's priority inversion, and where could it happen here?**
   A low-priority task holds a lock that a high-priority task needs, while a medium-priority task keeps the low one from running. Here, TelemetryTask (priority 2) holds the data store mutex while ModeMgrTask (5) wants it and EpsTask (4) is runnable. FreeRTOS mutexes temporarily raise the holder to the waiter's priority (priority inheritance), and we keep the critical section to a struct copy.
4. **Why run the tasks on sat-second notifications instead of `vTaskDelayUntil`?**
   The RTOS tick under Docker drifts ~10%. At 600×, one sat-second is 1.7 ms, close to the 1 ms tick, so a delay-based loop would skip or double sat-seconds. Driving the cycle from `sat_time` gives exactly one cycle per sat-second when the system keeps up. The timeout keeps tasks alive if data stops. All timing logic uses `sat_time` differences, so a skipped cycle under overload can't distort timers.
5. **The fsw reported heater-off at 4.53 °C, but the rule says "off above 5 °C". Is that a bug?**
   No. The decision used the reading at the decision time (> 5 °C). The telemetry sample that first shows "off" is a second or two later, and the trusted temperature is a noisy mean (σ ≈ 0.14 °C) of an almost-flat temperature: near 5 °C in eclipse the heater only warms the board ~0.005 °C/s. The hysteresis band (0–5 °C) is what stops that noise from making the heater chatter. A unit test feeds noisy readings around 0 °C and checks it switches exactly once.

## ⚠️ Owner confirmation requested

- **Lock-step scheduling** (decision 1): it realises DESIGN §4.2's "periods in satellite seconds", and gives exactly one cycle per sat-second when the system keeps up. If you'd rather have the literal `vTaskDelayUntil(period/speed)` loop, it's a small change in `tasks/rtos.cpp`. I recommend keeping lock-step.
- **Fault log (Phase 1 item C)** is still open and is needed for Phase 4.
