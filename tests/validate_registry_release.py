#!/usr/bin/env python3
"""Exercise registry release validation and staging without network access."""

from __future__ import annotations

import importlib.util
import json
import subprocess
import sys
import tempfile
from pathlib import Path


ROOT = Path(__file__).resolve().parents[1]
SCRIPT = ROOT / "scripts/prepare_registry_release.py"
SPEC = importlib.util.spec_from_file_location("prepare_registry_release", SCRIPT)
assert SPEC and SPEC.loader
release = importlib.util.module_from_spec(SPEC)
SPEC.loader.exec_module(release)
# Staging exports this commit's tree and stamps it into the archived template.
RELEASE_COMMIT = subprocess.run(
    ["git", "-C", str(ROOT), "rev-parse", "HEAD"], check=True, capture_output=True, text=True
).stdout.strip()
# Files in the working directory that are not the commit's: an ignored build output and an
# untracked source, in the device template and in the DAP source. None may enter an archive.
STRAYS = (
    ROOT / "templates/platformio/src/build/local.cpp",
    ROOT / "src/stray_untracked.cpp",
    ROOT / "third_party/adafruit-dap-nivalo/source/build/stray.cpp",
)


def expect_rejected(package: str, tag: str) -> None:
    try:
        release.validate(package, tag)
    except ValueError:
        return
    raise AssertionError(f"release unexpectedly accepted {package} {tag}")


def expect_stage_rejected(stage: Path) -> None:
    try:
        release.ensure_device_stage(stage, "nivalo-ci", RELEASE_COMMIT)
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
        try:
            release.stage_package("device", device_identity["tag"], output / "unpinned", "main", dap_owner="nivalo-ci")
        except ValueError:
            pass
        else:
            raise AssertionError("a device package was staged without a full release commit")
        # Only what this run created is removed afterwards: a directory it made, and a stray file it
        # created exclusively. An existing file at a stray path stops the run and is left alone.
        created: list[tuple[Path, bool]] = []
        try:
            for stray in STRAYS:
                for directory in reversed(stray.relative_to(ROOT).parents):
                    if not (ROOT / directory).exists():
                        (ROOT / directory).mkdir()
                        created.append((ROOT / directory, True))
                try:
                    handle = stray.open("x", encoding="utf-8")
                except FileExistsError:
                    raise AssertionError(f"{stray} already exists; move it away and run again") from None
                created.append((stray, False))
                with handle:
                    handle.write("#error stray file in a release\n")
            device = release.stage_package(
                "device", device_identity["tag"], output, RELEASE_COMMIT, dap_owner="nivalo-ci"
            )
            dap = release.stage_package("dap", dap_identity["tag"], output, RELEASE_COMMIT)
        finally:
            for path, directory in reversed(created):
                path.rmdir() if directory else path.unlink()
        for staged in (
            device / "templates/platformio/src/build",
            device / "src/stray_untracked.cpp",
            dap / "build",
        ):
            assert not staged.exists(), f"a file outside the release commit was staged: {staged}"

        # An invalid tag is refused before anything is cleared: the staged package survives.
        for package, identity, owner in (("device", device_identity, "nivalo-ci"), ("dap", dap_identity, None)):
            try:
                release.stage_package(package, f"{identity['tag']}.unexpected", output, RELEASE_COMMIT, dap_owner=owner)
            except ValueError:
                pass
            else:
                raise AssertionError(f"a {package} package was staged with an invalid tag")
        assert (device / "LICENSE").is_file(), "an invalid tag erased the staged device package"
        assert any(dap.iterdir()), "an invalid tag erased the staged DAP package"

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
        # The archived template names exactly the release commit; the repository's keeps the
        # placeholder.
        template_path = device / "templates/platformio/platformio.ini"
        template = template_path.read_text(encoding="utf-8")
        assert release.template_sdk_lines(template) == [
            f"sdk = {release.TEMPLATE_REPOSITORY}#{RELEASE_COMMIT}"
        ]
        assert release.template_sdk_lines(
            (ROOT / "templates/platformio/platformio.ini").read_text(encoding="utf-8")
        ) == [f"sdk = {release.TEMPLATE_REPOSITORY}#{release.TEMPLATE_PLACEHOLDER}"]
        # A template that would build against the placeholder, another commit, a floating branch,
        # or without a kit never ships.
        for tampered in (
            template.replace(RELEASE_COMMIT, release.TEMPLATE_PLACEHOLDER),
            template.replace(RELEASE_COMMIT, "f" * 40),
            template.replace(RELEASE_COMMIT, "main"),
            template.replace("[env:esp32-c3-devkitm-1]", "[env:esp32-c3-other]"),
        ):
            template_path.write_text(tampered, encoding="utf-8")
            expect_stage_rejected(device)
        template_path.write_text(template, encoding="utf-8")
        release.ensure_device_stage(device, "nivalo-ci", RELEASE_COMMIT)

        # The archived renderer keeps the archive's commit and refuses any other SDK.
        render = device / "scripts/render_template.py"
        rendered = output / "rendered"
        subprocess.run(
            [sys.executable, str(render), "--output", str(rendered), "--board", "featheresp32"],
            check=True,
            capture_output=True,
        )
        assert f"#{RELEASE_COMMIT}\n" in (rendered / "platformio.ini").read_text(encoding="utf-8")
        for other in (["--sdk-commit", "f" * 40], ["--sdk-path", str(ROOT)]):
            refused = subprocess.run(
                [sys.executable, str(render), "--output", str(output / "other"), *other],
                capture_output=True,
                text=True,
            )
            assert refused.returncode != 0 and "belongs to SDK commit" in refused.stderr, refused.stderr

        (device / "scripts/browser_flash_platformio.py").unlink()
        expect_stage_rejected(device)

        dap_manifest = json.loads((dap / "library.json").read_text(encoding="utf-8"))
        assert dap_manifest["name"] == "Nivalo Adafruit DAP"
        assert (dap / "license.txt").is_file()
        assert not any(path.is_symlink() for path in output.rglob("*"))

    print("validated fail-closed registry metadata, tags, and staging")


if __name__ == "__main__":
    main()
