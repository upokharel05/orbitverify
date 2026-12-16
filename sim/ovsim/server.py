"""Simulator runtime: clock, UDP link to the flight software, HTTP control API.

Everything runs in ONE asyncio event loop (one thread):
  * the clock task: send SENSOR, sleep 1/speed, step truth by 1 sat-second
  * the UDP protocol: receives fsw packets on port 5002
  * the FastAPI app (served by uvicorn on 8100): /health /state /scenario/reset /speed

All handlers are `async def`, so they run on that same loop, never in a
thread pool. That means no locks: a reset can only happen *between* ticks,
never in the middle of one.
"""

from __future__ import annotations

import asyncio
import json
import logging
import os
import socket

import ovinterfaces as ovi
import uvicorn
from fastapi import FastAPI, HTTPException
from pydantic import BaseModel, Field

from .sim import MAX_SPEED, MIN_SPEED, Simulator

log = logging.getLogger("ovsim")

STATUS_LOG_EVERY_S = 600       # one status line per 10 sat-minutes
RESOLVE_RETRY_REAL_S = 5.0     # how often to retry looking up the fsw host


class FswLink(asyncio.DatagramProtocol):
    """UDP socket bound to 5002: receives fsw output, also sends SENSOR to the fsw.

    If OV_FSW_LOG is set, every valid fsw packet is appended to that file as one
    JSON line, together with the simulator's truth at the moment it arrived
    (dev/analysis aid; the test-facing /recording API comes in Phase 4).
    """

    def __init__(self, sim: Simulator) -> None:
        self.sim = sim
        self.transport: asyncio.DatagramTransport | None = None
        self._bad_logged = 0
        path = os.environ.get("OV_FSW_LOG")
        if path:
            os.makedirs(os.path.dirname(path) or ".", exist_ok=True)
        # A big buffer, flushed by the clock every status line. Line buffering
        # (one write() per packet) is far too slow on a Docker Desktop bind
        # mount: it dropped the sim from 575x to ~430x.
        self._log_file = open(path, "a", encoding="utf-8", buffering=65536) if path else None
        if self._log_file:
            log.info("logging fsw packets to %s", path)

    def flush_log(self) -> None:
        if self._log_file:
            self._log_file.flush()

    def _record(self, packet: dict) -> None:
        s = self.sim
        o = s.orbit.state(s.sat_time)
        line = {
            "rx_sat_time": s.sat_time,
            "truth": {
                "in_sunlight": o.in_sunlight,
                "battery_pct": round(s.battery.pct, 3),
                "temp_c": round(s.thermal.temp_c, 3),
                "heater_on": s.actuators.heater_on,
            },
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
        self.sim.handle_fsw_packet(packet)
        if self._log_file:
            self._record(packet)

    def error_received(self, exc: Exception) -> None:
        # ICMP "port unreachable" when the fsw isn't listening yet: expected, ignore.
        log.debug("udp error: %s", exc)


class Clock:
    """Drives satellite time: 1 tick = 1 sat-second = 1/speed real seconds."""

    def __init__(self, sim: Simulator, link: FswLink, fsw_host: str, fsw_port: int) -> None:
        self.sim = sim
        self.link = link
        self.fsw_host = fsw_host
        self.fsw_port = fsw_port
        self.fsw_addr: tuple[str, int] | None = None
        self.generation = 0  # bumped on reset so an in-flight tick is discarded

    def on_reset(self) -> None:
        self.generation += 1

    async def resolve_fsw(self) -> None:
        """Look up the fsw container's address once, and again whenever it fails
        (the container may start after us). Never block the clock on DNS."""
        loop = asyncio.get_running_loop()
        warned = False
        while True:
            try:
                info = await loop.getaddrinfo(self.fsw_host, self.fsw_port,
                                              family=socket.AF_INET, type=socket.SOCK_DGRAM)
                addr = info[0][4]
                if addr != self.fsw_addr:
                    log.info("sending SENSOR to %s (%s:%d)", self.fsw_host, *addr)
                self.fsw_addr = addr
                await asyncio.sleep(30.0)  # re-check: a restarted container may get a new IP
            except OSError:
                if not warned:
                    log.warning("fsw host %r not found yet; time keeps running, retrying",
                                self.fsw_host)
                    warned = True
                await asyncio.sleep(RESOLVE_RETRY_REAL_S)

    async def run(self) -> None:
        loop = asyncio.get_running_loop()
        deadline = loop.time()
        while True:
            gen = self.generation
            packet = self.sim.sensor_packet()
            if self.fsw_addr is not None and self.link.transport is not None:
                self.link.transport.sendto(ovi.encode(packet), self.fsw_addr)

            # Fixed-rate schedule: aim at absolute deadlines so timing errors
            # don't accumulate. If we fall far behind (e.g. a pause), resync
            # instead of sprinting to catch up.
            deadline += 1.0 / self.sim.speed_factor
            delay = deadline - loop.time()
            if delay < -1.0:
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
               f"heater={'ON' if tm['heater_on'] else 'off'}")
        log.info("t=%6d  truth: batt=%5.1f%% temp=%6.2fC %-6s pass=%-9s | %s",
                 s.sat_time, s.battery.pct, s.thermal.temp_c,
                 "SUN" if o["in_sunlight"] else "SHADOW",
                 ",".join(o["stations_in_view"]) or "-", fsw)


# ---- HTTP API (DESIGN.md §6.8) -------------------------------------------------

class ResetRequest(BaseModel):
    seed: int = 42
    start_battery_pct: float | None = Field(default=None, ge=0.0, le=100.0)
    start_time: int = Field(default=0, ge=0, description="sat seconds after the epoch")


class SpeedRequest(BaseModel):
    factor: float = Field(ge=MIN_SPEED, le=MAX_SPEED)


def create_app(sim: Simulator, clock: Clock) -> FastAPI:
    app = FastAPI(title="OV-1 simulator control API", version="0.2.0")

    @app.get("/health")
    async def health() -> dict:
        return {"status": "ok", "sat_time": sim.sat_time}

    @app.get("/state")
    async def state() -> dict:
        return sim.snapshot()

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

    return app


async def serve(sim: Simulator) -> None:
    net = sim.cfg.network
    loop = asyncio.get_running_loop()
    link = FswLink(sim)
    await loop.create_datagram_endpoint(lambda: link, local_addr=("0.0.0.0", net.sim_rx_port))
    clock = Clock(sim, link, net.fsw_host, net.fsw_sensor_port)

    config = uvicorn.Config(create_app(sim, clock), host="0.0.0.0", port=net.http_port,
                            log_level="warning")
    server = uvicorn.Server(config)
    log.info("HTTP control API on :%d, receiving fsw packets on udp :%d",
             net.http_port, net.sim_rx_port)
    await asyncio.gather(server.serve(), clock.run(), clock.resolve_fsw())
