"""Ground-pass and eclipse report (DESIGN.md OPEN ITEM #1, now resolved).

    python -m ovsim.passes [--hours 48] [--stations Davis,Svalbard] [--quiet]

Prints every pass (elevation > the station's minimum) over the configured
stations, and the gaps between contacts, compared with the F_COMMS_LOST
thresholds (8 h radio reset, 12 h SAFE; DESIGN.md §5.2).

Passes from different stations are merged into "contacts" (if two overlapped,
they'd count as one contact). Two gap measures matter:
  * end -> next start: how long OV-1 is out of contact.
  * start -> next start: what the fsw's contact timer actually reaches, because
    the ground sends a NOOP at the START of each contact (DESIGN.md §5.3).
"""

from __future__ import annotations

import argparse
from dataclasses import replace
from datetime import timedelta

import numpy as np

from .config import load_config
from .orbit import OrbitModel, merge_contacts

COMMS_LOST_S = 8 * 3600        # DESIGN.md §5.2 F_COMMS_LOST
COMMS_LOST_SAFE_S = 12 * 3600  # F_COMMS_LOST_SAFE
PST = timedelta(hours=-8)      # Davis local standard time (January)


def hms(seconds: float) -> str:
    s = int(round(seconds))
    return f"{s // 3600:2d}h{(s % 3600) // 60:02d}m{s % 60:02d}s"


def eclipse_windows(sunlit: np.ndarray) -> list[tuple[int, int]]:
    """(start, end) index pairs of complete shadow runs (cut-off edges excluded)."""
    shadow = ~sunlit
    edges = np.flatnonzero(np.diff(shadow.astype(np.int8)))
    out = []
    for a, b in zip(edges, edges[1:]):
        if shadow[a + 1]:  # a is the last sunlit sample before shadow
            out.append((int(a + 1), int(b + 1)))
    return out


def check(label: str, value: float) -> str:
    return (f"{label}: {hms(value)}  (8 h F_COMMS_LOST: "
            f"{'EXCEEDED' if value > COMMS_LOST_S else 'ok'}; 12 h F_COMMS_LOST_SAFE: "
            f"{'EXCEEDED' if value > COMMS_LOST_SAFE_S else 'ok'})")


def main() -> None:
    ap = argparse.ArgumentParser(description=__doc__.splitlines()[0])
    ap.add_argument("--config", default="sim/config.yaml")
    ap.add_argument("--hours", type=float, default=48.0)
    ap.add_argument("--stations", default="", help="comma-separated subset (default: all)")
    ap.add_argument("--quiet", action="store_true", help="summary only, no per-pass table")
    args = ap.parse_args()

    cfg = load_config(args.config)
    if args.stations:
        wanted = set(args.stations.split(","))
        cfg = replace(cfg, ground_stations=tuple(g for g in cfg.ground_stations if g.name in wanted))
        if not cfg.ground_stations:
            raise SystemExit(f"no configured station matches {args.stations!r}")
    orbit = OrbitModel(cfg)
    end_s = args.hours * 3600
    passes = orbit.find_passes(0, end_s)
    names = ", ".join(f"{g.name} (>{g.min_elevation_deg:g}°)" for g in cfg.ground_stations)

    print(f"OV-1 passes over {names}; {args.hours:g} h from {cfg.epoch:%Y-%m-%d %H:%M}Z; "
          f"orbit period {orbit.period_min:.2f} min\n")
    if not args.quiet:
        print(f"{'#':>3}  {'station':<9} {'rise (UTC)':<15} {'PST':<5} {'dur':>6} {'max el':>7}  "
              f"{'gap end->rise':>13}  {'rise->rise':>11}")
        prev = None
        for i, p in enumerate(passes, 1):
            rise = cfg.epoch + timedelta(seconds=p.rise_s)
            gap = r2r = ""
            if prev is not None:
                gap, r2r = hms(p.rise_s - prev.set_s), hms(p.rise_s - prev.rise_s)
            print(f"{i:3d}  {p.station:<9} {rise:%m-%d %H:%M:%S} {rise + PST:%H:%M} "
                  f"{p.duration_s / 60:5.1f}m {p.max_elevation_deg:6.1f}°  {gap:>13}  {r2r:>11}")
            prev = p
        print()

    contacts = merge_contacts(passes)
    if len(contacts) < 2:
        print("fewer than 2 contacts; no gaps to report")
        return
    gaps = [b[0] - a[1] for a, b in zip(contacts, contacts[1:])]
    r2r = [b[0] - a[0] for a, b in zip(contacts, contacts[1:])]
    worst = int(np.argmax(r2r))
    worst_at = cfg.epoch + timedelta(seconds=contacts[worst][0])

    print(f"{len(passes)} passes -> {len(contacts)} contacts "
          f"({len(contacts) / (args.hours / 24):.1f}/day), total contact "
          f"{sum(b - a for a, b in contacts) / 60:.0f} min")
    print(f"epoch -> first contact: {hms(contacts[0][0])}")
    print(check("MAX gap end->start  ", max(gaps)))
    print(check("MAX start->start    ", max(r2r)) + f"  [from {worst_at:%m-%d %H:%M}Z]")
    print(f"start->start intervals over 8 h: {sum(x > COMMS_LOST_S for x in r2r)}, "
          f"over 12 h: {sum(x > COMMS_LOST_SAFE_S for x in r2r)} (of {len(r2r)}); "
          f"margin to 8 h: {hms(COMMS_LOST_S - max(r2r))}")
    longest = sorted(r2r, reverse=True)[:5]
    print("5 longest start->start intervals: " + ", ".join(hms(x).strip() for x in longest))

    orbit.ensure_cached(0)
    _, sunlit = orbit.sunlit_array()
    ecl = eclipse_windows(sunlit)
    if ecl:
        d = np.array([b - a for a, b in ecl]) / 60
        print(f"\neclipses (first {len(sunlit) / 3600:.0f} h): {len(ecl)}, duration "
              f"{d.min():.1f}-{d.max():.1f} min, sunlit fraction {sunlit.mean():.3f}")


if __name__ == "__main__":
    main()
