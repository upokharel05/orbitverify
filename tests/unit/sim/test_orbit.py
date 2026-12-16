"""Orbit sanity checks: does OV-1 fly the orbit DESIGN.md §1 describes?"""

from pathlib import Path

import numpy as np

from ovsim.make_tle import make_tle, tle_checksum
from ovsim.orbit import great_circle_km, merge_contacts, read_tle
from ovsim.passes import eclipse_windows


def test_committed_tle_matches_generator(cfg):
    # sim/data/ov1.tle must be exactly what make_tle produces (no hand edits).
    assert read_tle(cfg.tle_file) == make_tle()


def test_tle_checksums():
    for line in make_tle():
        assert int(line[68]) == tle_checksum(line)


def test_period_about_95_minutes(orbit):
    assert 94.0 < orbit.period_min < 96.0


def test_altitude_about_500_km(orbit):
    # Geodetic height (above the WGS-84 ellipsoid) of a CIRCULAR orbit still
    # varies with latitude: Earth's polar radius is ~21 km smaller than its
    # equatorial radius, so OV-1 is ~500 km up at the equator but ~520 km over
    # the poles. Check both ends of that, not one flat band.
    states = [orbit.state(t) for t in range(0, 6 * 3600, 30)]
    equator = [s.alt_km for s in states if abs(s.lat_deg) < 10]
    polar = [s.alt_km for s in states if abs(s.lat_deg) > 75]
    assert 490 < min(equator) and max(equator) < 510
    assert 510 < min(polar) and max(polar) < 535
    assert 15 < (sum(polar) / len(polar)) - (sum(equator) / len(equator)) < 30


def test_max_latitude_matches_inclination(orbit):
    # A 97.4 deg orbit reaches latitude 180 - 97.4 = 82.6 deg.
    lats = [abs(orbit.state(t).lat_deg) for t in range(0, 2 * 3600)]
    assert abs(max(lats) - 82.6) < 0.5


def test_eclipse_every_orbit_about_a_third(orbit):
    _, sunlit = orbit.sunlit_array()
    windows = eclipse_windows(sunlit)
    durations_min = np.array([b - a for a, b in windows]) / 60
    hours = len(sunlit) / 3600
    assert abs(len(windows) - hours * 60 / orbit.period_min) <= 2   # one per orbit
    assert 30 < durations_min.min() and durations_min.max() < 40     # "~35 min"
    assert 0.6 < sunlit.mean() < 0.7                                # ~1/3 in shadow


def test_pass_windows_agree_with_per_second_samples(orbit):
    # find_passes (bisection to 1 ms) vs the cache's per-second elevation test.
    day = 24 * 3600
    in_view_s = sum(orbit.state(t).ground_in_view for t in range(0, day))
    passes = [p for p in orbit.passes if p.set_s <= day]
    contacts = merge_contacts(passes)
    assert passes, "expected passes within a day"
    assert abs(in_view_s - sum(b - a for a, b in contacts)) <= 2 * len(contacts) + 2
    for p in passes:
        assert p.max_elevation_deg > 10.0
        mid = orbit.state(int((p.rise_s + p.set_s) / 2))
        assert p.station in mid.stations_in_view and mid.ground_in_view


def test_both_stations_have_passes_and_any_counts(orbit, cfg):
    names = {g.name for g in cfg.ground_stations}
    assert names == {"Davis", "Svalbard"}
    assert {p.station for p in orbit.passes} == names
    for t in range(0, 12 * 3600, 5):
        s = orbit.state(t)
        assert s.ground_in_view == any(
            s.station_elevations_deg[g.name] > g.min_elevation_deg for g in cfg.ground_stations)


def test_contact_gaps_below_comms_lost_threshold(orbit):
    # OPEN ITEM #1 decision: with Davis + Svalbard, the fsw contact timer (reset
    # by a NOOP at the start of each contact) must never reach F_COMMS_LOST = 8 h
    # in normal operations. Checked over the 48 h cache; see the 7-day report in
    # docs/notes/phase-02.md for the long-run margin.
    contacts = merge_contacts(orbit.passes)
    start_to_start = [b[0] - a[0] for a, b in zip(contacts, contacts[1:])]
    assert max(start_to_start) < 8 * 3600


def test_merge_contacts_joins_overlaps():
    from ovsim.orbit import PassWindow
    p = [PassWindow("A", 0, 100, 20), PassWindow("B", 50, 200, 30), PassWindow("A", 300, 400, 15)]
    assert merge_contacts(p) == [(0, 200), (300, 400)]


def test_every_target_overflown_within_48h(orbit, cfg):
    seen = {orbit.state(t).over_target for t in range(0, 48 * 3600, 10)}
    for target in cfg.targets:
        assert target.name in seen


def test_over_target_really_within_radius(orbit, cfg):
    by_name = {t.name: t for t in cfg.targets}
    for t in range(0, 48 * 3600, 7):
        s = orbit.state(t)
        if s.over_target:
            tg = by_name[s.over_target]
            assert great_circle_km(s.lat_deg, s.lon_deg, tg.lat_deg, tg.lon_deg) <= cfg.target_radius_km


def test_great_circle_known_distance():
    # One degree of latitude is ~111.2 km on a 6371 km sphere.
    assert abs(great_circle_km(0, 0, 1, 0) - 111.19) < 0.05
