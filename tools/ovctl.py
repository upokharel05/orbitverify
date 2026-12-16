"""ovctl: drive the running stack by hand (standard library only).

    python tools/ovctl.py state                         # truth + fsw view, short
    python tools/ovctl.py speed 600
    python tools/ovctl.py reset [--seed 42] [--battery 80]
    python tools/ovctl.py fault battery_drain watts=30  # inject (DESIGN.md §6.8)
    python tools/ovctl.py clear battery_drain
    python tools/ovctl.py cmd RESUME_NORMAL --wait-pass # uplink a COMMAND, wait for its ACK
    python tools/ovctl.py events [--follow]             # EVENT packets from /recording
    python tools/ovctl.py wait-mode SAFE [--timeout 120]

Commands go to the simulator's uplink port (UDP 6002), exactly like the
ground segment will send them. They only reach the fsw during a pass, so
--wait-pass waits for one first.
"""

from __future__ import annotations

import argparse
import json
import socket
import sys
import time
import urllib.error
import urllib.request

SIM = "http://localhost:8100"
UPLINK = ("127.0.0.1", 6002)
EPOCH_2026 = 1767225600  # cmd_seq = tenths of a second since 2026: unique and increasing


def http(method: str, path: str, body: dict | None = None) -> dict:
    data = json.dumps(body).encode() if body is not None else None
    req = urllib.request.Request(SIM + path, data=data, method=method,
                                 headers={"content-type": "application/json"})
    try:
        with urllib.request.urlopen(req, timeout=10) as r:
            return json.loads(r.read())
    except urllib.error.HTTPError as e:
        sys.exit(f"HTTP {e.code}: {e.read().decode()}")


def state() -> dict:
    return http("GET", "/state")


def fsw_view() -> dict | None:
    rec = http("GET", f"/recording?types=TELEMETRY&since_seq={max(0, state()['recording']['latest_seq'] - 50)}")
    return rec["packets"][-1]["packet"] if rec["packets"] else None


def show_state(_args) -> None:
    s = state()
    tm = fsw_view()
    print(f"t={s['sat_time']}  {s['utc']}  speed={s['speed_factor']:g}x")
    print(f"truth: battery {s['battery']['pct']:.1f}%  temp {s['thermal']['temp_c']:.1f} C  "
          f"{'SUN' if s['orbit']['in_sunlight'] else 'SHADOW'}  in view: {s['orbit']['stations_in_view'] or '-'}  "
          f"injected: {list(s['faults']) or '-'}")
    if tm:
        print(f"fsw:   mode {tm['mode']}  battery {tm['battery_pct']:.1f}%  trusted {tm['temp_trusted_c']} C  "
              f"heater {'ON' if tm['heater_on'] else 'off'}  camera {'ON' if tm['camera_on'] else 'off'}  "
              f"faults {tm['active_faults'] or '-'}  contact_age {tm['contact_age_s']:.0f} s")
    nxt = s["orbit"]["next_pass"]
    if nxt:
        print(f"next pass: {nxt['station']} at t={nxt['rise_sat_time']:.0f} (in {nxt['rise_sat_time'] - s['sat_time']:.0f} s)")


def parse_params(items: list[str]) -> dict:
    out = {}
    for it in items:
        k, _, v = it.partition("=")
        try:
            out[k] = json.loads(v)
        except json.JSONDecodeError:
            out[k] = v
    return out


def wait_until(pred, timeout: float, what: str):
    t0 = time.time()
    while time.time() - t0 < timeout:
        v = pred()
        if v:
            return v
        time.sleep(0.2)
    sys.exit(f"timeout waiting for {what}")


