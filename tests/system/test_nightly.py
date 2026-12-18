"""Nightly 24 h mission run (DESIGN.md §9.4).

One simulated day is flown ONCE (module fixture) with every fault kind
injected at a random, date-seeded time. Each test then checks one fault
family in that recording against its requirement: detected, handled per
DESIGN.md §5.2, and no false alarms. Plus mission survival: the fsw never
stopped and the battery never truly emptied.

Run:  .venv/Scripts/python -m pytest -m nightly -v
Seed: today's UTC date (override with OV_MISSION_SEED=20270101 to replay a night).
"""

from __future__ import annotations

import os

import pytest

from mission import DAY_S, MissionLog, date_seed, fly_day
from ovtest import Sat, requirement

pytestmark = pytest.mark.nightly


@pytest.fixture(scope="module")
def mission(stack, pytestconfig) -> MissionLog:
    seed = int(os.environ.get("OV_MISSION_SEED") or date_seed())  # empty (CI default) = today
    sat = Sat(stack, pytestconfig.getoption("--speed"))
    log = fly_day(sat, seed, speed=pytestconfig.getoption("--speed"))
    print(f"\nmission seed {seed}: {DAY_S} sat-s flown in {log.real_s:.0f} s real")
    for i in log.injections:
        print(f"  {i.kind:<20} {str(i.params):<40} inject t={i.t_inject}  clear t={i.t_clear}")
    return log


def first_after(events, t, where=lambda e: True):
    return next((e for e in events if e["sat_time"] >= t and where(e)), None)


# ---- Survival ----------------------------------------------------------------------

@requirement("REQ-PWR-002")
def test_mission_battery_drain_safed_and_battery_never_empty(mission):
    (drain,) = mission.of_kind("battery_drain")
    crit = first_after(mission.events("F_BATT_CRIT_SET"), drain.t_inject)
    assert crit is not None, "battery drain never reached F_BATT_CRIT"
    safe = first_after(mission.events("MODE_CHANGE"), crit["sat_time"] - 1,
                       lambda e: e["data"]["to"] == "SAFE")
    assert safe is not None and safe["sat_time"] - crit["sat_time"] <= 5
    # Survival beats mission: SAFE protected the battery all day.
    assert mission.min_truth_battery > 0.5, f"battery truly reached {mission.min_truth_battery:.2f} %"
    # No battery alarms without a drain cause.
    for e in mission.events("F_BATT_LOW_SET") + mission.events("F_BATT_CRIT_SET"):
        assert e["sat_time"] >= drain.t_inject, f"battery alarm before any drain: {e}"


# ---- Sensors -------------------------------------------------------------------------

@requirement("REQ-SEN-001")
def test_mission_every_sensor_fault_detected_within_60s(mission):
    kinds = ["temp_sensor_dead", "temp_sensor_stuck", "temp_sensor_offset"]
    injected = [i for k in kinds for i in mission.of_kind(k)]
    assert len(injected) == 3, "every sensor fault kind should have been injected"
    for inj in injected:
        n = inj.params["sensor"]
        ev = first_after(mission.events(f"F_TEMP_SENSOR_{n}_SET"), inj.t_inject)
        assert ev is not None, f"{inj.kind} on sensor {n} never detected"
        # Injection is exact (API response); the first bad reading is <= 1 s later.
        assert ev["sat_time"] - inj.t_inject <= 61, f"{inj.kind}: {ev['sat_time'] - inj.t_inject} s"
    # Every sensor failure the fsw declared has an injected cause before it.
    for n in (1, 2):
        for ev in mission.events(f"F_TEMP_SENSOR_{n}_SET"):
            cause = [i for i in injected if i.params["sensor"] in (n, "both") and i.t_inject <= ev["sat_time"]]
            assert cause, f"sensor {n} declared failed with no fault injected: {ev}"


# ---- Thermal -------------------------------------------------------------------------------

@requirement("REQ-THM-002")
def test_mission_over_temperature_handled(mission):
    (hot,) = mission.of_kind("env_hot")
    sets = [e for e in mission.events("F_TEMP_HOT_SET") if e["sat_time"] >= hot.t_inject]
    assert sets, "env_hot never produced F_TEMP_HOT"
    assert all(e["sat_time"] <= hot.t_clear for e in sets), "F_TEMP_HOT after the hot environment ended"
    # Each episode: camera off from 5 s after the set until its clear. (With the
    # +45 C sink, eclipses can cool OV-1 below 40 C while the fault is still
    # injected, so several set/clear episodes are correct hysteresis.)
    tlm = mission.packets("TELEMETRY")
    clears = mission.events("F_TEMP_HOT_CLEAR")
    for ev in sets:
        clear = first_after(clears, ev["sat_time"])
        assert clear is not None, f"F_TEMP_HOT from t={ev['sat_time']:.0f} never cleared"
        window = [p for p in tlm if ev["sat_time"] + 5 <= p["sat_time"] <= clear["sat_time"]]
        assert window and all(not p["camera_on"] for p in window)
    assert not [e for e in mission.events("F_TEMP_HOT_SET") if e["sat_time"] < hot.t_inject], \
        "F_TEMP_HOT before any hot environment"
    assert not mission.events("F_TEMP_COLD_SET"), "no cold fault was injected"


# ---- Watchdog / liveness --------------------------------------------------------------------

@requirement("REQ-WDG-001")
def test_mission_frozen_task_restarted_and_fsw_alive_all_day(mission):
    (freeze,) = mission.of_kind("freeze_task")
    task = freeze.params["task"]
    restarts = mission.events("TASK_RESTART")
    mine = first_after(restarts, freeze.t_inject, lambda e: e["data"]["task"] == task)
    assert mine is not None, f"{task} was frozen but never restarted"
    assert mine["sat_time"] - freeze.t_inject <= 6  # hook -> freeze (<= 1 s) -> restart (<= 5 s)
    assert len(restarts) == 1, f"unexpected restarts: {restarts}"
    # The fsw ran the whole day: (lock-step) telemetry for essentially every sat-second.
    secs = {p["sat_time"] for p in mission.packets("TELEMETRY")}
    assert len(secs) >= 0.999 * DAY_S, f"telemetry for only {len(secs)} of {DAY_S} sat-seconds"


# ---- Comms -----------------------------------------------------------------------------------

@requirement("REQ-COM-001")
def test_mission_contact_loss_alarms_exactly_when_due(mission):
    (blackout,) = mission.of_kind("comms_blackout")
    # Commands during the blackout must not have reached the fsw.
    for r in mission.records:
        if r["source"] == "ground" and blackout.t_inject <= r["rx_sat_time"] < blackout.t_clear:
            assert not r["forwarded"], f"command got through a blackout: {r}"
    # F_COMMS_LOST is due exactly when the time since the last real contact
    # (or boot) reaches 8 h; work out the expected set from the recording.
    contacts = [mission.t0] + mission.contacts() + [mission.t_end]
    expected = [a + 8 * 3600 for a, b in zip(contacts, contacts[1:]) if b - a >= 8 * 3600]
    seen = [e["sat_time"] for e in mission.events("F_COMMS_LOST_SET")]
    assert len(seen) == len(expected), f"F_COMMS_LOST at {seen}, expected {expected}"
    for s, x in zip(seen, expected):
        assert abs(s - x) <= 2
