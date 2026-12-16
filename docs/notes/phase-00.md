# Phase 0: Repo + build skeleton

## What was built (plain English)

A "walking skeleton": the smallest version of the system that goes through every layer of the toolchain, so later phases add features without fighting the build.

- **Folder layout** per DESIGN.md §14. Empty folders hold a `.gitkeep` so the structure shows up in git.
- **Git submodules**
  - `fsw/third_party/FreeRTOS-Kernel`, pinned to release **V11.3.3** (a tagged release, not a moving `main`, so builds are reproducible).
  - `third_party/AstroVision`, the owner's SGP4 + Cesium repo (used from Phase 2; never modified).
- **jsmn** vendored as a single header at `fsw/third_party/jsmn/` with its MIT license (used from Phase 1).
- **CMake** (`fsw/CMakeLists.txt`) with `OV_TARGET=sim` (stm32 errors out clearly until Phase 13). It builds the FreeRTOS kernel with the **POSIX port**, then our code with `-Wall -Wextra -Werror -fno-exceptions -fno-rtti`.
- **FreeRTOSConfig.h** (`fsw/config/sim/`) with **dynamic allocation turned off completely**.
- **`fsw/main.cpp`**: one statically allocated FreeRTOS task that prints a heartbeat every second.
- **`fsw/config/params.h`**: an empty home for all thresholds, filled from Phase 3 on.
- **Dockerfiles**
  - `fsw/Dockerfile` has two stages: a `build` stage with the compiler, and a `runtime` stage with only the binary.
  - `sim/Dockerfile` is a Python 3.12 stub that just stays alive.
- **`docker-compose.yml`** (project name `orbitverify`) with services `fsw`, `sim` and `fsw-build`. `fsw-build` is in the `tools` profile and is used for `ctest` from Phase 1 on.
- `.gitattributes` forces LF line endings, because CRLF from Windows breaks scripts inside Linux containers. `.gitignore` and `.dockerignore` are added too.

## Done-when check

`docker compose up fsw`:
```
[fsw] OV-1 flight software starting (FreeRTOS V11.3.3, POSIX port)
[fsw] heartbeat 1 (tick=0)
[fsw] heartbeat 2 (tick=1000)
[fsw] heartbeat 3 (tick=2000)
...
```

## Key design decisions and why

1. **No FreeRTOS heap at all** (`configSUPPORT_DYNAMIC_ALLOCATION 0`). The rule is "no heap after init", and this goes further. `xTaskCreate()` and `xQueueCreate()` don't exist in this build, so accidental dynamic allocation is a *compile error*. Every task stack and TCB is a global array whose size is known at link time. `configKERNEL_PROVIDED_STATIC_MEMORY` lets the kernel own the idle task's memory.
2. **Strict flags on our code only.** `-Werror` applies to `ov_flight_flags`, which only our targets link. A warning in a future FreeRTOS release shouldn't break our build, and we shouldn't patch third-party code.
3. **Repo root as the Docker build context.** The fsw image will need `interfaces/*.schema.json` (Phase 1 tests) and the sim image needs `third_party/AstroVision` (Phase 2). A root `.dockerignore` keeps the context small.
4. **Multi-stage fsw image.** The runtime image has no compiler, which is closer to "the binary that flies". The build stage is reused for unit tests.
5. **Pinned FreeRTOS release tag.** CI and a laptop build exactly the same kernel.
6. **Line-buffered stdout with a static buffer.** In Docker, stdout is a pipe, so libc would buffer the heartbeat into bursts. `setvbuf` with our own array fixes that without a libc malloc.

## Things worth knowing

- **The RTOS tick is not accurate on the POSIX port.** In the log, 1000 ticks took ~1.11 s of wall time on Docker Desktop. The tick is driven by `SIGALRM`, and signal delivery under WSL2 adds latency. This is exactly why the design makes all flight timing use `sat_time` from SENSOR packets. The Phase 0 heartbeat uses ticks only because it's a toolchain check and no sim exists yet.
- The POSIX port itself calls `malloc(1)` once per task, at task creation (`port.c`, thread-local marker). That happens at init, inside the Linux-only port, not in our code, and doesn't exist on the STM32 port.
- No new dependencies beyond DESIGN.md §0. The Debian and Python base images are open source and fall under the Docker line.

## Interview questions

1. **Why run FreeRTOS on Linux at all, if the target is a microcontroller?**
   The POSIX port runs each FreeRTOS task as a pthread, with the scheduler deciding which one may run. You get the same task, queue and mutex semantics, so the flight code is the same, and it runs in CI and Docker without hardware. The HAL hides the one real difference: UDP sockets in the sim build versus USB serial on STM32.
2. **Why forbid dynamic allocation in flight software?**
   Heap allocation can fail or fragment at runtime, and the timing isn't deterministic. On a spacecraft that you can't reboot by hand, a malloc that fails after 3 weeks in orbit is a mission risk. With static allocation, the memory footprint is known at link time. Here it's enforced by the RTOS config, not just by convention.
3. **What's the difference between `vTaskDelay` and `xTaskDelayUntil`?**
   `vTaskDelay(1 s)` sleeps 1 s *after* the work, so the period becomes 1 s plus work time and drifts. `xTaskDelayUntil` wakes at fixed multiples of the period from the last wake time, so the period stays fixed.
4. **Why `-fno-exceptions -fno-rtti`?**
   Exceptions add hidden control flow, code size and runtime cost that's hard to bound, and many embedded toolchains don't support them well. RTTI adds type metadata we don't need. Errors are returned explicitly as `bool` or status codes, which makes every failure path visible in review.
5. **Your heartbeat uses ticks. Isn't that against your own rule?**
   It's deliberate and limited to Phase 0. The rule covers flight logic, and this task is a toolchain check. The log even shows ticks running ~10% slow under Docker, which is why real logic uses simulator `sat_time`.
