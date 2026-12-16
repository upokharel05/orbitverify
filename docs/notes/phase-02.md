# Phase 2: Simulator skeleton

## What was built (plain English)

The **environment simulator** (`sim/ovsim/`), the program that plays "the universe" for OV-1. It owns the truth (where the satellite is, how full the battery really is, how hot it really is) and it owns **time**.

| Module | Job |
|---|---|
| `orbit.py` | Chains AstroVision engine calls: SGP4 → Earth-fixed → lat/lon/alt, Earth-shadow test, elevation from Davis, distance to the 3 targets. Caches one sample per second for 48 h, built in about 1 s. |
| `models.py` | Truth models. Battery: energy bookkeeping. Thermal: first-order heat balance. Storage: images, refuse when full, downlink oldest first. |
| `sim.py` | The core. One `step()` = exactly 1 satellite second. Builds SENSOR packets with seeded noise and applies ACTUATOR packets. **No I/O and no clock**, so it's deterministic. |
| `server.py` | The runtime. One asyncio loop runs the clock (send SENSOR, sleep 1/speed, step), the UDP socket (5002) and the HTTP API (8100): `/health`, `/state`, `/scenario/reset`, `/speed`. |
| `make_tle.py` | Generates OV-1's synthetic TLE from the mission definition instead of a magic string. |
| `passes.py` | Pass/gap/eclipse report (OPEN ITEM #1). |
| `listen.py` | Dev tool: prints and validates packets arriving on a UDP port. |

**Tests:** 34 pytest unit tests (`docker compose run --rm --build sim-test`, about 4 s). They cover:
- orbit geometry: period, altitude, inclination, eclipses, passes, targets;
- battery math, thermal targets on the real orbit, and storage rules;
- determinism, and that every SENSOR packet is schema-valid;
- the API.

## Done-when check

`GET /state` after 9 sat-minutes (starts in shadow):
```
battery 80% -> 79.07%   expected 2.5 W x 536 s = 0.93 %   ✓
temp 15 -> 4.01 C       expected -35 + 50*exp(-536/2160) = 4.0 C   ✓
alt 504 km, lat 33.7, in_sunlight false, next Davis pass at t=23110 s (06:25 UTC)
```
SENSOR packets captured at the fsw port, from inside the fsw container's network namespace:
```
[1] 214 B valid SENSOR: {"type":"SENSOR","apid":1,"seq":1246,"sat_time":1246.0,"battery_pct":77.902,...}
[2] 214 B valid SENSOR: {"type":"SENSOR","apid":1,"seq":1247,"sat_time":1247.0,...}
```
At 600×, the clock delivered 5862 sat-seconds in 10 real seconds (ideal 6000; the shortfall includes HTTP latency).

## Key design decisions and why

1. **The core has no I/O.** `Simulator` never touches sockets or clocks. The runtime only calls `sensor_packet()` / `step()` / `handle_fsw_packet()`. That's why the same seed gives bit-identical sensor streams (a test checks 300 packets), and why tests run in milliseconds without a network.
2. **Two RNG streams from one seed** (`"42/noise"`, `"42/payload"`). Sensor noise always draws exactly 4 numbers per tick. If image sizes came from the same stream, *when* the fsw takes a picture (which depends on real-time UDP timing) would shift every later noise value and break determinism.
3. **One event loop, no threads.** The HTTP handlers are `async def`, so they run between ticks, never during one. No locks are needed. A reset bumps a generation counter, so the clock throws away a tick that was in progress across the reset.
4. **Deadline-based pacing.** The clock sleeps until absolute deadlines (`deadline += 1/speed`), so jitter doesn't accumulate. After a long stall it resyncs instead of sprinting.
5. **The orbit cache doesn't depend on the seed.** The orbit is the same for every scenario, so the 48 h cache is built once at startup and survives resets. It's only rebuilt if a scenario runs past 48 h.
6. **The TLE is generated, not hand-typed.** RAAN = Sun RA + (LTAN − 12 h)·15°, which gives a 10:30 descending node (the usual EO choice; DESIGN says "~10:30" without naming the node). A test checks that the committed `ov1.tle` equals the generator's output.
7. **Thermal constants were derived, not tuned by trial and error.** The three equilibria are T_sink + Q/k, and τ = C/k sets how far the eclipse cools:

   | Case | Equilibrium | Requirement (DESIGN §3) |
   |---|---|---|
   | sun, no heater | **+25 °C** | ≈ 25 °C |
   | eclipse, no heater | −35 °C, reached with τ = 36 min → **−15 °C** after a 34.6 min eclipse | ≈ −15 °C |
   | eclipse, heater | **+15 °C** | stays > 0 °C |

   k = 0.06 W/K, C = 129.6 J/K, Q_sun = 3.6 W, Q_int = 2 W, Q_heater = 3 W, T_sink = −68.3 °C. Tests fly the real eclipse sequence and confirm −18 < min < −12 without the heater, and min > −0.1 °C with a 0/5 °C thermostat. C is small because this is a lumped model of the electronics stack, not of the whole 4 kg spacecraft.
8. **Sim-side choices not fixed by DESIGN** (all in `sim/config.yaml`, none part of an interface):
   - bus voltage 8.0 V, only to turn solar watts into `solar_current_a`;
   - Q_internal is constant (2 W), not dependent on the camera or radio;
   - before the first ACTUATOR packet: radio on, everything else off, SUN pointing.
9. **One test assumption was wrong, so I fixed the test.** I expected altitude within 480–520 km everywhere. It's 501–528 km, because a circular orbit is ~21 km higher above the *ellipsoid* over the poles (Earth's polar radius is smaller). The test now checks that physics explicitly: ~500 km at the equator, ~520 km at the poles.

