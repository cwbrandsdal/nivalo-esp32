"""A check's results reach a board channel reader that comes late.

python verify_check_channel.py <program> <checks file>: the program runs in check mode with NIVALO_VIRTUAL_BOARD_SOCKET
naming a socket nobody listens on yet. 3 s later, when its check is long done, a reader opens it. Every result must
arrive as a 'C' record (NivaloVirtualBoard.h), the last one {"done": true}, and the program must end with status 0.
"""
from __future__ import annotations

import json
import os
import socket
import struct
import subprocess
import sys
import tempfile
import time


def main() -> int:
    program, checks = sys.argv[1], sys.argv[2]
    with tempfile.TemporaryDirectory() as folder:
        path = os.path.join(folder, "board.sock")
        env = dict(os.environ, NIVALO_VIRTUAL_CHECKS=checks, NIVALO_VIRTUAL_BOARD_SOCKET=path)
        process = subprocess.Popen([program], env=env, stdout=subprocess.DEVNULL, stderr=subprocess.PIPE)
        time.sleep(3.0)
        if process.poll() is not None:
            print(f"FAILED: the program ended (status {process.returncode}) before a reader came")
            return 1
        server = socket.socket(socket.AF_UNIX, socket.SOCK_STREAM)
        server.bind(path)
        server.listen(1)
        server.settimeout(20)
        connection, _ = server.accept()
        connection.settimeout(20)
        data = b""
        while True:
            chunk = connection.recv(65536)
            if not chunk:
                break
            data += chunk
        status = process.wait(timeout=30)
        stderr = process.stderr.read().decode("utf-8", errors="replace") if process.stderr else ""
    results = []
    at = 0
    while at + 3 <= len(data):
        kind = data[at : at + 1]
        (length,) = struct.unpack("<H", data[at + 1 : at + 3])
        payload = data[at + 3 : at + 3 + length]
        at += 3 + length
        if kind == b"C":
            results.append(json.loads(payload.decode("utf-8")))
    for line in results:
        print("  " + json.dumps(line))
    if status != 0 or not results or results[-1].get("done") is not True:
        print(f"FAILED: status {status}, results {json.dumps(results)}\n{stderr[-2000:]}")
        return 1
    print("check channel: ok")
    return 0


if __name__ == "__main__":
    sys.exit(main())
