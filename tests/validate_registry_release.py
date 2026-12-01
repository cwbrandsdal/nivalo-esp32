#!/usr/bin/env python3
"""Exercise registry release validation and staging without network access."""

from __future__ import annotations

import importlib.util
import json
import tempfile
from pathlib import Path


ROOT = Path(__file__).resolve().parents[1]
SCRIPT = ROOT / "scripts/prepare_registry_release.py"
SPEC = importlib.util.spec_from_file_location("prepare_registry_release", SCRIPT)
assert SPEC and SPEC.loader
release = importlib.util.module_from_spec(SPEC)
SPEC.loader.exec_module(release)


def expect_rejected(package: str, tag: str) -> None:
    try:
        release.validate(package, tag)
    except ValueError:
        return
    raise AssertionError(f"release unexpectedly accepted {package} {tag}")


def expect_stage_rejected(stage: Path) -> None:
    try:
        release.ensure_device_stage(stage, "nivalo-ci")
    except ValueError:
        return
    raise AssertionError("unsafe device stage unexpectedly passed structural validation")


def main() -> None:
    device_identity = release.release_identity("device")
    dap_identity = release.release_identity("dap")
    assert release.validate("device", device_identity["tag"]) == device_identity["version"]
    assert release.validate("dap", dap_identity["tag"]) == dap_identity["version"]
    expect_rejected("device", f"{device_identity['tag']}.unexpected")
    expect_rejected("dap", f"{dap_identity['tag']}.unexpected")

    with tempfile.TemporaryDirectory() as temporary:
        output = Path(temporary)
        device = release.stage_package(
            "device", device_identity["tag"], output, dap_owner="nivalo-ci"
        )
        dap = release.stage_package("dap", dap_identity["tag"], output)

        assert (device / "LICENSE").is_file()
        assert (device / "src/NivaloDevice.h").is_file()
        assert (device / "scripts/browser_flash_platformio.py").is_file()
        assert (device / "scripts/browser_flash_artifact.py").is_file()
        assert not (device / "tests").exists()
        assert not (device / "third_party").exists()

        bridge_path = device / "examples/Esp32Stm32Bridge/platformio.ini"
        bridge = bridge_path.read_text(encoding="utf-8")
        dependency = release.dap_registry_dependency("nivalo-ci")
        assert dependency == f"nivalo-ci/Nivalo Adafruit DAP@{dap_identity['version']}"

        bridge_path.write_text(
            bridge.replace(dependency, "nivalo-ci/Nivalo Adafruit DAP@1.8.3-nivalo.2"),
            encoding="utf-8",
        )
        expect_stage_rejected(device)
        bridge_path.write_text(bridge, encoding="utf-8")

        assert (device / "templates/platformio/src/main.cpp").is_file()
        assert (device / "scripts/render_template.py").is_file()
        template_path = device / "templates/platformio/platformio.ini"
        template = template_path.read_text(encoding="utf-8")
        # A template that would build against a floating branch, or without a kit, never ships.
        template_path.write_text(
            template.replace("#@NIVALO_SDK_COMMIT@", "#main"), encoding="utf-8"
        )
        expect_stage_rejected(device)
        template_path.write_text(
            template.replace("[env:esp32-c3-devkitm-1]", "[env:esp32-c3-other]"), encoding="utf-8"
        )
        expect_stage_rejected(device)
        template_path.write_text(template, encoding="utf-8")
        release.ensure_device_stage(device, "nivalo-ci")

        (device / "scripts/browser_flash_platformio.py").unlink()
        expect_stage_rejected(device)

        dap_manifest = json.loads((dap / "library.json").read_text(encoding="utf-8"))
        assert dap_manifest["name"] == "Nivalo Adafruit DAP"
        assert (dap / "license.txt").is_file()
        assert not any(path.is_symlink() for path in output.rglob("*"))

    print("validated fail-closed registry metadata, tags, and staging")


if __name__ == "__main__":
    main()
