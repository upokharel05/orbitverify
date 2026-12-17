# OrbitVerify — Design Document (v1)

**Project:** OrbitVerify, flight software for a simulated satellite (OV-1), plus an automated integration and verification platform
**Owner:** Utkarsha Pokharel
**Status:** Design approved, ready to build
**Purpose:** Personal portfolio project. It shows flight software, fault management, requirements verification and CI skills to satellite companies.

> **This is the single source of truth.** If code and this document disagree, the document wins. If the document is wrong, change it first, with the owner's approval, then change the code.

---

## 0. Licensing rule: 100% free and legal

Every tool in this project is **open source** or used under an **official free license**. No cracked software, no shared license keys, no license-server tricks. The only possible cost is an **optional** STM32 board (hardware).

| Tool | Role | License / how it's free |
|---|---|---|
| C++ (GCC/Clang), CMake | Flight software build | Free / open source |
| FreeRTOS kernel | RTOS | MIT |
| jsmn | Zero-allocation JSON tokenizer for flight software | MIT |
| GoogleTest | Unit tests | BSD-3 |
| lcov (with gcc's gcov) | Unit-test coverage report | GPL-2.0 (tool only; not linked into anything) |
| Python, pytest, FastAPI | Sim, tests, backend | Open source |
| jsonschema, referencing | Python packet validation against `interfaces/*.schema.json` (reference validator, error messages) | MIT |
| jsonschema-rs | Fast validation of the same schemas (~300x faster; needed at 600x sim speed) | MIT |
| uvicorn, PyYAML, httpx | Sim HTTP server, sim config, API test client | BSD-3 / MIT / BSD-3 |
| NumPy | Sim orbit cache (also required by `astrovision_engine`) | BSD-3 |
| pybind11, scikit-build-core | Build-time only: compiling AstroVision's engine bindings | BSD-3 / Apache 2.0 |
| Docker Engine / Docker Desktop | Containers | Docker Engine is open source; Docker Desktop is free for personal use |
| GitHub Actions | CI | Free for public repositories |
| PostgreSQL | Results DB | PostgreSQL License |
| InfluxDB OSS 2.x | Telemetry DB | MIT (open-source edition) |
| React, Vite, Recharts | Dashboard | MIT |
| CesiumJS | 3D orbit view | Apache 2.0 (the Cesium ion imagery token is a free community account; reuse AstroVision's setup) |
| AstroVision | SGP4 engine + Cesium globe | Owner's own repo |
| **NASA GMAT** | Orbit cross-check (**replaces STK**) | Open source (NASA) |
| **Scilab / Xcos** | Block-diagram power model (**replaces Simulink**) | Open source |
| **Gaphor** (or Eclipse Papyrus) | SysML diagrams (**replaces Cameo**) | Open source |
| NASA NOS3 | Reference architecture to study | Open source (NASA) |
| STM32CubeIDE / arm-none-eabi-gcc | Embedded build | Free from ST / open source |

**Why the substitutions:** STK's free base edition was discontinued after v12.2; Cameo only has time-limited evaluation licenses; UC Davis's free MATLAB covers coursework only, not personal projects. *Optional:* if the owner legitimately obtains a STK trial (from AGI/Ansys support) or a MATLAB license, the same one-job tasks can be repeated in those tools. **The project must never depend on them.**

---

## 1. Mission & scope

**OV-1** is a **3U Earth-observation CubeSat** in **~500 km low Earth orbit** (97.4° inclination, sun-synchronous, ~10:30 local time crossing, so it has an eclipse every orbit).
- ~95-minute orbits, roughly a third of each one in Earth's shadow
- Ground stations: **Davis, CA** (38.5449° N, 121.7405° W) and **Svalbard** (78.23° N, 15.39° E; added by the OPEN ITEM #1 decision, §5.3). A pass counts when elevation > 10°; OV-1 is "in contact" when **any** station has a pass
- Mission: autonomously image targets when conditions allow, and downlink data during ground passes
- Guiding rule: **survival beats mission**

**Targets** (an overflight counts when the sub-satellite point is within 300 km): Sacramento Valley CA (38.6, -121.5), Amazon Basin (-3.5, -62.0), Sahara (23.0, 12.0).

### In scope (v1)
- Flight software: EPS, TCS, COMMS, PAYLOAD, ADCS-lite, C&DH
- 5 modes: STARTUP, NORMAL, IMAGING, DOWNLINK, SAFE
- FDIR for 4 faults (low battery, temperature sensor failure, temperature out of range, lost comms) plus a watchdog
- Python environment simulator with fault injection
- 12 requirements verified automatically in CI, plus a nightly 24 h mission run
- Ground segment: PostgreSQL + InfluxDB + FastAPI + React (live telemetry, commands, traceability, 3D orbit)
- STM32 hardware-in-the-loop (manual)

### Out of scope (v1)
Real attitude physics, real images or radio hardware, detailed physics, security/encryption, multiple satellites, in-flight parameter updates, image scheduling commands.

### Cut order (if behind schedule)
1. STM32 hardware → 2. 3D orbit page → 3. DOWNLINK mode → 4. stuck-sensor fault.
**Never cut:** flight software core, FDIR, the test system, CI.

---

## 2. System architecture

Four separate programs, each in its own Docker container, started together with Docker Compose. They talk over **UDP** with **JSON** messages.

```
                 ┌─────────────────────────────┐
                 │  ENVIRONMENT SIMULATOR (sim)│  Python. Owns "truth" and TIME.
                 │  orbit (AstroVision SGP4),  │  Orbit, sun/shadow, battery, thermal,
                 │  power, thermal, radio,     │  radio link, fault injection.
                 │  fault injection, HTTP API  │
                 └──────┬───────────────▲──────┘
         SENSOR (5001)  │               │  ACTUATOR / TLM / EVENT / ACK (5002)
                        ▼               │
                 ┌──────────────────────┴──────┐
                 │  FLIGHT SOFTWARE (fsw)      │  C++ / FreeRTOS (POSIX port in Docker,
                 │                             │  real FreeRTOS on STM32).
                 └─────────────────────────────┘  Only knows what its sensors say.

   sim ── radio downlink, passes only (6001) ──►  ┌─────────────────────────┐
   sim ── EGSE test port, always on (6003) ────►  │  GROUND SEGMENT (ground)│
   sim ◄── uplink commands (6002) ─────────────── │  FastAPI + Postgres +   │
                                                  │  InfluxDB + React       │
                                                  └─────────────────────────┘

   TEST SYSTEM (pytest + GoogleTest): starts the stack, controls the sim over HTTP (8100),
   sends commands, reads telemetry, checks requirements. CI runs it on every push.
```

### Key architecture rules
1. **The simulator owns time** (§8.1). The flight software uses `sat_time` from the latest SENSOR packet for all timing logic.
2. **Truth vs belief:** only the simulator knows the real battery and temperature. The flight software only knows its (possibly faulty) sensors.
3. **The radio is in the simulator.** It forwards uplink and downlink only during ground passes, and drops everything during a comms-blackout fault.
4. **EGSE test port:** real spacecraft have a test connection used in the lab (EGSE = Electrical Ground Support Equipment). The sim forwards **all** flight software output to port 6003 at all times, so tests and the dashboard can see everything even outside passes. Packets are tagged `"link": "egse"` vs `"link": "radio"`.
5. **Sim control is a side channel** (HTTP on 8100). The flight software never sees it.

### Ports
| Port | Proto | Direction | Content |
|---|---|---|---|
| 5001 | UDP | sim → fsw | SENSOR, COMMAND (forwarded uplink) |
| 5002 | UDP | fsw → sim | ACTUATOR, TELEMETRY, EVENT, COMMAND_ACK |
| 5003 | UDP | test → fsw | **Test hooks only** (compiled only with `-DOV_TEST_HOOKS`, §5.6) |
| 6001 | UDP | sim → ground | Radio downlink (passes only) |
| 6002 | UDP | ground → sim | Radio uplink (COMMAND) |
| 6003 | UDP | sim → ground | EGSE copy of all fsw output (always) |
| 8100 | HTTP | test/ground → sim | Sim control API |
| 8200 | HTTP/WS | browser → ground | Ground API + WebSocket |
| 3000 | HTTP | browser | Dashboard |
| 5432 / 8086 | TCP | ground | PostgreSQL / InfluxDB |

(These avoid AstroVision's default ports 8000/8080/5173.)

---

## 3. Subsystems

| Subsystem | Sensors | Actuators | Decisions |
|---|---|---|---|
| **EPS** (power) | `battery_pct`, `solar_current_a` | Load switches (camera, heater, radio TX) | Shed loads when battery is low |
| **TCS** (thermal) | `temp1_c`, `temp2_c` (redundant) | `heater_on` | Heater on <0°C, off >5°C; camera off when hot |
| **COMMS** | `ground_in_view` | `radio_on`, transmit | Downlink stored data in passes; reset the radio on lost contact |
| **PAYLOAD** (camera) | camera status | `camera_on`, `take_image` | Image only when conditions allow; stop when storage is full |
| **ADCS-lite** | current pointing | `pointing` = SUN / TARGET | SUN to charge, TARGET to image |
| **C&DH** | ground commands, all states | mode changes | Mode manager, fault manager, telemetry, command handling |

### Power numbers (simulator truth, tunable in `sim/config.yaml`)
- Battery capacity: **40 Wh**; starts at **80%**
- Solar generation in sunlight: **7.0 W** if SUN-pointing, **3.0 W** if TARGET-pointing, **0 W** in shadow
- Loads: flight computer 1.0 W (always) · ADCS 1.0 W (always) · radio idle 0.5 W / transmitting 4.0 W · camera 5.0 W · heater 3.0 W
- Charge model: `ΔWh = (generation − total_load) × Δt_hours`, clamped to 0–100%

### Thermal model (simulator truth)
First-order model: `dT/dt = (Q_sun·in_sunlight + Q_heater·heater_on + Q_internal − k·(T − T_sink)) / C`.
Tune the constants so that: sunlight equilibrium ≈ **25°C**; a 35-minute eclipse with no heater bottoms out around **-15°C**; with the heater on it stays **above 0°C**. That way heater logic gets exercised naturally every orbit.

### Storage
- Capacity **512 MB**; each image is a record `{id, sat_time, target, size_mb}` with `size_mb` drawn from 8–15 MB (seeded)
- Downlink rate **2 MB/s** satellite time during passes in DOWNLINK mode
- Storage full → refuse new images (no overwrite)

---

## 4. Flight software design

### 4.1 Platform
- Language: **flight-style C++17** (§4.6)
- RTOS: **FreeRTOS kernel**, **POSIX/Linux port** for laptop + CI (inside Docker, since the user's machine may be Windows), and the **ARM Cortex-M port** on STM32
- JSON: **jsmn** for parsing (no allocation) + a fixed-buffer `snprintf` encoder

### 4.2 Tasks

All periods are in **satellite seconds**. Real period = `period_sat / speed_factor` (speed comes from the `OV_SPEED` env var at startup, default 60).

**Lock-step scheduling (owner-approved, Phase 3):** `SensorTask` polls the HAL every RTOS tick and, when a SENSOR with a new `sat_time` arrives, wakes every 1 s task with a FreeRTOS task notification. Each 1 s task also has a stale timeout (3 sat-s at the current speed) so the system keeps running if sensor data stops. All timing logic uses elapsed `sat_time`, never cycle counts.

| Priority (high→low) | Task | Period | Job |
|---|---|---|---|
| 7 | `WatchdogTask` | 1 s | Each task must "check in" each period; on 3 missed check-ins → restart the task (§5.6) |
| 6 | `FaultMgrTask` (FDIR) | 1 s | Evaluate all fault monitors, run responses, log events |
| 6 | `CmdHandlerTask` | event (queue) | Validate + execute commands, send ACKs |
| 5 | `ModeMgrTask` | 1 s | Mode state machine |
| 5 | `SensorTask` | 1 s | Pull the latest SENSOR values from the HAL → data store |
| 4 | `EpsTask`, `TcsTask`, `AdcsTask` | 1 s | Load switching, heater control, pointing |
| 3 | `PayloadTask` | 1 s | Imaging + storage management |
| 3 | `CommsTask` | 1 s | Downlink in DOWNLINK mode, contact timer |
| 2 | `TelemetryTask` | 1 s | Build + send TELEMETRY |

### 4.3 Data sharing
- **Data store:** one struct holding the latest sensor values, sensor health, device states, mode and fault flags, protected by a FreeRTOS **mutex**. Tasks copy what they need under the lock; they never hold it long.
- **Queues:** `cmdQueue` (HAL → CmdHandler), `eventQueue` (any → Telemetry, for EVENT packets), `modeRequestQueue` (FDIR/CmdHandler → ModeMgr).
- **Rule:** only `ModeMgrTask` changes the mode. Everyone else *requests* a change through `modeRequestQueue`.

### 4.4 Mode state machine

```
STARTUP ──(self-check pass)──► NORMAL
NORMAL ──(over_target ∧ battery>50% ∧ temps OK ∧ storage free ∧ no active faults)──► IMAGING
IMAGING ──(target passed ∨ any imaging condition fails)──► NORMAL
NORMAL ──(ground_in_view ∧ images stored)──► DOWNLINK
DOWNLINK ──(pass ends ∨ storage empty)──► NORMAL
ANY ──(FDIR safe-mode request ∨ ENTER_SAFE cmd)──► SAFE
SAFE ──(RESUME_NORMAL cmd, accepted only if no critical fault is active)──► NORMAL
```
- **Self-check (STARTUP):** both temperature sensors in range, battery > 25%, at least one SENSOR packet received. Pass → NORMAL. Fail → SAFE.
- **IMAGING:** pointing = TARGET, camera on, one image every 30 s.
- **SAFE:** camera off, pointing = SUN, radio idle (still receives), heater per TCS rules (or timer if blind), minimum loads.
- **Priority when multiple transitions apply:** SAFE > DOWNLINK > IMAGING.

### 4.5 HAL (Hardware Abstraction Layer)
Flight logic calls only these functions (in `fsw/hal/hal.h`):
```cpp
bool  hal_init();
bool  hal_get_sensors(SensorFrame& out);      // latest SENSOR data incl. sat_time
bool  hal_set_actuators(const ActuatorFrame&);
bool  hal_send_packet(const char* json, size_t len); // TLM, EVENT, ACK
bool  hal_poll_command(CommandFrame& out);    // non-blocking
void  hal_led_set_mode(Mode m);               // no-op in sim
```
Two implementations, chosen by CMake option `OV_TARGET=sim|stm32`:
- `fsw/hal/sim/` — UDP sockets to the simulator
- `fsw/hal/stm32/` — USB-CDC serial, with an LED for mode

### 4.6 Flight-style coding rules
- No exceptions (`-fno-exceptions`), no RTTI
- **No heap allocation after init**: no `new`/`malloc`/STL containers that allocate in the run loop; use fixed-size arrays and `std::array`
- All FreeRTOS objects created statically or at init
- Every loop has a bound; every function checks inputs
- Thresholds live in one header, `fsw/config/params.h` (named constants, units in the name: `kLowBattWarnPct`)
- Compile with `-Wall -Wextra -Werror`

---

## 5. Fault management (FDIR)

### 5.1 Principles
- **Persistence:** a condition must hold continuously for N satellite seconds before it counts
- **Hysteresis:** separate set and clear thresholds
- **Tiered escalation:** gentlest response first; SAFE as the last resort
- Every detection, response and clear → an EVENT packet + fault counter + fault log (in-memory ring buffer of 32 entries). The fault log is **not** sent in TELEMETRY (it would exceed 2048 bytes); the ground rebuilds it from the EVENT packets (owner decision, Phase 3).

### 5.2 Fault table

| Fault ID | Detection | Isolation | Response (tiers) | Clears |
|---|---|---|---|---|
| `F_BATT_LOW` | `battery_pct < 30` for 10 s | `solar_current_a` consistent with `in_sunlight` | Stop imaging, camera off | battery > 40% |
| `F_BATT_CRIT` | `battery_pct < 20` for 10 s | same | Request SAFE | ground RESUME_NORMAL (only if > 40%) |
| `F_TEMP_SENSOR_n` (n=1,2) | value < -60 or > 100 (instantly), OR value frozen (Δ < 0.01°C) for 60 s while the other sensor changes > 0.5°C, OR \|t1 − t2\| > 5°C for 10 s (blame the frozen/impossible one; if neither is, blame the one further from its 60 s moving average) | per-sensor checks | Mark sensor FAILED, use the other | RESET_FAULTS command |
| `F_TEMP_BLIND` | both sensors FAILED | — | Request SAFE; heater on a fixed timer: **10 min on / 20 min off** | RESET_FAULTS + a sensor healthy |
| `F_TEMP_COLD` | trusted temp < -10°C for 10 s | trusted sensor(s) only | Heater forced on, camera off; < -20°C for 10 s → SAFE | > -5°C |
| `F_TEMP_HOT` | trusted temp > 45°C for 10 s | trusted sensor(s) only | Camera + heater off; > 60°C for 10 s → SAFE | < 40°C |
| `F_COMMS_LOST` | no valid command received for **8 h** (was 6 h; §5.3) | — | Tier 1: radio reset (radio off 10 s, then on) | any valid command received |
| `F_COMMS_LOST_SAFE` | no valid command for **12 h** | — | Tier 2: request SAFE | any valid command received |
| `F_TASK_FROZEN` | a task misses 3 consecutive check-ins | watchdog knows which task | Restart that task; 3 restarts of any task within 1 h → SAFE | auto after 1 h without a restart |

### 5.3 "Contact" definition
Any **valid** COMMAND (including NOOP) resets the contact timer. The **ground segment auto-sends a NOOP at the start of every pass** (configurable), so normal operations keep the timer alive.

> ✅ **OPEN ITEM #1: RESOLVED (owner decision, Phase 2).**
> *Problem:* with only the Davis station and a sun-synchronous orbit, natural gaps between passes exceed the original 6 h `F_COMMS_LOST` threshold, and even the 12 h `F_COMMS_LOST_SAFE` threshold, so OV-1 would enter SAFE during normal ops.
> *Analysis* (`python -m ovsim.passes`): with Davis only, there are 2.5 passes/day and the worst start-to-start interval is **13 h 04 m** in 48 h.
> *Decision:* (a) add the **Svalbard** station (78.23° N, 15.39° E, > 10°) **and** raise `F_COMMS_LOST` to **8 h**. `F_COMMS_LOST_SAFE` stays at 12 h.
> *Result:* with Davis + Svalbard there are 13.7 contacts/day. Over a 7-day run, the worst start-to-start interval is **7 h 42 m** (a recurring nightly gap), so neither threshold trips in normal operations. The margin to 8 h is ~18 min. A unit test (`test_contact_gaps_below_comms_lost_threshold`) guards this.

### 5.6 Watchdog test hook
To test `F_TASK_FROZEN`, the flight software (only when built with `-DOV_TEST_HOOKS`) listens on UDP 5003 for `{"hook":"freeze_task","task":"TcsTask","duration_s":20}`. **This code must not exist in normal or STM32 builds** (guarded by `#ifdef`). This is the one place tests touch the flight software directly, so document it as such.

---

## 6. Interface contracts

### 6.1 Common header (every packet)
```json
{ "type": "TELEMETRY", "apid": 100, "seq": 4182, "sat_time": 3600.0, ... }
```
| Field | Type | Meaning |
|---|---|---|
| `type` | string | SENSOR, ACTUATOR, TELEMETRY, EVENT, COMMAND, COMMAND_ACK |
| `apid` | int | Source: 1 = sim, 100 = fsw C&DH, 200 = ground |
| `seq` | int | Per-source counter, wraps at 16383 (CCSDS-style 14-bit) |
| `sat_time` | float | Satellite seconds since scenario epoch (`2027-01-01T00:00:00Z`) |

Max packet size: **2048 bytes**. JSON schemas live in `interfaces/*.schema.json`; Python validates against them, and C++ tests check encoder output against them.

### 6.2 SENSOR (sim → fsw, every 1 sat-second)
| Field | Type | Unit |
|---|---|---|
| `battery_pct` | float | % |
| `solar_current_a` | float | A |
| `temp1_c`, `temp2_c` | float | °C |
| `in_sunlight` | bool | |
| `ground_in_view` | bool | |
| `over_target` | string or null | target name |
| `speed_factor` | float | current sim speed |

### 6.3 ACTUATOR (fsw → sim, every 1 sat-second and on change)
`heater_on` bool · `camera_on` bool · `radio_on` bool · `radio_tx` bool · `pointing` "SUN"|"TARGET" · `take_image` bool (one-shot)

### 6.4 TELEMETRY (fsw → sim → ground, 1 Hz)
`mode` · `battery_pct` · `temp1_c` · `temp2_c` · `temp1_ok` · `temp2_ok` · `temp_trusted_c` · `heater_on` · `camera_on` · `radio_on` · `pointing` · `images_stored` · `storage_used_mb` · `active_faults` (string[]) · `fault_counters` (object) · `task_health` (object: task → "OK"|"MISSED"|"RESTARTED") · `last_cmd_seq` · `contact_age_s`

### 6.5 EVENT (fsw → sim → ground)
`event_id` (e.g. `F_BATT_CRIT_SET`, `MODE_CHANGE`) · `severity` INFO|WARN|CRIT · `message` · `data` (object)

### 6.6 COMMAND (ground → sim → fsw)
`cmd_seq` (int, unique, increasing) · `name` · `args` (object)

| Command | Args | Accepted when | Effect |
|---|---|---|---|
| `NOOP` | — | always | ACK only (resets the contact timer) |
| `ENTER_SAFE` | — | not already SAFE | Request SAFE |
| `RESUME_NORMAL` | — | mode == SAFE and no critical fault active | Request NORMAL |
| `RESET_FAULTS` | — | always | Clear latched faults, mark sensors healthy for re-check |
| `REQUEST_DOWNLINK` | — | mode ∈ {NORMAL} and ground_in_view and images stored | Request DOWNLINK |

### 6.7 COMMAND_ACK (fsw → ground)
`cmd_seq` · `status` ACCEPTED|REJECTED|EXECUTED · `reason` (string; required when REJECTED: e.g. `"UNKNOWN_COMMAND"`, `"DUPLICATE_SEQ"`, `"INVALID_IN_MODE"`, `"CRITICAL_FAULT_ACTIVE"`)
**Every command gets an ACK within 2 sat-seconds** (REQ-CMD-001). Duplicate or old `cmd_seq` → REJECTED `DUPLICATE_SEQ`.

### 6.8 Sim control API (HTTP, port 8100)
| Method + path | Body | Effect |
|---|---|---|
| `GET /health` | — | ok |
| `GET /state` | — | Truth: battery, temps, position, sun, pass, target, storage, speed |
| `POST /scenario/reset` | `{seed, start_battery_pct?, start_time?}` | Restart from the epoch |
| `POST /speed` | `{factor}` | Set the speed factor (1–600) |
| `POST /faults` | `{fault, params}` | Inject a fault |
| `DELETE /faults/{fault}` | — | Clear a fault |
| `GET /recording?since_seq=` | — | Every packet seen (EGSE log) for tests |

**Injectable faults:** `battery_drain` (extra W load), `solar_failure` (generation = 0), `temp_sensor_stuck` (sensor id), `temp_sensor_dead` (sensor id → reads -999), `temp_sensor_offset` (id, +°C), `env_hot` / `env_cold` (shift the thermal sink), `comms_blackout` (radio drops everything).

---

## 7. Requirements

The canonical list is `requirements/requirements.yaml`. Every system test is tagged with a requirement ID.

| ID | Requirement | Verified by |
|---|---|---|
| REQ-MODE-001 | Enter NORMAL within 30 s after a successful startup self-check | System |
| REQ-MODE-002 | Leave SAFE only on a RESUME_NORMAL command | System |
| REQ-PWR-001 | Battery < 30% for 10 s → stop imaging, camera off within 5 s | System |
| REQ-PWR-002 | Battery < 20% for 10 s → SAFE within 5 s | System |
| REQ-THM-001 | Heater on below 0°C, off above 5°C | Unit + system |
| REQ-THM-002 | Temp > 45°C for 10 s → camera off within 5 s | System |
| REQ-SEN-001 | Detect a failed temp sensor within 60 s and continue on the healthy one | Unit + system |
| REQ-SEN-002 | Both temp sensors failed → SAFE + heater timer | System |
| REQ-COM-001 | 8 h without contact → radio reset; 12 h → SAFE | System (high speed) |
| REQ-CMD-001 | ACK every command within 2 s; reject invalid/unsafe with a reason | Unit + system |
| REQ-WDG-001 | Restart a frozen task within 5 s; 3 freezes → SAFE | System (test hook) |
| REQ-PAY-001 | Image only over a target with battery > 50%, temps OK, free storage | Unit + system |

---

## 8. Simulator design (`sim/`)

### 8.1 Time model
- `sat_time` starts at 0 = epoch `2027-01-01T00:00:00Z`
- The main loop steps **1 satellite second** per tick; real sleep per tick = `1 / speed_factor`
- Speed: default **60x**; tests use up to **600x**. If 600x proves flaky with the POSIX port, use **300x** and document it.
- **Lock-step co-simulation (owner decision, Phase 6).** After sending SENSOR(t), the simulator waits for the fsw's TELEMETRY(t) (the last thing the fsw does each cycle) before stepping to t+1; the speed factor is a *maximum*. Every sat-second is then processed exactly once, however the host schedules the fsw. Without it, sim time free-ran and ~70-150 ms host stalls (Docker Desktop/WSL2) starved the fsw's low-priority tasks for many sat-seconds, so the watchdog restarted healthy tasks (Phase 4/6 findings). If the fsw goes quiet the clock steps after 0.5 s, and after 3 misses in a row it free-runs until the fsw's telemetry returns. Configurable in `sim/config.yaml` (`lockstep`) or with `OV_LOCKSTEP=0`. Measured: 300x set -> 299x achieved, 600x set -> ~500x achieved, 100 % telemetry coverage and 0 false watchdog restarts in both. System tests default to 600x (a maximum).
- The flight software never reads the wall clock for logic; it uses `sat_time` from SENSOR packets.

### 8.2 Orbit
- Use **AstroVision's `astrovision_engine` Python package** (pybind11 bindings of the C++ SGP4 engine) from `github.com/upokharel05/AstroVision`. Include it as a **git submodule** at `third_party/AstroVision` and install it as a path dependency in the sim's Docker image.
- OV-1's orbit: a synthetic TLE (~500 km, 97.4°, epoch 2027-01-01) stored in `sim/data/ov1.tle`
- Each tick: position → sub-satellite lat/lon → sunlight/eclipse (cylindrical shadow model is fine) → elevation from each ground station (> 10° = pass; `ground_in_view` = any station) → target overflight
- If the bindings lack a function (e.g. look angles), implement it in Python in `sim/orbit.py`, **don't modify AstroVision**.
- Pre-compute and cache 48 h of orbit events at scenario reset for speed.

### 8.3 Sensors + noise
- `battery_pct` noise σ = 0.3%, temps σ = 0.2°C, solar current σ = 0.02 A
- **Fixed seed** per scenario (`seed` in reset; default 42) → repeatable tests

### 8.4 Radio
- Uplink and downlink only when `ground_in_view` and fsw `radio_on`, and no `comms_blackout`
- Always mirror fsw output to the EGSE port 6003

---

## 9. Test strategy

### 9.1 Unit tests (GoogleTest, `tests/unit/`)
Pure logic, no RTOS, no network: the mode state machine, each fault monitor (persistence + hysteresis), sensor voting, command validation, the JSON encoder/decoder. Built with the `sim` target on the host. Target: run in < 5 s.

### 9.2 System tests (pytest, `tests/system/`)
- Fixture starts the stack (Docker Compose, fsw built with `OV_TEST_HOOKS`), resets the scenario with a fixed seed, sets the speed
- Each test is decorated `@requirement("REQ-XXX-NNN")`, sets up conditions (via `/faults`, `/scenario/reset`, commands), and asserts on recorded telemetry/events using `sat_time` deadlines
- At least one test per requirement; also negative tests (e.g. RESUME_NORMAL rejected while critical)

### 9.3 Results file
After a run, pytest writes `results/run-<timestamp>.json`:
```json
{ "run_id": "...", "git_sha": "...", "started": "...", "kind": "ci|nightly|local|hil",
  "results": [ { "test": "test_batt_crit_enters_safe", "requirement": "REQ-PWR-002",
                 "status": "pass|fail|skip", "duration_s": 12.3, "message": "" } ] }
```
plus JUnit XML for GitHub.

### 9.4 Nightly mission run
One test flies a full **24 h** simulated day at 600x with **randomly injected faults** (seeded by date) and asserts: no crash, every fault detected and handled per the table, the battery never truly hits 0%.

---

## 10. CI (`.github/workflows/`)
- `ci.yml` — on every push + PR: build fsw → unit tests (+ gcov/lcov coverage report, **no threshold**) → `docker compose up` → system tests → upload `results/*.json`, JUnit and coverage as artifacts → job summary table of requirement pass/fail
- `nightly.yml` — `schedule` (e.g. 09:00 UTC) + manual trigger: the 24 h mission run → artifacts
- The README shows CI + coverage badges

---

## 11. Ground segment (`ground/`)

### 11.1 Storage
**PostgreSQL**
- `requirements(id PK, text, verification, subsystem)` — seeded from requirements.yaml
- `test_runs(id PK, kind, git_sha, started_at, finished_at, passed, failed)`
- `test_results(id PK, run_id FK, test_name, requirement_id FK, status, duration_s, message)`
- `events(id PK, run_id, sat_time, event_id, severity, message, data JSONB)`
- `commands(id PK, cmd_seq, name, sent_at, status, reason)`

**InfluxDB** — measurement `telemetry`, tags `run_id`, `link` (radio|egse), `mode`; fields = numeric/boolean telemetry fields; timestamp = epoch + `sat_time`.

### 11.2 Backend (FastAPI)
- UDP receiver (asyncio) on 6001 + 6003 → writes to InfluxDB/Postgres → pushes to WebSocket clients
- Auto-NOOP at pass start (configurable)
- REST: `GET /api/runs`, `GET /api/runs/{id}`, `GET /api/matrix`, `GET /api/telemetry?run_id&from&to&fields`, `GET /api/events?run_id`, `POST /api/commands`, `POST /api/import` (results JSON), `GET /api/sim/state` (proxy)
- `WS /ws/live` — live telemetry + events + ACKs
- CLI: `python -m ground.import_results results/run-*.json` (for CI artifacts downloaded from GitHub)

### 11.3 Dashboard (React + Vite + TypeScript, Recharts)
1. **Runs** — table of runs: kind, date, git SHA, pass/fail
2. **Live / Telemetry** — live charts (battery, temps + trusted temp, storage), a mode timeline bar, the event log, **command buttons** (NOOP, ENTER_SAFE, RESUME_NORMAL, RESET_FAULTS, REQUEST_DOWNLINK) showing ACK status; can also replay a past run
3. **Traceability matrix** — 12 requirements × latest run, green/red/grey, click → the tests and evidence
4. **Orbit (3D)** — reuse AstroVision's Cesium globe components (copy and adapt into `ground/frontend`): the OV-1 track, the Davis and Svalbard stations, pass visibility, sunlit/eclipse coloring

---

## 12. Hardware-in-the-loop (STM32)
- Board: any **STM32 Nucleo-64** with FreeRTOS support (e.g. NUCLEO-F446RE or NUCLEO-L476RG); USB via the onboard ST-LINK virtual COM port
- Same flight code, `OV_TARGET=stm32`, real FreeRTOS Cortex-M port, the static allocation config
- `tools/serial_bridge.py`: USB serial (newline-delimited JSON, 115200 baud) ⇄ UDP 5001/5002, so the sim and ground are unchanged
- LED: solid = NORMAL, slow blink = IMAGING/DOWNLINK, fast blink = SAFE
- HIL run: `pytest tests/system -m hil --target=stm32` at a **lower speed (≤ 10x)** (serial bandwidth); results tagged `kind=hil`. Manual only (not in CI).

---

## 13. Engineering tools (one job each, all free)

| Tool | Job | Output in repo |
|---|---|---|
| **Gaphor** (SysML) | Block definition diagram of OV-1 subsystems + requirements diagram of the 12 requirements | `models/sysml/ov1.gaphor` + PNG exports |
| **Scilab/Xcos** | Battery charge model (blocks: solar → sum → integrator → saturation) over one orbit; compare to the Python sim → "matches within X%" | `models/xcos/battery.zcos`, `models/xcos/compare.py`, plot PNG |
| **NASA GMAT** | OV-1 orbit + Davis station; export eclipse and pass times; compare to AstroVision SGP4 → "agree within Y s" | `models/gmat/ov1.script`, CSV, `models/gmat/compare.py`, plot |
| **NASA NOS3** | Run it, study its architecture; write a 1-page comparison note | `docs/nos3_comparison.md` |

Resume wording must match reality, e.g. "validated orbit/eclipse timing against NASA GMAT."

---

## 14. Repository layout
```
orbitverify/
  CLAUDE.md
  README.md
  docker-compose.yml
  docs/            DESIGN.md, BUILD_PLAN.md, notes/, nos3_comparison.md
  requirements/    requirements.yaml
  interfaces/      *.schema.json
  fsw/
    CMakeLists.txt
    config/        params.h, FreeRTOSConfig.h (sim + stm32)
    core/          data_store, mode_manager, fdir, cmd_handler, telemetry, json codec
    tasks/         one file per task
    hal/           hal.h, sim/, stm32/
    third_party/   FreeRTOS-Kernel (submodule), jsmn
  sim/             sim package, config.yaml, data/ov1.tle, Dockerfile
  tests/
    unit/          GoogleTest
    system/        pytest + conftest.py + requirement marker
  ground/
    backend/       FastAPI app, receiver, db, Dockerfile
    frontend/      React app, Dockerfile
  tools/           serial_bridge.py, scripts
  models/          sysml/, xcos/, gmat/
  third_party/     AstroVision (submodule)
  .github/workflows/  ci.yml, nightly.yml
```
