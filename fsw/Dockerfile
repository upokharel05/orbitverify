# OV-1 flight software image (sim target, FreeRTOS POSIX port).
# Build context is the repo root (see docker-compose.yml) so later phases can
# reach interfaces/*.schema.json and tests/unit from here.

# ---- Stage 1: build ---------------------------------------------------------
# Also used directly by the `fsw-build` compose service for running ctest.
FROM debian:bookworm-slim AS build

RUN apt-get update \
 && apt-get install -y --no-install-recommends build-essential cmake \
 && rm -rf /var/lib/apt/lists/*

WORKDIR /src
COPY fsw/ fsw/

RUN cmake -S fsw -B build -DOV_TARGET=sim -DCMAKE_BUILD_TYPE=Release \
 && cmake --build build -j"$(nproc)"

WORKDIR /src/build

# ---- Stage 2: runtime -------------------------------------------------------
# Only the binary: small image, no compiler on the "spacecraft".
FROM debian:bookworm-slim AS runtime
COPY --from=build /src/build/ov1_fsw /usr/local/bin/ov1_fsw
ENTRYPOINT ["/usr/local/bin/ov1_fsw"]
