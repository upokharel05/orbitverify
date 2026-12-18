"""ovtest: the system-test toolkit (DESIGN.md §9.2).

Tests talk to the running stack exactly like the outside world does:
  * the simulator's HTTP control API (:8100): reset, speed, faults, truth, /recording
  * the radio uplink (UDP :6002): COMMANDs (they only reach the fsw in a pass)
  * the test hook (UDP :5003): freeze a task (fsw built with OV_TEST_HOOKS only)

All timing assertions use sat_time from packets, never the wall clock. The
wall clock is only a safety net so a dead stack can't hang the suite.
Standard library only (plus pytest).
"""

from __future__ import annotations

import http.client
import json
import os
import socket
import subprocess
import time
import urllib.error
import urllib.parse
from pathlib import Path
from typing import Any, Callable

import pytest

REPO = Path(__file__).resolve().parents[2]
SIM_URL = os.environ.get("OV_SIM_URL", "http://localhost:8100")
UPLINK = ("127.0.0.1", 6002)
HOOK = ("127.0.0.1", 5003)

# @requirement("REQ-XXX-NNN"): every system test must have exactly one (conftest enforces).
requirement = pytest.mark.requirement

Packet = dict[str, Any]


def compose(*args: str, env_extra: dict[str, str] | None = None, check: bool = True,
            timeout: float = 900) -> subprocess.CompletedProcess:
    env = {**os.environ, **(env_extra or {})}
    return subprocess.run(["docker", "compose", *args], cwd=REPO, env=env, check=check,
                          capture_output=True, text=True, timeout=timeout)


class SimClient:
    """HTTP client for the sim control API over ONE persistent keep-alive
    connection. Opening a new TCP connection per request (~20/s while polling)
    occasionally hung for 15 s in Docker Desktop's port forwarding on Windows,
    while the simulator itself logged no slow request (Phase 7 finding)."""

    def __init__(self, url: str = SIM_URL) -> None:
        u = urllib.parse.urlsplit(url)
        self._host, self._port = u.hostname or "localhost", u.port or 80
        self._conn: http.client.HTTPConnection | None = None
        self._last_used = 0.0

    IDLE_RECONNECT_S = 2.0  # uvicorn closes idle keep-alive connections after 5 s

    def _request(self, method: str, path: str, body: Any) -> Any:
        if self._conn is not None and time.monotonic() - self._last_used > self.IDLE_RECONNECT_S:
            self.close()  # don't send on a connection the server may have closed
        if self._conn is None:
            self._conn = http.client.HTTPConnection(self._host, self._port, timeout=15)
        self._last_used = time.monotonic()
        data = json.dumps(body).encode() if body is not None else None
        self._conn.request(method, path, body=data, headers={"content-type": "application/json"})
        r = self._conn.getresponse()
        payload = r.read()
        self._last_used = time.monotonic()
        if r.status >= 400:
            raise urllib.error.HTTPError(path, r.status, payload.decode(errors="replace"), r.headers, None)
        return json.loads(payload)

    def _call(self, method: str, path: str, body: Any = None) -> Any:
        try:
            return self._request(method, path, body)
        except (OSError, http.client.HTTPException) as exc:
            self.close()  # drop the broken connection
            if method != "GET":
                raise  # never resend a POST/DELETE: it could apply twice
            print(f"[ovtest] {method} {path}: {exc!r}; reconnecting and retrying once")
            return self._request(method, path, body)

    def close(self) -> None:
        if self._conn is not None:
            self._conn.close()
            self._conn = None

    def get(self, path: str) -> Any:
        return self._call("GET", path)

    def post(self, path: str, body: Any) -> Any:
        return self._call("POST", path, body)

    def delete(self, path: str) -> Any:
        return self._call("DELETE", path)

    def healthy(self) -> bool:
        try:
            return self.get("/health")["status"] == "ok"
        except (urllib.error.URLError, OSError, http.client.HTTPException, ValueError):
            return False


