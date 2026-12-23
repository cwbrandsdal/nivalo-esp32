#!/usr/bin/env python3
"""Validate release metadata and create a minimal registry staging tree.

A package is staged from the release commit's Git tree (git archive), never from the working
directory, so an ignored, untracked or changed file can never enter a release archive. This script
performs no network operations. Publishing is deliberately left to the guarded GitHub Actions
workflow.
"""

from __future__ import annotations

import argparse
import io
import json
import os
import re
import shutil
import subprocess
import sys
import tarfile
import tempfile
from pathlib import Path

sys.path.insert(0, str(Path(__file__).resolve().parent))

from pack_registry_archive import STAGE_MARKER  # noqa: E402


ROOT = Path(__file__).resolve().parents[1]
PACKAGES = ("device", "dap")
DEVICE_RELEASE_SCRIPTS = (
    "browser_flash_artifact.py",
    "browser_flash_platformio.py",
    "inspect_firmware_image.py",
    # library.json's build script.
    "nivalo_sdk_commit.py",
    "render_template.py",
)
# The starter template's reference kits (templates/platformio, README "Starter template"). The
# repository's copy names the SDK by a placeholder; the release archive's names the release commit.
TEMPLATE_KITS = ("esp32", "esp32s2", "esp32s3", "esp32c3", "featheresp32", "esp32-s3-devkitc-1", "esp32-c3-devkitm-1")
TEMPLATE_REPOSITORY = "https://github.com/cwbrandsdal/nivalo-esp32.git"
TEMPLATE_PLACEHOLDER = "@NIVALO_SDK_COMMIT@"
COMMIT = re.compile(r"[0-9a-f]{40}")
DAP_LOCAL_SOURCE = "../../third_party/adafruit-dap-nivalo/source"
LOCAL_PORT_KEYS = {"upload_port", "monitor_port"}


def properties(path: Path) -> dict[str, str]:
    result: dict[str, str] = {}
    for raw in path.read_text(encoding="utf-8").splitlines():
        if raw and not raw.startswith("#") and "=" in raw:
            key, value = raw.split("=", 1)
            result[key] = value
    return result


def expected_tag(package: str, version: str) -> str:
    return f"v{version}" if package == "device" else f"dap-v{version}"


def dap_registry_dependency(owner: str, tree: Path = ROOT) -> str:
    if not re.fullmatch(r"[A-Za-z0-9][A-Za-z0-9_.-]*", owner):
        raise ValueError("DAP PlatformIO owner is required and has an invalid format")
    source = tree / "third_party/adafruit-dap-nivalo/source"
    manifest = json.loads((source / "library.json").read_text(encoding="utf-8"))
    fork = json.loads((source.parent / "fork-manifest.json").read_text(encoding="utf-8"))
    name = manifest.get("name")
    version = manifest.get("version")
    planned = fork.get("plannedPackage", {})
    if (
        name != "Nivalo Adafruit DAP"
        or not isinstance(version, str)
        or planned.get("platformioName") != name
        or planned.get("version") != version
        or planned.get("releaseTag") != expected_tag("dap", version)
    ):
        raise ValueError("DAP registry identity does not match the reviewed fork plan")
    return f"{owner}/{name}@{version}"


