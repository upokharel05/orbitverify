"""ovinterfaces: build, encode, decode and validate OV-1 packets (DESIGN.md §6).

Shared by the simulator, the ground segment and the tests, so every Python
component speaks the same packet format. The JSON schemas in
``interfaces/*.schema.json`` are the source of truth; this module only adds
what a schema can't express (the 2048-byte size limit, NaN rejection, the
sequence counter).

Usage::

    from ovinterfaces import command, encode, decode, SeqCounter, APID_GROUND

    seq = SeqCounter()
    pkt = command(seq.next(), sat_time=120.0, cmd_seq=1, name="NOOP")
    data = encode(pkt)        # compact JSON bytes, validated, size-checked
    back = decode(data)       # dict, validated

Schemas are found next to this package (``interfaces/``). Set ``OV_SCHEMA_DIR``
to override, e.g. if the package is installed somewhere else.
"""

from __future__ import annotations

import json
import os
from functools import lru_cache
from pathlib import Path
from typing import Any

import jsonschema_rs
from jsonschema import Draft202012Validator
from referencing import Registry, Resource

__all__ = [
    "MAX_PACKET_BYTES", "SEQ_MODULO", "APID_SIM", "APID_FSW", "APID_GROUND",
    "PACKET_TYPES", "COMMAND_NAMES", "FAULT_IDS", "TASK_NAMES",
    "PacketError", "SeqCounter",
    "build", "sensor", "command", "validate", "encode", "decode", "schema_dir",
]

MAX_PACKET_BYTES = 2048   # DESIGN.md §6.1
SEQ_MODULO = 16384        # 14-bit counter: 0..16383, then wraps to 0

APID_SIM = 1
APID_FSW = 100
APID_GROUND = 200

_SCHEMA_FILES = {
    "SENSOR": "sensor.schema.json",
    "ACTUATOR": "actuator.schema.json",
    "TELEMETRY": "telemetry.schema.json",
    "EVENT": "event.schema.json",
    "COMMAND": "command.schema.json",
    "COMMAND_ACK": "command_ack.schema.json",
}
PACKET_TYPES = tuple(_SCHEMA_FILES)

# v1 command set (DESIGN.md §6.6). The schema allows any name on purpose so the
# fsw can be tested with unknown commands; this list is for convenience.
COMMAND_NAMES = ("NOOP", "ENTER_SAFE", "RESUME_NORMAL", "RESET_FAULTS", "REQUEST_DOWNLINK")


class PacketError(ValueError):
    """A packet is malformed, violates its schema, or is too large."""


def schema_dir() -> Path:
    env = os.environ.get("OV_SCHEMA_DIR")
    return Path(env) if env else Path(__file__).resolve().parent.parent


@lru_cache(maxsize=1)
def _schemas() -> dict[str, dict]:
    """Load every *.schema.json once, keyed by file name."""
    out = {}
    for path in sorted(schema_dir().glob("*.schema.json")):
        out[path.name] = json.loads(path.read_text(encoding="utf-8"))
    if "header.schema.json" not in out:
        raise PacketError(f"schemas not found in {schema_dir()} (set OV_SCHEMA_DIR)")
    return out


@lru_cache(maxsize=1)
def _validators() -> dict[str, Draft202012Validator]:
    schemas = _schemas()
    # The registry lets "$ref": "header.schema.json" resolve locally, by $id,
    # instead of trying to fetch a URL.
    registry = Registry().with_resources(
        (s["$id"], Resource.from_contents(s)) for s in schemas.values()
    )
    return {
        ptype: Draft202012Validator(schemas[fname], registry=registry)
        for ptype, fname in _SCHEMA_FILES.items()
    }


@lru_cache(maxsize=1)
def _fast_validators() -> dict[str, Any]:
    """Same schemas, compiled by jsonschema-rs (Rust): ~300x faster.

    Why two validators: at 600x the simulator handles ~1800 packets per real
    second, and the pure-Python validator needs ~2 ms for one TELEMETRY packet.
    The Rust one answers "valid?" in microseconds. The Python one is only used
    to explain WHY a packet is invalid (better messages). A unit test checks
    the two always agree.
    """
    schemas = _schemas()
    registry = jsonschema_rs.Registry([(s["$id"], s) for s in schemas.values()])
    return {
        ptype: jsonschema_rs.validator_for(schemas[fname], registry=registry)
        for ptype, fname in _SCHEMA_FILES.items()
    }