class Sat:
    """One test's view of OV-1: boot it, poke it, watch what it reports."""

    def __init__(self, client: SimClient, speed: float) -> None:
        self.sim = client
        self.speed = speed
        self._records: list[dict[str, Any]] = []
        self._next_seq = 0
        self._cmd_seq = 0
        self.boot_event: Packet | None = None

    # ---- Scenario -----------------------------------------------------------------

    def boot(self, *, seed: int = 42, start_time: int = 0, start_battery_pct: float | None = None,
             speed: float | None = None, boot_speed: float = 5.0) -> Packet:
        """Fresh scenario + fresh fsw boot. Order matters: stop the fsw, reset the
        sim, start the fsw. Then /recording holds only the new instance's packets."""
        compose("stop", "fsw")
        body: dict[str, Any] = {"seed": seed, "start_time": start_time}
        if start_battery_pct is not None:
            body["start_battery_pct"] = start_battery_pct
        self.sim.post("/speed", {"factor": boot_speed})  # slow while the process starts
        self.sim.post("/scenario/reset", body)
        self._records, self._next_seq, self._cmd_seq = [], 0, 0
        compose("start", "fsw")
        # The first thing a booted fsw reports: its self-check result.
        self.boot_event = self.wait_for(
            lambda: self.first_event("MODE_CHANGE", where=lambda e: e["data"]["from"] == "STARTUP"),
            what="fsw boot (MODE_CHANGE from STARTUP)", real_timeout=60)
        self.set_speed(speed if speed is not None else self.speed)
        return self.boot_event

    def set_speed(self, factor: float) -> None:
        self.sim.post("/speed", {"factor": factor})
        self.speed = factor

    def state(self) -> dict[str, Any]:
        return self.sim.get("/state")

    def now(self) -> int:
        return self.sim.get("/health")["sat_time"]

    def inject(self, fault: str, **params: Any) -> int:
        """Inject a simulator fault; returns the sat_time it took effect."""
        return self.sim.post("/faults", {"fault": fault, "params": params})["sat_time"]

    def clear(self, fault: str) -> int:
        return self.sim.delete(f"/faults/{fault}")["sat_time"]

    # ---- Recording (everything the fsw sent, plus ground commands) ------------------

    def refresh(self) -> list[dict[str, Any]]:
        while True:
            rec = self.sim.get(f"/recording?since_seq={self._next_seq}&limit=20000")
            self._records.extend(rec["packets"])
            self._next_seq = rec["next_seq"]
            if len(rec["packets"]) < 20000:
                return self._records

    def packets(self, ptype: str) -> list[Packet]:
        return [r["packet"] for r in self.refresh() if r["packet"]["type"] == ptype]

    def telemetry(self) -> list[Packet]:
        return self.packets("TELEMETRY")

    def events(self, event_id: str | None = None) -> list[Packet]:
        return [e for e in self.packets("EVENT") if event_id is None or e["event_id"] == event_id]

    def first_event(self, event_id: str, *, after: float = -1.0,
                    where: Callable[[Packet], bool] | None = None) -> Packet | None:
        for e in self.events(event_id):
            if e["sat_time"] >= after and (where is None or where(e)):
                return e
        return None

    def mode_changes(self) -> list[Packet]:
        return self.events("MODE_CHANGE")

    def boot_sat_time(self) -> float:
        """When this fsw instance got its first SENSOR (its self-check moment),
        derived from its own telemetry: sat_time - contact_age (no commands yet)."""
        t = self.wait_for(lambda: next(iter(self.telemetry()), None), what="first telemetry")
        return t["sat_time"] - t["contact_age_s"]

    # ---- Waiting: deadlines in sat_time, wall clock only as a safety net ------------

    def wait_for(self, pred: Callable[[], Any], *, deadline_sat: float | None = None,
                 what: str = "condition", real_timeout: float | None = None, poll_s: float = 0.1) -> Any:
        t0 = time.monotonic()
        if real_timeout is None:
            span = (deadline_sat - self.now()) if deadline_sat is not None else 3600
            real_timeout = 30 + 3 * max(span, 0) / self.speed
        while True:
            result = pred()
            if result:
                return result
            if deadline_sat is not None and self.now() > deadline_sat:
                result = pred()  # one last look: it may have arrived just now
                if result:
                    return result
                pytest.fail(f"{what}: not seen by sat_time {deadline_sat:.0f}")
            if time.monotonic() - t0 > real_timeout:
                pytest.fail(f"{what}: real-time safety timeout after {real_timeout:.0f} s "
                            f"(sim at sat_time {self.now()})")
            time.sleep(poll_s)

    def wait_sat_time(self, t: float) -> None:
        self.wait_for(lambda: self.now() >= t, what=f"sat_time {t:.0f}",
                      real_timeout=30 + 3 * max(t - self.now(), 0) / self.speed)

    def run_for(self, sat_s: float) -> None:
        self.wait_sat_time(self.now() + sat_s)

    def wait_event(self, event_id: str, *, after: float = -1.0, within_s: float | None = None,
                   where: Callable[[Packet], bool] | None = None) -> Packet:
        start = after if after >= 0 else self.now()
        deadline = start + within_s if within_s is not None else None
        return self.wait_for(lambda: self.first_event(event_id, after=after, where=where),
                             deadline_sat=deadline, what=f"EVENT {event_id}")

    def wait_mode(self, mode: str, *, after: float = -1.0, within_s: float | None = None) -> Packet:
        return self.wait_event("MODE_CHANGE", after=after, within_s=within_s,
                               where=lambda e: e["data"]["to"] == mode)

    # ---- Commands (radio uplink: only in a pass) -------------------------------------

    def wait_link(self, *, within_s: float = 30000) -> int:
        start = self.now()
        self.wait_for(lambda: self.state()["radio"]["link_up"], deadline_sat=start + within_s,
                      what="radio link (pass)")
        return self.now()

    def send_command(self, name: str, cmd_seq: int | None = None) -> int:
        if cmd_seq is None:
            self._cmd_seq += 1
            cmd_seq = self._cmd_seq
        else:
            self._cmd_seq = max(self._cmd_seq, cmd_seq)
        pkt = {"type": "COMMAND", "apid": 200, "seq": cmd_seq % 16384,
               "sat_time": float(self.now()), "cmd_seq": cmd_seq, "name": name, "args": {}}
        with socket.socket(socket.AF_INET, socket.SOCK_DGRAM) as s:
            s.sendto(json.dumps(pkt).encode(), UPLINK)
        return cmd_seq

    def command(self, name: str, cmd_seq: int | None = None) -> tuple[Packet, float]:
        """Send a command during a pass and wait for its ACK. Returns (ack,
        forwarded_at): the sat_time the simulator handed it to the fsw."""
        n_before = len(self.refresh())  # only look at what arrives AFTER sending:
        seq = self.send_command(name, cmd_seq)  # a replayed cmd_seq has an older ACK

        def find():
            fwd = ack = None
            for r in self.refresh()[n_before:]:
                p = r["packet"]
                if p.get("cmd_seq") != seq:
                    continue
                if p["type"] == "COMMAND" and r["source"] == "ground":
                    fwd = r
                if p["type"] == "COMMAND_ACK":
                    ack = p
            if fwd is not None and not fwd["forwarded"]:
                pytest.fail(f"{name} (cmd_seq {seq}) was not forwarded: radio link down")
            return (ack, fwd["rx_sat_time"]) if ack is not None and fwd is not None else None

        return self.wait_for(find, what=f"ACK for {name} (cmd_seq {seq})", real_timeout=20)

    # ---- Test hook (OV_TEST_HOOKS builds only) ---------------------------------------

    def freeze_task(self, task: str, duration_s: float) -> None:
        with socket.socket(socket.AF_INET, socket.SOCK_DGRAM) as s:
            s.sendto(json.dumps({"hook": "freeze_task", "task": task,
                                 "duration_s": duration_s}).encode(), HOOK)


