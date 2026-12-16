"""Simulator core: owns truth and time (DESIGN.md §2 rule 1, §8.1).

`Simulator` has no sockets, no sleeping and no wall clock. The runtime
(server.py) calls, once per tick:

    packet = sim.sensor_packet()   # SENSOR for the current sat_time
    ... send it, sleep 1/speed real seconds ...
    sim.step()                     # advance truth by exactly 1 satellite second

and passes every packet from the flight software to `handle_fsw_packet()`.
Keeping the core free of I/O makes it deterministic: the same seed gives the
same sensor noise, whatever the speed or the machine.
"""

from __future__ import annotations

import random
from collections import Counter
from dataclasses import asdict, replace
from datetime import timedelta
from typing import Any

import ovinterfaces as ovi

from .config import SimConfig
from .models import ActuatorState, Battery, StorageModel, ThermalModel
from .orbit import OrbitModel, OrbitState

MIN_SPEED = 1.0    # DESIGN.md §6.8
MAX_SPEED = 600.0


class Simulator:
    def __init__(self, cfg: SimConfig, orbit: OrbitModel) -> None:
        self.cfg = cfg
        self.orbit = orbit
        self.speed_factor = min(max(cfg.default_speed, MIN_SPEED), MAX_SPEED)
        self.reset(cfg.default_seed)

    # ---- Scenario control -----------------------------------------------------

    def reset(self, seed: int, start_battery_pct: float | None = None,
              start_time: int = 0) -> None:
        """Restart from the epoch (or `start_time` sat seconds after it)."""
        if start_time < 0:
            raise ValueError("start_time must be >= 0")
        self.seed = seed
        self.sat_time = int(start_time)
        # Two independent random streams, both derived from the seed. Sensor
        # noise draws exactly 4 numbers per tick, so its sequence never depends
        # on when the fsw happens to take an image.
        self._noise_rng = random.Random(f"{seed}/noise")
        self._payload_rng = random.Random(f"{seed}/payload")
        self._seq = ovi.SeqCounter()

        self.battery = Battery(self.cfg.power, self.cfg.power.start_pct
                               if start_battery_pct is None else start_battery_pct)
        self.thermal = ThermalModel(self.cfg.thermal)
        self.storage = StorageModel(self.cfg.storage)
        a = self.cfg.default_actuators
        self.actuators = ActuatorState(a.heater_on, a.camera_on, a.radio_on, a.radio_tx, a.pointing)
        self.last_actuator_sat_time: int | None = None
        self.rx_counts: Counter[str] = Counter()
        self.rx_rejected = 0
        self.last_fsw_telemetry: dict[str, Any] | None = None  # the fsw's view, for logs
        self.sensor_sent = 0
        self._orbit_now: OrbitState = self.orbit.state(self.sat_time)

    def set_speed(self, factor: float) -> None:
        if not MIN_SPEED <= factor <= MAX_SPEED:
            raise ValueError(f"speed factor must be in {MIN_SPEED:g}..{MAX_SPEED:g}")
        self.speed_factor = float(factor)

    # ---- Time ---------------------------------------------------------------

    def step(self) -> None:
        """Advance truth from sat_time to sat_time + 1 s.

        The physics over [t, t+1) uses the orbit state at t and the actuator
        commands in force at t: a simple, explicit (Euler) step.
        """
        dt = 1.0
        o = self._orbit_now
        act = self.actuators
        self.battery.step(dt, o.in_sunlight, act)
        self.thermal.step(dt, o.in_sunlight, act.heater_on)
        if act.radio_on and act.radio_tx and o.ground_in_view:
            self.storage.downlink(dt)
        self.sat_time += 1
        self._orbit_now = self.orbit.state(self.sat_time)

    # ---- Packets --------------------------------------------------------------

    def sensor_packet(self) -> dict[str, Any]:
        """SENSOR packet for the current sat_time: truth + seeded Gaussian noise."""
        n = self.cfg.noise
        g = self._noise_rng.gauss
        o = self._orbit_now
        battery = min(max(self.battery.pct + g(0.0, n.battery_pct), 0.0), 100.0)
        solar = max(self.battery.solar_current_a + g(0.0, n.solar_current_a), 0.0)
        t1 = self.thermal.temp_c + g(0.0, n.temp_c)
        t2 = self.thermal.temp_c + g(0.0, n.temp_c)
        self.sensor_sent += 1
        return ovi.sensor(
            self._seq.next(), float(self.sat_time),
            battery_pct=round(battery, 3),
            solar_current_a=round(solar, 4),
            temp1_c=round(t1, 3),
            temp2_c=round(t2, 3),
            in_sunlight=o.in_sunlight,
            ground_in_view=o.ground_in_view,
            over_target=o.over_target,
            speed_factor=self.speed_factor,
        )

    def handle_fsw_packet(self, packet: dict[str, Any]) -> None:
        """React to a (schema-valid) packet from the flight software."""
        ptype = packet["type"]
        self.rx_counts[ptype] += 1
        if ptype == "TELEMETRY":
            self.last_fsw_telemetry = packet
        if ptype != "ACTUATOR":
            return  # TELEMETRY/EVENT/ACK: forwarded to ground from Phase 4 on
        self.actuators = replace(
            self.actuators,
            heater_on=packet["heater_on"], camera_on=packet["camera_on"],
            radio_on=packet["radio_on"], radio_tx=packet["radio_tx"],
            pointing=packet["pointing"],
        )
        self.last_actuator_sat_time = self.sat_time
        # take_image is a one-shot trigger; the camera must be powered.
        if packet["take_image"] and packet["camera_on"]:
            self.storage.take_image(self.sat_time, self._orbit_now.over_target, self._payload_rng)

    # ---- Introspection (GET /state) -----------------------------------------------

    def snapshot(self) -> dict[str, Any]:
        o = self._orbit_now
        nxt = self.orbit.next_pass(self.sat_time)
        utc = self.cfg.epoch + timedelta(seconds=self.sat_time)
        return {
            "sat_time": self.sat_time,
            "utc": utc.isoformat().replace("+00:00", "Z"),
            "speed_factor": self.speed_factor,
            "seed": self.seed,
            "battery": {
                "pct": round(self.battery.pct, 3),
                "energy_wh": round(self.battery.energy_wh, 4),
                "generation_w": self.battery.generation_w,
                "load_w": self.battery.load_w,
            },
            "thermal": {
                "temp_c": round(self.thermal.temp_c, 3),
                "equilibrium_c": round(self.thermal.equilibrium_c(
                    o.in_sunlight, self.actuators.heater_on), 2),
            },
            "orbit": {
                "lat_deg": round(o.lat_deg, 4),
                "lon_deg": round(o.lon_deg, 4),
                "alt_km": round(o.alt_km, 2),
                "in_sunlight": o.in_sunlight,
                "station_elevation_deg": {k: round(v, 2)
                                          for k, v in o.station_elevations_deg.items()},
                "stations_in_view": list(o.stations_in_view),
                "ground_in_view": o.ground_in_view,
                "over_target": o.over_target,
                "next_pass": None if nxt is None else {
                    "station": nxt.station,
                    "rise_sat_time": round(nxt.rise_s, 1),
                    "set_sat_time": round(nxt.set_s, 1),
                    "max_elevation_deg": round(nxt.max_elevation_deg, 1),
                },
            },
            "storage": {
                "images": len(self.storage.images),
                "used_mb": round(self.storage.used_mb, 3),
                "capacity_mb": self.cfg.storage.capacity_mb,
                "refused": self.storage.refused,
                "downlinked_mb": round(self.storage.downlinked_mb, 3),
            },
            "actuators": asdict(self.actuators),
            "link": {
                "sensor_sent": self.sensor_sent,
                "fsw_rx": dict(self.rx_counts),
                "fsw_rx_rejected": self.rx_rejected,
                "last_actuator_sat_time": self.last_actuator_sat_time,
            },
        }
