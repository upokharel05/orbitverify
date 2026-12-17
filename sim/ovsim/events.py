"""Orbit event windows as JSON: passes and target overflights.

    python -m ovsim.events [--hours 48]

Used by the system tests to start a scenario just before an interesting
moment (a pass for commands, an overflight for imaging) instead of flying for
hours of sat-time to reach it. Same orbit model as the simulator itself.
"""

from __future__ import annotations

import argparse
import json

from .config import load_config
from .orbit import OrbitModel


def main() -> None:
    ap = argparse.ArgumentParser(description=__doc__.splitlines()[0])
    ap.add_argument("--config", default="sim/config.yaml")
    ap.add_argument("--hours", type=float, default=48.0)
    args = ap.parse_args()

    cfg = load_config(args.config)
    orbit = OrbitModel(cfg)
    orbit.ensure_cached(0)
    end = int(args.hours * 3600)

    passes = [{"station": p.station, "rise": round(p.rise_s, 1), "set": round(p.set_s, 1),
               "max_elevation_deg": round(p.max_elevation_deg, 1)}
              for p in orbit.find_passes(0, end)]

    targets, eclipses = [], []
    cur_t, start_t, cur_shadow, start_s = None, 0, None, 0
    for t in range(end + 1):
        s = orbit.state(t)
        if s.over_target != cur_t:
            if cur_t is not None:
                targets.append({"target": cur_t, "start": start_t, "end": t})
            cur_t, start_t = s.over_target, t
        shadow = not s.in_sunlight
        if shadow != cur_shadow:
            if cur_shadow:
                eclipses.append({"start": start_s, "end": t})
            cur_shadow, start_s = shadow, t

    print(json.dumps({"hours": args.hours, "passes": passes, "targets": targets,
                      "eclipses": eclipses}))


if __name__ == "__main__":
    main()
