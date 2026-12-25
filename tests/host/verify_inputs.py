"""Inputs while a virtual board runs (README, "Inputs"; NivaloVirtualBoard.h, "Inputs" and "Wiring").

python verify_inputs.py <nivalo-virtual-init> <program> <wiring file>: the program (virtual_inputs_sketch.cpp) runs
under init as a device run does, wired by the file, with this script as the board channel's reader. It sends 'I'
records on the program's connection and reads every 'O', 'P', 'N', 'S' and 'R' record that comes back:
- the wiring's start value is in place before setup(), and an input reaches the sketch at its next read, with its pin
  record and reading (the run printed first: a BME280 turned from 24 to 30 C, the fan's pin, the reading);
- numbering: a number above the last applies (one may be skipped), the last one again gets its answer and isn't read
  again, a lower one is refused; payloads too short, numbered 0 or of another kind get no answer;
- the pin rules: a set pin wins over its pull until it is released, the sketch's output and pins the chip doesn't
  have, or without an ADC for a voltage, are refused in the board's words, as are lines that aren't inputs;
- a restart (the sketch's ESP.restart()) keeps every input's last value, applied before setup(), and the numbers.
"""
from __future__ import annotations

import os
import signal
import socket
import struct
import subprocess
import sys
import tempfile
import threading
import time

INPUT_PULLUP = 2
OUTPUT = 4
WAIT_S = 10.0


class Failed(Exception):
    pass


class Board:
    """The board channel's reader: every connection's records, and the program's connection to send on."""

    def __init__(self, path: str) -> None:
        self.server = socket.socket(socket.AF_UNIX, socket.SOCK_STREAM)
        self.server.bind(path)
        self.server.listen(8)
        self.changed = threading.Condition()
        self.serial = ""
        self.answers: list[tuple[int, bool, str | None]] = []
        self.pins: dict[int, tuple[int, int]] = {}
        self.log: list[tuple[float, str]] = []
        self.restarts: list[str] = []
        self.program: socket.socket | None = None
        self.connections = 0
        threading.Thread(target=self.accept, daemon=True).start()

    def accept(self) -> None:
        while True:
            try:
                connection, _ = self.server.accept()
            except OSError:
                return
            threading.Thread(target=self.read, args=(connection,), daemon=True).start()

    def read(self, connection: socket.socket) -> None:
        data = b""
        first = True
        while True:
            try:
                chunk = connection.recv(65536)
            except OSError:
                return
            if not chunk:
                return
            data += chunk
            while len(data) >= 3:
                kind = data[0:1]
                (length,) = struct.unpack("<H", data[1:3])
                if len(data) < 3 + length:
                    break
                payload = data[3 : 3 + length]
                data = data[3 + length :]
                with self.changed:
                    if first:
                        # The program's connection never opens with the gate's G; this test has no gate.
                        self.program = connection
                        self.connections += 1
                        first = False
                    self.take(kind, payload)
                    self.changed.notify_all()

    def take(self, kind: bytes, payload: bytes) -> None:
        at = time.monotonic()
        if kind == b"S":
            text = payload.decode("utf-8", errors="replace")
            self.serial += text
            for line in text.splitlines():
                if line.strip():
                    self.log.append((at, "S " + line.strip()))
        elif kind == b"P":
            self.pin(payload, at)
        elif kind == b"N":
            for i in range(payload[0]):
                self.pin(payload[1 + 7 * i : 8 + 7 * i], at)
        elif kind == b"O":
            number, outcome = struct.unpack("<IB", payload[:5])
            if outcome == 0 and len(payload) != 5 or outcome not in (0, 1):
                raise Failed(f"a malformed answer {payload!r}")
            why = payload[5:].decode("utf-8") if outcome == 1 else None
            self.answers.append((number, outcome == 0, why))
            self.log.append((at, f"O {number} " + ("applied" if outcome == 0 else f"refused: {why}")))
        elif kind == b"R":
            self.restarts.append(payload.decode("utf-8", errors="replace"))
            self.log.append((at, "R " + self.restarts[-1]))

    def pin(self, payload: bytes, at: float) -> None:
        number, mode, value, bits = struct.unpack("<BBIB", payload)
        if self.pins.get(number) != (mode, value):
            self.log.append((at, f"P GPIO{number} mode {mode} value {value}"))
        self.pins[number] = (mode, value)

    def send(self, payload: bytes, kind: bytes = b"I") -> float:
        with self.changed:
            connection = self.program
        if connection is None:
            raise Failed("no program connection to send on")
        record = kind + struct.pack("<H", len(payload)) + payload
        connection.sendall(record)
        return time.monotonic()

    def send_slowly(self, payload: bytes) -> None:
        with self.changed:
            connection = self.program
        record = b"I" + struct.pack("<H", len(payload)) + payload
        for byte in record:
            connection.sendall(bytes([byte]))
            time.sleep(0.01)

    def wait(self, ready, what: str, timeout: float = WAIT_S) -> None:
        with self.changed:
            if not self.changed.wait_for(ready, timeout):
                raise Failed(f"no {what} within {timeout} s; serial so far:\n{self.serial[-1500:]}")


