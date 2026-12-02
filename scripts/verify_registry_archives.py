#!/usr/bin/env python3
"""Build clean PlatformIO consumers from the exact registry archives."""

from __future__ import annotations

import argparse
import json
import os
import re
import shutil
import subprocess
import sys
import tarfile
import tempfile
import time
from pathlib import Path

sys.path.insert(0, str(Path(__file__).resolve().parent))

from browser_flash_artifact import inspect_artifact  # noqa: E402


DEVICE_LOCAL_DEPENDENCY = "symlink://../.."
PINNED_PLATFORM = "espressif32@7.0.1"
# The packaged starter template's environments, the chip targets and the reference kits, and the chip
# each builds for.
TEMPLATE_KITS = (
    ("esp32", "esp32"),
    ("esp32s2", "esp32s2"),
    ("esp32s3", "esp32s3"),
    ("esp32c3", "esp32c3"),
    ("featheresp32", "esp32"),
    ("esp32-s3-devkitc-1", "esp32s3"),
    ("esp32-c3-devkitm-1", "esp32c3"),
)
TEMPLATE_REPOSITORY = "https://github.com/cwbrandsdal/nivalo-esp32.git"
TEMPLATE_SDK = re.compile(rf"^sdk = {re.escape(TEMPLATE_REPOSITORY)}#([0-9a-f]{{40}})$")


def git(directory: Path, *arguments: str) -> str:
    return subprocess.run(
        ["git", "-C", str(directory), *arguments], check=True, capture_output=True, text=True
    ).stdout.strip()


def archived_template_commit(template: Path) -> str:
    """The release commit the archived template names as its SDK: exactly one, never a placeholder."""

    lines = [line.strip() for line in (template / "platformio.ini").read_text(encoding="utf-8").splitlines()]
    commits = [match.group(1) for match in map(TEMPLATE_SDK.match, lines) if match]
    if len(commits) != 1 or sum(line.startswith("sdk") for line in lines) != 1:
        raise ValueError("the archived template does not name exactly one release commit as its SDK")
    return commits[0]


def resolved_sdk(project: Path, environment: str) -> dict[str, str]:
    """The NivaloDevice package PlatformIO installed for environment: its record, version and clone."""

    found = []
    libraries = project / ".pio/libdeps" / environment
    # A registry package keeps its record in <package>/.piopm; a git one keeps its clone and puts
    # the record in <package>/.git/.piopm.
    for metadata in [*libraries.glob("*/.piopm"), *libraries.glob("*/.git/.piopm")]:
        package = json.loads(metadata.read_text(encoding="utf-8"))
        if package.get("name") != "NivaloDevice":
            continue
        directory = metadata.parent.parent if metadata.parent.name == ".git" else metadata.parent
        manifest = json.loads((directory / "library.json").read_text(encoding="utf-8"))
        clone = (directory / ".git").is_dir()
        found.append(
            {
                "uri": package.get("spec", {}).get("uri") or "",
                "installed": package.get("version") or "",
                "version": manifest.get("version") or "",
                "head": git(directory, "rev-parse", "HEAD") if clone else "",
                "changes": git(directory, "status", "--porcelain", "--untracked-files=no") if clone else "",
            }
        )
    if len(found) != 1:
        raise ValueError(f"{environment}: expected one NivaloDevice package, found {len(found)}")
    return found[0]


def check_resolution(sdk: dict[str, str], commit: str, version: str, environment: str) -> None:
    # PlatformIO records a git package's source as git+<url>#<ref> and its version as
    # <library.json version>+sha.<short commit>; the clone it built must be at that commit, unchanged.
    if sdk["uri"] != f"git+{TEMPLATE_REPOSITORY}#{commit}":
        raise ValueError(f"{environment}: the SDK came from {sdk['uri']!r}, not {TEMPLATE_REPOSITORY}#{commit}")
    if sdk["head"] != commit or sdk["changes"]:
        raise ValueError(f"{environment}: the SDK's clone is at {sdk['head'] or 'no commit'}, not {commit} unchanged")
    if sdk["version"] != version:
        raise ValueError(f"{environment}: the SDK's library.json says {sdk['version']}, not {version}")
    if not sdk["installed"].startswith(f"{version}+sha.") or not commit.startswith(sdk["installed"].split("+sha.", 1)[1]):
        raise ValueError(f"{environment}: PlatformIO installed {sdk['installed']!r}, not {version} at {commit}")


