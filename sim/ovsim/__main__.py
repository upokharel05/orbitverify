"""Phase 0 stub: keeps the container alive so docker compose wiring can be tested.

The real simulator (time loop, orbit, power/thermal, HTTP API) arrives in Phase 2.
"""

import time


def main() -> None:
    print("[sim] stub simulator running (real simulator arrives in Phase 2)")
    while True:
        time.sleep(3600)


if __name__ == "__main__":
    main()
