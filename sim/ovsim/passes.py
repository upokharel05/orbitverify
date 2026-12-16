"""Ground-pass and eclipse report, used for DESIGN.md OPEN ITEM #1.

    python -m ovsim.passes [--hours 48] [--config sim/config.yaml]

Prints every Davis pass (elevation > 10 deg) and the gaps between them, and
compares the gaps with the F_COMMS_LOST thresholds (6 h radio reset, 12 h SAFE).

Two gap measures matter:
  * set -> next rise: how long OV-1 is out of contact.
  * rise -> next rise: what the fsw's contact timer actually reaches, because the
    ground sends a NOOP at the START of each pass (DESIGN.md §5.3). The timer is
    reset at a rise and next reset at the following rise.
"""

from __future__ import annotations

import argparse
from datetime import timedelta

import numpy as np

from .config import load_config
from .orbit import OrbitModel

COMMS_LOST_S = 6 * 3600        # DESIGN.md §5.2 F_COMMS_LOST
COMMS_LOST_SAFE_S = 12 * 3600  # F_COMMS_LOST_SAFE
PST = timedelta(hours=-8)      # Davis local standard time (January)


def hms(seconds: float) -> str:
    s = int(round(seconds))
    return f"{s // 3600:2d}h{(s % 3600) // 60:02d}m{s % 60:02d}s"


def eclipse_windows(sunlit: np.ndarray) -> list[tuple[int, int]]:
    """(start, end) index pairs of contiguous shadow runs, edges excluded if cut off."""
    shadow = ~sunlit
    edges = np.flatnonzero(np.diff(shadow.astype(np.int8)))
    out = []
    for a, b in zip(edges[::1], edges[1::1]):
        if shadow[a + 1]:  # a is the last sunlit sample before shadow
            out.append((int(a + 1), int(b + 1)))
    return out


def main() -> None:
    ap = argparse.ArgumentParser(description=__doc__.splitlines()[0])
    ap.add_argument("--config", default="sim/config.yaml")
    ap.add_argument("--hours", type=float, default=48.0)
    args = ap.parse_args()

    cfg = load_config(args.config)
    orbit = OrbitModel(cfg)
    end_s = args.hours * 3600
    passes = orbit.find_passes(0, end_s)
    gs = cfg.ground_station

    print(f"OV-1 passes over {gs.name} (elev > {gs.min_elevation_deg:g} deg), "
          f"{args.hours:g} h from {cfg.epoch:%Y-%m-%d %H:%M}Z, orbit period {orbit.period_min:.2f} min\n")
    print(f"{'#':>2}  {'rise (UTC)':<17} {'local PST':<9} {'dur':>6} {'max el':>7}  "
          f"{'gap set->rise':>14}  {'rise->rise':>11}")
    max_gap = (0.0, None)
    max_r2r = (0.0, None)
    prev = None
    for i, p in enumerate(passes, 1):
        rise_utc = cfg.epoch + timedelta(seconds=p.rise_s)
        gap = r2r = ""
        if prev is not None:
            g = p.rise_s - prev.set_s
            rr = p.rise_s - prev.rise_s
            gap, r2r = hms(g), hms(rr)
            if g > max_gap[0]:
                max_gap = (g, (prev, p))
            if rr > max_r2r[0]:
                max_r2r = (rr, (prev, p))
        print(f"{i:2d}  {rise_utc:%m-%d %H:%M:%S}    {rise_utc + PST:%H:%M}   "
              f"{p.duration_s / 60:5.1f}m {p.max_elevation_deg:6.1f}°  {gap:>14}  {r2r:>11}")
        prev = p

    # Leading/trailing gaps (epoch -> first rise, last set -> end) aren't true
    # pass-to-pass gaps, but are shown so nothing is hidden.
    lead = passes[0].rise_s if passes else end_s
    print(f"\n{len(passes)} passes; total contact {sum(p.duration_s for p in passes) / 60:.1f} min "
          f"({len(passes) / (args.hours / 24):.1f} passes/day)")
    print(f"epoch -> first rise: {hms(lead)}")
    print(f"MAX gap set->rise : {hms(max_gap[0])}   (6 h threshold: "
          f"{'EXCEEDED' if max_gap[0] > COMMS_LOST_S else 'ok'}; 12 h: "
          f"{'EXCEEDED' if max_gap[0] > COMMS_LOST_SAFE_S else 'ok'})")
    print(f"MAX rise->rise    : {hms(max_r2r[0])}   (6 h threshold: "
          f"{'EXCEEDED' if max_r2r[0] > COMMS_LOST_S else 'ok'}; 12 h: "
          f"{'EXCEEDED' if max_r2r[0] > COMMS_LOST_SAFE_S else 'ok'})")
    n_over6 = sum(1 for a, b in zip(passes, passes[1:]) if b.rise_s - a.rise_s > COMMS_LOST_S)
    n_over12 = sum(1 for a, b in zip(passes, passes[1:]) if b.rise_s - a.rise_s > COMMS_LOST_SAFE_S)
    print(f"rise->rise intervals over 6 h: {n_over6}, over 12 h: {n_over12} "
          f"(out of {max(len(passes) - 1, 0)})")

    # Eclipse sanity check (from the per-second cache).
    orbit.ensure_cached(0)
    _, sunlit = orbit.sunlit_array()
    ecl = eclipse_windows(sunlit)
    if ecl:
        d = np.array([b - a for a, b in ecl]) / 60
        print(f"\neclipses: {len(ecl)} in {len(sunlit) / 3600:.0f} h, duration "
              f"{d.min():.1f}-{d.max():.1f} min, sunlit fraction {sunlit.mean():.3f}")


if __name__ == "__main__":
    main()
