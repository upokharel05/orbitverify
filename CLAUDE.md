# CLAUDE.md — OrbitVerify

You are building **OrbitVerify**: flight software for a simulated 3U CubeSat (OV-1) plus an automated verification platform. The owner, Utkarsha, is building this to learn and to present it in job interviews at satellite companies. **They must understand every part**, so clarity beats cleverness.

## Read first
1. `docs/DESIGN.md` — the single source of truth (architecture, interfaces, FDIR, requirements)
2. `docs/BUILD_PLAN.md` — phases and "Done when" checks
3. `requirements/requirements.yaml` — canonical requirement IDs

## How to work
- **One phase at a time**, in BUILD_PLAN order. Don't start the next phase until the owner says so.
- At the end of each phase:
  1. Run that phase's "Done when" checks and show the output.
  2. Write `docs/notes/phase-NN.md`: what was built, in plain English; key design decisions and *why*; 3–5 interview questions the owner should be able to answer about this phase (with short answers).
  3. Commit with a clear message (`phase 3: flight software tasks end to end`).
- **Never change** interface contracts (DESIGN.md §6), requirements, FDIR thresholds or the architecture without asking the owner first. If the design is wrong or ambiguous, **stop and ask**; don't guess.
- **OPEN ITEM #1** (DESIGN.md §5.3) must be reported and decided by the owner in Phase 2.
- Prefer simple, readable code with comments explaining *why*, not *what*.

## Licensing — hard rule
- Use **only open-source or officially free tools**. Never download, suggest or configure cracked software, shared license keys, or license workarounds.
- Do **not** add dependencies on STK, MATLAB/Simulink or Cameo. Their free substitutes are GMAT, Scilab/Xcos and Gaphor (DESIGN.md §0).
- Before adding any new dependency, check that its license is open source and note it in DESIGN.md §0.

## Flight software rules (`fsw/`)
- C++17, `-Wall -Wextra -Werror -fno-exceptions -fno-rtti`
- **No heap allocation after init**: no `new`/`malloc`, no allocating STL containers in run loops. Use fixed-size arrays and `std::array`.
- FreeRTOS objects created statically or at init
- All thresholds in `fsw/config/params.h` as named constants with units (`kLowBattWarnPct`)
- Timing logic uses `sat_time` from SENSOR packets, **never the wall clock**
- Only `ModeMgrTask` changes the mode; others send requests via `modeRequestQueue`
- Test hooks only inside `#ifdef OV_TEST_HOOKS`; they must not exist in normal or STM32 builds
- Flight logic calls only `fsw/hal/hal.h`; no sockets or serial in core/ or tasks/

## Testing rules
- Every system test has `@requirement("REQ-...")` and asserts against `sat_time` deadlines
- Tests are deterministic: fixed seed via `/scenario/reset`
- Unit tests must not need FreeRTOS or the network
- Don't weaken a test to make it pass. If a requirement can't be met, report it.

## Common commands (keep updated as they're created)
```bash
docker compose up --build                 # full stack
docker compose run --rm --build fsw-build ctest   # unit tests (C++ + schema checks + Python helper); --build so edits are picked up
docker compose run --rm --build sim-test          # simulator unit tests (pytest, no network)
MSYS_NO_PATHCONV=1 docker compose run --rm --build fsw-build sh /src/tools/coverage.sh   # fsw/core coverage -> results/coverage/index.html
docker compose run --rm sim python -m ovsim.passes --hours 48   # pass/contact-gap + eclipse report (all stations; --stations Davis to filter)
curl localhost:8100/state                         # simulator truth (stack running)
curl -X POST localhost:8100/speed -H 'content-type: application/json' -d '{"factor":600}'
# Log every fsw packet + truth, then analyse cadence / battery / heater (Git Bash: prefix MSYS_NO_PATHCONV=1)
OV_FSW_LOG=/app/results/fsw_rx.jsonl docker compose up --build -d
python tools/analyze_fsw_log.py results/fsw_rx.jsonl
OV_TEST_HOOKS=ON docker compose up --build -d     # test build: freeze-task hook on udp 5003 (never for flight)
python tools/ovctl.py state | fault battery_drain watts=30 | clear battery_drain | cmd RESUME_NORMAL --wait-pass | events | wait-mode SAFE
# Sim time is lock-stepped with the fsw (DESIGN.md §8.1): speed is a maximum; OV_LOCKSTEP=0 to free-run
python -m venv .venv && .venv/Scripts/pip install -r tests/system/requirements.txt   # once (Linux: .venv/bin/)
.venv/Scripts/python -m pytest -v                 # system tests: builds + starts the stack (OV_TEST_HOOKS=ON), ~6 min
.venv/Scripts/python -m pytest -v --keep-stack --no-build   # faster re-runs against the running stack
.venv/Scripts/python -m pytest tests/system/test_power.py -v # one file
.venv/Scripts/python -m pytest -m nightly -v -s   # 24 h mission run (~3 min); OV_MISSION_SEED=YYYYMMDD to replay a night
python tools/ci_summary.py                        # requirement traceability table from results/ (also the CI job summary)
# results: results/run-<timestamp>.json (DESIGN §9.3) + results/junit-system.xml
```

## Environment notes
- The owner may develop on **Windows**. The FreeRTOS POSIX port must build and run **inside Docker (Linux)**; don't require native Linux tooling on the host.
- AstroVision is a git submodule at `third_party/AstroVision`. Use its `astrovision_engine` Python bindings; **don't modify AstroVision**. Add missing helpers in `sim/`.
- Ports: see DESIGN.md §2 (they avoid AstroVision's 8000/8080/5173).
