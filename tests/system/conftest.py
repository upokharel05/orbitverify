"""System-test plumbing (DESIGN.md §9.2-9.3).

  * starts the stack once per session: `docker compose up -d --build` with
    OV_TEST_HOOKS=ON (the watchdog test needs the freeze hook)
  * gives every test a fresh scenario and a freshly booted fsw (the `sat` fixture)
  * enforces exactly one @requirement per test, with an ID from requirements.yaml
  * writes results/run-<timestamp>.json (§9.3); JUnit comes from pytest.ini

Options:
  --keep-stack      leave the stack running afterwards (faster re-runs)
  --no-build        don't rebuild images at session start
  --speed N         maximum sim speed for tests (default 600; in lock-step the
                    fsw sets the actual pace, ~500x here; DESIGN.md §8.1)
"""

from __future__ import annotations

import json
import os
import re
import subprocess
import time
from datetime import datetime, timezone
from pathlib import Path

import pytest

from ovtest import REPO, Sat, SimClient, compose

RESULTS = REPO / "results"
REQ_FILE = REPO / "requirements" / "requirements.yaml"
_RESULTS: list[dict] = []
_STARTED = datetime.now(timezone.utc)


def known_requirements() -> list[str]:
    # The IDs are simple "- id: REQ-..." lines; no YAML library needed.
    return re.findall(r"^\s*-\s*id:\s*(REQ-[A-Z]+-\d+)", REQ_FILE.read_text(encoding="utf-8"), re.M)


def pytest_addoption(parser):
    g = parser.getgroup("orbitverify")
    g.addoption("--keep-stack", action="store_true", help="don't `docker compose down` at the end")
    g.addoption("--no-build", action="store_true", help="don't rebuild images at session start")
    g.addoption("--speed", type=float, default=600.0, help="max sim speed (lock-step: the fsw sets the pace)")


def pytest_collection_modifyitems(config, items):
    known = set(known_requirements())
    errors = []
    for item in items:
        marks = list(item.iter_markers("requirement"))
        if len(marks) != 1 or len(marks[0].args) != 1:
            errors.append(f"{item.nodeid}: needs exactly one @requirement(\"REQ-...\")")
            continue
        rid = marks[0].args[0]
        if rid not in known:
            errors.append(f"{item.nodeid}: {rid} is not in requirements.yaml")
        item.user_properties.append(("requirement", rid))  # -> JUnit XML property
    if errors:
        raise pytest.UsageError("\n".join(errors))


# ---- Fixtures -------------------------------------------------------------------------

@pytest.fixture(scope="session")
def stack(pytestconfig):
    client = SimClient()
    args = ["up", "-d"] + ([] if pytestconfig.getoption("--no-build") else ["--build"])
    compose(*args, env_extra={"OV_TEST_HOOKS": "ON"}, timeout=1800)
    t0 = time.monotonic()
    while not client.healthy():
        if time.monotonic() - t0 > 90:
            pytest.exit("simulator did not become healthy", returncode=3)
        time.sleep(0.5)
    yield client
    if not pytestconfig.getoption("--keep-stack"):
        compose("down", check=False)


@pytest.fixture(scope="session")
def orbit_events(stack):
    """Pass and overflight windows for the first 48 h (same orbit model as the sim)."""
    out = compose("run", "--rm", "sim", "python", "-m", "ovsim.events", "--hours", "48").stdout
    return json.loads(out.strip().splitlines()[-1])