def payload(number: int, line: bytes | str) -> bytes:
    return struct.pack("<I", number) + (line.encode("utf-8") if isinstance(line, str) else line)


def ask(board: Board, number: int, line: bytes | str, applied: bool = True, why: str | None = None) -> float:
    count = len(board.answers)
    sent = board.send(payload(number, line))
    board.wait(lambda: len(board.answers) > count, f"answer to input {number} ({line!r})")
    got = board.answers[count]
    if got != (number, applied, why):
        raise Failed(f"input {number} ({line!r}): expected {(number, applied, why)}, got {got}")
    return sent


def serial_after(board: Board, mark: int, text: str, what: str) -> None:
    board.wait(lambda: text in board.serial[mark:], what)


def run(init: str, program: str, wiring: str, folder: str) -> None:
    path = os.path.join(folder, "board.sock")
    board = Board(path)
    env = {key: value for key, value in os.environ.items() if not key.startswith("NIVALO_VIRTUAL_")}
    env.update(NIVALO_VIRTUAL_BOARD_SOCKET=path, NIVALO_VIRTUAL_WIRING=wiring,
               NIVALO_VIRTUAL_STATE_FILE=os.path.join(folder, "state.bin"))
    process = subprocess.Popen([init, program], env=env, stdout=subprocess.DEVNULL, stderr=subprocess.PIPE)
    try:
        # The wiring's start value is there before setup().
        serial_after(board, 0, "start room 24.00 C button 1 soil 1650 mV\n", "start line with the wiring's 24 C")
        board.wait(lambda: board.pins.get(4) == (OUTPUT, 0) and board.pins.get(5) == (INPUT_PULLUP, 1),
                   "fan off and button released")

        # The recorded run: 24 to 30 C, the answer, the fan's pin and the reading.
        mark = len(board.serial)
        log_from = len(board.log)
        pressed = ask(board, 1, "set room.temperature 30 C")
        serial_after(board, mark, "room 30.00 C\n", "reading of 30 C")
        board.wait(lambda: board.pins.get(4) == (OUTPUT, 1), "fan's pin on")
        print("recorded run: set room.temperature 30 C, as input 1")
        for at, line in board.log[log_from:]:
            print(f"  +{(at - pressed) * 1000:6.0f} ms  {line}")

        # The last number again: its answer, not read again (the line is another).
        mark = len(board.serial)
        ask(board, 1, "set room.temperature 20 C")
        time.sleep(0.5)
        if "room 20.00 C" in board.serial[mark:]:
            raise Failed("input 1 was applied a second time")

        # A skipped number is fine; a set pin wins over the pull, and shows on the input.
        mark = len(board.serial)
        ask(board, 3, "set pin 5 low")
        serial_after(board, mark, "button 0\n", "button held")
        board.wait(lambda: board.pins.get(5) == (INPUT_PULLUP, 0), "GPIO5 shown low")
        ask(board, 2, "set pin 5 high", False, "input 2 is out of order: the last was 3")

        # The sketch's output, refused, and the refusal again for its number; the pin stays as the sketch drives it.
        ask(board, 4, "set pin 4 low", False, "GPIO 4 is the sketch's output; an input can't drive it")
        ask(board, 4, "set pin 4 low", False, "GPIO 4 is the sketch's output; an input can't drive it")
        if board.pins.get(4) != (OUTPUT, 1):
            raise Failed(f"the fan's pin changed: {board.pins.get(4)}")

        # Released: the pull again.
        mark = len(board.serial)
        ask(board, 5, "release pin 5")
        serial_after(board, mark, "button 1\n", "button released")
        board.wait(lambda: board.pins.get(5) == (INPUT_PULLUP, 1), "GPIO5 shown at its pull")

        # The board's words.
        ask(board, 6, "set analog 6 100 mV", False, "GPIO 6 has no ADC on the ESP32-C3")
        ask(board, 7, "set pin 52 high", False, "GPIO 52 doesn't exist on the ESP32-C3")
        ask(board, 8, "advance 2s", False, "only set and release lines are inputs")
        ask(board, 9, "start room.temperature 20 C", False, "only set and release lines are inputs")
        ask(board, 10, "set hall.temperature 20 C", False, 'no sensor named "hall" above')
        ask(board, 11, "set room.temperature 99 C", False, "99 C is outside -40 to 85")
        one_line = "an input is one line of 1 to 256 bytes of UTF-8, without a line end or a control character"
        ask(board, 12, "set pin 5 low\nrelease pin 5", False, one_line)
        ask(board, 13, b"set pin 5 \xff", False, one_line)
        ask(board, 14, "set pin 5 low " + "x" * 243, False, one_line)
        long_word = "set pin 5 low " + "y" * 242
        ask(board, 15, long_word, False, ('"' + "y" * 242 + '" is left over')[:253] + "...")

        # No answer: too short, numbered 0, another kind. The next input's answer comes next.
        board.send(b"\x10\x00\x00")
        board.send(payload(0, "set pin 5 low"))
        board.send(payload(99, "set pin 5 low"), kind=b"Z")
        mark = len(board.serial)
        ask(board, 16, "set analog 3 1000 mV")
        serial_after(board, mark, "soil 1000 mV\n", "the soil's new voltage")

        # A record in pieces.
        count = len(board.answers)
        mark = len(board.serial)
        board.send_slowly(payload(17, "set pin 5 low"))
        board.wait(lambda: len(board.answers) > count, "answer to input 17")
        if board.answers[count] != (17, True, None):
            raise Failed(f"input 17: {board.answers[count]}")
        serial_after(board, mark, "button 0\n", "button held again")

        # A restart keeps every input's last value, applied before setup(), and the numbers.
        connections = board.connections
        mark = len(board.serial)
        ask(board, 18, "set analog 2 500 mV")
        serial_after(board, mark, "restart\n", "the sketch's restart")
        board.wait(lambda: board.connections > connections, "the next start's connection")
        serial_after(board, mark, "start room 30.00 C button 0 soil 1000 mV\n",
                     "next start with the kept inputs before setup()")
        ask(board, 18, "set analog 2 700 mV")
        ask(board, 17, "set pin 5 high", False, "input 17 is out of order: the last was 18")
        mark = len(board.serial)
        ask(board, 19, "set room.temperature 25 C")
        serial_after(board, mark, "room 25.00 C\n", "a reading after the restart")
        # Input 18's second line would have restarted the board again.
        if len(board.restarts) != 1:
            raise Failed(f"restarts: {board.restarts}")
    finally:
        process.send_signal(signal.SIGTERM)
        try:
            process.wait(timeout=10)
        except subprocess.TimeoutExpired:
            process.kill()
        board.server.close()


def main() -> int:
    init, program, wiring = sys.argv[1], sys.argv[2], sys.argv[3]
    with tempfile.TemporaryDirectory() as folder:
        try:
            run(init, program, wiring, folder)
        except Failed as error:
            print(f"FAILED: {error}")
            return 1
    print("inputs: ok")
    return 0


if __name__ == "__main__":
    sys.exit(main())
