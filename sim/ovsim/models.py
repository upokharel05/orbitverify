"""Truth models: battery, thermal, storage (DESIGN.md §3).

Each model is a small class with explicit state and a `step(dt_s, ...)` method.
No I/O, no clock, no randomness except where a seeded RNG is passed in, so
the unit tests can drive them directly and get the same answer every time.
"""

from __future__ import annotations

import random
from dataclasses import dataclass, field

from .config import Power, Storage, Thermal


@dataclass
class ActuatorState:
    """Latest commands from the flight software (DESIGN.md §6.3)."""
    heater_on: bool = False
    camera_on: bool = False
    radio_on: bool = True
    radio_tx: bool = False
    pointing: str = "SUN"  # "SUN" | "TARGET"


class Battery:
    """Energy bookkeeping: dWh = (generation - load) * dt_h, clamped to 0..capacity."""

    def __init__(self, cfg: Power, start_pct: float) -> None:
        self.cfg = cfg
        self.energy_wh = cfg.capacity_wh * min(max(start_pct, 0.0), 100.0) / 100.0
        self.generation_w = 0.0
        self.load_w = 0.0
        # Injected faults (DESIGN.md §6.8)
        self.extra_load_w = 0.0      # battery_drain
        self.solar_failed = False    # solar_failure

    @property
    def pct(self) -> float:
        return 100.0 * self.energy_wh / self.cfg.capacity_wh

    @property
    def solar_current_a(self) -> float:
        return self.generation_w / self.cfg.bus_voltage_v

    def generation(self, in_sunlight: bool, pointing: str) -> float:
        if not in_sunlight or self.solar_failed:
            return 0.0
        if pointing == "TARGET":
            return self.cfg.solar_target_pointing_w
        return self.cfg.solar_sun_pointing_w

    def load(self, act: ActuatorState) -> float:
        c = self.cfg
        w = c.load_flight_computer_w + c.load_adcs_w  # always on
        if act.radio_on:
            w += c.load_radio_tx_w if act.radio_tx else c.load_radio_idle_w
        if act.camera_on:
            w += c.load_camera_w
        if act.heater_on:
            w += c.load_heater_w
        return w + self.extra_load_w

    def step(self, dt_s: float, in_sunlight: bool, act: ActuatorState) -> None:
        self.generation_w = self.generation(in_sunlight, act.pointing)
        self.load_w = self.load(act)
        self.energy_wh += (self.generation_w - self.load_w) * dt_s / 3600.0
        self.energy_wh = min(max(self.energy_wh, 0.0), self.cfg.capacity_wh)


class ThermalModel:
    """First-order lumped model:
    dT/dt = (Q_sun*in_sun + Q_heater*heater_on + Q_internal - k*(T - T_sink)) / C

    Integrated with explicit Euler at dt = 1 s. That's stable and accurate here
    because the time constant C/k is ~36 min, i.e. about 2000x the step.
    """

    def __init__(self, cfg: Thermal, start_temp_c: float | None = None) -> None:
        self.cfg = cfg
        self.temp_c = cfg.start_temp_c if start_temp_c is None else start_temp_c
        self.sink_offset_c = 0.0  # env_hot (+) / env_cold (-) faults shift the sink

    @property
    def t_sink_c(self) -> float:
        return self.cfg.t_sink_c + self.sink_offset_c

    def equilibrium_c(self, in_sunlight: bool, heater_on: bool) -> float:
        c = self.cfg
        q = c.q_internal_w + (c.q_sun_w if in_sunlight else 0.0) + (c.q_heater_w if heater_on else 0.0)
        return self.t_sink_c + q / c.k_w_per_k

    def step(self, dt_s: float, in_sunlight: bool, heater_on: bool) -> None:
        c = self.cfg
        q_in = (c.q_sun_w * in_sunlight + c.q_heater_w * heater_on + c.q_internal_w)
        q_out = c.k_w_per_k * (self.temp_c - self.t_sink_c)
        self.temp_c += (q_in - q_out) / c.capacity_j_per_k * dt_s


@dataclass
class ImageRecord:
    id: int
    sat_time: int
    target: str | None
    size_mb: float


@dataclass
class StorageModel:
    """On-board image storage (DESIGN.md §3 Storage). Full -> refuse, never overwrite."""
    cfg: Storage
    images: list[ImageRecord] = field(default_factory=list)
    next_id: int = 1
    refused: int = 0       # take_image while full
    downlinked_mb: float = 0.0

    @property
    def used_mb(self) -> float:
        return sum(img.size_mb for img in self.images)

    def take_image(self, sat_time: int, target: str | None, rng: random.Random) -> ImageRecord | None:
        size = rng.uniform(self.cfg.image_size_min_mb, self.cfg.image_size_max_mb)
        if self.used_mb + size > self.cfg.capacity_mb:
            self.refused += 1
            return None
        img = ImageRecord(self.next_id, sat_time, target, round(size, 3))
        self.next_id += 1
        self.images.append(img)
        return img

    def downlink(self, dt_s: float) -> None:
        """Send the oldest images first at the configured rate."""
        budget = self.cfg.downlink_mb_per_s * dt_s
        while budget > 0 and self.images:
            img = self.images[0]
            sent = min(budget, img.size_mb)
            img.size_mb = round(img.size_mb - sent, 6)
            budget -= sent
            self.downlinked_mb += sent
            if img.size_mb <= 1e-9:
                self.images.pop(0)
