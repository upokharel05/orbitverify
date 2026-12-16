"""OV-1 orbit: where it is, whether it's sunlit, what it can see.

All orbital mathematics comes from AstroVision's C++ engine (astrovision_engine).
This module only chains the calls and caches the results:

    sat_time -> UTC -> SGP4 (TEME) -> Earth-fixed (ITRF) -> lat/lon/alt
                                   -> sunlit?  (engine's Earth-shadow test)
                                   -> elevation seen from each ground station
                                   -> within 300 km of a target?

`ground_in_view` is true when ANY station sees OV-1 above its minimum elevation
(Davis + Svalbard; DESIGN.md §1, OPEN ITEM #1 decision).

The orbit doesn't depend on the scenario seed, so the cache survives
/scenario/reset. It holds one sample per satellite second for `cache_hours`
(48 h = 172 800 samples, built in about 1 s) and is rebuilt from a new start
point if the simulation runs past it.
"""

from __future__ import annotations

import math
from dataclasses import dataclass
from datetime import datetime

import astrovision_engine as av
import numpy as np

from .config import GroundStation, SimConfig

EARTH_MEAN_RADIUS_KM = 6371.0  # for great-circle distance to targets


@dataclass(frozen=True)
class OrbitState:
    """Truth about OV-1's orbit at one satellite second."""
    sat_time: int
    lat_deg: float
    lon_deg: float
    alt_km: float
    in_sunlight: bool
    station_elevations_deg: dict[str, float]
    stations_in_view: tuple[str, ...]
    over_target: str | None

    @property
    def ground_in_view(self) -> bool:
        return bool(self.stations_in_view)


@dataclass(frozen=True)
class PassWindow:
    """One ground-station pass, in satellite seconds (from AstroVision find_passes)."""
    station: str
    rise_s: float
    set_s: float
    max_elevation_deg: float

    @property
    def duration_s(self) -> float:
        return self.set_s - self.rise_s


def great_circle_km(lat1_deg, lon1_deg, lat2_deg, lon2_deg):
    """Haversine distance on a spherical Earth (works on floats or numpy arrays)."""
    p1, p2 = np.radians(lat1_deg), np.radians(lat2_deg)
    dp = p2 - p1
    dl = np.radians(lon2_deg) - np.radians(lon1_deg)
    h = np.sin(dp / 2) ** 2 + np.cos(p1) * np.cos(p2) * np.sin(dl / 2) ** 2
    return 2 * EARTH_MEAN_RADIUS_KM * np.arcsin(np.sqrt(np.clip(h, 0.0, 1.0)))


def read_tle(path) -> tuple[str, str]:
    """Return the two element lines; an optional name line is skipped."""
    lines = [ln.rstrip() for ln in open(path, encoding="ascii") if ln.strip()]
    l1 = next(ln for ln in lines if ln.startswith("1 "))
    l2 = next(ln for ln in lines if ln.startswith("2 "))
    return l1, l2


def merge_contacts(passes: list[PassWindow]) -> list[tuple[float, float]]:
    """Combine passes from all stations into contact windows (overlaps merged)."""
    out: list[list[float]] = []
    for p in sorted(passes, key=lambda p: p.rise_s):
        if out and p.rise_s <= out[-1][1]:
            out[-1][1] = max(out[-1][1], p.set_s)
        else:
            out.append([p.rise_s, p.set_s])
    return [(a, b) for a, b in out]