def validate(package: str, tag: str, tree: Path = ROOT) -> str:
    if package not in PACKAGES:
        raise ValueError(f"unsupported package: {package}")

    if package == "device":
        manifest_path = tree / "library.json"
        properties_path = tree / "library.properties"
        manifest = json.loads(manifest_path.read_text(encoding="utf-8"))
        metadata = properties(properties_path)
        if manifest["name"] != "NivaloDevice" or metadata["name"] != "NivaloDevice":
            raise ValueError("device package name mismatch")
        if manifest["version"] != metadata["version"]:
            raise ValueError("device version mismatch")
        if manifest["license"] != "MIT" or not (tree / "LICENSE").is_file():
            raise ValueError("device MIT license metadata/file mismatch")
        version = manifest["version"]
        # The version every boot banner prints.
        banner = re.findall(
            r'^#define NIVALO_LIBRARY_VERSION "([^"]*)"$',
            (tree / "src/NivaloConsole.h").read_text(encoding="utf-8"),
            flags=re.MULTILINE,
        )
        if banner != [version]:
            raise ValueError("device version mismatch: src/NivaloConsole.h NIVALO_LIBRARY_VERSION")
    else:
        source = tree / "third_party/adafruit-dap-nivalo/source"
        manifest = json.loads((source / "library.json").read_text(encoding="utf-8"))
        metadata = properties(source / "library.properties")
        fork = json.loads((source.parent / "fork-manifest.json").read_text(encoding="utf-8"))
        provenance = json.loads((source.parent / "upstream-provenance.json").read_text(encoding="utf-8"))
        if manifest["name"] != "Nivalo Adafruit DAP" or metadata["name"] != manifest["name"]:
            raise ValueError("DAP package name mismatch")
        if manifest["version"] != metadata["version"] or manifest["version"] != fork["plannedPackage"]["version"]:
            raise ValueError("DAP version mismatch")
        if manifest["license"] != "BSD-3-Clause":
            raise ValueError("unexpected DAP license metadata")
        expected_dependencies = {
            "Adafruit SPIFlash": "5.1.1",
            "SdFat - Adafruit Fork": "2.3.103",
            "Adafruit TinyUSB Library": "3.7.7",
            "MIDI Library": "5.0.2",
        }
        if {item["name"]: item["version"] for item in manifest["dependencies"]} != expected_dependencies:
            raise ValueError("unexpected DAP dependency graph")
        if provenance["commit"] != "8ca356d92e73d0d1005534030849e7ca37324805":
            raise ValueError("unexpected DAP upstream commit")
        if not (source / provenance["licenseFile"]).is_file():
            raise ValueError("DAP upstream license is missing")
        version = manifest["version"]

    wanted = expected_tag(package, version)
    if tag != wanted:
        raise ValueError(f"tag {tag!r} does not match metadata; expected {wanted!r}")
    if not re.fullmatch(r"(?:dap-)?v[0-9]+\.[0-9]+\.[0-9]+(?:-[0-9A-Za-z.-]+)?", tag):
        raise ValueError("release tag is not version-shaped")
    return version


def release_identity(package: str) -> dict[str, str]:
    if package == "device":
        manifest_path = ROOT / "library.json"
    elif package == "dap":
        manifest_path = ROOT / "third_party/adafruit-dap-nivalo/source/library.json"
    else:
        raise ValueError(f"unsupported package: {package}")
    version = json.loads(manifest_path.read_text(encoding="utf-8"))["version"]
    tag = expected_tag(package, version)
    validate(package, tag)
    return {
        "version": version,
        "tag": tag,
        "archive": f"{package}-{version}.tar.gz",
    }


def ensure_safe_stage(stage: Path) -> None:
    forbidden_names = {".git", ".pio", ".env", "nivalo_config.h"}
    for path in stage.rglob("*"):
        if path.name in forbidden_names or path.is_symlink():
            raise ValueError(f"unsafe release path: {path.relative_to(stage)}")
        if path.is_file():
            data = path.read_bytes()
            if b"-----BEGIN PRIVATE KEY-----" in data or b"-----BEGIN EC PRIVATE KEY-----" in data:
                raise ValueError(f"private key material in release: {path.relative_to(stage)}")


def normalize_registry_bridge_config(path: Path, dap_owner: str, tree: Path = ROOT) -> None:
    """Remove workstation-only settings and select the exact registry DAP package."""

    dependency = dap_registry_dependency(dap_owner, tree)
    source = path.read_text(encoding="utf-8")
    normalized_lines: list[str] = []
    for line in source.splitlines():
        stripped = line.strip()
        key = stripped.partition("=")[0].strip().lower()
        if key in LOCAL_PORT_KEYS:
            continue
        if stripped == f"-I{DAP_LOCAL_SOURCE}":
            continue
        if stripped == f"symlink://{DAP_LOCAL_SOURCE}":
            indentation = line[: len(line) - len(line.lstrip())]
            normalized_lines.append(f"{indentation}{dependency}")
            continue
        normalized_lines.append(line)

    normalized = "\n".join(normalized_lines) + "\n"
    path.write_text(normalized, encoding="utf-8", newline="\n")


def ensure_device_stage(stage: Path, dap_owner: str, sdk_commit: str, tree: Path = ROOT) -> None:
    browser_project = stage / "examples/Esp32Only"
    browser_config = browser_project / "platformio.ini"
    bridge_config = stage / "examples/Esp32Stm32Bridge/platformio.ini"
    expected_script = stage / "scripts/browser_flash_platformio.py"
    expected_helper = stage / "scripts/browser_flash_artifact.py"
    for required in (browser_config, bridge_config, expected_script, expected_helper):
        if not required.is_file():
            raise ValueError(f"device stage is missing {required.relative_to(stage)}")

    matches = re.findall(
        r"^\s*extra_scripts\s*=\s*post:([^\s]+)\s*$",
        browser_config.read_text(encoding="utf-8"),
        flags=re.MULTILINE,
    )
    if len(matches) != 1:
        raise ValueError("browser example must select exactly one post-build script")
    selected_script = (browser_project / matches[0]).resolve()
    if selected_script != expected_script.resolve():
        raise ValueError("browser example post-build script does not resolve inside the package")

    bridge = bridge_config.read_text(encoding="utf-8")
    normalized_local_path = bridge.replace("\\", "/")
    if "third_party/adafruit-dap-nivalo" in normalized_local_path:
        raise ValueError("registry bridge example retains a repository-local DAP path")
    for line in bridge.splitlines():
        key = line.strip().partition("=")[0].strip().lower()
        if key in LOCAL_PORT_KEYS:
            raise ValueError("registry bridge example retains a workstation serial port")
    dependency = dap_registry_dependency(dap_owner, tree)
    if sum(line.strip() == dependency for line in bridge.splitlines()) != 1:
        raise ValueError("registry bridge example must select the exact DAP package once")
    ensure_template_stage(stage, sdk_commit)


