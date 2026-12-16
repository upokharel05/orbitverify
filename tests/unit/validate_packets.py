"""Validate every *.json packet in a folder against interfaces/*.schema.json.

Run by ctest after the C++ unit tests, which write each packet they encode to
<build>/encoded/. This is the Phase 1 "done when": every C++-encoded packet
validates against its schema.

    python validate_packets.py DIR [--require-types ACTUATOR,TELEMETRY,...]

--require-types makes the check fail if a type has no files at all, so an
empty folder (e.g. tests didn't run) can't pass by accident.
"""

from __future__ import annotations

import argparse
import sys
from collections import Counter
from pathlib import Path

from ovinterfaces import PacketError, decode


def main() -> int:
    ap = argparse.ArgumentParser(description=__doc__.splitlines()[0])
    ap.add_argument("folder", type=Path)
    ap.add_argument("--require-types", default="",
                    help="comma-separated packet types that must each appear at least once")
    args = ap.parse_args()

    files = sorted(args.folder.glob("*.json"))
    failures = 0
    seen: Counter[str] = Counter()

    for path in files:
        try:
            packet = decode(path.read_bytes())  # size check + JSON parse + schema
        except PacketError as exc:
            failures += 1
            print(f"FAIL {path.name}: {exc}")
            continue
        seen[packet["type"]] += 1
        print(f"ok   {path.name:<40} {packet['type']:<12} {path.stat().st_size:>5} bytes")

    required = [t for t in args.require_types.split(",") if t]
    missing = [t for t in required if seen[t] == 0]
    for t in missing:
        print(f"FAIL no {t} packets found in {args.folder}")

    print(f"\n{len(files) - failures}/{len(files)} packets valid; by type: {dict(seen)}")
    return 1 if failures or missing or not files else 0


if __name__ == "__main__":
    sys.exit(main())