def send_cmd(args) -> None:
    if args.wait_pass:
        print("waiting for a pass...", flush=True)
        wait_until(lambda: state()["radio"]["link_up"], args.timeout, "a pass")
    s = state()
    since = s["recording"]["latest_seq"]
    cmd_seq = int((time.time() - EPOCH_2026) * 10)
    pkt = {"type": "COMMAND", "apid": 200, "seq": cmd_seq % 16384, "sat_time": float(s["sat_time"]),
           "cmd_seq": cmd_seq, "name": args.name, "args": {}}
    socket.socket(socket.AF_INET, socket.SOCK_DGRAM).sendto(json.dumps(pkt).encode(), UPLINK)
    print(f"sent {args.name} cmd_seq={cmd_seq} at t={s['sat_time']} (link up: {s['radio']['link_up']})")

    def ack():
        rec = http("GET", f"/recording?since_seq={since}&types=COMMAND,COMMAND_ACK")
        fwd = next((r for r in rec["packets"] if r["packet"]["type"] == "COMMAND"
                    and r["packet"]["cmd_seq"] == cmd_seq), None)
        a = next((r for r in rec["packets"] if r["packet"]["type"] == "COMMAND_ACK"
                  and r["packet"]["cmd_seq"] == cmd_seq), None)
        return (fwd, a) if a else None
    fwd, r = wait_until(ack, args.timeout, "the ACK (was the link up?)")
    a = r["packet"]
    # Latency measured from when the simulator forwarded the command to the fsw
    # (not from this tool's clock, which includes HTTP round trips).
    t_fwd = fwd["rx_sat_time"] if fwd else s["sat_time"]
    print(f"ACK {a['status']}{' ' + a['reason'] if 'reason' in a else ''}  "
          f"(forwarded t={t_fwd}, ACK stamped t={a['sat_time']:.0f}: {a['sat_time'] - t_fwd:.0f} sat-s)")


def events(args) -> None:
    since = 0
    while True:
        rec = http("GET", f"/recording?since_seq={since}&types=EVENT")
        for r in rec["packets"]:
            e = r["packet"]
            print(f"t={e['sat_time']:>8.0f}  {e['severity']:<4}  {e['event_id']:<24} {e['message']}")
        since = rec["next_seq"]
        if not args.follow:
            return
        time.sleep(0.5)


def wait_mode(args) -> None:
    t0 = time.time()
    tm = wait_until(lambda: (v := fsw_view()) and v["mode"] == args.mode and v, args.timeout,
                    f"mode {args.mode}")
    print(f"mode {args.mode} at sat_time {tm['sat_time']:.0f} (waited {time.time() - t0:.1f} s real)")


def main() -> None:
    ap = argparse.ArgumentParser(description=__doc__.splitlines()[0])
    sub = ap.add_subparsers(dest="cmd", required=True)
    sub.add_parser("state").set_defaults(fn=show_state)
    p = sub.add_parser("speed"); p.add_argument("factor", type=float)
    p.set_defaults(fn=lambda a: print(http("POST", "/speed", {"factor": a.factor})))
    p = sub.add_parser("reset"); p.add_argument("--seed", type=int, default=42)
    p.add_argument("--battery", type=float)
    p.set_defaults(fn=lambda a: print("reset at t=", http("POST", "/scenario/reset", {
        "seed": a.seed, **({"start_battery_pct": a.battery} if a.battery is not None else {})})["sat_time"]))
    p = sub.add_parser("fault"); p.add_argument("name"); p.add_argument("params", nargs="*")
    p.set_defaults(fn=lambda a: print(http("POST", "/faults", {"fault": a.name, "params": parse_params(a.params)})))
    p = sub.add_parser("clear"); p.add_argument("name")
    p.set_defaults(fn=lambda a: print(http("DELETE", f"/faults/{a.name}")))
    p = sub.add_parser("cmd"); p.add_argument("name"); p.add_argument("--wait-pass", action="store_true")
    p.add_argument("--timeout", type=float, default=120)
    p.set_defaults(fn=send_cmd)
    p = sub.add_parser("events"); p.add_argument("--follow", action="store_true"); p.set_defaults(fn=events)
    p = sub.add_parser("wait-mode"); p.add_argument("mode"); p.add_argument("--timeout", type=float, default=120)
    p.set_defaults(fn=wait_mode)
    args = ap.parse_args()
    args.fn(args)


if __name__ == "__main__":
    main()
