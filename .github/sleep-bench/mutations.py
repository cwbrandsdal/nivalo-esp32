"""TEMPORARY (#157): mutation checks of the sleep's host tests, run on CI's machine.

    mutations.py <build-dir>

Each mutation is applied alone to the checkout; its test target is built and run, and must fail; the file is
then restored. The build directory is configured once (cmake) before.
"""
import os
import subprocess
import sys
from pathlib import Path

ROOT = Path(__file__).resolve().parents[2]
BUILD = Path(sys.argv[1])

MUTATIONS = [
    ("the interval counted from the start, not the call", "src/NivaloSleep.cpp",
     "const int64_t planned = _setAtMs + (int64_t)_seconds * 1000LL;",
     "const int64_t planned = (int64_t)_seconds * 1000LL;", "nivalo_v12_sleep_tests"),
    ("every wait counted without the last message from the server", "src/NivaloSleep.cpp",
     "const int64_t from = later(later(_requestedAtMs, _begunAtMs), _lastDownlinkMs);",
     "const int64_t from = later(_requestedAtMs, _begunAtMs);", "nivalo_v12_sleep_tests"),
    ("the board's own work doesn't hold it past the minute", "src/NivaloSleep.cpp",
     "if (now - from < GiveUpAfterMs || ownWork)", "if (now - from < GiveUpAfterMs)", "nivalo_v12_sleep_tests"),
    ("the join allowance taken off the timer again", "src/NivaloSleep.cpp",
     "const int64_t room = _backByAtMs - nowMs;", "const int64_t room = _backByAtMs - nowMs - JoinAllowanceMs;",
     "nivalo_v12_sleep_tests"),
    ("the outage access point's station ignored", "src/NivaloSleep.cpp",
     "facts.setupOpen || facts.outageAccessPointJoined ||", "facts.setupOpen ||", "nivalo_v12_sleep_tests"),
    ("a grant with another backBy lets it go", "src/NivaloSleep.cpp",
     "welcome.work == NIVALO_WORK_SLEEP && welcome.backByMs == _backByUtcMs", "welcome.work == NIVALO_WORK_SLEEP",
     "nivalo_v12_sleep_tests"),
    ("no 15 s without an answer", "src/NivaloSleep.cpp",
     "if (now - _openedAtMs < AnswerWaitMs || ownWork)", "if (true)", "nivalo_v12_sleep_tests"),
    ("no 5 s of quiet after wait", "src/NivaloSleep.cpp",
     "if (_phase == ANSWERED && now - later(_answeredAtMs, _lastDownlinkMs) < QuietMs)", "if (false)",
     "nivalo_v12_sleep_tests"),
    ("a sleep poll with readings not yet handed over", "src/NivaloSleep.cpp",
     "!facts.writingSet && !facts.readingsUnsent;", "!facts.writingSet;", "nivalo_v12_sleep_tests"),
    ("asleep without a claim", "src/NivaloSleep.cpp",
     "const bool never = !facts.claimed ||", "const bool never = false ||", "nivalo_v12_sleep_tests"),
    ("backBy past 7 days", "src/NivaloSleep.cpp", "if (backBy > latest)", "if (false)", "nivalo_v12_sleep_tests"),
    ("the sleep poll doesn't wait for the snapshot after the first welcome", "src/NivaloReporter.cpp",
     "if (static_cast<int32_t>(_snapshotWelcomes.load(std::memory_order_acquire) - firstWelcome) < 0)",
     "if (false)", "nivalo_reporter_tests"),
    ("every call holds the sleep poll, not only the request's first", "src/NivaloReporter.cpp",
     "    if (!first)\n    {\n        return;\n    }", "    if (!first && false)\n    {\n        return;\n    }",
     "nivalo_reporter_tests"),
    ("the request's batch isn't posted at once", "src/NivaloReporter.cpp",
     "const bool posted = _batch.readings() == 0U || postBatch();", "const bool posted = _batch.readings() == 0U;",
     "nivalo_reporter_tests"),
    ("a set on its way doesn't hold the sleep poll", "src/NivaloSleep.cpp",
     "!facts.writingSet && !facts.readingsUnsent;", "!facts.readingsUnsent;", "nivalo_v12_sleep_tests"),
    ("a set on its way holds the board past the minute", "src/NivaloSleep.cpp",
     "const bool ownWork = facts.busy;", "const bool ownWork = facts.busy || facts.writingSet;", "nivalo_v12_sleep_tests"),
    ("after wait, the 5 s of quiet forgotten while the board isn't idle", "src/NivaloSleep.cpp",
     "        if (_phase == ASKED)\n        {\n            clearPoll();",
     "        if (_phase == ASKED || _phase == ANSWERED)\n        {\n            clearPoll();", "nivalo_v12_sleep_tests"),
    ("a written set the sketch hasn't copied isn't settling", "src/NivaloSettings.h",
     "return _pending || _generation.load(std::memory_order_acquire) != _reported;", "return _pending;",
     "nivalo_v12_settings_tests"),
    ("the readings queued for flash aren't written before a silent sleep", "src/NivaloDeviceSleep.cpp",
     "    settleReadings();\n    char wifi[24];", "    char wifi[24];", "nivalo_virtual_sleep_offline"),
]


def run(name, path, old, new, target):
    file = ROOT / path
    original = file.read_bytes()
    text = original.decode("utf-8")
    if text.count(old) != 1:
        print(f"NOT FOUND: {name}")
        return False
    file.write_bytes(text.replace(old, new, 1).encode("utf-8"))
    try:
        built = subprocess.run(["cmake", "--build", str(BUILD), "--target", target, "--parallel"],
                               capture_output=True, text=True)
        if built.returncode != 0:
            print(f"BUILD FAILED: {name}")
            print(built.stdout[-2000:], built.stderr[-2000:])
            return False
        # A virtual program runs without its board channel.
        environment = dict(os.environ, NIVALO_VIRTUAL_BOARD_SOCKET="")
        result = subprocess.run([str(BUILD / target)], capture_output=True, text=True, cwd=str(BUILD),
                                env=environment, timeout=60)
        last = (result.stdout or result.stderr).strip().splitlines()[-1:] or [""]
        print(f"{'caught' if result.returncode != 0 else 'MISSED'}: {name}: {last[0]}")
        return result.returncode != 0
    finally:
        file.write_bytes(original)


results = [run(*m) for m in MUTATIONS]
print(f"{sum(results)} of {len(results)} caught")
sys.exit(0 if all(results) else 1)
