"""HTTP control API (DESIGN.md §6.8), in-process (no network)."""

import pytest
from fastapi.testclient import TestClient

from ovsim.server import Clock, FswLink, create_app


@pytest.fixture
def client(sim):
    clock = Clock(sim, FswLink(sim), "fsw", 5001)
    return TestClient(create_app(sim, clock)), sim, clock


def test_health_and_state(client):
    c, sim, _ = client
    assert c.get("/health").json()["status"] == "ok"
    s = c.get("/state").json()
    for key in ("sat_time", "battery", "thermal", "orbit", "storage", "speed_factor"):
        assert key in s


def test_reset(client):
    c, sim, clock = client
    sim.step()
    gen = clock.generation
    r = c.post("/scenario/reset", json={"seed": 9, "start_battery_pct": 25, "start_time": 3600})
    assert r.status_code == 200
    body = r.json()
    assert body["sat_time"] == 3600 and body["seed"] == 9
    assert body["battery"]["pct"] == pytest.approx(25.0)
    assert clock.generation == gen + 1     # in-flight tick will be discarded


@pytest.mark.parametrize("body", [{"start_battery_pct": 101}, {"start_time": -5}, {"seed": "x"}])
def test_reset_rejects_bad_input(client, body):
    c, _, _ = client
    assert c.post("/scenario/reset", json=body).status_code == 422


def test_speed(client):
    c, sim, _ = client
    assert c.post("/speed", json={"factor": 600}).json() == {"speed_factor": 600.0}
    assert c.post("/speed", json={"factor": 0}).status_code == 422
    assert c.post("/speed", json={"factor": 1000}).status_code == 422
    assert sim.speed_factor == 600.0
