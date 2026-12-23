"""In check mode nivalo-virtual-init ends with the program.

python verify_check_init.py <init> <program> <checks file>: init runs the program in check mode, without a board
channel (results are "check <JSON>" lines on stderr). The check must run once: init ends with status 0, and exactly one
result says the run is done. An init that starts the program again runs the check again and again.
"""
from __future__ import annotations

import json
import os
import subprocess
import sys
import tempfile


def main() -> int:
    init, program, checks = sys.argv[1], sys.argv[2], sys.argv[3]
    with tempfile.TemporaryDirectory() as folder:
        env = dict(os.environ, NIVALO_VIRTUAL_CHECKS=checks, NIVALO_VIRTUAL_BOARD_SOCKET="",
                   NIVALO_VIRTUAL_STATE_FILE=os.path.join(folder, "nvs.bin"))
        try:
            finished = subprocess.run([init, program], env=env, stdout=subprocess.DEVNULL, stderr=subprocess.PIPE,
                                      timeout=40)
        except subprocess.TimeoutExpired:
            print("FAILED: init didn't end within 40 s")
            return 1
    lines = finished.stderr.decode("utf-8", "replace").splitlines()
    done = [line for line in lines if line.startswith("check ") and json.loads(line[len("check "):]).get("done")]
    if finished.returncode != 0:
        print(f"FAILED: init ended with status {finished.returncode}")
        return 1
    if len(done) != 1:
        print(f"FAILED: the check ran {len(done)} times")
        return 1
    print("check init: ok")
    return 0


if __name__ == "__main__":
    sys.exit(main())
