"""Analyse a simulator fsw-packet log (OV_FSW_LOG JSON lines).

    python tools/analyze_fsw_log.py results/fsw_rx.jsonl

Answers the Phase 3 "done when" from the flight software's own telemetry:
  * cadence: how many sat-seconds have exactly one TELEMETRY packet
  * battery: does the fsw-reported battery rise in sun and fall in shadow?
  * heater: does it toggle every orbit, at the right temperatures?
Each log line holds the fsw packet plus the simulator's truth when it arrived
(the in_sunlight flag comes from there; telemetry itself doesn't carry it).
Standard library only, so it runs anywhere.
"""

from __future__ import annotations

import json
import sys
from collections import Counter


def main(path: str) -> None:
    rows = [json.loads(line) for line in open(path, encoding="utf-8")]
    tlm = [r for r in rows if r["pkt"]["type"] == "TELEMETRY"]
    events = [r["pkt"] for r in rows if r["pkt"]["type"] == "EVENT"]
    if not tlm:
        raise SystemExit("no TELEMETRY in log")

    # ---- Cadence ---------------------------------------------------------------
    times = [r["pkt"]["sat_time"] for r in tlm]
    span = times[-1] - times[0] + 1
    counts = Counter(times)
    steps = Counter(int(b - a) for a, b in zip(times, times[1:]))
    print(f"TELEMETRY packets: {len(tlm)} over {span:.0f} sat-s "
          f"({times[0]:.0f} -> {times[-1]:.0f})")
    print(f"  sat-seconds with exactly 1 packet: {sum(1 for c in counts.values() if c == 1) / span:.1%}; "
          f"duplicates: {sum(c - 1 for c in counts.values())}; "
          f"step histogram (s): {dict(sorted(steps.items()))}")
    print(f"  modes seen: {dict(Counter(r['pkt']['mode'] for r in tlm))}")
    for e in events:
        print(f"  EVENT t={e['sat_time']:.0f} {e['event_id']} {e['message']}")

    # ---- Battery: split into contiguous sun / shadow arcs ------------------------
    arcs = []  # (in_sun, t_start, t_end, batt_start, batt_end)
    cur = None
    for r in tlm:
        sun = r["truth"]["in_sunlight"]
        t, b = r["pkt"]["sat_time"], r["pkt"]["battery_pct"]
        if cur is None or cur[0] != sun:
            if cur is not None:
                arcs.append(tuple(cur))
            cur = [sun, t, t, b, b]
        cur[2], cur[4] = t, b
    arcs.append(tuple(cur))
    full = [a for a in arcs[1:-1] if a[2] - a[1] > 600]  # drop partial first/last arcs
    print(f"\nBattery per complete arc (fsw telemetry), {len(full)} arcs:")
    print(f"  {'arc':<7} {'start':>7} {'min':>5} {'batt start':>10} {'batt end':>9} {'change':>8}")
    ok = True
    for sun, t0, t1, b0, b1 in full:
        trend_ok = (b1 > b0) if sun else (b1 < b0)
        ok &= trend_ok or (sun and b1 >= 99.0)  # a full battery can't rise further
        print(f"  {'SUN' if sun else 'SHADOW':<7} {t0:7.0f} {(t1 - t0) / 60:5.1f} {b0:10.2f} {b1:9.2f} "
              f"{b1 - b0:+8.2f} {'ok' if trend_ok else '(full)' if sun and b1 >= 99 else 'WRONG'}")
    print(f"  => battery rises in every sun arc and falls in every shadow arc: {ok}")

    # ---- Heater toggles ----------------------------------------------------------
    toggles = []
    prev = tlm[0]["pkt"]["heater_on"]
    for r in tlm[1:]:
        p = r["pkt"]
        if p["heater_on"] != prev:
            toggles.append((p["sat_time"], p["heater_on"], p["temp_trusted_c"], r["truth"]["in_sunlight"]))
            prev = p["heater_on"]
    print(f"\nHeater toggles: {len(toggles)} "
          f"({len(toggles) / 2 / (span / 5673):.2f} on/off cycles per orbit)")
    for t, on, temp, sun in toggles[:12]:
        print(f"  t={t:7.0f}  heater {'ON ' if on else 'off'}  trusted temp at switch {temp:6.2f} C"
              f"  ({'sun' if sun else 'shadow'})")
    ons = [x for x in toggles if x[1]]
    offs = [x for x in toggles if not x[1]]
    if ons and offs:
        # The heater turns on in the cycle AFTER the temp dropped below 0, so the
        # telemetry sample at the switch is just under 0; likewise just over 5 for off.
        print(f"  switch-ON temps: {min(x[2] for x in ons):.2f}..{max(x[2] for x in ons):.2f} C "
              f"(rule: < 0);  switch-OFF temps: {min(x[2] for x in offs):.2f}..{max(x[2] for x in offs):.2f} C (rule: > 5)")


if __name__ == "__main__":
    main(sys.argv[1] if len(sys.argv) > 1 else "results/fsw_rx.jsonl")
