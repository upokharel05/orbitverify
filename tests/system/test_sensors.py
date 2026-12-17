"""REQ-SEN-001 / REQ-SEN-002: temperature sensor failures."""

import pytest

from ovtest import requirement, samples_between

DEAD_C = -999.0


@requirement("REQ-SEN-001")
@pytest.mark.parametrize("fault, params", [
    ("temp_sensor_dead", {"sensor": 1}),                    # impossible value
    ("temp_sensor_stuck", {"sensor": 1}),                   # frozen while the other moves
    ("temp_sensor_offset", {"sensor": 1, "offset_c": 12}),  # disagreement, blame by moving average
], ids=["dead", "stuck", "offset"])
def test_failed_sensor_detected_within_60s_and_healthy_one_used(sat, fault, params):
    sat.boot()
    sat.run_for(120)  # 60 s of healthy history for the monitors
    resp = sat.sim.post("/faults", {"fault": fault, "params": params})
    t_inj = resp["sat_time"]
    ev = sat.wait_event("F_TEMP_SENSOR_1_SET", after=t_inj, within_s=90)
    sat.run_for(60)
    tlm = sat.telemetry()

    # When did sensor 1 start misbehaving, as the fsw saw it?
    if fault == "temp_sensor_stuck":
        # The first sample from which sensor 1 never changes again (telemetry
        # prints 2 decimals, so compare samples to each other, not to the
        # simulator's 3-decimal stuck value).
        window = [p for p in tlm if t_inj <= p["sat_time"] <= ev["sat_time"]]
        i = len(window) - 1
        while i > 0 and window[i - 1]["temp1_c"] == window[-1]["temp1_c"]:
            i -= 1
        t_fail = window[i]["sat_time"]
        assert abs(window[-1]["temp1_c"] - resp["params"]["value_c"]) <= 0.005
    elif fault == "temp_sensor_dead":
        t_fail = next(p["sat_time"] for p in tlm if p["temp1_c"] == DEAD_C)
    else:
        t_fail = t_inj
    assert ev["sat_time"] - t_fail <= 60, f"detected after {ev['sat_time'] - t_fail} s"

    # Continue operating on the healthy sensor.
    after = samples_between(tlm, ev["sat_time"] + 2, ev["sat_time"] + 60)
    assert after
    for p in after:
        assert p["temp1_ok"] is False and p["temp2_ok"] is True
        assert abs(p["temp_trusted_c"] - p["temp2_c"]) < 0.011  # trusted = the healthy one
        assert p["mode"] != "SAFE"


@requirement("REQ-SEN-002")
def test_both_sensors_failed_enter_safe_and_heater_cycles_10_on_20_off(sat):
    sat.boot()
    sat.run_for(60)
    t_inj = sat.inject("temp_sensor_dead", sensor="both")
    blind = sat.wait_event("F_TEMP_BLIND_SET", after=t_inj, within_s=5)
    safe = sat.wait_mode("SAFE", after=t_inj, within_s=6)
    assert safe["sat_time"] - blind["sat_time"] <= 5

    t0 = blind["sat_time"]  # the heater timer runs from here
    sat.wait_sat_time(t0 + 1800 + 120)
    tlm = samples_between(sat.telemetry(), t0 + 3, t0 + 1800 + 100)
    assert len(tlm) > 1500
    edges = (t0, t0 + 600, t0 + 1800)
    wrong = []
    for p in tlm:
        if any(abs(p["sat_time"] - e) <= 3 for e in edges):
            continue  # allow the 1-2 s switching latency at each edge
        expect_on = ((p["sat_time"] - t0) % 1800) < 600
        if p["heater_on"] != expect_on:
            wrong.append(p["sat_time"])
        assert p["temp_trusted_c"] is None and not p["temp1_ok"] and not p["temp2_ok"]
    assert not wrong, f"heater not on the 10/20 min timer at t={wrong[:5]}"