def template_sdk_lines(config: str) -> list[str]:
    return [line.strip() for line in config.splitlines() if line.strip().startswith("sdk")]


def stamp_template(stage: Path, sdk_commit: str) -> None:
    """Name the release commit as the archived template's SDK, in place of the placeholder."""

    path = stage / "templates/platformio/platformio.ini"
    config = path.read_text(encoding="utf-8")
    placeholder = f"sdk = {TEMPLATE_REPOSITORY}#{TEMPLATE_PLACEHOLDER}"
    if template_sdk_lines(config) != [placeholder] or config.count(placeholder) != 1:
        raise ValueError("the repository's template must name the SDK only as the commit placeholder")
    path.write_text(
        config.replace(placeholder, f"sdk = {TEMPLATE_REPOSITORY}#{sdk_commit}"), encoding="utf-8", newline="\n"
    )


def ensure_template_stage(stage: Path, sdk_commit: str) -> None:
    """The packaged starter template: every reference kit, Hello, and the release commit as its SDK."""

    template = stage / "templates/platformio"
    for name in ("platformio.ini", "nivalo.json", "src/main.cpp", "src/nivalo_build_identity.cpp"):
        if not (template / name).is_file():
            raise ValueError(f"device stage is missing templates/platformio/{name}")
    for name in ("render_template.py", "inspect_firmware_image.py"):
        if not (stage / "scripts" / name).is_file():
            raise ValueError(f"device stage is missing scripts/{name}")
    config = (template / "platformio.ini").read_text(encoding="utf-8")
    # Exactly the release commit: never the placeholder, a local path, a branch or another commit,
    # so the shipped template builds against the commit the archive was made from and nothing else.
    if template_sdk_lines(config) != [f"sdk = {TEMPLATE_REPOSITORY}#{sdk_commit}"]:
        raise ValueError("packaged template must name the SDK as exactly the release commit")
    for kit in TEMPLATE_KITS:
        if f"[env:{kit}]" not in config.splitlines():
            raise ValueError(f"packaged template is missing the {kit} environment")
    manifest = json.loads((template / "nivalo.json").read_text(encoding="utf-8"))
    if manifest.get("board") not in TEMPLATE_KITS or manifest.get("libraries") != []:
        raise ValueError("packaged template nivalo.json must name a reference kit and no libraries")


def export_tree(commit: str, destination: Path) -> Path:
    """The release commit's files exactly as committed (git archive), and nothing else."""

    if not COMMIT.fullmatch(commit):
        raise ValueError("the release commit must be a full 40-character commit SHA")
    archive = subprocess.run(
        ["git", "-C", str(ROOT), "archive", "--format=tar", commit],
        check=True,
        capture_output=True,
    ).stdout
    with tarfile.open(fileobj=io.BytesIO(archive)) as tree:
        tree.extractall(destination, filter="data")
    return destination


def stage_marker(package: str) -> bytes:
    return f"nivalo registry stage v1: {package}\n".encode("ascii")


def is_link(path: Path) -> bool:
    """A symlink, or on Windows a directory junction (which `is_symlink()` doesn't report)."""

    return path.is_symlink() or os.path.isjunction(path)


def ensure_replaceable(destination: Path, package: str) -> None:
    """Only a real directory this script staged for the same package is ever replaced or removed."""

    if not is_link(destination) and not destination.exists():
        return
    marker = destination / STAGE_MARKER
    if (
        is_link(destination)
        or not destination.is_dir()
        or is_link(marker)
        or not marker.is_file()
        or marker.read_bytes() != stage_marker(package)
    ):
        raise ValueError(
            f"{destination} exists and is not a {package} package this script staged: move it away and stage again"
        )


