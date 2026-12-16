"""Entry point: python -m ovsim [--config sim/config.yaml]"""

from __future__ import annotations

import argparse
import asyncio
import logging
import time

from .config import load_config
from .orbit import OrbitModel
from .server import serve
from .sim import Simulator


def main() -> None:
    ap = argparse.ArgumentParser(description="OV-1 environment simulator")
    ap.add_argument("--config", default="sim/config.yaml")
    args = ap.parse_args()

    logging.basicConfig(level=logging.INFO, format="[sim] %(message)s")
    log = logging.getLogger("ovsim")

    cfg = load_config(args.config)
    t0 = time.perf_counter()
    orbit = OrbitModel(cfg)
    orbit.ensure_cached(0)
    log.info("orbit: period %.2f min; %g h cache built in %.1f s; %d passes in cache (%s)",
             orbit.period_min, cfg.cache_hours, time.perf_counter() - t0, len(orbit.passes),
             ", ".join(gs.name for gs in cfg.ground_stations))

    sim = Simulator(cfg, orbit)
    log.info("scenario: seed=%d speed=%gx battery=%.0f%% epoch=%s",
             sim.seed, sim.speed_factor, sim.battery.pct, cfg.epoch.isoformat())
    try:
        asyncio.run(serve(sim))
    except KeyboardInterrupt:
        pass


if __name__ == "__main__":
    main()
