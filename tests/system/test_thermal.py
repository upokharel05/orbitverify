"""REQ-THM-001 / REQ-THM-002: heater control and over-temperature."""

from ovtest import persistence_check, requirement, samples_between

ORBIT_S = 5673  # 94.55 min
LATENCY_S = 2   # TCS decides, EPS switches next cycle, telemetry reports it


def violations(tlm, wrong):
    """Samples where `wrong(p)` holds and is still true LATENCY_S later."""
    out = []
    for i, p in enumerate(tlm):
        if not wrong(p):
            continue
        later = [q for q in tlm[i:] if q["sat_time"] <= p["sat_time"] + LATENCY_S]
        if later and all(wrong(q) for q in later) and later[-1]["sat_time"] >= p["sat_time"] + LATENCY_S:
            out.append(p)
    return out


@requirement("REQ-THM-001")
def test_heater_on_below_0_off_above_5(sat):
    sat.boot()  # starts in eclipse at 15 C: the heater has work to do every orbit
    sat.run_for(2 * ORBIT_S)
    tlm = [p for p in sat.telemetry() if p["temp_trusted_c"] is not None]
    assert len(tlm) > 1.5 * ORBIT_S

    cold_off = violations(tlm, lambda p: p["temp_trusted_c"] < 0.0 and not p["heater_on"])
    warm_on = violations(tlm, lambda p: p["temp_trusted_c"] > 5.0 and p["heater_on"])
    assert not cold_off, f"heater off below 0 C at t={[p['sat_time'] for p in cold_off[:5]]}"
    assert not warm_on, f"heater on above 5 C at t={[p['sat_time'] for p in warm_on[:5]]}"

    switches = [b for a, b in zip(tlm, tlm[1:]) if a["heater_on"] != b["heater_on"]]
    assert any(p["heater_on"] for p in switches) and any(not p["heater_on"] for p in switches), \
        "heater never toggled: the test didn't exercise the rule"


@requirement("REQ-THM-002")
def test_over_temperature_turns_camera_off_within_5s(sat, orbit_events):
    start = orbit_events["eclipses"][0]["end"]  # begin at the start of a sunlit arc
    sat.boot(start_time=start)
    sat.inject("env_hot", delta_c=40)  # sunlit equilibrium 65 C
    hot = sat.wait_event("F_TEMP_HOT_SET", within_s=ORBIT_S)
    t_set = hot["sat_time"]
    sat.run_for(40)
    tlm = sat.telemetry()

    start_bound, deadline = persistence_check(tlm, lambda p: p["temp_trusted_c"], 45.0, "below", t_set)
    assert t_set - start_bound >= 10, f"declared after only {t_set - start_bound} s above 45 C"
    assert t_set <= deadline

    after = samples_between(tlm, deadline, t_set + 40)
    assert after
    assert all(not p["camera_on"] for p in after)
    assert all(not p["heater_on"] for p in after)  # response also forces the heater off
    assert all(p["mode"] != "IMAGING" for p in after)
