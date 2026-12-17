"""REQ-PAY-001: image only over a target with battery > 50 %, temps within
limits and free storage. Images are checked from simulator TRUTH (each image
records the target it was really taken over)."""

from ovtest import requirement, samples_between


def longest_overflight(orbit_events):
    return max(orbit_events["targets"], key=lambda w: w["end"] - w["start"])


@requirement("REQ-PAY-001")
def test_images_taken_only_over_the_target_with_conditions_met(sat, orbit_events):
    w = longest_overflight(orbit_events)
    sat.boot(start_time=w["start"] - 600)
    sat.wait_sat_time(w["end"] + 60)
    st = sat.state()

    images = st["storage"]["recent_images"]
    assert len(images) >= 2, f"expected images over {w['target']}, got {images}"
    for img in images:
        assert img["target"] == w["target"]
        assert w["start"] <= img["sat_time"] <= w["end"]

    imaging = [e for e in sat.mode_changes() if e["data"]["to"] == "IMAGING"]
    assert len(imaging) == 1 and w["start"] <= imaging[0]["sat_time"] <= w["start"] + 3
    left = [e for e in sat.mode_changes() if e["data"]["from"] == "IMAGING"]
    assert left and left[0]["sat_time"] <= w["end"] + 3

    # While the camera was on, every imaging condition held.
    on = [p for p in sat.telemetry() if p["camera_on"]]
    assert on
    for p in on:
        assert w["start"] <= p["sat_time"] <= w["end"] + 2
        assert p["battery_pct"] > 50.0
        assert p["temp_trusted_c"] is not None and -10.0 <= p["temp_trusted_c"] <= 45.0
        assert not p["active_faults"]

    # And outside the window: no take_image at all.
    shots = [a for a in sat.packets("ACTUATOR") if a["take_image"]]
    assert shots and all(w["start"] <= a["sat_time"] <= w["end"] for a in shots)


@requirement("REQ-PAY-001")
def test_no_images_with_battery_at_or_below_50_percent(sat, orbit_events):
    # Negative: the same overflight with the battery at 45 %.
    w = longest_overflight(orbit_events)
    sat.boot(start_time=w["start"] - 600, start_battery_pct=45)
    sat.wait_sat_time(w["end"] + 60)
    assert sat.state()["storage"]["taken_total"] == 0
    assert not [e for e in sat.mode_changes() if e["data"]["to"] == "IMAGING"]
    over = samples_between(sat.telemetry(), w["start"], w["end"])
    assert over and all(not p["camera_on"] for p in over)
