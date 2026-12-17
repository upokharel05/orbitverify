# OV-1 flight software image (sim target, FreeRTOS POSIX port).
# Build context is the repo root (see docker-compose.yml) so the build can
# reach interfaces/*.schema.json and tests/unit.

# ---- Stage 1: build ---------------------------------------------------------
# Also used directly by the `fsw-build` compose service for running ctest.
FROM debian:bookworm-slim AS build

# libgtest-dev: GoogleTest (BSD-3), prebuilt by Debian.
# python3 + venv: for the schema check and Python helper tests run by ctest.
# lcov (GPL-2.0): coverage reports from gcov data (tools/coverage.sh).
RUN apt-get update \
 && apt-get install -y --no-install-recommends \
      build-essential cmake libgtest-dev python3 python3-venv lcov \
 && rm -rf /var/lib/apt/lists/*

# Pinned Python packages in a venv (Debian forbids pip into the system Python).
# Copied before the sources so this layer stays cached across code edits.
COPY interfaces/requirements.txt /tmp/requirements.txt
RUN python3 -m venv /opt/venv \
 && /opt/venv/bin/pip install --no-cache-dir -r /tmp/requirements.txt
ENV PATH="/opt/venv/bin:${PATH}"

# OFF for normal builds; system tests build with OV_TEST_HOOKS=ON (DESIGN.md §5.6).
ARG OV_TEST_HOOKS=OFF

WORKDIR /src
COPY interfaces/ interfaces/
COPY tests/unit/ tests/unit/
COPY tools/coverage.sh tools/coverage.sh
COPY fsw/ fsw/

RUN cmake -S fsw -B build -DOV_TARGET=sim -DCMAKE_BUILD_TYPE=Release -DOV_TEST_HOOKS=${OV_TEST_HOOKS} \
 && cmake --build build -j"$(nproc)"

WORKDIR /src/build

# ---- Stage 2: runtime -------------------------------------------------------
# Only the binary: small image, no compiler on the "spacecraft".
FROM debian:bookworm-slim AS runtime
COPY --from=build /src/build/ov1_fsw /usr/local/bin/ov1_fsw
ENTRYPOINT ["/usr/local/bin/ov1_fsw"]
