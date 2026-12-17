"""REQ-COM-001: loss of contact (8 h radio reset, 12 h SAFE).

One long test (about 46 000 sat-s, ~2.5 min at 300x): a NOOP during a pass
proves the timer restarts on contact; then nothing more is sent.
"""

import pytest

from ovtest import pass_window, requirement, samples_between

H8, H12 = 8 * 3600, 12 * 3600


@requirement("REQ-COM-001")
@pytest.mark.slow
def test_radio_reset_at_8h_safe_at_12h_and_contact_restarts_the_timer(sat, orbit_events):
    p = pass_window(orbit_events, station="Davis", min_len=300)
    sat.boot(start_time=int(p["rise"]) - 3000)
    boot = sat.boot_sat_time()
    sat.wait_sat_time(p["rise"] - 60)
    sat.set_speed(60)
    sat.wait_link()
    ack, t_contact = sat.command("NOOP")
    assert ack["status"] == "EXECUTED"
    sat.set_speed(300)

    lost = sat.wait_event("F_COMMS_LOST_SET", after=t_contact, within_s=H8 + 60)
    # Counted from the NOOP, not from boot: contact restarted the timer. (boot
    # + 8 h passed ~3000 s earlier without the fault.)
    assert t_contact - boot > 2000
    assert abs(lost["sat_time"] - (t_contact + H8)) <= 2

    reset = sat.wait_event("RADIO_RESET", after=lost["sat_time"] - 1, within_s=5)
    sat.wait_event("RADIO_ON", after=reset["sat_time"], within_s=15)
    tlm = sat.telemetry()
    off = samples_between(tlm, reset["sat_time"] + 2, reset["sat_time"] + 8)
    on = samples_between(tlm, reset["sat_time"] + 13, reset["sat_time"] + 30)
    assert off and all(not q["radio_on"] for q in off), "radio not off during the reset"
    assert on and all(q["radio_on"] for q in on), "radio not back on 10 s later"

    lost12 = sat.wait_event("F_COMMS_LOST_SAFE_SET", after=t_contact, within_s=H12 + 60)
    assert abs(lost12["sat_time"] - (t_contact + H12)) <= 2
    safe = sat.wait_mode("SAFE", after=lost12["sat_time"] - 1, within_s=6)
    assert safe["sat_time"] - lost12["sat_time"] <= 5