def build_archived_template(
    extracted: Path, root: Path, pio: str, environment: dict[str, str] | None
) -> str:
    """Build the archived template exactly as shipped, on every reference kit.

    Its SDK is the release commit it names, from GitHub: each build must resolve exactly that
    commit and the archive's version, and produce a USB-only image for its chip that fits both OTA
    slots (checked by the archived inspector). Returns the commit.
    """

    template = extracted / "templates/platformio"
    commit = archived_template_commit(template)
    version = json.loads((extracted / "library.json").read_text(encoding="utf-8"))["version"]
    project = root / "template-consumer"
    shutil.copytree(template, project)
    run(
        pio,
        "run",
        "--project-dir",
        str(project),
        *[option for kit, _ in TEMPLATE_KITS for option in ("--environment", kit)],
        "--jobs",
        "1",
        environment=environment,
    )
    for kit, chip in TEMPLATE_KITS:
        check_resolution(resolved_sdk(project, kit), commit, version, kit)
        run(
            sys.executable,
            str(extracted / "scripts/inspect_firmware_image.py"),
            str(project / ".pio/build" / kit),
            "--chip",
            chip,
        )
    return commit


def extract_archive(archive: Path, destination: Path) -> None:
    try:
        destination.mkdir(parents=True)
    except FileExistsError as error:
        raise ValueError(f"archive destination already exists: {destination}") from error
    destination_root = destination.resolve()
    with tarfile.open(archive, "r:gz") as package:
        for member in package.getmembers():
            if member.issym() or member.islnk() or member.isdev():
                raise ValueError(f"unsafe archive member: {member.name}")
            target = (destination / member.name).resolve()
            if target != destination_root and destination_root not in target.parents:
                raise ValueError(f"archive path escapes destination: {member.name}")
        package.extractall(destination, filter="data")


def replace_once(path: Path, old: str, new: str) -> None:
    source = path.read_text(encoding="utf-8")
    if source.count(old) != 1:
        raise ValueError(f"expected exactly one {old!r} in {path}")
    path.write_text(source.replace(old, new), encoding="utf-8", newline="\n")


def run(*arguments: str, environment: dict[str, str] | None = None) -> None:
    subprocess.run(arguments, check=True, env=environment)


def platformio_file_uri(path: Path) -> str:
    # PlatformIO 6.1 on Windows treats RFC 8089 file:///C:/... as /C:/...
    # but accepts its documented file://C:/... package spelling.
    if os.name == "nt":
        return f"file://{path.as_posix()}"
    return path.as_uri()


def fresh_platformio_environment(core_dir: Path | None) -> dict[str, str] | None:
    if core_dir is None:
        return None
    core_dir = core_dir.resolve()
    if core_dir.exists() and any(core_dir.iterdir()):
        raise ValueError(f"PlatformIO core directory is not empty: {core_dir}")
    core_dir.mkdir(parents=True, exist_ok=True)
    environment = os.environ.copy()
    environment["PLATFORMIO_CORE_DIR"] = str(core_dir)
    return environment


def preflight_windows_toolchain(
    core_dir: Path | None,
    environment: dict[str, str] | None,
    attempts: int = 3,
    windows: bool | None = None,
) -> None:
    if windows is None:
        windows = os.name == "nt"
    if not windows or core_dir is None or environment is None:
        return
    compiler = (
        core_dir.resolve()
        / "packages/toolchain-xtensa-esp32/bin/xtensa-esp32-elf-g++.exe"
    )
    if not compiler.is_file():
        raise FileNotFoundError(
            f"fresh PlatformIO toolchain is missing {compiler.name}"
        )
    last_error = ""
    with tempfile.TemporaryDirectory(prefix="nivalo-toolchain-preflight-") as temporary:
        source = Path(temporary) / "preflight.cpp"
        output = Path(temporary) / "preflight.o"
        source.write_text("int nivalo_registry_preflight = 1;\n", encoding="ascii")
        for attempt in range(attempts):
            completed = subprocess.run(
                [str(compiler), "-c", str(source), "-o", str(output)],
                check=False,
                capture_output=True,
                text=True,
                env=environment,
            )
            if completed.returncode == 0 and output.is_file():
                return
            last_error = completed.stderr.strip()
            time.sleep(0.25 * (attempt + 1))
    raise RuntimeError(
        "fresh PlatformIO compiler preflight failed after "
        f"{attempts} attempts: {last_error}"
    )


