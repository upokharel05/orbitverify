# OV-1 environment simulator image.
# Build context is the repo root: we need sim/, interfaces/ and the AstroVision engine.

# ---- Stage 1: build -----------------------------------------------------------
# Compiles AstroVision's C++ SGP4 engine into a Python extension. g++ is only
# needed here; CMake/Ninja/pybind11 come from PyPI via the engine's build
# requirements (scikit-build-core), exactly like AstroVision's own Dockerfile.
FROM python:3.12-slim-bookworm AS build
RUN apt-get update \
 && apt-get install -y --no-install-recommends g++ \
 && rm -rf /var/lib/apt/lists/*
RUN python -m venv /opt/venv
ENV PATH="/opt/venv/bin:${PATH}"

# Engine first: the slowest step, and it only changes when AstroVision changes.
COPY third_party/AstroVision/engine/ /src/astrovision-engine/
RUN pip install --no-cache-dir /src/astrovision-engine \
 && python -c "import astrovision_engine as e; print('astrovision_engine', e.__version__)"

COPY interfaces/requirements.txt /tmp/req-interfaces.txt
COPY sim/requirements.txt /tmp/req-sim.txt
RUN pip install --no-cache-dir -r /tmp/req-interfaces.txt -r /tmp/req-sim.txt

# ---- Stage 2: runtime -----------------------------------------------------------
FROM python:3.12-slim-bookworm AS runtime
COPY --from=build /opt/venv /opt/venv
ENV PATH="/opt/venv/bin:${PATH}" \
    PYTHONPATH="/app:/app/interfaces" \
    PYTHONUNBUFFERED=1
WORKDIR /app
COPY interfaces/ interfaces/
COPY sim/config.yaml sim/config.yaml
COPY sim/data/ sim/data/
COPY sim/ovsim/ ovsim/
EXPOSE 8100/tcp 5002/udp
CMD ["python", "-m", "ovsim", "--config", "sim/config.yaml"]

# ---- Stage 3: test (unit tests; not used in the running stack) ------------------
FROM runtime AS test
COPY tests/unit/sim/ tests/unit/sim/
CMD ["pytest", "-q", "-p", "no:cacheprovider", "tests/unit/sim"]
