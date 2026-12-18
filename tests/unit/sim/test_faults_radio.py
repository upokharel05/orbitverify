"""Fault injection (DESIGN.md §6.8), radio rules (§2 rule 3, §8.4) and /recording."""

import ovinterfaces as ovi
import pytest

from ovsim.sim import DEAD_SENSOR_C, FaultError


def actuator(**kw):
    fields = dict(heater_on=False, camera_on=False, radio_on=True, radio_tx=False,
                  pointing="SUN", take_image=False)
    fields.update(kw)
    return ovi.build("ACTUATOR", ovi.APID_FSW, 0, 0.0, **fields)


def telemetry_like():
    return {"type": "TELEMETRY"}


def find_time(orbit, want_in_view: bool, start=0):
    for t in range(start, 48 * 3600):
        if orbit.state(t).ground_in_view == want_in_view:
            return t
    raise AssertionError("no such time in cache")


def test_battery_drain_and_solar_failure(sim):
    sim.reset(seed=1)
    base = sim.battery.load(sim.actuators)
    sim.inject_fault("battery_drain", {"watts": 20})
    assert sim.battery.load(sim.actuators) == pytest.approx(base + 20)
    sim.inject_fault("solar_failure")
    assert sim.battery.generation(True, "SUN") == 0.0
    sim.clear_fault("battery_drain")
    sim.clear_fault("solar_failure")
    assert sim.battery.load(sim.actuators) == pytest.approx(base)
    assert sim.battery.generation(True, "SUN") == 7.0


def test_sensor_faults(sim):
    sim.reset(seed=1)
    sim.inject_fault("temp_sensor_dead", {"sensor": 2})
    p = sim.sensor_packet()
    assert p["temp2_c"] == DEAD_SENSOR_C and p["temp1_c"] != DEAD_SENSOR_C

    sim.reset(seed=1)
    sim.inject_fault("temp_sensor_stuck", {"sensor": 1})
    readings = set()
    for _ in range(100):
        readings.add(sim.sensor_packet()["temp1_c"])
        sim.step()
    assert len(readings) == 1  # frozen, while the truth keeps moving

    sim.reset(seed=1)
    clean = sim.sensor_packet()["temp1_c"]
    sim.reset(seed=1)
    sim.inject_fault("temp_sensor_offset", {"sensor": 1, "offset_c": 12})
    assert sim.sensor_packet()["temp1_c"] == pytest.approx(clean + 12, abs=1e-3)


def test_sensor_faults_keep_noise_stream_aligned(sim):
    # A fault on sensor 1 must not shift sensor 2's noise sequence.
    sim.reset(seed=5)
    clean = [sim.sensor_packet()["temp2_c"] for _ in range(20)]
    sim.reset(seed=5)
    sim.inject_fault("temp_sensor_dead", {"sensor": 1})
    faulty = [sim.sensor_packet()["temp2_c"] for _ in range(20)]
    assert clean == faulty


def test_env_hot_cold_shift_sink(sim):
    sim.reset(seed=1)
    sink = sim.thermal.t_sink_c
    sim.inject_fault("env_hot", {"delta_c": 40})
    assert sim.thermal.t_sink_c == pytest.approx(sink + 40)
    with pytest.raises(FaultError):
        sim.inject_fault("env_cold")
    sim.clear_fault("env_hot")
    sim.inject_fault("env_cold", {"delta_c": 15})
    assert sim.thermal.t_sink_c == pytest.approx(sink - 15)


def test_bad_fault_requests(sim):
    for name, params in [("nope", {}), ("battery_drain", {"watts": -1}),
                         ("battery_drain", {"volts": 3}), ("temp_sensor_dead", {"sensor": 0})]:
        with pytest.raises(FaultError):
            sim.inject_fault(name, params)
    with pytest.raises(FaultError):
        sim.clear_fault("comms_blackout")


def test_faults_cleared_by_reset(sim):
    sim.inject_fault("comms_blackout")
    sim.reset(seed=1)
    assert sim.faults == {}


