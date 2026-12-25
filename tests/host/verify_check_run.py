"""One check run of checks_runs.json: a virtual program in check mode against its checks file.

python verify_check_run.py <program folder> <checks_runs.json> <run>: runs the run's program twice with
NIVALO_VIRTUAL_CHECKS set to the run's file. Each time the results (the "check {...}" lines on stderr, as the
program writes them without a board channel) must be exactly the run's, in order, and end the run, and each of the
run's "serial" lines, if any, must be a line of the program's serial output (its stdout). Prints the real time each
run took.
"""
from __future__ import annotations

import json
import os
import subprocess
import sys
import time
from pathlib import Path


def results(program: str, checks: Path) -> tuple[list, float, str, list[str]]:
    env = dict(os.environ, NIVALO_VIRTUAL_CHECKS=str(checks), NIVALO_VIRTUAL_BOARD_SOCKET="")
    started = time.monotonic()
    completed = subprocess.run([program], env=env, capture_output=True, timeout=150, check=False)
    took = time.monotonic() - started
    lines = []
    stderr = completed.stderr.decode("utf-8", errors="replace")
    for line in stderr.splitlines():
        if line.startswith("check "):
            lines.append(json.loads(line[len("check "):]))
    return lines, took, stderr, completed.stdout.decode("utf-8", errors="replace").splitlines()


def main() -> int:
    folder, runs_file, name = Path(sys.argv[1]), Path(sys.argv[2]), sys.argv[3]
    run = json.loads(runs_file.read_text(encoding="utf-8"))[name]
    program = str(folder / run["program"])
    checks = runs_file.parent / run["checks"]
    expected = run["results"]
    answers = []
    for attempt in (1, 2):
        got, took, stderr, serial = results(program, checks)
        print(f"check run {name}, attempt {attempt}: {took:.2f} s real time")
        for line in got:
            print("  " + json.dumps(line))
        if got != expected:
            print(f"FAILED: {name}\n  expected {json.dumps(expected)}\n  got      {json.dumps(got)}")
            print(stderr[-4000:])
            return 1
        missing = [line for line in run.get("serial", []) if line not in serial]
        if missing:
            print(f"FAILED: {name}: no serial line {json.dumps(missing)}\n  serial: {json.dumps(serial[-20:])}")
            return 1
        answers.append(got)
    print(f"check run {name}: ok")
    return 0


if __name__ == "__main__":
    sys.exit(main())
