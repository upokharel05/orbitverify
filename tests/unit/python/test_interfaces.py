"""Unit tests for the Python packet helper (interfaces/ovinterfaces)."""

from __future__ import annotations

import json
from pathlib import Path

import pytest

import ovinterfaces as ovi
from ovinterfaces import PacketError

FIXTURES = Path(__file__).resolve().parent.parent / "fixtures"


def nominal_sensor(**overrides):
    fields = dict(battery_pct=80.0, solar_current_a=0.8, temp1_c=20.0, temp2_c=20.1,
                  in_sunlight=True, ground_in_view=False, speed_factor=60.0)
    fields.update(overrides)
    return ovi.sensor(1, 10.0, **fields)


def test_sensor_builder_round_trip():
    pkt = nominal_sensor(over_target="Sahara")
    assert ovi.decode(ovi.encode(pkt)) == pkt


def test_command_builder_defaults_args_to_empty_object():
    pkt = ovi.command(3, 99.5, cmd_seq=1, name="NOOP")
    assert pkt["args"] == {} and pkt["apid"] == ovi.APID_GROUND


def test_encode_is_compact():
    data = ovi.encode(ovi.command(0, 0, cmd_seq=0, name="NOOP"))
    assert b" " not in data


@pytest.mark.parametrize("field,value", [
    ("battery_pct", "80"),        # wrong type
    ("in_sunlight", 1),           # int is not bool
    ("over_target", ""),          # empty name
    ("speed_factor", 0),
])
def test_bad_sensor_fields_rejected(field, value):
    with pytest.raises(PacketError):
        nominal_sensor(**{field: value})


def test_header_rules():
    with pytest.raises(PacketError):
        ovi.build("SENSOR", ovi.APID_FSW, 0, 0.0)            # wrong apid for SENSOR
    with pytest.raises(PacketError):
        ovi.command(16384, 0.0, cmd_seq=1, name="NOOP")      # seq is 14-bit
    with pytest.raises(PacketError):
        ovi.command(0, -1.0, cmd_seq=1, name="NOOP")         # negative sat_time
    with pytest.raises(PacketError):
        ovi.validate({"type": "BOGUS"})
    with pytest.raises(PacketError):
        ovi.validate(["not", "an", "object"])


def test_extra_fields_rejected_but_link_allowed():
    pkt = ovi.command(0, 0.0, cmd_seq=1, name="NOOP")
    ovi.validate({**pkt, "link": "radio"})
    with pytest.raises(PacketError):
        ovi.validate({**pkt, "link": "carrier-pigeon"})
    with pytest.raises(PacketError):
        ovi.validate({**pkt, "extra": 1})


def test_ack_rejected_needs_reason():
    ack = {"type": "COMMAND_ACK", "apid": 100, "seq": 0, "sat_time": 1.0,
           "cmd_seq": 4, "status": "REJECTED"}
    with pytest.raises(PacketError):
        ovi.validate(ack)
    ovi.validate({**ack, "reason": "DUPLICATE_SEQ"})
    ovi.validate({**ack, "status": "ACCEPTED"})


def test_size_limit_and_nan():
    huge = ovi.build("EVENT", ovi.APID_FSW, 0, 0.0, event_id="X", severity="INFO",
                     message="m", data={f"k{i}": "v" * 20 for i in range(100)})
    with pytest.raises(PacketError, match="max is 2048"):
        ovi.encode(huge)
    with pytest.raises(PacketError):
        ovi.decode(b"x" * 3000)
    with pytest.raises(PacketError):
        ovi.decode(b'{"type":"SENSOR","battery_pct":NaN}')
    with pytest.raises(PacketError):
        ovi.decode(b"{not json")


def test_seq_counter_wraps_at_16383():
    c = ovi.SeqCounter(start=16382)
    assert [c.next(), c.next(), c.next()] == [16382, 16383, 0]
    with pytest.raises(ValueError):
        ovi.SeqCounter(start=16384)


def test_enums_loaded_from_schema():
    assert len(ovi.FAULT_IDS) == 10 and "F_TASK_FROZEN" in ovi.FAULT_IDS
    assert len(ovi.TASK_NAMES) == 11 and "TcsTask" in ovi.TASK_NAMES


@pytest.mark.parametrize("path", sorted(FIXTURES.glob("*.json")), ids=lambda p: p.name)
def test_fixtures_are_valid(path):
    # The C++ decoder tests use these files, so they must be valid packets.
    ovi.decode(path.read_bytes())


def test_every_schema_is_valid_json_schema():
    from jsonschema import Draft202012Validator
    for path in ovi.schema_dir().glob("*.schema.json"):
        Draft202012Validator.check_schema(json.loads(path.read_text()))


def test_fast_and_reference_validators_agree():
    # validate() trusts jsonschema-rs for speed; the Python jsonschema library is
    # the reference implementation. They must give the same verdict on every
    # kind of mistake the schemas are meant to catch.
    tlm = {"type": "TELEMETRY", "apid": 100, "seq": 1, "sat_time": 2.0, "mode": "NORMAL",
           "battery_pct": 80.0, "temp1_c": 20.0, "temp2_c": 20.0, "temp1_ok": True,
           "temp2_ok": True, "temp_trusted_c": None, "heater_on": False, "camera_on": False,
           "radio_on": True, "pointing": "SUN", "images_stored": 0, "storage_used_mb": 0.0,
           "active_faults": ["F_BATT_LOW"], "fault_counters": {"F_BATT_LOW": 1},
           "task_health": {"TcsTask": "OK"}, "last_cmd_seq": None, "contact_age_s": 5.0}
    ack = {"type": "COMMAND_ACK", "apid": 100, "seq": 0, "sat_time": 1.0, "cmd_seq": 4,
           "status": "REJECTED", "reason": "DUPLICATE_SEQ"}
    cases = [
        tlm, {**tlm, "link": "egse"}, {**tlm, "extra": 1}, {**tlm, "mode": "NAP"},
        {**tlm, "apid": 1}, {k: v for k, v in tlm.items() if k != "seq"},
        {**tlm, "task_health": {"TcsTask": "RESTART"}}, {**tlm, "active_faults": ["F_X"]},
        {**tlm, "active_faults": ["F_BATT_LOW", "F_BATT_LOW"]}, {**tlm, "seq": 16384},
        {**tlm, "images_stored": 1.5}, {**tlm, "temp1_ok": 1},
        ack, {k: v for k, v in ack.items() if k != "reason"}, {**ack, "status": "ACCEPTED"},
        {**ack, "reason": "lower_case"},
    ]
    fast = ovi._fast_validators()
    ref = ovi._validators()
    for pkt in cases:
        f = fast[pkt["type"]].is_valid(pkt)
        r = not list(ref[pkt["type"]].iter_errors(pkt))
        assert f == r, f"validators disagree on {pkt}"