# ---- Telemetry analysis helpers -------------------------------------------------------

def last_time_where(tlm: list[Packet], pred: Callable[[Packet], bool], before: float) -> float | None:
    """sat_time of the last telemetry sample before `before` satisfying pred."""
    t = None
    for p in tlm:
        if p["sat_time"] >= before:
            break
        if pred(p):
            t = p["sat_time"]
    return t


def samples_between(tlm: list[Packet], t0: float, t1: float) -> list[Packet]:
    return [p for p in tlm if t0 <= p["sat_time"] <= t1]


def pass_window(orbit_events: dict, *, station: str | None = None, after: float = 0.0,
                min_len: float = 240.0) -> dict:
    """First pass (optionally at `station`) rising after `after` and lasting >= min_len s."""
    for p in orbit_events["passes"]:
        if (p["rise"] > after and p["set"] - p["rise"] >= min_len
                and (station is None or p["station"] == station)):
            return p
    raise AssertionError("no suitable pass in the 48 h window")


def persistence_check(tlm: list[Packet], value: Callable[[Packet], float | None], threshold: float,
                      ok_side: str, t_set: float, persist_s: float = 10.0,
                      respond_s: float = 5.0) -> tuple[float, float]:
    """For "condition for N s -> response within M s" requirements.

    `ok_side` is "above" (OK while value >= threshold, e.g. battery) or
    "below" (OK while value <= threshold, e.g. temperature).

    Returns (earliest_start_bound, deadline):
      * The response must not come before the condition really persisted:
        check  t_set - earliest_start_bound >= persist_s.
      * It must come by `deadline` = latest possible start + persist_s + respond_s.

    Telemetry prints 2 decimals, so a reading within 0.005 of the threshold is
    ambiguous: it counts as "maybe OK" for the deadline (never a false fail) and
    "not definitely OK" for the not-early check. A skipped sample (the fsw
    never saw that second) is handled the same way: the fsw can only judge the
    readings it receives (requirements.yaml: "within N s" is measured from when
    the condition has persisted long enough to count).
    """
    margin = 0.01  # one printed digit

    def ok(p: Packet, m: float) -> bool:
        v = value(p)
        if v is None:
            return False
        return v >= threshold + m if ok_side == "above" else v <= threshold - m

    definitely_ok = last_time_where(tlm, lambda p: ok(p, margin), before=t_set)
    maybe_ok = last_time_where(tlm, lambda p: ok(p, 0.0), before=t_set)
    assert definitely_ok is not None and maybe_ok is not None, "condition held for the whole recording"
    return definitely_ok, maybe_ok + 1 + persist_s + respond_s
