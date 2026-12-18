"""Requirement traceability table for CI (DESIGN.md §10).

    python tools/ci_summary.py [--results results] [--out summary.md]

Merges, per requirement in requirements/requirements.yaml:
  * unit tests    results/gtest-unit.xml   (GoogleTest XML; tests tagged with
                                            OV_REQUIREMENT("REQ-...") carry a property)
  * system tests  results/run-*.json        (DESIGN.md §9.3; newest file of each kind)
  * coverage      results/coverage/coverage.info (lcov), if present

and prints a Markdown table. In GitHub Actions it is also appended to the job
summary ($GITHUB_STEP_SUMMARY). It never fails the build itself: the test
steps do that. Standard library only.
"""

from __future__ import annotations

import argparse
import json
import os
import re
import sys
import xml.etree.ElementTree as ET
from collections import defaultdict
from pathlib import Path

REPO = Path(__file__).resolve().parents[1]
ICON = {"PASS": "✅ PASS", "FAIL": "❌ FAIL", "SKIP": "⚪ SKIP", "PENDING": "⏳ PENDING", "—": "—"}


def requirements() -> list[dict]:
    text = (REPO / "requirements" / "requirements.yaml").read_text(encoding="utf-8")
    out = []
    for block in re.split(r"\n\s*-\s+id:\s*", text)[1:]:
        rid = block.split()[0]
        m_text = re.search(r"text:\s*(.+)", block)
        m_ver = re.search(r"verification:\s*\[([^\]]*)\]", block)
        out.append({"id": rid, "text": m_text.group(1).strip() if m_text else "",
                    "verification": [v.strip() for v in m_ver.group(1).split(",")] if m_ver else []})
    return out


def unit_results(path: Path) -> dict[str, list[str]]:
    """requirement -> list of 'pass'/'fail' from GoogleTest XML properties."""
    res: dict[str, list[str]] = defaultdict(list)
    if not path.exists():
        return res
    for tc in ET.parse(path).getroot().iter("testcase"):
        rid = next((p.get("value") for p in tc.iter("property") if p.get("name") == "requirement"), None)
        if rid:
            failed = tc.find("failure") is not None or tc.find("error") is not None
            res[rid].append("fail" if failed else "pass")
    return res


def system_results(folder: Path) -> tuple[dict[str, list[str]], list[dict]]:
    """requirement -> statuses, from the newest run file of each kind (ci, nightly, ...)."""
    res: dict[str, list[str]] = defaultdict(list)
    newest: dict[str, Path] = {}
    for f in sorted(folder.glob("run-*.json")):
        kind = json.loads(f.read_text(encoding="utf-8")).get("kind", "?")
        newest[kind] = f  # sorted by timestamp name: the last one wins
    runs = []
    for kind, f in newest.items():
        doc = json.loads(f.read_text(encoding="utf-8"))
        runs.append(doc)
        for r in doc["results"]:
            res[r["requirement"]].append(r["status"])
    return res, runs


def verdict(statuses: list[str]) -> str:
    if not statuses:
        return "—"
    if "fail" in statuses:
        return "FAIL"
    return "PASS" if all(s == "pass" for s in statuses) else "SKIP"


def coverage_line(info: Path) -> str | None:
    if not info.exists():
        return None
    lf = lh = brf = brh = 0
    for line in info.read_text().splitlines():
        if line.startswith("LF:"): lf += int(line[3:])
        elif line.startswith("LH:"): lh += int(line[3:])
        elif line.startswith("BRF:"): brf += int(line[4:])
        elif line.startswith("BRH:"): brh += int(line[4:])
    if not lf:
        return None
    br = f", branches {100 * brh / brf:.1f} %" if brf else ""
    return f"Unit-test coverage of `fsw/core`: lines **{100 * lh / lf:.1f} %**{br} (report only, no threshold)"


def main() -> None:
    ap = argparse.ArgumentParser(description=__doc__.splitlines()[0])
    ap.add_argument("--results", type=Path, default=REPO / "results")
    ap.add_argument("--out", type=Path)
    args = ap.parse_args()

    unit_path = args.results / "gtest-unit.xml"
    unit = unit_results(unit_path)
    unit_ran = unit_path.exists()  # the nightly job runs system tests only
    system, runs = system_results(args.results)
    system_ran = bool(runs)  # the unit job has no system results yet
    lines = ["## OV-1 requirement verification", ""]
    for run in runs:
        st = [r["status"] for r in run["results"]]
        lines.append(f"- **{run['kind']}** run `{run['run_id']}` @ `{run['git_sha'][:12]}`: "
                     f"{st.count('pass')} passed, {st.count('fail')} failed, {st.count('skip')} skipped")
    if not system_ran:
        lines.append("- System tests: not part of this job (see the system job's summary)")
    if not unit_ran:
        lines.append("- Unit tests: not part of this job")
    cov = coverage_line(args.results / "coverage" / "coverage.info")
    if cov:
        lines.append(f"- {cov}")
    lines += ["", "| Requirement | Verified by | Unit | System | Verdict |", "|---|---|---|---|---|"]
    failing = []
    for req in requirements():
        rid = req["id"]
        u, s = unit.get(rid, []), system.get(rid, [])
        # 1) Any failing evidence fails the requirement, required method or not.
        # 2) A required method that ran in this job but has no tests: not verified.
        # 3) A required method not run in this job: pending (e.g. the unit job
        #    has no system results yet).
        ran = {"unit": unit_ran, "system": system_ran}
        got = {"unit": u, "system": s}
        if "fail" in u + s:
            overall = "FAIL"
        else:
            states = []
            for method in req["verification"]:
                if not ran.get(method, False):
                    states.append("PENDING")
                elif not got.get(method):
                    states.append("FAIL")  # required but nothing verifies it
                else:
                    states.append(verdict(got[method]))
            overall = ("FAIL" if "FAIL" in states else "PENDING" if "PENDING" in states
                       else "PASS" if states and all(v == "PASS" for v in states) else "SKIP")
        if overall == "FAIL":
            failing.append(rid)
        cell = lambda st: f"{ICON[verdict(st)]} ({len(st)})" if st else "—"
        lines.append(f"| **{rid}**<br><sub>{req['text']}</sub> | {', '.join(req['verification'])} | "
                     f"{cell(u)} | {cell(s)} | {ICON[overall]} |")
    pending = [r["id"] for r in requirements() if r["id"] not in failing] if not (unit_ran and system_ran) else []
    if failing:
        lines += ["", f"**Not verified:** {', '.join(failing)}"]
    elif pending:
        lines += ["", "**No failures in this job.** Requirements needing evidence from another job are PENDING."]
    else:
        lines += ["", "**All requirements verified.**"]
    md = "\n".join(lines) + "\n"

    sys.stdout.reconfigure(encoding="utf-8", errors="replace")  # emoji on any console
    print(md)
    if args.out:
        args.out.write_text(md, encoding="utf-8")
    if os.environ.get("GITHUB_ACTIONS") == "true":
        for rid in failing:  # annotation per unverified requirement
            print(f"::error title=Requirement not verified::{rid}: see the job summary table")
    summary = os.environ.get("GITHUB_STEP_SUMMARY")
    if summary:
        with open(summary, "a", encoding="utf-8") as f:
            f.write(md)


if __name__ == "__main__":
    main()
