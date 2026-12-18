"""Simulator runtime: clock, UDP links, HTTP control API.

Everything runs in ONE asyncio event loop (one thread):
  * the clock task: send SENSOR, sleep 1/speed, step truth by 1 sat-second
  * FswLink   udp :5002  fsw output -> truth (ACTUATOR), /recording,
                         EGSE copy to ground:6003 (always), radio copy to ground:6001 (in contact)
  * GroundLink udp :6002 ground COMMANDs -> fsw:5001, only while the radio link is up
  * the FastAPI app (uvicorn, :8100): /health /state /scenario/reset /speed /faults /recording

All handlers are `async def`, so they run on that same loop, never in a
thread pool. That means no locks: a reset can only happen *between* ticks,
never in the middle of one. The radio rules themselves live in sim.py.
"""

from __future__ import annotations

import asyncio
import json
import logging
import os
import socket
import time
from typing import Any

import ovinterfaces as ovi
import uvicorn
from fastapi import FastAPI, HTTPException, Query, Response
from pydantic import BaseModel, Field

from .sim import FAULTS, MAX_SPEED, MIN_SPEED, FaultError, Simulator

log = logging.getLogger("ovsim")

STATUS_LOG_EVERY_S = 600       # one status line per 10 sat-minutes
RESOLVE_RETRY_REAL_S = 5.0     # how often to retry looking up a host


def tagged(packet: dict[str, Any], link: str) -> bytes:
    """Copy of a packet with "link" set (DESIGN.md §2 rule 4), compact JSON."""
    return json.dumps({**packet, "link": link}, separators=(",", ":")).encode()


class Resolver:
    """Keeps one hostname resolved in the background. Never blocks the clock on
    DNS; a container that starts later (or restarts with a new IP) is picked up."""

    def __init__(self, label: str, host: str, port: int) -> None:
        self.label, self.host, self.port = label, host, port
        self.addr: tuple[str, int] | None = None

    async def run(self) -> None:
        loop = asyncio.get_running_loop()
        warned = False
        while True:
            try:
                info = await loop.getaddrinfo(self.host, self.port, family=socket.AF_INET,
                                              type=socket.SOCK_DGRAM)
                addr = info[0][4]
                if addr != self.addr:
                    log.info("%s: %s -> %s:%d", self.label, self.host, *addr)
                self.addr = addr
                await asyncio.sleep(30.0)
            except OSError:
                if not warned:
                    log.warning("%s: host %r not found (yet); retrying quietly", self.label, self.host)
                    warned = True
                self.addr = None
                await asyncio.sleep(RESOLVE_RETRY_REAL_S)


class LockStep:
    """Lock-step co-simulation (DESIGN.md §8.1; owner decision, Phase 6).

    Free-running sim time (the original model) advanced whether or not the
    fsw got CPU time. A ~100 ms host stall then starved the fsw's low-priority
    tasks for many sat-seconds, and its watchdog (correctly, by its rules)
    restarted healthy tasks. In lock-step the clock sends SENSOR(t) and waits
    for the fsw's TELEMETRY(t), which is the LAST thing the fsw does each cycle
    (lowest-priority task), before stepping. Every sat-second is then fully
    processed exactly once; a host stall just stretches real time.

    If the fsw goes quiet (stopped, booting, a frozen task), each tick waits at
    most `timeout_s`; after `max_misses` timeouts in a row the clock free-runs
    until the fsw's telemetry comes back. The universe never stops for a dead fsw.
    """

    def __init__(self, enabled: bool, timeout_s: float, max_misses: int) -> None:
        self.enabled = enabled
        self.timeout_s = timeout_s
        self.max_misses = max_misses
        self.engaged = enabled      # currently waiting for the fsw?
        self.timeouts = 0           # total, for /state
        self._consecutive = 0
        self._awaiting: int | None = None
        self._event = asyncio.Event()

    def arm(self, sat_time: int) -> None:
        """Call BEFORE sending SENSOR(sat_time), so a fast reply can't be missed."""
        self._awaiting = sat_time
        self._event.clear()

    def on_telemetry(self, sat_time: float) -> None:
        if not self.enabled:
            return
        if not self.engaged:            # the fsw is back: lock on again
            self.engaged = True
            self._consecutive = 0
        if self._awaiting is not None and sat_time >= self._awaiting:
            self._event.set()

    async def wait(self) -> None:
        if not (self.enabled and self.engaged):
            return
        try:
            await asyncio.wait_for(self._event.wait(), self.timeout_s)
            self._consecutive = 0
        except asyncio.TimeoutError:
            self.timeouts += 1
            self._consecutive += 1
            if self._consecutive >= self.max_misses:
                self.engaged = False     # fsw gone: free-run until it speaks again
                log.info("lock-step: no fsw telemetry for %d ticks, free-running", self.max_misses)

    def status(self) -> dict:
        return {"enabled": self.enabled, "engaged": self.engaged, "timeouts": self.timeouts}


