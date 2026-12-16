"""Dev tool: listen on a UDP port, validate and print OV-1 packets.

    python -m ovsim.listen 5001 [--count 5]

Used in Phase 2 to prove SENSOR packets reach the fsw port before the flight
software can receive them (Phase 3): run it inside the fsw container's network
namespace, e.g.
    docker run --rm --network container:orbitverify-fsw-1 orbitverify-sim \
        python -m ovsim.listen 5001 --count 5
"""

from __future__ import annotations

import argparse
import socket

import ovinterfaces as ovi


def main() -> None:
    ap = argparse.ArgumentParser(description=__doc__.splitlines()[0])
    ap.add_argument("port", type=int)
    ap.add_argument("--count", type=int, default=0, help="stop after N packets (0 = forever)")
    args = ap.parse_args()

    sock = socket.socket(socket.AF_INET, socket.SOCK_DGRAM)
    sock.bind(("0.0.0.0", args.port))
    print(f"listening on udp :{args.port}", flush=True)
    n = 0
    while args.count == 0 or n < args.count:
        data, addr = sock.recvfrom(ovi.MAX_PACKET_BYTES + 1)
        n += 1
        try:
            pkt = ovi.decode(data)
            status = "valid " + pkt["type"]
        except ovi.PacketError as exc:
            status = f"INVALID ({exc})"
        print(f"[{n}] {len(data)} B from {addr[0]} {status}: {data.decode(errors='replace')}",
              flush=True)


if __name__ == "__main__":
    main()
