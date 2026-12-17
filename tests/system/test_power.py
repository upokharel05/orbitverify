"""REQ-PWR-001 / REQ-PWR-002: low and critical battery.

Timing is judged from the fsw's own telemetry: the battery value in each
TELEMETRY packet is the reading FDIR judged that second. "Within N s" is
measured from the moment the condition had persisted long enough to count
(requirements.yaml header). See ovtest.persistence_check.
"""

from ovtest import persistence_check, requirement, samples_between


def battery(p):
    return p["battery_pct"]


@requirement("REQ-PWR-001")
def test_low_battery_stops_imaging_and_camera_off_within_5s(sat):
    sat.boot(start_battery_pct=34)
    sat.inject("battery_drain", watts=40)
    low = sat.wait_event("F_BATT_LOW_SET", within_s=3000)
    t_set = low["sat_time"]
    sat.run_for(40)
    tlm = sat.telemetry()

    start_bound, deadline = persistence_check(tlm, battery, 30.0, "above", t_set)
    assert t_set - start_bound >= 10, f"declared after only {t_set - start_bound} s of < 30 %"
    assert t_set <= deadline

    # By the deadline: camera off and no imaging, and it stays that way.
    after = samples_between(tlm, deadline, t_set + 40)
    assert after, "no telemetry after the fault"
    assert all(not p["camera_on"] for p in after)
    assert all(p["mode"] != "IMAGING" for p in after)
    assert "F_BATT_LOW" in after[-1]["active_faults"]


@requirement("REQ-PWR-002")
def test_critical_battery_enters_safe_within_5s(sat):
    sat.boot(start_battery_pct=27)  # passes the self-check (> 25 %)
    sat.inject("battery_drain", watts=40)
    crit = sat.wait_event("F_BATT_CRIT_SET", within_s=3000)
    safe = sat.wait_mode("SAFE", after=crit["sat_time"] - 1, within_s=6)
    assert safe["data"]["reason"] == "FDIR"

    tlm = sat.telemetry()
    start_bound, deadline = persistence_check(tlm, battery, 20.0, "above", crit["sat_time"])
    # Never declared before 10 s of continuous < 20 %...
    assert crit["sat_time"] - start_bound >= 10,         f"declared after only {crit['sat_time'] - start_bound} s of < 20 %"
    # ...and SAFE within 5 s of the condition having persisted 10 s.
    assert safe["sat_time"] <= deadline,         f"SAFE at {safe['sat_time']:.0f}, deadline {deadline:.0f}"