class FswLink(asyncio.DatagramProtocol):
    """UDP :5002. Receives fsw output; the same socket sends SENSOR and uplinked
    COMMANDs to the fsw, and the EGSE/radio copies to the ground.

    If OV_FSW_LOG is set, every valid fsw packet is also appended to that file
    as one JSON line with the simulator's truth at that moment (analysis aid:
    tools/analyze_fsw_log.py).
    """

    def __init__(self, sim: Simulator, fsw: Resolver, egse: Resolver, radio: Resolver,
                 lockstep: LockStep | None = None) -> None:
        self.sim = sim
        self.fsw, self.egse, self.radio = fsw, egse, radio
        self.lockstep = lockstep or LockStep(False, 0.0, 1)
        self.transport: asyncio.DatagramTransport | None = None
        self._bad_logged = 0
        path = os.environ.get("OV_FSW_LOG")
        if path:
            os.makedirs(os.path.dirname(path) or ".", exist_ok=True)
        # A big buffer, flushed by the clock every status line. Line buffering
        # (one write() per packet) is far too slow on a Docker Desktop bind mount.
        self._log_file = open(path, "a", encoding="utf-8", buffering=65536) if path else None
        if self._log_file:
            log.info("logging fsw packets to %s", path)

    def send(self, data: bytes, target: Resolver) -> None:
        if self.transport is not None and target.addr is not None:
            self.transport.sendto(data, target.addr)

    def flush_log(self) -> None:
        if self._log_file:
            self._log_file.flush()

    def _log_line(self, packet: dict) -> None:
        s = self.sim
        o = s.orbit.state(s.sat_time)
        line = {
            "rx_sat_time": s.sat_time,
            "truth": {"in_sunlight": o.in_sunlight, "battery_pct": round(s.battery.pct, 3),
                      "temp_c": round(s.thermal.temp_c, 3), "heater_on": s.actuators.heater_on},
            "pkt": packet,
        }
        self._log_file.write(json.dumps(line, separators=(",", ":")) + "\n")

    def connection_made(self, transport) -> None:
        self.transport = transport

    def datagram_received(self, data: bytes, addr) -> None:
        try:
            packet = ovi.decode(data)
        except ovi.PacketError as exc:
            self.sim.rx_rejected += 1
            if self._bad_logged < 20:  # don't flood the log if the fsw misbehaves
                self._bad_logged += 1
                log.warning("rejected packet from %s: %s", addr, exc)
            return
        over_radio = self.sim.handle_fsw_packet(packet, raw=data.decode())
        if packet["type"] == "TELEMETRY":
            self.lockstep.on_telemetry(packet["sat_time"])
        self.send(tagged(packet, "egse"), self.egse)       # lab test port: always
        if over_radio:
            self.send(tagged(packet, "radio"), self.radio)  # real radio: only in contact
        if self._log_file:
            self._log_line(packet)

    def error_received(self, exc: Exception) -> None:
        # ICMP "port unreachable" when a peer isn't listening yet: expected, ignore.
        log.debug("udp error: %s", exc)