def test_radio_link_needs_pass_radio_on_and_no_blackout(sim, orbit):
    t_pass = find_time(orbit, True)
    sim.reset(seed=1, start_time=t_pass)
    assert sim.radio_link_up()
    sim.handle_fsw_packet(actuator(radio_on=False))
    assert not sim.radio_link_up()           # fsw radio off (e.g. radio reset)
    sim.handle_fsw_packet(actuator(radio_on=True))
    sim.inject_fault("comms_blackout")
    assert not sim.radio_link_up()
    sim.clear_fault("comms_blackout")
    assert sim.radio_link_up()

    sim.reset(seed=1, start_time=find_time(orbit, False))
    assert not sim.radio_link_up()           # no station in view


def test_uplink_and_downlink_gating(sim, orbit):
    cmd = ovi.command(0, 0.0, cmd_seq=1, name="NOOP")
    sim.reset(seed=1, start_time=find_time(orbit, False))
    assert sim.handle_uplink(cmd) is False
    assert sim.handle_fsw_packet({"type": "TELEMETRY"}) is False
    sim.reset(seed=1, start_time=find_time(orbit, True))
    assert sim.handle_uplink(cmd) is True
    assert sim.handle_fsw_packet({"type": "EVENT"}) is True
    assert sim.handle_fsw_packet(actuator()) is False   # actuators never go to the ground
    assert sim.uplink["forwarded"] == 1


def test_recording_order_filter_and_reset(sim):
    sim.reset(seed=1)
    sim.handle_fsw_packet(actuator())
    sim.handle_fsw_packet({"type": "TELEMETRY"})
    sim.handle_uplink(ovi.command(0, 0.0, cmd_seq=1, name="NOOP"))
    rec = sim.get_recording()
    assert [r["source"] for r in rec["packets"]] == ["fsw", "fsw", "ground"]
    assert "forwarded" in rec["packets"][2]
    seqs = [r["rec_seq"] for r in rec["packets"]]
    assert seqs == sorted(seqs)
    assert [r["packet"]["type"] for r in sim.get_recording(types={"TELEMETRY"})["packets"]] == ["TELEMETRY"]
    last = rec["latest_seq"]
    sim.reset(seed=1)                        # new scenario: empty log, seq keeps counting
    assert sim.get_recording(since_seq=last)["packets"] == []
    sim.handle_fsw_packet({"type": "TELEMETRY"})
    assert sim.get_recording(since_seq=last)["packets"][0]["rec_seq"] == last + 1


def test_sensor_fault_on_both_sensors(sim):
    # REQ-SEN-002 needs both sensors dead at once.
    sim.reset(seed=1)
    sim.inject_fault("temp_sensor_dead", {"sensor": "both"})
    p = sim.sensor_packet()
    assert p["temp1_c"] == DEAD_SENSOR_C and p["temp2_c"] == DEAD_SENSOR_C
    with pytest.raises(FaultError):
        sim.inject_fault("temp_sensor_stuck", {"sensor": "all"})


def test_snapshot_reports_image_truth(sim):
    sim.reset(seed=1)
    sim.handle_fsw_packet(actuator(take_image=True, camera_on=True))
    st = sim.snapshot()["storage"]
    assert st["taken_total"] == 1
    assert st["recent_images"][0]["id"] == 1
    assert "target" in st["recent_images"][0]


def test_recording_scales_to_a_full_day(sim):
    # Regression (Phase 7): a 24 h mission holds ~180 000 packets. Polling for
    # "what's new" must not get slower as the day goes on.
    import json, time
    sim.reset(seed=1)
    pkt = {"type": "TELEMETRY", "x": 1}
    raw = json.dumps(pkt)
    for _ in range(200_000):
        sim.record("fsw", pkt, raw=raw)
    t0 = time.perf_counter()
    for _ in range(100):
        doc = json.loads(sim.get_recording_json(since_seq=sim.rec_seq - 50, limit=20000))
    per_poll = (time.perf_counter() - t0) / 100
    assert len(doc["packets"]) == 50 and doc["next_seq"] == sim.rec_seq
    assert per_poll < 0.005, f"{per_poll * 1e3:.1f} ms per poll"


def test_recording_json_matches_python_view(sim):
    sim.reset(seed=1)
    sim.handle_fsw_packet({"type": "EVENT", "event_id": "X"}, raw='{"type":"EVENT","event_id":"X"}')
    sim.handle_uplink(ovi.command(0, 0.0, cmd_seq=1, name="NOOP"))
    import json
    assert json.loads(sim.get_recording_json()) == sim.get_recording()