def stage_package(
    package: str, tag: str, output: Path, release_commit: str, dap_owner: str | None = None
) -> Path:
    """Build the package in a new directory inside `output`, verify it, then swap it into place.

    Any failure removes only that new directory, so a previously staged package stays as it was.
    """

    if package == "device" and dap_owner is None:
        raise ValueError("--dap-owner is required when staging the device package")
    if is_link(output):
        raise ValueError(f"the stage output {output} is a symlink or junction: name a real directory")
    destination = output / package
    ensure_replaceable(destination, package)
    output.mkdir(parents=True, exist_ok=True)
    building = Path(tempfile.mkdtemp(prefix=f".{package}-new-", dir=output))
    try:
        build_package(package, tag, building, release_commit, dap_owner)
        ensure_safe_stage(building)
        (building / STAGE_MARKER).write_bytes(stage_marker(package))
        ensure_replaceable(destination, package)
        previous = swap_into_place(building, destination)
    except BaseException:
        shutil.rmtree(building, ignore_errors=True)
        raise
    if previous is not None:
        shutil.rmtree(previous)
    return destination


def swap_into_place(building: Path, destination: Path) -> Path | None:
    """Rename the new package to `destination`; return the directory holding the previous one."""

    if not destination.exists():
        building.rename(destination)
        return None
    aside = Path(tempfile.mkdtemp(prefix=f".{destination.name}-old-", dir=destination.parent))
    destination.rename(aside / destination.name)
    try:
        building.rename(destination)
    except BaseException:
        (aside / destination.name).rename(destination)
        aside.rmdir()
        raise
    return aside


def build_package(
    package: str, tag: str, destination: Path, release_commit: str, dap_owner: str | None
) -> None:
    with tempfile.TemporaryDirectory(prefix="nivalo-release-tree-") as temporary:
        # Every staged file, the manifests that decide the bridge's DAP dependency included, comes
        # from the release commit's tree.
        tree = export_tree(release_commit, Path(temporary))
        validate(package, tag, tree)
        if package == "device":
            for name in ("library.json", "library.properties", "README.md", "LICENSE"):
                shutil.copy2(tree / name, destination / name)
            shutil.copytree(tree / "src", destination / "src")
            shutil.copytree(
                tree / "examples",
                destination / "examples",
                ignore=shutil.ignore_patterns(".pio", "nivalo_config.h"),
            )
            shutil.copytree(
                tree / "templates",
                destination / "templates",
                ignore=shutil.ignore_patterns(".pio"),
            )
            stamp_template(destination, release_commit)
            scripts = destination / "scripts"
            scripts.mkdir()
            for name in DEVICE_RELEASE_SCRIPTS:
                shutil.copy2(tree / "scripts" / name, scripts / name)
            normalize_registry_bridge_config(
                destination / "examples/Esp32Stm32Bridge/platformio.ini", dap_owner, tree
            )
            ensure_device_stage(destination, dap_owner, release_commit, tree)
        else:
            source = tree / "third_party/adafruit-dap-nivalo/source"
            for path in source.iterdir():
                target = destination / path.name
                shutil.copytree(path, target) if path.is_dir() else shutil.copy2(path, target)

def git(*arguments: str) -> str:
    return subprocess.run(
        ["git", "-C", str(ROOT), *arguments], check=True, capture_output=True, text=True
    ).stdout.strip()


def main() -> None:
    parser = argparse.ArgumentParser()
    parser.add_argument("--package", choices=PACKAGES, required=True)
    parser.add_argument("--tag")
    parser.add_argument("--dap-owner")
    parser.add_argument(
        "--release-commit",
        help="the release commit, whose Git tree is staged (and, for the device package, stamped into its "
        "template); must be this checkout's HEAD",
    )
    parser.add_argument("--identity-field", choices=("version", "tag", "archive"))
    parser.add_argument("--output", type=Path, default=ROOT / "dist/registry-stage")
    args = parser.parse_args()
    if args.identity_field:
        if args.tag:
            parser.error("--tag and --identity-field cannot be used together")
        print(release_identity(args.package)[args.identity_field])
        return
    if not args.tag:
        parser.error("--tag is required when staging a package")
    # The commit the rest of a release run checked out and built: never another one.
    head = git("rev-parse", "HEAD")
    if args.release_commit != head:
        parser.error(f"--release-commit must be this checkout's HEAD ({head})")
    # Absolute, but not resolved: resolving would follow a linked --output before stage_package can refuse it.
    # No "..": after a linked component it names a different directory than abspath() would.
    if ".." in args.output.parts:
        parser.error("--output must not contain '..': name the directory directly")
    stage = stage_package(
        args.package, args.tag, Path(os.path.abspath(args.output)), args.release_commit, dap_owner=args.dap_owner
    )
    print(stage)


if __name__ == "__main__":
    main()
