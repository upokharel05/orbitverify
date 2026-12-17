"""Load sim/config.yaml into typed, read-only objects.

Typed dataclasses (instead of passing raw dicts around) mean a typo in a key
fails loudly at startup, not as a KeyError in the middle of a 24 h run.
"""

from __future__ import annotations

import os
from dataclasses import dataclass
from datetime import datetime
from pathlib import Path

import yaml


@dataclass(frozen=True)
class Network:
    fsw_host: str
    fsw_sensor_port: int
    sim_rx_port: int
    http_port: int
    ground_host: str
    uplink_port: int
    downlink_port: int
    egse_port: int


@dataclass(frozen=True)
class GroundStation:
    name: str
    lat_deg: float
    lon_deg: float
    height_km: float
    min_elevation_deg: float


@dataclass(frozen=True)
class Target:
    name: str
    lat_deg: float
    lon_deg: float


@dataclass(frozen=True)
class Power:
    capacity_wh: float
    start_pct: float
    bus_voltage_v: float
    solar_sun_pointing_w: float
    solar_target_pointing_w: float
    load_flight_computer_w: float
    load_adcs_w: float
    load_radio_idle_w: float
    load_radio_tx_w: float
    load_camera_w: float
    load_heater_w: float


@dataclass(frozen=True)
class Thermal:
    k_w_per_k: float
    capacity_j_per_k: float
    q_sun_w: float
    q_heater_w: float
    q_internal_w: float
    t_sink_c: float
    start_temp_c: float


@dataclass(frozen=True)
class Storage:
    capacity_mb: float
    image_size_min_mb: float
    image_size_max_mb: float
    downlink_mb_per_s: float


@dataclass(frozen=True)
class Noise:
    battery_pct: float
    temp_c: float
    solar_current_a: float


@dataclass(frozen=True)
class Actuators:
    heater_on: bool = False
    camera_on: bool = False
    radio_on: bool = True
    radio_tx: bool = False
    pointing: str = "SUN"


@dataclass(frozen=True)
class Lockstep:
    enabled: bool
    timeout_s: float
    max_misses: int


@dataclass(frozen=True)
class SimConfig:
    epoch: datetime
    tle_file: Path
    default_seed: int
    default_speed: float
    cache_hours: float
    network: Network
    ground_stations: tuple[GroundStation, ...]
    target_radius_km: float
    targets: tuple[Target, ...]
    power: Power
    thermal: Thermal
    storage: Storage
    noise: Noise
    default_actuators: Actuators
    lockstep: Lockstep


def load_config(path: str | Path) -> SimConfig:
    path = Path(path)
    raw = yaml.safe_load(path.read_text(encoding="utf-8"))

    epoch = datetime.fromisoformat(raw["epoch_utc"].replace("Z", "+00:00"))
    if epoch.utcoffset() is None:
        raise ValueError("epoch_utc must include a timezone (use ...Z)")

    net = dict(raw["network"])
    net["fsw_host"] = os.environ.get("OV_FSW_HOST", net["fsw_host"])
    net["ground_host"] = os.environ.get("OV_GROUND_HOST", net["ground_host"])
    speed = float(os.environ.get("OV_SPEED", raw["default_speed"]))

    p = raw["power"]
    loads = p["loads_w"]
    s = raw["storage"]
    tle = Path(raw["tle_file"])

    return SimConfig(
        epoch=epoch,
        # Relative paths are relative to the working directory (the repo root or /app).
        tle_file=tle,
        default_seed=int(raw["default_seed"]),
        default_speed=speed,
        cache_hours=float(raw["cache_hours"]),
        network=Network(**net),
        ground_stations=tuple(GroundStation(**g) for g in raw["ground_stations"]),
        target_radius_km=float(raw["targets"]["radius_km"]),
        targets=tuple(Target(**t) for t in raw["targets"]["list"]),
        power=Power(
            capacity_wh=p["capacity_wh"], start_pct=p["start_pct"],
            bus_voltage_v=p["bus_voltage_v"],
            solar_sun_pointing_w=p["solar_sun_pointing_w"],
            solar_target_pointing_w=p["solar_target_pointing_w"],
            load_flight_computer_w=loads["flight_computer"], load_adcs_w=loads["adcs"],
            load_radio_idle_w=loads["radio_idle"], load_radio_tx_w=loads["radio_tx"],
            load_camera_w=loads["camera"], load_heater_w=loads["heater"],
        ),
        thermal=Thermal(**raw["thermal"]),
        storage=Storage(
            capacity_mb=s["capacity_mb"],
            image_size_min_mb=s["image_size_mb"][0], image_size_max_mb=s["image_size_mb"][1],
            downlink_mb_per_s=s["downlink_mb_per_s"],
        ),
        noise=Noise(**raw["noise"]),
        default_actuators=Actuators(**raw["default_actuators"]),
        lockstep=Lockstep(
            enabled=bool(raw["lockstep"]["enabled"]) and os.environ.get("OV_LOCKSTEP", "1") != "0",
            timeout_s=float(raw["lockstep"]["timeout_s"]),
            max_misses=int(raw["lockstep"]["max_misses"]),
        ),
    )
