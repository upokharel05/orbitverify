"""REQ-MODE-001 / REQ-MODE-002: start-up and SAFE mode exits."""

from ovtest import pass_window, requirement


@requirement("REQ-MODE-001")
def test_enters_normal_within_30s_of_successful_self_check(sat):
    boot = sat.boot()
    assert boot["data"]["to"] == "NORMAL"
    assert boot["data"]["reason"] == "SELF_CHECK_PASS"
    # The self-check runs on the first SENSOR the fsw receives; measure in its time.
    t_self_check = sat.boot_sat_time()
    assert boot["sat_time"] - t_self_check <= 30


@requirement("REQ-MODE-001")
def test_failed_self_check_goes_to_safe_not_normal(sat):
    # Negative: battery 20 % fails the self-check (needs > 25 %).
    boot = sat.boot(start_battery_pct=20)
    assert boot["data"]["to"] == "SAFE"
    assert boot["data"]["reason"] == "SELF_CHECK_FAIL"
    sat.run_for(600)
    assert not [e for e in sat.mode_changes() if e["data"]["to"] == "NORMAL"]


@requirement("REQ-MODE-002")
def test_safe_is_left_only_by_resume_normal(sat, orbit_events):
    p1 = pass_window(orbit_events, min_len=300)
    sat.boot(start_time=int(p1["rise"]) - 120, speed=60)
    sat.wait_link()
    ack, _ = sat.command("ENTER_SAFE")
    assert ack["status"] == "ACCEPTED"
    safe = sat.wait_mode("SAFE", within_s=5)

    # Fly on to the next pass at full speed: passes, data, sunlight... nothing
    # but RESUME_NORMAL may take OV-1 out of SAFE.
    sat.set_speed(300)
    p2 = pass_window(orbit_events, after=p1["set"] + 600, min_len=300)
    sat.wait_sat_time(p2["rise"] - 60)
    sat.set_speed(60)
    sat.wait_link()
    after_safe = [e for e in sat.mode_changes() if e["sat_time"] >= safe["sat_time"]]
    assert [e["data"]["to"] for e in after_safe] == ["SAFE"], "left SAFE without RESUME_NORMAL"

    ack, fwd = sat.command("RESUME_NORMAL")
    assert ack["status"] == "ACCEPTED"
    normal = sat.wait_mode("NORMAL", after=fwd, within_s=5)
    assert normal["data"]["reason"] == "RESUME_NORMAL"


@requirement("REQ-MODE-002")
def test_resume_rejected_while_critical_fault_active(sat, orbit_events):
    # Negative: battery critical -> SAFE; RESUME_NORMAL must be refused while
    # F_BATT_CRIT is active with the battery <= 40 %.
    # 10 %: unambiguously critical, so this test depends on MODE-002's rule,
    # not on the exact F_BATT_CRIT threshold (REQ-PWR-002 owns that). Found by
    # the Phase 7 broken-threshold CI demo, where 18 % made this fail too.
    p = pass_window(orbit_events, min_len=300)
    sat.boot(start_time=int(p["rise"]) - 300, start_battery_pct=10, speed=60)
    sat.wait_event("F_BATT_CRIT_SET", within_s=60)
    sat.wait_link()
    ack, fwd = sat.command("RESUME_NORMAL")
    assert ack["status"] == "REJECTED"
    assert ack["reason"] == "CRITICAL_FAULT_ACTIVE"
    sat.run_for(60)
    assert not [e for e in sat.mode_changes() if e["data"]["to"] == "NORMAL"]