## ⚠️ OPEN ITEM #1: report for the owner

`python -m ovsim.passes --hours 48` (Davis, elevation > 10°, AstroVision `find_passes`, rise/set to 1 ms):

```
 #  rise (UTC)        local PST    dur  max el   gap set->rise   rise->rise
 1  01-01 06:25:10    22:25     7.3m   60.3°
 2  01-01 17:57:17    09:57     3.4m   12.7°       11h24m51s    11h32m07s
 3  01-01 19:29:28    11:29     6.8m   35.3°        1h28m48s     1h32m10s
 4  01-02 06:05:30    22:05     7.3m   71.2°       10h29m17s    10h36m03s
 5  01-02 19:09:36    11:09     7.3m   66.4°       12h56m47s    13h04m06s

5 passes; total contact 32.0 min (2.5 passes/day)
MAX gap set->rise : 12h56m47s   (6 h threshold: EXCEEDED; 12 h: EXCEEDED)
MAX rise->rise    : 13h04m06s   (6 h threshold: EXCEEDED; 12 h: EXCEEDED)
eclipses: 30 in 48 h, duration 34.6 min, sunlit fraction 0.631
```

**Finding: the problem is worse than DESIGN anticipated.** The natural gap doesn't just exceed 6 h (radio reset), it also exceeds **12 h**. With Davis alone and the current thresholds, OV-1 would enter **SAFE mode during normal operations** about once every 2 days, even with a NOOP at every pass. The passes come in two daily clusters (~10:00–11:30 and ~22:00 local), because a sun-synchronous orbit crosses a given latitude at the same two local times every day.

How each option changes things (48 h, worst rise→rise interval, which is what the contact timer reaches):

| Option | Passes / 48 h | Max rise→rise | > 6 h | > 12 h |
|---|---|---|---|---|
| Davis only, 10° mask (current) | 5 | **13 h 04 m** | 3 | **1** |
| Davis only, 5° mask | 8 | 11 h 31 m | 3 | 0 |
| Davis only, 0° mask | 11 | 9 h 55 m | 3 | 0 |
| **(a) Davis + Svalbard**, 10° | 26 | 7 h 42 m | **1** | 0 |
| Svalbard only, 10° | 21 | 9 h 34 m | 1 | 0 |

Observations to help the decision:
- **(a) A second station alone doesn't fully fix it.** Even Davis + Svalbard has one 7 h 42 m interval in 48 h, so a radio reset would still happen about daily unless F_COMMS_LOST is raised above ~8 h. It does remove the SAFE-mode problem completely.
- **(b) Raising the thresholds** would need roughly F_COMMS_LOST > 13.1 h and F_COMMS_LOST_SAFE > ~14 h for Davis only, which needs a margin above the 48 h worst case. A longer run (e.g. 7 days) should confirm the true worst case first.
- **(c) Accepting radio resets as normal** with Davis only still leaves the 12 h SAFE problem, so (c) alone isn't enough.
- Changing the elevation mask is a DESIGN.md §1 change ("a pass counts when elevation > 10°"), so it's listed only for information.

