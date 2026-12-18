# OrbitVerify

[![CI](https://github.com/upokharel05/orbitverify/actions/workflows/ci.yml/badge.svg)](https://github.com/upokharel05/orbitverify/actions/workflows/ci.yml)
[![Nightly mission](https://github.com/upokharel05/orbitverify/actions/workflows/nightly.yml/badge.svg)](https://github.com/upokharel05/orbitverify/actions/workflows/nightly.yml)

Flight software for a simulated 3U CubeSat (**OV-1**, C++17 on FreeRTOS) plus an automated verification platform: an environment simulator, fault injection, and 12 requirements verified in CI on every push, with a nightly 24-hour mission run.

> 🚧 Work in progress. The full README (architecture, demo, results) comes in the final phase. Until then:
> - Design: [`docs/DESIGN.md`](docs/DESIGN.md) · Plan: [`docs/BUILD_PLAN.md`](docs/BUILD_PLAN.md) · Requirements: [`requirements/requirements.yaml`](requirements/requirements.yaml)
> - Phase notes: [`docs/notes/`](docs/notes/)
> - Unit-test coverage and the requirement traceability table are in each CI run's **job summary**.

Quick start (Docker required):

```bash
git clone --recursive https://github.com/upokharel05/orbitverify.git && cd orbitverify
docker compose up --build                                   # simulator + flight software
python -m venv .venv && .venv/bin/pip install -r tests/system/requirements.txt
.venv/bin/python -m pytest -v                               # all system tests (~5 min)
```

All tools are open source or free (see DESIGN.md §0).
