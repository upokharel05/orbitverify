"""Simulator core: determinism, packets, actuator handling, time."""

import ovinterfaces as ovi
import pytest


def first_packets(sim, n):
    out = []
    for _ in range(n):
        out.append(sim.sensor_packet())
        sim.step()
    return out


def test_same_seed_same_packets(sim):
    sim.reset(seed=7)
    a = first_packets(sim, 300)
    sim.reset(seed=7)
    b = first_packets(sim, 300)
    assert a == b


def test_different_seed_different_noise(sim):
    sim.reset(seed=1)
    a = first_packets(sim, 10)
    sim.reset(seed=2)
    b = first_packets(sim, 10)
    assert [p["temp1_c"] for p in a] != [p["temp1_c"] for p in b]


def test_sensor_packets_are_schema_valid_and_timed(sim):
    sim.reset(seed=42, start_time=1000)
    pkts = first_packets(sim, 50)
    for i, p in enumerate(pkts):
        ovi.validate(p)
        assert p["sat_time"] == 1000.0 + i     # one packet per sat-second
        assert p["seq"] == i
        assert p["apid"] == ovi.APID_SIM


def test_noise_has_design_sigma(sim):
    sim.reset(seed=3)
    true_temp = sim.thermal.temp_c
    diffs = [sim.sensor_packet()["temp1_c"] - true_temp for _ in range(4000)]  # no step: truth fixed
    mean = sum(diffs) / len(diffs)
    sigma = (sum((d - mean) ** 2 for d in diffs) / len(diffs)) ** 0.5
    assert abs(mean) < 0.02 and sigma == pytest.approx(0.2, rel=0.08)


def test_reset_options(sim):
    sim.reset(seed=5, start_battery_pct=33.0, start_time=7200)
    assert sim.sat_time == 7200 and sim.battery.pct == pytest.approx(33.0)
    with pytest.raises(ValueError):
        sim.reset(seed=5, start_time=-1)


def test_battery_rises_in_sun_and_falls_in_shadow(sim, orbit):
    sim.reset(seed=42)
    deltas = {True: [], False: []}
    for _ in range(int(orbit.period_min * 60)):
        before, lit = sim.battery.pct, sim.orbit.state(sim.sat_time).in_sunlight
        sim.step()
        deltas[lit].append(sim.battery.pct - before)
    assert all(d > 0 or sim.battery.pct >= 100 for d in deltas[True])
    assert all(d < 0 for d in deltas[False])


def actuator(**kw):
    fields = dict(heater_on=False, camera_on=False, radio_on=True, radio_tx=False,
                  pointing="SUN", take_image=False)
    fields.update(kw)
    return ovi.build("ACTUATOR", ovi.APID_FSW, 0, 0.0, **fields)


def test_actuator_packet_changes_truth(sim):
    sim.reset(seed=42)
    sim.handle_fsw_packet(actuator(heater_on=True, pointing="TARGET"))
    assert sim.actuators.heater_on and sim.actuators.pointing == "TARGET"
    assert sim.last_actuator_sat_time == 0
    assert sim.rx_counts["ACTUATOR"] == 1


def test_take_image_needs_camera_on(sim):
    sim.reset(seed=42)
    sim.handle_fsw_packet(actuator(take_image=True))                  # camera off
    assert sim.storage.images == []
    sim.handle_fsw_packet(actuator(take_image=True, camera_on=True))
    assert len(sim.storage.images) == 1


def test_speed_limits(sim):
    sim.set_speed(600)
    assert sim.speed_factor == 600
    for bad in (0, 0.5, 601):
        with pytest.raises(ValueError):
            sim.set_speed(bad)


def test_snapshot_is_sensible(sim):
    sim.reset(seed=42)
    s = sim.snapshot()
    assert s["utc"] == "2027-01-01T00:00:00Z"
    assert 0 <= s["battery"]["pct"] <= 100
    assert -90 <= s["orbit"]["lat_deg"] <= 90
    assert s["orbit"]["next_pass"]["rise_sat_time"] > 0
