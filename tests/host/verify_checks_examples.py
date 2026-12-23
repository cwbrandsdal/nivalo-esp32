"""Every file of checks/examples.json, read by the virtual board's checks reader (checks_read_tool).

python verify_checks_examples.py <checks_read_tool> <examples.json>: each accepted file must give exactly its
statements, each refused file exactly its error (line, column, words).
"""
import json
import subprocess
import sys
import tempfile
from pathlib import Path


def main() -> int:
    tool, examples = sys.argv[1], Path(sys.argv[2])
    cases = json.loads(examples.read_text(encoding="utf-8"))
    failures = 0
    with tempfile.TemporaryDirectory() as folder:
        path = Path(folder) / "checks.txt"
        for kind in ("accepted", "refused"):
            for case in cases[kind]:
                path.write_bytes(case["text"].encode("utf-8"))
                completed = subprocess.run([tool, str(path)], capture_output=True, check=False)
                if completed.returncode != 0:
                    print(f"FAILED: {case['name']}: the reader ended with {completed.returncode}")
                    failures += 1
                    continue
                answer = json.loads(completed.stdout.decode("utf-8"))
                expected = {"statements": case["statements"]} if kind == "accepted" else {"error": case["error"]}
                if answer != expected:
                    print(f"FAILED: {case['name']}\n  expected {json.dumps(expected)}\n  got      {json.dumps(answer)}")
                    failures += 1
        count = len(cases["accepted"]) + len(cases["refused"])
    if failures == 0:
        print(f"checks examples: ok ({count} files)")
    return 1 if failures else 0


if __name__ == "__main__":
    sys.exit(main())
