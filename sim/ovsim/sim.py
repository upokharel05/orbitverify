"""Simulator core: owns truth and time (DESIGN.md §2 rule 1, §8.1).

`Simulator` has no sockets, no sleeping and no wall clock. The runtime
(server.py) calls, once per tick:

    packet = sim.sensor_packet()   # SENSOR for the current sat_time
    ... send it, sleep 1/speed real seconds ...
    sim.step()                     # advance truth by exactly 1 satellite second

and passes every packet from the flight software to `handle_fsw_packet()`
and every ground command to `handle_uplink()`. The core also decides the
radio rules (what may cross the radio link right now), keeps the /recording
log, and applies injected faults. Keeping it free of I/O makes it
deterministic: the same seed gives the same sensor noise on any machine.
"""

from __future__ import annotations

import json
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
DEAD_SENSOR_C = -999.0   # what a dead temperature sensor reads (§6.8)
RECORDING_MAX = 400_000  # packets kept for /recording (> 24 h of fsw output: ~180 000)

# Injectable faults (DESIGN.md §6.8) and their default parameters.
FAULTS: dict[str, dict[str, Any]] = {
    "battery_drain": {"watts": 10.0},        # extra load
    "solar_failure": {},                     # generation = 0
    "temp_sensor_stuck": {"sensor": 1},      # reads the value it had at injection, forever
    "temp_sensor_dead": {"sensor": 1},       # reads -999
    "temp_sensor_offset": {"sensor": 1, "offset_c": 10.0},
    "env_hot": {"delta_c": 30.0},            # thermal sink +delta
    "env_cold": {"delta_c": 30.0},           # thermal sink -delta
    "comms_blackout": {},                    # radio drops everything
}


class FaultError(ValueError):
    pass


