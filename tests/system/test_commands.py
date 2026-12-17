"""REQ-CMD-001: every command ACKed within 2 s; invalid/unsafe rejected with a reason.

All during one pass, at a gentle 20x so the whole session fits comfortably in
the pass. The 2 s is measured from when the simulator handed the command to
the fsw (the /recording forward time) to the sat_time stamped on the ACK.
"""

from ovtest import pass_window, requirement


@requirement("REQ-CMD-001")
def test_every_command_acked_within_2s_and_invalid_ones_rejected_with_reason(sat, orbit_events):
    p = pass_window(orbit_events, min_len=400)
    sat.boot(start_time=int(p["rise"]) - 120, speed=60)
    sat.wait_link()
    sat.set_speed(20)

    # (name, cmd_seq or None for "next", expected status, expected reason)
    steps = [
        ("NOOP", 1, "EXECUTED", None),
        ("SELF_DESTRUCT", 2, "REJECTED", "UNKNOWN_COMMAND"),
        ("NOOP", 1, "REJECTED", "DUPLICATE_SEQ"),          # replay of seq 1
        ("RESUME_NORMAL", 3, "REJECTED", "INVALID_IN_MODE"),  # not in SAFE
        ("ENTER_SAFE", 4, "ACCEPTED", None),
        ("ENTER_SAFE", 5, "REJECTED", "INVALID_IN_MODE"),    # already SAFE
        ("REQUEST_DOWNLINK", 6, "REJECTED", "INVALID_IN_MODE"),
        ("RESET_FAULTS", 7, "ACCEPTED", None),
        ("RESUME_NORMAL", 8, "ACCEPTED", None),
    ]
    for name, seq, status, reason in steps:
        ack, forwarded = sat.command(name, cmd_seq=seq)
        where = f"{name} (cmd_seq {seq})"
        assert ack["status"] == status, f"{where}: {ack}"
        assert ack.get("reason") == reason, f"{where}: {ack}"
        assert ack["sat_time"] - forwarded <= 2, f"{where}: ACK {ack['sat_time'] - forwarded} s late"
        if name == "ENTER_SAFE" and status == "ACCEPTED":
            sat.wait_mode("SAFE", after=forwarded, within_s=5)

    sat.wait_mode("NORMAL", within_s=5)
    # Every forwarded command got exactly one ACK.
    forwarded = [r for r in sat.refresh() if r["source"] == "ground" and r["forwarded"]]
    acks = sat.packets("COMMAND_ACK")
    assert len(acks) == len(forwarded) == len(steps)