@pytest.fixture
def sat(stack, pytestconfig, request):
    s = Sat(stack, pytestconfig.getoption("--speed"))
    yield s
    # Nothing to undo (the next test resets and reboots). But if the test
    # failed, keep the evidence: the whole recording, and the event log in the
    # report. (Each test resets the scenario, so it's gone afterwards.)
    rep = getattr(request.node, "rep_call", None)
    if rep is not None and rep.failed:
        out = RESULTS / "failures"
        out.mkdir(parents=True, exist_ok=True)
        try:
            records = s.refresh()
            state = s.state()
        except Exception as exc:  # the stack itself may be the problem
            print(f"(could not fetch evidence: {exc})")
            return
        path = out / f"{request.node.name}.json"
        path.write_text(json.dumps({"state": state, "recording": records}), encoding="utf-8")
        tail = [f"t={e['sat_time']:.0f} {e['event_id']} {e['message']}" for e in s.events()[-8:]]
        for r in _RESULTS:
            if r["test"] == request.node.name:
                r["evidence"] = "last fsw events: " + " | ".join(tail)
        print(f"\n--- evidence saved to {path.relative_to(REPO)} ---")
        for e in s.events()[-40:]:
            print(f"  t={e['sat_time']:>8.0f}  {e['severity']:<4} {e['event_id']:<22} {e['message']}  {e['data']}")


# ---- Results file (§9.3) ------------------------------------------------------------------

def _git_sha() -> str:
    try:
        sha = subprocess.run(["git", "rev-parse", "HEAD"], cwd=REPO, capture_output=True,
                             text=True, check=True).stdout.strip()
        dirty = subprocess.run(["git", "status", "--porcelain"], cwd=REPO, capture_output=True,
                               text=True).stdout.strip()
        return sha + ("-dirty" if dirty else "")
    except (subprocess.CalledProcessError, FileNotFoundError):
        return "unknown"


@pytest.hookimpl(hookwrapper=True)
def pytest_runtest_makereport(item, call):
    outcome = yield
    rep = outcome.get_result()
    setattr(item, f"rep_{rep.when}", rep)  # lets the `sat` fixture see if the test failed
    rid = next((v for k, v in item.user_properties if k == "requirement"), None)
    # Record once per test: the call phase, or setup if it failed/skipped there.
    if rep.when == "call" or (rep.when == "setup" and not rep.passed):
        status = {"passed": "pass", "failed": "fail", "skipped": "skip"}[rep.outcome]
        msg = ""
        if not rep.passed:
            msg = rep.longreprtext.strip().splitlines()[-1][:500] if rep.longreprtext else rep.outcome
        _RESULTS.append({"test": item.name, "requirement": rid, "status": status,
                         "duration_s": round(rep.duration, 2), "message": msg})


def pytest_sessionfinish(session, exitstatus):
    if not _RESULTS:
        return
    RESULTS.mkdir(exist_ok=True)
    stamp = _STARTED.strftime("%Y%m%dT%H%M%SZ")
    doc = {
        "run_id": f"{os.environ.get('OV_RUN_KIND', 'local')}-{stamp}",
        "git_sha": _git_sha(),
        "started": _STARTED.isoformat(),
        "kind": os.environ.get("OV_RUN_KIND", "local"),
        "results": _RESULTS,
    }
    (RESULTS / f"run-{stamp}.json").write_text(json.dumps(doc, indent=2), encoding="utf-8")


def _gh_escape(text: str) -> str:
    # GitHub workflow-command escaping for annotation messages.
    return text.replace("%", "%25").replace("\r", "%0D").replace("\n", "%0A")


def pytest_terminal_summary(terminalreporter):
    if not _RESULTS:
        return
    tr = terminalreporter
    if os.environ.get("GITHUB_ACTIONS") == "true":
        # One annotation per failed test: shows on the run page and in PRs,
        # readable without opening (or having access to) the raw logs.
        for r in _RESULTS:
            if r["status"] == "fail":
                body = r["message"] + ("\n" + r["evidence"] if r.get("evidence") else "")
                tr.write_line(f"::error title={r['requirement']} {r['test']}::{_gh_escape(body)}")
    tr.section("Requirement verification (system tests)")
    by_req: dict[str, list[str]] = {}
    for r in _RESULTS:
        by_req.setdefault(r["requirement"], []).append(r["status"])
    for rid in known_requirements():
        st = by_req.get(rid)
        verdict = "NOT TESTED" if not st else ("PASS" if all(s == "pass" for s in st) else
                                               "FAIL" if "fail" in st else "SKIP")
        tr.write_line(f"  {rid:<14} {verdict:<11} ({len(st or [])} test{'s' if st and len(st) != 1 else ''})")
