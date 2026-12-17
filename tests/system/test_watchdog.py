"""REQ-WDG-001: frozen tasks are restarted; repeated freezes -> SAFE.

Uses the freeze hook (UDP 5003), which only exists in OV_TEST_HOOKS builds:
the `stack` fixture builds the fsw that way.
"""

from ovtest import requirement


def freeze_and_wait_restart(sat, task="TcsTask"):
    t = sat.now()
    sat.freeze_task(task, 20)
    hook = sat.wait_event("TEST_HOOK_FREEZE", after=t, within_s=10)
    restart = sat.wait_event("TASK_RESTART", after=hook["sat_time"], within_s=10,
                             where=lambda e: e["data"]["task"] == task)
    return hook, restart


@requirement("REQ-WDG-001")
def test_frozen_task_is_restarted_within_5s_and_works_again(sat):
    sat.boot()
    sat.run_for(30)
    hook, restart = freeze_and_wait_restart(sat)
    tlm = sat.telemetry()
    # The task stopped checking in the second before the watchdog first saw it
    # MISSED. Fall back to the hook time if telemetry skipped that sample.
    missed = [p["sat_time"] for p in tlm
              if p["sat_time"] > hook["sat_time"] and p["task_health"]["TcsTask"] == "MISSED"]
    freeze_start = (missed[0] - 1) if missed else hook["sat_time"]
    assert restart["sat_time"] - freeze_start <= 5, \
        f"restarted {restart['sat_time'] - freeze_start} s after the freeze"

    sat.run_for(120)
    last = sat.telemetry()[-1]
    assert last["task_health"]["TcsTask"] == "OK"      # the new instance checks in
    assert last["fault_counters"]["F_TASK_FROZEN"] == 1
    assert not [e for e in sat.mode_changes() if e["data"]["to"] == "SAFE"], \
        "one freeze must not cause SAFE"


@requirement("REQ-WDG-001")
def test_three_freezes_within_an_hour_enter_safe(sat):
    sat.boot()
    sat.run_for(30)
    for _ in range(3):
        _, restart = freeze_and_wait_restart(sat)
        sat.run_for(60)
    esc = sat.first_event("F_TASK_FROZEN_SAFE")
    assert esc is not None
    safe = sat.wait_mode("SAFE", after=esc["sat_time"] - 1, within_s=6)
    assert safe["sat_time"] - esc["sat_time"] <= 5
    assert safe["data"]["reason"] == "FDIR"