def _enum_from_telemetry(def_name: str) -> tuple[str, ...]:
    return tuple(_schemas()["telemetry.schema.json"]["$defs"][def_name]["enum"])


# Read from the schema so there is exactly one list of fault IDs / task names.
FAULT_IDS = _enum_from_telemetry("fault_id")
TASK_NAMES = _enum_from_telemetry("task_name")


class SeqCounter:
    """Per-source packet counter that wraps at 16383 like the fsw's."""

    def __init__(self, start: int = 0) -> None:
        if not 0 <= start < SEQ_MODULO:
            raise ValueError("start must be in 0..16383")
        self._next = start

    def next(self) -> int:
        value = self._next
        self._next = (self._next + 1) % SEQ_MODULO
        return value


def validate(packet: Any) -> None:
    """Raise PacketError if ``packet`` (a dict) doesn't match its schema."""
    if not isinstance(packet, dict):
        raise PacketError("packet must be a JSON object")
    ptype = packet.get("type")
    fast = _fast_validators().get(ptype) if isinstance(ptype, str) else None
    if fast is None:
        raise PacketError(f"unknown packet type: {ptype!r}")
    if fast.is_valid(packet):
        return  # the common case: microseconds
    # Invalid: ask the Python validator for a readable explanation.
    validator = _validators()[ptype]
    errors = sorted(validator.iter_errors(packet), key=lambda e: list(e.absolute_path))
    if not errors:
        # The two validators disagree: fail safe, and say so loudly.
        raise PacketError(f"invalid {ptype} packet (rejected by jsonschema-rs only)")
    details = "; ".join(
        f"{'/'.join(str(p) for p in e.absolute_path) or '<root>'}: {e.message}"
        for e in errors
    )
    raise PacketError(f"invalid {ptype} packet: {details}")


def _reject_constant(name: str) -> None:
    # Python's json accepts NaN/Infinity, but they aren't valid JSON and the
    # fsw parser would reject them.
    raise PacketError(f"non-standard JSON constant: {name}")


def encode(packet: dict) -> bytes:
    """Validate and serialize a packet to compact UTF-8 JSON (<= 2048 bytes)."""
    validate(packet)
    try:
        data = json.dumps(packet, separators=(",", ":"), allow_nan=False).encode("utf-8")
    except ValueError as exc:  # NaN / Infinity
        raise PacketError(str(exc)) from exc
    if len(data) > MAX_PACKET_BYTES:
        raise PacketError(f"packet is {len(data)} bytes, max is {MAX_PACKET_BYTES}")
    return data


def decode(data: bytes | str) -> dict:
    """Parse and validate one packet received from the wire."""
    raw = data.encode("utf-8") if isinstance(data, str) else data
    if len(raw) > MAX_PACKET_BYTES:
        raise PacketError(f"packet is {len(raw)} bytes, max is {MAX_PACKET_BYTES}")
    try:
        packet = json.loads(raw, parse_constant=_reject_constant)
    except (json.JSONDecodeError, UnicodeDecodeError) as exc:
        raise PacketError(f"not valid JSON: {exc}") from exc
    validate(packet)
    return packet


def build(ptype: str, apid: int, seq: int, sat_time: float, **fields: Any) -> dict:
    """Build any packet: common header + type-specific fields. Validated."""
    packet = {"type": ptype, "apid": apid, "seq": seq, "sat_time": sat_time, **fields}
    validate(packet)
    return packet


def sensor(seq: int, sat_time: float, *, battery_pct: float, solar_current_a: float,
           temp1_c: float, temp2_c: float, in_sunlight: bool, ground_in_view: bool,
           speed_factor: float, over_target: str | None = None) -> dict:
    """SENSOR packet (sim -> fsw), DESIGN.md §6.2."""
    return build("SENSOR", APID_SIM, seq, sat_time,
                 battery_pct=battery_pct, solar_current_a=solar_current_a,
                 temp1_c=temp1_c, temp2_c=temp2_c, in_sunlight=in_sunlight,
                 ground_in_view=ground_in_view, over_target=over_target,
                 speed_factor=speed_factor)


def command(seq: int, sat_time: float, *, cmd_seq: int, name: str,
            args: dict | None = None) -> dict:
    """COMMAND packet (ground -> sim -> fsw), DESIGN.md §6.6."""
    return build("COMMAND", APID_GROUND, seq, sat_time,
                 cmd_seq=cmd_seq, name=name, args=args if args is not None else {})
