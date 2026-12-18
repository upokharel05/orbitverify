"""The 24 h mission run (DESIGN.md §9.4), used by test_nightly.py.

Flies one full simulated day with a set of faults injected at random times,
seeded by the date (so tonight's run is reproducible tomorrow with the same
seed). The harness also plays the ground segment, which doesn't exist yet
(Phase 8):
  * a NOOP at every pass (keeps the contact timer alive, like the real ground)
  * RESET_FAULTS once a sensor fault has been removed from the simulator
  * RESUME_NORMAL when OV-1 is in SAFE and healthy again (battery > 45 %)

Everything that happened is kept in a MissionLog; the nightly tests then check,
fault by fault, that the fsw detected and handled it per DESIGN.md §5.2, and
that nothing *else* went wrong.
"""

from __future__ import annotations

import random
import time
from dataclasses import dataclass, field
from datetime import date, datetime, timezone
from typing import Any

import pytest

from ovtest import Packet, Sat  # noqa: F401 (Packet used in type hints)

DAY_S = 86400
TASKS_TO_FREEZE = ["TcsTask", "AdcsTask", "EpsTask", "PayloadTask", "CommsTask",
                   "TelemetryTask", "ModeMgrTask", "FaultMgrTask", "CmdHandlerTask"]
RESUME_BATTERY_PCT = 45.0   # ground policy: resume only with margin above the 40 % rule
OPS_SPEED = 30.0            # slow down while talking to OV-1 in a pass
MAX_DRAIN_S = 4 * 3600      # safety: remove a battery drain after this long regardless


@dataclass
class Injection:
    kind: str
    planned: int                 # planned start (sat-s from mission start)
    duration: int | None         # None: battery_drain lasts until OV-1 is in SAFE
    params: dict[str, Any] = field(default_factory=dict)
    t_inject: float | None = None
    t_clear: float | None = None


@dataclass
class MissionLog:
    seed: int
    t0: float
    t_end: float = 0.0
    injections: list[Injection] = field(default_factory=list)
    min_truth_battery: float = 100.0
    records: list[dict] = field(default_factory=list)
    real_s: float = 0.0

    def packets(self, ptype: str) -> list[Packet]:
        return [r["packet"] for r in self.records if r["packet"]["type"] == ptype]

    def events(self, event_id: str | None = None) -> list[Packet]:
        return [e for e in self.packets("EVENT") if event_id is None or e["event_id"] == event_id]

    def of_kind(self, kind: str) -> list[Injection]:
        return [i for i in self.injections if i.kind == kind and i.t_inject is not None]

    def contacts(self) -> list[float]:
        """sat_times the fsw actually received a ground command."""
        return sorted(r["rx_sat_time"] for r in self.records
                      if r["source"] == "ground" and r.get("forwarded"))


def date_seed(d: date | None = None) -> int:
    d = d or datetime.now(timezone.utc).date()
    return d.year * 10000 + d.month * 100 + d.day


def plan_day(seed: int) -> list[Injection]:
    """Every fault kind once, in a seeded random order, each in its own slot
    of the day at a random offset, with random parameters."""
    rng = random.Random(seed)
    kinds = ["battery_drain", "temp_sensor_dead", "temp_sensor_stuck", "temp_sensor_offset",
             "env_hot", "freeze_task", "comms_blackout"]
    rng.shuffle(kinds)
    slot = DAY_S / len(kinds)
    plans = []
    for i, kind in enumerate(kinds):
        start = int(i * slot + rng.uniform(0.05, 0.35) * slot)
        sensor = rng.choice([1, 2])
        if kind == "battery_drain":
            inj = Injection(kind, start, None, {"watts": round(rng.uniform(25, 40), 1)})
        elif kind == "temp_sensor_dead":
            inj = Injection(kind, start, int(rng.uniform(600, 1800)), {"sensor": sensor})
        elif kind == "temp_sensor_stuck":
            inj = Injection(kind, start, int(rng.uniform(900, 1800)), {"sensor": sensor})
        elif kind == "temp_sensor_offset":
            inj = Injection(kind, start, int(rng.uniform(600, 1800)),
                            {"sensor": sensor, "offset_c": round(rng.uniform(8, 15), 1)})
        elif kind == "env_hot":
            inj = Injection(kind, start, int(rng.uniform(6000, 7000)), {"delta_c": 45.0})
        elif kind == "freeze_task":
            inj = Injection(kind, start, 20, {"task": rng.choice(TASKS_TO_FREEZE)})
        else:  # comms_blackout
            inj = Injection(kind, start, int(rng.uniform(3600, 3 * 3600)))
        # Leave an hour after the fault for detection, response and recovery
        # inside the day, so every check has something to look at.
        if inj.duration is not None and inj.planned + inj.duration > DAY_S - 3600:
            inj.duration = max(600, DAY_S - 3600 - inj.planned)
        plans.append(inj)
    return plans