class OrbitModel:
    def __init__(self, cfg: SimConfig) -> None:
        self._cfg = cfg
        self._epoch_ns = av.datetime_to_unix_ns(cfg.epoch)
        self._propagator = av.Sgp4Propagator(av.parse_tle(*read_tle(cfg.tle_file)))
        self.stations: tuple[GroundStation, ...] = cfg.ground_stations
        self._observers = [
            av.Observer(av.Geodetic.from_degrees(gs.lat_deg, gs.lon_deg, gs.height_km))
            for gs in self.stations
        ]
        self._min_elev = np.array([gs.min_elevation_deg for gs in self.stations])
        self._cache_len = int(cfg.cache_hours * 3600)
        self._target_names = [t.name for t in cfg.targets]
        self._cache_start = -1  # nothing cached yet
        self.passes: list[PassWindow] = []

    @property
    def epoch(self) -> datetime:
        return self._cfg.epoch

    @property
    def period_min(self) -> float:
        return self._propagator.mean_orbit.period_min

    def sat_time_to_unix_ns(self, sat_time: float) -> int:
        return self._epoch_ns + int(round(sat_time * 1e9))

    # ---- Cache --------------------------------------------------------------

    def ensure_cached(self, sat_time: int) -> None:
        """Make sure `sat_time` is inside the cache; rebuild from there if not."""
        start = self._cache_start
        if start < 0 or not (start <= sat_time < start + self._cache_len):
            self._build_cache(sat_time)

    def _build_cache(self, start: int) -> None:
        n = self._cache_len
        lat = np.empty(n)
        lon = np.empty(n)
        alt = np.empty(n)
        elev = np.empty((len(self.stations), n))  # one row per station
        sunlit = np.empty(n, dtype=bool)

        for i in range(n):
            ns = self.sat_time_to_unix_ns(start + i)
            sample = self._propagator.propagate_checked_unix_ns(ns)
            if not sample.ok:
                raise RuntimeError(f"SGP4 failed at sat_time={start + i}: {sample.status}")
            r_itrf, v_itrf = av.teme_to_itrf_unix_ns(
                sample.position_teme_km, sample.velocity_teme_km_s, ns)
            geo = av.itrf_to_geodetic(r_itrf)
            lat[i] = math.degrees(geo.latitude_rad)
            lon[i] = math.degrees(geo.longitude_rad)
            alt[i] = geo.height_km
            for k, obs in enumerate(self._observers):
                elev[k, i] = math.degrees(av.look_angles(obs, r_itrf, v_itrf).elevation_rad)
            # Shadow test: Sun (mean-of-date) vs satellite (TEME). The two frames
            # differ by nutation (< 0.01 deg), far below what an eclipse edge needs.
            sun = av.sun_position_mod_km(av.julian_date_from_unix_ns(ns))
            sunlit[i] = av.is_sunlit(sample.position_teme_km, sun)

        # Nearest target within the radius, else -1. Vectorised over all samples.
        target = np.full(n, -1, dtype=np.int8)
        best = np.full(n, np.inf)
        for idx, t in enumerate(self._cfg.targets):
            d = great_circle_km(lat, lon, t.lat_deg, t.lon_deg)
            closer = (d <= self._cfg.target_radius_km) & (d < best)
            target[closer] = idx
            best = np.minimum(best, d)

        self._lat, self._lon, self._alt = lat, lon, alt
        self._elev, self._sunlit, self._target = elev, sunlit, target
        self._in_view = elev > self._min_elev[:, None]
        self._cache_start = start
        self.passes = self.find_passes(start, start + n)

    # ---- Queries --------------------------------------------------------------

    def state(self, sat_time: int) -> OrbitState:
        self.ensure_cached(sat_time)
        i = sat_time - self._cache_start
        t = int(self._target[i])
        return OrbitState(
            sat_time=sat_time,
            lat_deg=float(self._lat[i]),
            lon_deg=float(self._lon[i]),
            alt_km=float(self._alt[i]),
            in_sunlight=bool(self._sunlit[i]),
            station_elevations_deg={gs.name: float(self._elev[k, i])
                                    for k, gs in enumerate(self.stations)},
            stations_in_view=tuple(gs.name for k, gs in enumerate(self.stations)
                                   if self._in_view[k, i]),
            over_target=self._target_names[t] if t >= 0 else None,
        )

    def find_passes(self, start_s: float, end_s: float) -> list[PassWindow]:
        """Passes over every station, sorted by rise. Rise/set are the moments the
        elevation crosses the station's minimum, refined to ~1 ms by the engine."""
        out = []
        for gs, obs in zip(self.stations, self._observers):
            search = av.find_passes_unix_ns(
                self._propagator, obs,
                self.sat_time_to_unix_ns(start_s), self.sat_time_to_unix_ns(end_s),
                math.radians(gs.min_elevation_deg))
            for p in search.passes:
                out.append(PassWindow(
                    station=gs.name,
                    rise_s=(p.rise.unix_ns - self._epoch_ns) / 1e9,
                    set_s=(p.set.unix_ns - self._epoch_ns) / 1e9,
                    max_elevation_deg=math.degrees(p.culmination.elevation_rad),
                ))
        return sorted(out, key=lambda p: p.rise_s)

    def next_pass(self, sat_time: float) -> PassWindow | None:
        """The current pass if in one, else the next one inside the cache."""
        for p in self.passes:
            if p.set_s >= sat_time:
                return p
        return None

    def sunlit_array(self) -> tuple[int, np.ndarray]:
        """(cache start, per-second sunlit flags), for reports and tests."""
        return self._cache_start, self._sunlit