class GroundLink(asyncio.DatagramProtocol):
    """UDP :6002. COMMANDs from the ground. Forwarded to the fsw only while the
    radio link is up (pass + fsw radio on + no comms_blackout); otherwise lost,
    like a real uplink."""

    def __init__(self, sim: Simulator, fsw_link: FswLink) -> None:
        self.sim = sim
        self.fsw_link = fsw_link

    def datagram_received(self, data: bytes, addr) -> None:
        try:
            packet = ovi.decode(data)
        except ovi.PacketError as exc:
            log.warning("uplink: rejected packet from %s: %s", addr, exc)
            return
        if packet["type"] != "COMMAND":
            log.warning("uplink: ignoring %s packet from %s", packet["type"], addr)
            return
        if self.sim.handle_uplink(packet, raw=data.decode()):
            self.fsw_link.send(data, self.fsw_link.fsw)  # unchanged bytes, as received


class Clock:
    """Drives satellite time: 1 tick = 1 sat-second = 1/speed real seconds."""

    def __init__(self, sim: Simulator, link: FswLink) -> None:
        self.sim = sim
        self.link = link
        self.generation = 0  # bumped on reset so an in-flight tick is discarded

    def on_reset(self) -> None:
        self.generation += 1

    async def run(self) -> None:
        loop = asyncio.get_running_loop()
        deadline = loop.time()
        while True:
            gen = self.generation
            tick_start = loop.time()
            self.link.lockstep.arm(self.sim.sat_time)
            self.link.send(ovi.encode(self.sim.sensor_packet()), self.link.fsw)
            await self.link.lockstep.wait()  # lock-step: the fsw has finished this sat-second

            # Pace to the speed factor (a MAXIMUM in lock-step). Absolute
            # deadlines, so timing errors don't accumulate; if we fall far
            # behind (a pause, a slow fsw), resync instead of sprinting.
            period = 1.0 / self.sim.speed_factor
            deadline += period
            delay = deadline - loop.time()
            if loop.time() - tick_start > 1.0:
                # Diagnostics: one tick took > 1 s real (blocked loop or a stalled fsw).
                log.warning("tick at t=%d took %.1f s real", self.sim.sat_time, loop.time() - tick_start)
            if delay < -1.0:
                # Behind schedule: normal in lock-step when the fsw sets a slower
                # pace than the speed factor. Resync instead of sprinting.
                deadline = loop.time()
            await asyncio.sleep(max(delay, 0.0))

            if gen != self.generation:   # reset happened while we slept
                deadline = loop.time()
                continue
            self.sim.step()
            if self.sim.sat_time % STATUS_LOG_EVERY_S == 0:
                self._log_status()
                self.link.flush_log()

    def _log_status(self) -> None:
        s = self.sim
        o = s.snapshot()["orbit"]
        tm = s.last_fsw_telemetry
        fsw = ("fsw: -" if tm is None else
               f"fsw: {tm['mode']} batt={tm['battery_pct']:.1f}% "
               f"T={tm['temp_trusted_c'] if tm['temp_trusted_c'] is None else round(tm['temp_trusted_c'], 1)}C "
               f"heater={'ON' if tm['heater_on'] else 'off'} faults={tm['active_faults'] or '-'}")
        log.info("t=%6d  truth: batt=%5.1f%% temp=%6.2fC %-6s pass=%-9s %s| %s",
                 s.sat_time, s.battery.pct, s.thermal.temp_c,
                 "SUN" if o["in_sunlight"] else "SHADOW",
                 ",".join(o["stations_in_view"]) or "-",
                 f"inject={list(s.faults)} " if s.faults else "", fsw)


# ---- HTTP API (DESIGN.md §6.8) -------------------------------------------------

class ResetRequest(BaseModel):
    seed: int = 42
    start_battery_pct: float | None = Field(default=None, ge=0.0, le=100.0)
    start_time: int = Field(default=0, ge=0, description="sat seconds after the epoch")


class SpeedRequest(BaseModel):
    factor: float = Field(ge=MIN_SPEED, le=MAX_SPEED)


class FaultRequest(BaseModel):
    fault: str = Field(description=f"one of: {', '.join(FAULTS)}")
    params: dict[str, Any] = Field(default_factory=dict)


