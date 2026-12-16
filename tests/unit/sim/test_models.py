"""Power, thermal and storage truth models (DESIGN.md §3)."""

import random

import pytest

from ovsim.models import ActuatorState, Battery, StorageModel, ThermalModel


def test_battery_energy_bookkeeping(cfg):
    b = Battery(cfg.power, 50.0)
    assert b.energy_wh == pytest.approx(20.0)
    act = ActuatorState(radio_on=True)                      # FC 1 + ADCS 1 + radio idle 0.5
    b.step(3600.0, in_sunlight=True, act=act)                # +7.0 - 2.5 = +4.5 W for 1 h
    assert b.energy_wh == pytest.approx(24.5)
    assert b.solar_current_a == pytest.approx(7.0 / 8.0)
    b.step(3600.0, in_sunlight=False, act=act)               # -2.5 W for 1 h
    assert b.energy_wh == pytest.approx(22.0)


def test_battery_loads_and_pointing(cfg):
    b = Battery(cfg.power, 50.0)
    everything = ActuatorState(heater_on=True, camera_on=True, radio_on=True, radio_tx=True)
    assert b.load(everything) == pytest.approx(1 + 1 + 4 + 5 + 3)  # tx replaces idle
    assert b.load(ActuatorState(radio_on=False)) == pytest.approx(2.0)
    assert b.generation(True, "TARGET") == 3.0
    assert b.generation(False, "SUN") == 0.0


def test_battery_clamped(cfg):
    b = Battery(cfg.power, 99.9)
    b.step(36000, True, ActuatorState())
    assert b.pct == 100.0
    b.step(360000, False, ActuatorState(camera_on=True))
    assert b.pct == 0.0


def test_thermal_equilibria_match_design(cfg):
    t = ThermalModel(cfg.thermal)
    assert t.equilibrium_c(in_sunlight=True, heater_on=False) == pytest.approx(25.0, abs=0.1)
    assert t.equilibrium_c(in_sunlight=False, heater_on=False) == pytest.approx(-35.0, abs=0.1)
    assert t.equilibrium_c(in_sunlight=False, heater_on=True) == pytest.approx(15.0, abs=0.1)


def run_orbits(cfg, orbit, thermostat: bool, hours: int = 12):
    """Fly the real sunlit/eclipse sequence; return temps of the last 2 orbits."""
    t = ThermalModel(cfg.thermal)
    heater = False
    temps = []
    for s in range(hours * 3600):
        if thermostat:           # stand-in for the fsw rule: on < 0 C, off > 5 C
            heater = True if t.temp_c < 0.0 else (False if t.temp_c > 5.0 else heater)
        t.step(1.0, orbit.state(s).in_sunlight, heater)
        temps.append(t.temp_c)
    last = int(2 * orbit.period_min * 60)
    return temps[-last:]


def test_eclipse_without_heater_reaches_about_minus_15(cfg, orbit):
    temps = run_orbits(cfg, orbit, thermostat=False)
    assert -18.0 < min(temps) < -12.0
    assert max(temps) < 25.0  # approaches, never exceeds, the sunlight equilibrium


def test_heater_keeps_temperature_above_zero(cfg, orbit):
    temps = run_orbits(cfg, orbit, thermostat=True)
    assert min(temps) > -0.1   # one 1 s step of undershoot at most


def test_storage_images_and_downlink(cfg):
    st = StorageModel(cfg.storage)
    rng = random.Random(1)
    imgs = [st.take_image(t, "Sahara", rng) for t in range(5)]
    assert all(8.0 <= i.size_mb <= 15.0 for i in imgs)
    used = st.used_mb
    st.downlink(1.0)                                  # 2 MB from the oldest image
    assert st.used_mb == pytest.approx(used - 2.0)
    st.downlink(1000.0)
    assert st.images == [] and st.downlinked_mb == pytest.approx(used)


def test_storage_full_refuses_never_overwrites(cfg):
    st = StorageModel(cfg.storage)
    rng = random.Random(2)
    while st.take_image(0, None, rng) is not None:
        pass
    n, used = len(st.images), st.used_mb
    assert used <= 512.0 and st.refused == 1
    assert st.take_image(1, None, rng) is None
    assert len(st.images) == n and st.used_mb == used