class Simulator:
    def __init__(self, cfg: SimConfig, orbit: OrbitModel) -> None:
        self.cfg = cfg
        self.orbit = orbit
        self.speed_factor = min(max(cfg.default_speed, MIN_SPEED), MAX_SPEED)
        # /recording: one tuple per packet (rec_seq, rx_sat_time, source,
        # forwarded, type, raw JSON text). Raw text is ~5x smaller than a dict
        # and can be served without re-encoding; rec_seq is contiguous, so
        # "since N" is a list index, not a scan (a 24 h run holds ~180 000).
        self._rec: list[tuple[int, int, str, bool | None, str, str]] = []
        self.rec_seq = 0  # never reset: tests can keep using since_seq across resets
        self.reset(cfg.default_seed)

    # ---- Scenario control -----------------------------------------------------

    def reset(self, seed: int, start_battery_pct: float | None = None,
              start_time: int = 0) -> None:
        """Restart from the epoch (or `start_time` sat seconds after it)."""
        if start_time < 0:
            raise ValueError("start_time must be >= 0")
        self.seed = seed
        self.sat_time = int(start_time)
        # Independent random streams, all derived from the seed. Sensor noise
        # draws exactly 4 numbers per tick, so its sequence never depends on
        # when the fsw happens to take an image.
        self._noise_rng = random.Random(f"{seed}/noise")
        self._payload_rng = random.Random(f"{seed}/payload")
        self._seq = ovi.SeqCounter()

        self.battery = Battery(self.cfg.power, self.cfg.power.start_pct
                               if start_battery_pct is None else start_battery_pct)
        self.thermal = ThermalModel(self.cfg.thermal)
        self.storage = StorageModel(self.cfg.storage)
        a = self.cfg.default_actuators
        self.actuators = ActuatorState(a.heater_on, a.camera_on, a.radio_on, a.radio_tx, a.pointing)
        self.faults: dict[str, dict[str, Any]] = {}
        self.last_actuator_sat_time: int | None = None
        self.rx_counts: Counter[str] = Counter()
        self.rx_rejected = 0
        self.sensor_sent = 0
        self.uplink = Counter()     # forwarded / dropped ground commands
        self.downlink = Counter()   # fsw packets sent over the radio / not
        self.last_fsw_telemetry: dict[str, Any] | None = None
        self._rec = []              # a new scenario starts a new log
        self._orbit_now: OrbitState = self.orbit.state(self.sat_time)

    def set_speed(self, factor: float) -> None:
        if not MIN_SPEED <= factor <= MAX_SPEED:
            raise ValueError(f"speed factor must be in {MIN_SPEED:g}..{MAX_SPEED:g}")
        self.speed_factor = float(factor)

    # ---- Fault injection (DESIGN.md §6.8) -------------------------------------------

    def inject_fault(self, name: str, params: dict[str, Any] | None = None) -> dict[str, Any]:
        if name not in FAULTS:
            raise FaultError(f"unknown fault {name!r}; known: {', '.join(FAULTS)}")
        p = {**FAULTS[name], **(params or {})}
        unknown = set(p) - set(FAULTS[name])
        if unknown:
            raise FaultError(f"unknown parameter(s) for {name}: {', '.join(sorted(unknown))}")
        if "sensor" in p and p["sensor"] not in (1, 2, "both"):
            raise FaultError('sensor must be 1, 2 or "both"')
        for k in ("watts", "delta_c"):
            if k in p and not (isinstance(p[k], (int, float)) and p[k] > 0):
                raise FaultError(f"{k} must be a positive number")
        if name in ("env_hot", "env_cold") and ({"env_hot", "env_cold"} - {name}) & set(self.faults):
            raise FaultError("env_hot and env_cold can't be active together")
        if name == "temp_sensor_stuck":
            # Freeze the sensor at what it reads now (truth; noise stops too).
            p["value_c"] = round(self.thermal.temp_c, 3)
        self.faults[name] = p
        self._apply_model_faults()
        return p

    def clear_fault(self, name: str) -> None:
        if name not in self.faults:
            raise FaultError(f"fault {name!r} is not active")
        del self.faults[name]
        self._apply_model_faults()

    def _apply_model_faults(self) -> None:
        f = self.faults
        self.battery.extra_load_w = float(f["battery_drain"]["watts"]) if "battery_drain" in f else 0.0
        self.battery.solar_failed = "solar_failure" in f
        offset = 0.0
        if "env_hot" in f:
            offset = float(f["env_hot"]["delta_c"])
        if "env_cold" in f:
            offset = -float(f["env_cold"]["delta_c"])
        self.thermal.sink_offset_c = offset

    def _sensor_reading(self, n: int, noisy_value: float) -> float:
        """Apply sensor faults to temperature sensor `n` (1 or 2)."""
        f = self.faults

        def hits(fault: str) -> bool:  # does this fault affect sensor n?
            return fault in f and f[fault]["sensor"] in (n, "both")

        if hits("temp_sensor_dead"):
            return DEAD_SENSOR_C
        if hits("temp_sensor_stuck"):
            return f["temp_sensor_stuck"]["value_c"]
        if hits("temp_sensor_offset"):
            return noisy_value + float(f["temp_sensor_offset"]["offset_c"])
        return noisy_value

    # ---- Time ---------------------------------------------------------------

    def step(self) -> None:
        """Advance truth from sat_time to sat_time + 1 s (explicit Euler step)."""
        dt = 1.0
        o = self._orbit_now
        act = self.actuators
        self.battery.step(dt, o.in_sunlight, act)
        self.thermal.step(dt, o.in_sunlight, act.heater_on)
        if act.radio_tx and self.radio_link_up():
            self.storage.downlink(dt)
        self.sat_time += 1
        self._orbit_now = self.orbit.state(self.sat_time)

    # ---- Radio rules (DESIGN.md §2 rule 3, §8.4) --------------------------------------

    def radio_link_up(self) -> bool:
        """Can anything cross the radio link right now? A station must see OV-1,
        the fsw's radio must be on, and there must be no comms_blackout."""
        return (self._orbit_now.ground_in_view and self.actuators.radio_on
                and "comms_blackout" not in self.faults)

    # ---- Packets --------------------------------------------------------------

    def sensor_packet(self) -> dict[str, Any]:
        """SENSOR packet for the current sat_time: truth + seeded noise + sensor faults."""
        n = self.cfg.noise
        g = self._noise_rng.gauss
        o = self._orbit_now
        # Always draw the same 4 numbers, faults or not, to keep the stream aligned.
        battery = min(max(self.battery.pct + g(0.0, n.battery_pct), 0.0), 100.0)
        solar = max(self.battery.solar_current_a + g(0.0, n.solar_current_a), 0.0)
        t1 = self._sensor_reading(1, self.thermal.temp_c + g(0.0, n.temp_c))
        t2 = self._sensor_reading(2, self.thermal.temp_c + g(0.0, n.temp_c))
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

    def handle_fsw_packet(self, packet: dict[str, Any], raw: str | None = None) -> bool:
        """React to a (schema-valid) packet from the fsw. Returns True if it may
        also go down the radio link (TELEMETRY/EVENT/ACK during a pass)."""
        ptype = packet["type"]
        self.rx_counts[ptype] += 1
        self.record("fsw", packet, raw=raw)
        if ptype == "TELEMETRY":
            self.last_fsw_telemetry = packet
        if ptype == "ACTUATOR":
            self.actuators = replace(
                self.actuators,
                heater_on=packet["heater_on"], camera_on=packet["camera_on"],
                radio_on=packet["radio_on"], radio_tx=packet["radio_tx"],
                pointing=packet["pointing"],
            )
            self.last_actuator_sat_time = self.sat_time
            if packet["take_image"] and packet["camera_on"]:
                self.storage.take_image(self.sat_time, self._orbit_now.over_target, self._payload_rng)
            return False  # actuator commands go to the hardware, not to the ground
        radio = self.radio_link_up()
        self.downlink["sent" if radio else "not_in_contact"] += 1
        return radio

    def handle_uplink(self, packet: dict[str, Any], raw: str | None = None) -> bool:
        """A COMMAND from the ground. Returns True if it reaches the fsw."""
        ok = self.radio_link_up()
        self.uplink["forwarded" if ok else "dropped"] += 1
        self.record("ground", packet, forwarded=ok, raw=raw)
        return ok

    # ---- /recording ----------------------------------------------------------------

    def record(self, source: str, packet: dict[str, Any], forwarded: bool | None = None,
               raw: str | None = None) -> None:
        self.rec_seq += 1
        if raw is None:
            raw = json.dumps(packet, separators=(",", ":"))
        self._rec.append((self.rec_seq, self.sat_time, source, forwarded, packet["type"], raw))
        if len(self._rec) > RECORDING_MAX:
            del self._rec[: RECORDING_MAX // 10]  # trim 10 % at a time (amortised O(1))

    def _scan(self, since_seq: int, limit: int, types: set[str] | None):
        """Records after since_seq (optionally only some types), up to `limit`.
        Returns (records, next_seq): next_seq is the last record LOOKED AT, so a
        filtered query moves forward instead of rescanning."""
        if not self._rec:
            return [], max(since_seq, self.rec_seq)
        first = self._rec[0][0]
        i = max(0, since_seq + 1 - first)
        out, last = [], max(since_seq, first - 1)
        while i < len(self._rec) and len(out) < limit:
            r = self._rec[i]
            last = r[0]
            if not types or r[4] in types:
                out.append(r)
            i += 1
        return out, last

    def _meta(self, next_seq: int) -> dict[str, int]:
        first = self._rec[0][0] if self._rec else self.rec_seq + 1
        return {"next_seq": next_seq, "first_available_seq": first, "latest_seq": self.rec_seq}

    def get_recording(self, since_seq: int = 0, limit: int = 5000,
                      types: set[str] | None = None) -> dict[str, Any]:
        """Same content as GET /recording, as Python objects (tests, tools)."""
        recs, nxt = self._scan(since_seq, limit, types)
        packets = []
        for seq, t, src, fwd, _ptype, raw in recs:
            entry: dict[str, Any] = {"rec_seq": seq, "rx_sat_time": t, "source": src}
            if fwd is not None:
                entry["forwarded"] = fwd
            entry["packet"] = json.loads(raw)
            packets.append(entry)
        # Pass next_seq back as since_seq to continue where you left off.
        return {"packets": packets, **self._meta(nxt)}

    def get_recording_json(self, since_seq: int = 0, limit: int = 5000,
                           types: set[str] | None = None) -> str:
        """GET /recording as JSON text, assembled from the stored raw packets
        (no decode/encode of each packet: fast even for 20 000 at a time)."""
        recs, nxt = self._scan(since_seq, limit, types)
        parts = []
        for seq, t, src, fwd, _ptype, raw in recs:
            f = "" if fwd is None else f'"forwarded":{"true" if fwd else "false"},'
            parts.append(f'{{"rec_seq":{seq},"rx_sat_time":{t},"source":"{src}",{f}"packet":{raw}}}')
        meta = json.dumps(self._meta(nxt))[1:-1]
        return '{"packets":[' + ",".join(parts) + "]," + meta + "}"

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
                "taken_total": self.storage.next_id - 1,
                # Truth about the latest images (id, when, over which target),
                # so tests can check imaging rules (REQ-PAY-001).
                "recent_images": [{"id": i.id, "sat_time": i.sat_time, "target": i.target}
                                  for i in self.storage.images[-20:]],
            },
            "actuators": asdict(self.actuators),
            "faults": self.faults,
            "radio": {
                "link_up": self.radio_link_up(),
                "uplink": dict(self.uplink),
                "downlink": dict(self.downlink),
            },
            "link": {
                "sensor_sent": self.sensor_sent,
                "fsw_rx": dict(self.rx_counts),
                "fsw_rx_rejected": self.rx_rejected,
                "last_actuator_sat_time": self.last_actuator_sat_time,
            },
            "recording": {"latest_seq": self.rec_seq, "size": len(self._rec)},
            # The fsw's own latest view (its last TELEMETRY packet), so clients
            # can watch it without pulling the whole recording.
            "fsw_telemetry": self.last_fsw_telemetry,
        }
