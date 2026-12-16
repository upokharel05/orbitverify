# OV-1 environment simulator image.
# Build context is the repo root, so Phase 2 can install the AstroVision
# engine from third_party/AstroVision as a path dependency.
#
# Phase 0: stub only (no AstroVision yet).
FROM python:3.12-slim

WORKDIR /app
COPY sim/ovsim/ ovsim/

# -u: unbuffered output so `docker compose logs` shows lines immediately.
CMD ["python", "-u", "-m", "ovsim"]