def create_app(sim: Simulator, clock: Clock) -> FastAPI:
    app = FastAPI(title="OV-1 simulator control API", version="0.4.0")

    @app.middleware("http")
    async def log_slow_requests(request, call_next):
        # Diagnostics: everything shares one event loop, so a slow handler
        # stalls the clock too. Anything over 1 s is worth knowing about.
        t0 = time.perf_counter()
        response = await call_next(request)
        dt = time.perf_counter() - t0
        if dt > 1.0:
            log.warning("slow request %s %s took %.1f s", request.method, request.url.path, dt)
        return response

    @app.get("/health")
    async def health() -> dict:
        return {"status": "ok", "sat_time": sim.sat_time}

    @app.get("/state")
    async def state() -> dict:
        return {**sim.snapshot(), "lockstep": clock.link.lockstep.status()}

    @app.post("/scenario/reset")
    async def reset(req: ResetRequest) -> dict:
        try:
            sim.reset(req.seed, req.start_battery_pct, req.start_time)
        except (ValueError, RuntimeError) as exc:
            raise HTTPException(status_code=422, detail=str(exc)) from exc
        clock.on_reset()
        log.info("scenario reset: seed=%d start_time=%d start_battery=%s",
                 req.seed, req.start_time, req.start_battery_pct)
        return sim.snapshot()

    @app.post("/speed")
    async def speed(req: SpeedRequest) -> dict:
        sim.set_speed(req.factor)
        log.info("speed factor -> %g", req.factor)
        return {"speed_factor": sim.speed_factor}

    @app.post("/faults")
    async def inject(req: FaultRequest) -> dict:
        try:
            params = sim.inject_fault(req.fault, req.params)
        except FaultError as exc:
            raise HTTPException(status_code=422, detail=str(exc)) from exc
        log.info("FAULT INJECTED at t=%d: %s %s", sim.sat_time, req.fault, params)
        return {"fault": req.fault, "params": params, "sat_time": sim.sat_time}

    @app.delete("/faults/{fault}")
    async def clear(fault: str) -> dict:
        try:
            sim.clear_fault(fault)
        except FaultError as exc:
            raise HTTPException(status_code=404, detail=str(exc)) from exc
        log.info("FAULT CLEARED at t=%d: %s", sim.sat_time, fault)
        return {"cleared": fault, "sat_time": sim.sat_time}

    @app.get("/recording")
    async def recording(since_seq: int = Query(0, ge=0),
                        limit: int = Query(5000, ge=1, le=50000),
                        types: str = Query("", description="comma-separated packet types")) -> Response:
        wanted = {t for t in types.split(",") if t} or None
        return Response(sim.get_recording_json(since_seq, limit, wanted), media_type="application/json")

    return app


async def serve(sim: Simulator) -> None:
    net = sim.cfg.network
    loop = asyncio.get_running_loop()
    fsw = Resolver("fsw", net.fsw_host, net.fsw_sensor_port)
    egse = Resolver("ground EGSE", net.ground_host, net.egse_port)
    radio = Resolver("ground radio", net.ground_host, net.downlink_port)

    ls = sim.cfg.lockstep
    lockstep = LockStep(ls.enabled, ls.timeout_s, ls.max_misses)
    link = FswLink(sim, fsw, egse, radio, lockstep)
    await loop.create_datagram_endpoint(lambda: link, local_addr=("0.0.0.0", net.sim_rx_port))
    await loop.create_datagram_endpoint(lambda: GroundLink(sim, link),
                                        local_addr=("0.0.0.0", net.uplink_port))
    clock = Clock(sim, link)

    config = uvicorn.Config(create_app(sim, clock), host="0.0.0.0", port=net.http_port,
                            log_level="warning")
    server = uvicorn.Server(config)
    log.info("HTTP API :%d | fsw rx udp :%d | ground uplink udp :%d | to ground %s:%d (radio), :%d (egse)",
             net.http_port, net.sim_rx_port, net.uplink_port, net.ground_host,
             net.downlink_port, net.egse_port)
    log.info("time: %s (max speed %gx)", "lock-step with the fsw" if ls.enabled else "free-running",
             sim.speed_factor)
    await asyncio.gather(server.serve(), clock.run(), fsw.run(), egse.run(), radio.run())
