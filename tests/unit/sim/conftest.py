"""Shared fixtures for simulator unit tests (run inside the sim test image, cwd=/app)."""

import pytest

from ovsim.config import load_config
from ovsim.orbit import OrbitModel
from ovsim.sim import Simulator


@pytest.fixture(scope="session")
def cfg():
    return load_config("sim/config.yaml")


@pytest.fixture(scope="session")
def orbit(cfg):
    o = OrbitModel(cfg)  # builds the 48 h cache once (~1 s) for the whole session
    o.ensure_cached(0)
    return o


@pytest.fixture
def sim(cfg, orbit):
    return Simulator(cfg, orbit)