def fly_day(sat: Sat, seed: int, speed: float = 600.0) -> MissionLog:
    started_real = time.monotonic()
    sat.boot(seed=seed % 100000, speed=speed)
    log = MissionLog(seed=seed, t0=sat.now())
    plans = sorted(plan_day(seed), key=lambda i: i.planned)
    log.injections = plans
    end = log.t0 + DAY_S
    handled_pass_rise: float | None = None
    last_pull = 0.0

    while True:
        st = sat.state()  # one small request: truth + the fsw's latest telemetry
        now = st["sat_time"]
        if now >= end:
            break
        log.min_truth_battery = min(log.min_truth_battery, st["battery"]["pct"])
        if time.monotonic() - last_pull > 5:   # pull the recording in chunks, not every poll
            sat.refresh()
            last_pull = time.monotonic()
        tm = st["fsw_telemetry"]

        # ---- Faults: inject and remove on schedule ----
        for inj in plans:
            if inj.t_inject is None and now - log.t0 >= inj.planned:
                if inj.kind.startswith("temp_sensor") and tm and not (tm["temp1_ok"] and tm["temp2_ok"]):
                    continue  # wait until the ground has reset the previous sensor fault
                if inj.kind == "freeze_task":
                    sat.freeze_task(inj.params["task"], inj.duration)
                    inj.t_inject = sat.now()
                else:
                    inj.t_inject = sat.inject(inj.kind, **inj.params)
            elif inj.t_inject is not None and inj.t_clear is None and inj.kind != "freeze_task":
                if inj.kind == "battery_drain":
                    done = (tm and tm["mode"] == "SAFE") or now - inj.t_inject > MAX_DRAIN_S
                else:
                    done = now - inj.t_inject >= inj.duration
                if done:
                    inj.t_clear = sat.clear(inj.kind)

        # ---- Ground ops: once per pass ----
        nxt = st["orbit"]["next_pass"]
        if st["radio"]["link_up"] and nxt and nxt["rise_sat_time"] != handled_pass_rise:
            handled_pass_rise = nxt["rise_sat_time"]
            ground_ops(sat, speed)
        time.sleep(0.1)

    log.t_end = end
    for inj in plans:  # anything still injected at the end of the day
        if inj.t_inject is not None and inj.t_clear is None and inj.kind != "freeze_task":
            inj.t_clear = sat.clear(inj.kind)
    sat.set_speed(speed)
    log.records = sat.refresh()
    log.real_s = time.monotonic() - started_real
    return log


def ground_ops(sat: Sat, speed: float) -> None:
    """What the operators do at each pass (the Phase 8 ground segment will
    automate the NOOP)."""
    sat.set_speed(OPS_SPEED)
    try:
        sat.send_command("NOOP")  # fire-and-forget: contact
        tm = sat.state()["fsw_telemetry"]
        if tm is None:
            return
        sensor_fault = not (tm["temp1_ok"] and tm["temp2_ok"])
        sim_faults = set(sat.state()["faults"])
        if sensor_fault and not any(f.startswith("temp_sensor") for f in sim_faults):
            _try(sat, "RESET_FAULTS")
        if tm["mode"] == "SAFE" and tm["battery_pct"] > RESUME_BATTERY_PCT:
            _try(sat, "RESUME_NORMAL")
    finally:
        sat.set_speed(speed)


def _try(sat: Sat, name: str) -> None:
    """Send a command if the link is still up; a REJECTED ACK or a lost uplink
    is fine (the ground simply tries again next pass)."""
    if not sat.state()["radio"]["link_up"]:
        return
    try:
        sat.command(name)
    except pytest.fail.Exception:  # uplink lost mid-pass: not a mission failure
        pass