### ✅ Resolution (owner decision)

**(a) add Svalbard + raise F_COMMS_LOST to 8 h** (F_COMMS_LOST_SAFE stays 12 h). Applied in:
- DESIGN.md §1, §5.2, §5.3 (now marked RESOLVED with the analysis), §7, §8.2, §11.3;
- REQ-COM-001 text in `requirements.yaml`;
- BUILD_PLAN Phase 11.

Simulator changes:
- `ground_stations` is now a list in `sim/config.yaml`;
- `ground_in_view` = **any** station above 10° (the SENSOR contract is unchanged);
- `/state` shows each station's elevation and which stations are in view;
- passes from both stations are merged into contacts for the gap analysis.

Re-run with both stations (`python -m ovsim.passes --hours 168 --quiet`):
```
96 passes -> 96 contacts (13.7/day), total contact 609 min
MAX start->start    :  7h42m10s  (8 h F_COMMS_LOST: ok; 12 h F_COMMS_LOST_SAFE: ok)
start->start intervals over 8 h: 0, over 12 h: 0 (of 95); margin to 8 h:  0h17m50s
5 longest start->start intervals: 7h42m10s, 7h41m45s, 6h09m42s, 6h07m41s, 6h06m08s
```
The worst interval is a nightly one: the last Svalbard pass (~22:20 UTC) to the first Davis pass (~06:05 UTC). It's very stable, so the **~18 min margin** holds over the week. Consequences to remember:
- The margin depends on the NOOP being sent at the *start* of each contact. If the ground's auto-NOOP is late or missed for one pass, a radio reset is the correct, designed response.
- Changing the orbit (e.g. a different node time) or a station's elevation mask must re-run this analysis. A new unit test (`test_contact_gaps_below_comms_lost_threshold`) fails if the 48 h worst case reaches 8 h.
- Sim tests: 37 pass, including new multi-station tests.

## Interview questions

1. **Why does the simulator own time instead of each program using its own clock?**
   It allows faster-than-real-time testing (600×: a 24 h mission in 2.4 min) and determinism. The fsw computes every timeout from `sat_time` in SENSOR packets, so "10 s persistence" means 10 *satellite* seconds at any speed. It also matches reality: flight software uses spacecraft time, not a laptop clock, and we already saw in Phase 0 that the RTOS tick drifts ~10% under Docker.
2. **How did you decide where to put the orbit plane?**
   For a sun-synchronous orbit, the plane keeps a fixed angle to the Sun. RAAN = right ascension of the Sun + (LTAN − 12 h) × 15°/h. For a 10:30 descending node (22:30 ascending), that's 281.2° + 157.5° = 78.7°. 97.4° is the inclination where J2 precession matches the Earth's ~0.986°/day motion around the Sun at 500 km.
3. **Your thermal model has a heat capacity of 130 J/K. Isn't that unrealistic?**
   For the whole spacecraft yes (~3600 J/K for 4 kg of aluminium). It's a lumped model of the electronics stack, tuned to the behaviour DESIGN asks for: 25 °C sun equilibrium, about −15 °C at the end of eclipse, above 0 °C with the heater. I derived the constants analytically from the equilibria and the time constant, then checked them against the real eclipse sequence in tests. The point is to exercise the heater logic every orbit, not to predict real temperatures.
4. **How do you make tests deterministic when there's random noise?**
   The noise comes from an RNG seeded via `/scenario/reset`, using separate streams so that real-time-dependent events (when an image is taken) can't shift the sensor noise sequence. The core has no clock or I/O, so the same seed gives identical packets, and a test checks this over 300 ticks.
5. **What did OPEN ITEM #1 show, and why does it happen?**
   With one mid-latitude station and a sun-synchronous orbit, passes cluster at two local times per day, so there are long gaps (up to 13 h in 48 h). That exceeds both the 6 h radio-reset and the 12 h SAFE thresholds, so the original design would put OV-1 into SAFE during normal operations. It's a requirements/operations conflict found by analysis before writing any FDIR code. Real missions solve it with more stations, or with comm-loss timers set from contact-gap analysis.
