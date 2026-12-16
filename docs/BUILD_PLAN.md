# OrbitVerify — 4-Day Build Plan

Work **one phase at a time**. Each phase ends with its "Done when" checks passing, a short plain-English note in `docs/notes/phase-NN.md`, and a commit. The owner reviews (and gets quizzed) before the next phase starts.

Days assume ~6–8 focused hours. **Days 1–2 are never cut.** Cut order if behind: STM32 → 3D orbit page → DOWNLINK mode → stuck-sensor fault.

---

## Day 1 — Flight software core (the "walking skeleton")

### Phase 0 — Repo + build skeleton
- Folder layout per DESIGN.md §14; git submodules: FreeRTOS-Kernel, AstroVision; vendor jsmn
- CMake for fsw with `OV_TARGET=sim`, the FreeRTOS POSIX port, `-Wall -Wextra -Werror -fno-exceptions`
- Dockerfiles (fsw, sim) + `docker-compose.yml` with stub services
- **Done when:** `docker compose up fsw` shows a FreeRTOS heartbeat task printing every second.

### Phase 1 — Interfaces
- `interfaces/*.schema.json` for all 6 packet types + the header (DESIGN.md §6)
- C++ JSON codec (jsmn parse + fixed-buffer encode) with GoogleTest round-trip tests
- Python `interfaces` helper module (build/validate packets)
- **Done when:** unit tests prove every C++-encoded packet validates against its schema.

### Phase 2 — Simulator skeleton
- Time loop (1 sat-second ticks, speed factor), orbit via `astrovision_engine`, sun/shadow, Davis passes, targets, 48 h event cache
- Power + thermal models + sensor noise (seeded); send SENSOR, receive ACTUATOR
- HTTP API: `/health`, `/state`, `/scenario/reset`, `/speed`
- **Report OPEN ITEM #1:** print the max natural gap between Davis passes over 48 h, and **stop and ask the owner** how to handle it.
- **Done when:** `GET /state` shows sensible orbit/eclipse/battery values and SENSOR packets arrive at the fsw port.

### Phase 3 — Flight software tasks, end to end
- Sim HAL (UDP), data store + mutex, queues, SensorTask, ModeMgrTask (STARTUP→NORMAL), EpsTask, TcsTask (heater hysteresis), AdcsTask, TelemetryTask
- **Done when:** with the stack running, telemetry at 1 Hz shows battery rising in sun / falling in shadow, and the heater toggling across orbits.

---

## Day 2 — Verification (the heart of the project)

### Phase 4 — Remaining FSW logic
- PayloadTask (IMAGING rules, storage), CommsTask (DOWNLINK, contact timer, radio reset), CmdHandlerTask (all 5 commands, validation, ACKs, duplicate detection)
- FaultMgrTask: all monitors in DESIGN.md §5.2 with persistence/hysteresis/escalation, event log, counters
- WatchdogTask + the `OV_TEST_HOOKS` freeze hook
- Sim: `/faults` injection API, radio pass gating, EGSE mirror, `/recording`
- **Done when:** injecting `battery_drain` by hand drives OV-1 into SAFE, and RESUME_NORMAL brings it back once recovered.

### Phase 5 — Unit tests (GoogleTest)
- Mode state machine, each fault monitor, sensor voting, command validation
- **Done when:** `ctest` passes in < 5 s and coverage is reported.

### Phase 6 — System tests (pytest)
- conftest: stack fixture, scenario reset, speed control, `@requirement` marker, recording helpers
- ≥ 1 test per requirement (12) + negative tests; results JSON + JUnit writer
- **Done when:** all 12 requirements pass locally, and breaking a threshold in `params.h` makes the matching test fail.

### Phase 7 — CI
- `ci.yml` (build, unit + coverage, compose, system tests, artifacts, job summary), `nightly.yml` (24 h mission run)
- **Done when:** a push to GitHub shows green; a deliberately broken commit shows red on the right requirement.

---

## Day 3 — Ground segment

### Phase 8 — Databases + receiver
- Postgres schema + seed from requirements.yaml; InfluxDB bucket; FastAPI UDP receiver for 6001/6003; auto-NOOP at pass start
- **Done when:** running the stack fills InfluxDB with telemetry and Postgres with events.

### Phase 9 — API
- REST endpoints + WebSocket (DESIGN.md §11.2); `import_results` CLI + `POST /api/import`
- **Done when:** importing a CI results file populates the matrix endpoint.

### Phase 10 — Dashboard pages 1–3
- Runs, Live/Telemetry (charts, mode timeline, event log, command buttons with ACK status), Traceability matrix
- **Done when:** you can watch OV-1 live, inject a fault from a terminal, see it go SAFE on screen, and click RESUME_NORMAL.

### Phase 11 — 3D orbit page *(cut #2)*
- Port AstroVision's Cesium globe; OV-1 track, Davis + Svalbard stations, pass + eclipse coloring
- **Done when:** the globe shows OV-1 moving in sync with live telemetry.

---

## Day 4 — Engineering tools, hardware, polish

### Phase 12 — Engineering tools *(owner-led; Claude Code helps with the scripts)*
- Gaphor SysML diagrams · Xcos battery model + `compare.py` · GMAT orbit + `compare.py` · NOS3 study note
- **Done when:** each tool has its artifact + comparison result in `models/` and a one-line result in the README.

### Phase 13 — STM32 HIL *(cut #1)*
- `OV_TARGET=stm32` build, STM32 HAL (USB-CDC, LED), static FreeRTOS config, `tools/serial_bridge.py`, HIL pytest marker
- **Done when:** the board runs the flight software, the LED shows mode changes, and a HIL test run passes the core requirements.

### Phase 14 — Presentation
- README: what/why, architecture diagram, demo GIF (fault → SAFE → recover), how to run, results, honest scope/limitations, tool licensing note
- **Done when:** a stranger can clone, run one command, and see the demo.
