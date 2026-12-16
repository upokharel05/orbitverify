"""Generate OV-1's synthetic TLE (sim/data/ov1.tle).

    python -m ovsim.make_tle [--out sim/data/ov1.tle]

OV-1 is fictional, so there's no real element set. We build one from the
mission definition (DESIGN.md §1):
  * ~500 km circular orbit
  * 97.4 deg inclination (sun-synchronous at 500 km)
  * descending node at 10:30 local solar time (the usual Earth-observation choice;
    the ascending node is then at 22:30)
  * epoch 2027-01-01T00:00:00Z

The only non-obvious number is the RAAN: the orbit plane must sit at a fixed
angle from the Sun. Local time of the ascending node (LTAN) relates to the
Sun's right ascension by  RAAN = RA_sun + (LTAN - 12 h) * 15 deg/h.
"""

from __future__ import annotations

import argparse
import math
from datetime import UTC, datetime
from pathlib import Path

import astrovision_engine as av

MU_KM3_S2 = 398600.8        # WGS-72, the gravity model SGP4 uses
EARTH_RADIUS_KM = 6378.135  # WGS-72 equatorial radius

ALTITUDE_KM = 500.0
INCLINATION_DEG = 97.4
LTDN_HOURS = 10.5           # local time of descending node
EPOCH = datetime(2027, 1, 1, tzinfo=UTC)
CATALOG_NUMBER = 99001      # fictional (99xxx is unused by real objects in this range)
BSTAR = 2.0e-5              # light drag; irrelevant over 48 h but realistic


def tle_checksum(line: str) -> int:
    """Sum of digits, with '-' counting as 1, modulo 10 (TLE column 69)."""
    return sum(int(c) if c.isdigit() else (1 if c == "-" else 0) for c in line[:68]) % 10


def tle_exp(value: float) -> str:
    """TLE 'assumed decimal point' format, e.g. 2.0e-5 -> ' 20000-4'."""
    if value == 0.0:
        return " 00000-0"
    exponent = math.floor(math.log10(abs(value))) + 1
    mantissa = abs(value) / 10**exponent  # in [0.1, 1)
    sign = "-" if value < 0 else " "
    return f"{sign}{round(mantissa * 1e5):05d}{'-' if exponent < 0 else '+'}{abs(exponent)}"


def sun_right_ascension_deg(when: datetime) -> float:
    jd = av.to_julian_date(when)
    x, y, _ = av.sun_position_mod_km(jd)
    return math.degrees(math.atan2(y, x)) % 360.0


def make_tle() -> tuple[str, str]:
    a_km = EARTH_RADIUS_KM + ALTITUDE_KM
    n_rev_day = math.sqrt(MU_KM3_S2 / a_km**3) * 86400.0 / (2.0 * math.pi)
    ltan_hours = (LTDN_HOURS + 12.0) % 24.0
    raan = (sun_right_ascension_deg(EPOCH) + (ltan_hours - 12.0) * 15.0) % 360.0

    day_of_year = EPOCH.timetuple().tm_yday + (
        EPOCH.hour * 3600 + EPOCH.minute * 60 + EPOCH.second) / 86400.0
    epoch_str = f"{EPOCH.year % 100:02d}{day_of_year:012.8f}"

    line1 = (f"1 {CATALOG_NUMBER:05d}U {'27001A':<8} {epoch_str:14s} {' .00000000':10s} "
             f"{' 00000-0':8s} {tle_exp(BSTAR):8s} 0 {999:4d}")
    line2 = (f"2 {CATALOG_NUMBER:05d} {INCLINATION_DEG:8.4f} {raan:8.4f} {1000:07d} "
             f"{0.0:8.4f} {0.0:8.4f} {n_rev_day:11.8f}{1:5d}")
    assert len(line1) == 68 and len(line2) == 68, (len(line1), len(line2))
    return line1 + str(tle_checksum(line1)), line2 + str(tle_checksum(line2))


def main() -> None:
    ap = argparse.ArgumentParser(description=__doc__.splitlines()[0])
    ap.add_argument("--out", type=Path, default=Path("sim/data/ov1.tle"))
    args = ap.parse_args()

    l1, l2 = make_tle()
    # Round-trip through the engine's parser (checks columns and checksums).
    orbit = av.Sgp4Propagator(av.parse_tle(l1, l2)).mean_orbit
    args.out.write_text(f"OV-1\n{l1}\n{l2}\n", encoding="ascii")
    print(f"wrote {args.out}\n{l1}\n{l2}")
    print(f"perigee {orbit.perigee_altitude_km:.1f} km, apogee {orbit.apogee_altitude_km:.1f} km, "
          f"period {orbit.period_min:.2f} min")


if __name__ == "__main__":
    main()