def build_archives(
    device_archive: Path, dap_archive: Path, fresh_core_dir: Path | None = None
) -> None:
    pio = shutil.which("pio") or shutil.which("platformio")
    if not pio:
        raise RuntimeError("PlatformIO CLI is not available")

    device_archive = device_archive.resolve()
    dap_archive = dap_archive.resolve()
    if not device_archive.is_file() or not dap_archive.is_file():
        raise FileNotFoundError("both device and DAP archives are required")

    environment = fresh_platformio_environment(fresh_core_dir)
    if environment is not None:
        # Separate installation from compilation and prove the newly extracted
        # Windows compiler subprocess chain is ready before a package build.
        run(
            pio,
            "pkg",
            "install",
            "--global",
            "--platform",
            PINNED_PLATFORM,
            environment=environment,
        )
        preflight_windows_toolchain(fresh_core_dir, environment)
    with tempfile.TemporaryDirectory(prefix="nivalo-registry-consumer-") as temporary:
        root = Path(temporary)
        extracted = root / "device-package"
        extracted_dap = root / "dap-package"
        extract_archive(device_archive, extracted)
        extract_archive(dap_archive, extracted_dap)
        dap_manifest = json.loads(
            (extracted_dap / "library.json").read_text(encoding="utf-8")
        )
        dap_suffix = f"/{dap_manifest['name']}@{dap_manifest['version']}"

        browser_project = extracted / "examples/Esp32Only"
        run(
            pio,
            "run",
            "--project-dir",
            str(browser_project),
            "--environment",
            "featheresp32-browser-provisioning",
            "--jobs",
            "1",
            environment=environment,
        )
        merged = (
            browser_project
            / ".pio/build/featheresp32-browser-provisioning/nivalo-provisioning.merged.bin"
        )
        if not merged.is_file():
            raise FileNotFoundError(f"packaged browser build did not create {merged.name}")
        inspection = inspect_artifact(merged.read_bytes())
        print(
            f"inspected packaged browser artifact: {inspection['artifactSizeBytes']} bytes, "
            f"sha256={inspection['artifactSha256']}"
        )

        standalone = root / "standalone-consumer"
        shutil.copytree(extracted / "examples/Esp32Only", standalone)
        shutil.rmtree(standalone / ".pio", ignore_errors=True)
        replace_once(
            standalone / "platformio.ini",
            DEVICE_LOCAL_DEPENDENCY,
            platformio_file_uri(device_archive),
        )
        # The default standalone consumer: Hello (Nivalo.h) on the Feather.
        run(
            pio,
            "run",
            "--project-dir",
            str(standalone),
            "--environment",
            "featheresp32",
            "--jobs",
            "1",
            environment=environment,
        )

        # The starter template exactly as the archive ships it, against the release commit it names.
        commit = build_archived_template(extracted, root, pio, environment)
        print(f"built the archived starter template on {len(TEMPLATE_KITS)} kits from {TEMPLATE_REPOSITORY}#{commit}")

        bridge = root / "bridge-consumer"
        shutil.copytree(extracted / "examples/Esp32Stm32Bridge", bridge)
        bridge_config = bridge / "platformio.ini"
        dap_dependencies = [
            line.strip()
            for line in bridge_config.read_text(encoding="utf-8").splitlines()
            if line.strip().endswith(dap_suffix)
        ]
        if len(dap_dependencies) != 1 or "/" not in dap_dependencies[0]:
            raise ValueError("bridge must select one owner-qualified exact DAP dependency")
        dap_dependency = dap_dependencies[0]
        replace_once(
            bridge_config,
            DEVICE_LOCAL_DEPENDENCY,
            platformio_file_uri(device_archive),
        )
        replace_once(
            bridge_config,
            dap_dependency,
            platformio_file_uri(dap_archive),
        )
        run(
            pio,
            "run",
            "--project-dir",
            str(bridge),
            "--environment",
            "featheresp32",
            "--jobs",
            "1",
            environment=environment,
        )


def main() -> None:
    parser = argparse.ArgumentParser()
    parser.add_argument("--device", type=Path, required=True)
    parser.add_argument("--dap", type=Path, required=True)
    parser.add_argument(
        "--fresh-core-dir",
        type=Path,
        help="require and use an empty PlatformIO core/cache directory",
    )
    args = parser.parse_args()
    build_archives(args.device, args.dap, fresh_core_dir=args.fresh_core_dir)
    print("verified browser, standalone, archived template (three kits), and bridge builds from exact registry archives")


if __name__ == "__main__":
    main()
