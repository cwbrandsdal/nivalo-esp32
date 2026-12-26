#!/usr/bin/env python3
"""Validate release metadata and create a minimal registry staging tree of the device library.

The package is staged from the release commit's Git tree (git archive), never from the working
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
# The staged package's directory in --output, and its archive's name.
PACKAGE = "device"
DEVICE_RELEASE_SCRIPTS = (
    "inspect_firmware_image.py",
    # library.json's build script.
    "nivalo_sdk_commit.py",
    "render_template.py",
)
# The starter template's reference kits (templates/platformio, README "Starter template"). The
# repository's copy names the SDK by a placeholder; the release archive's names the release commit.
TEMPLATE_KITS = (
    "esp32", "esp32s2", "esp32s3", "esp32c3", "esp32c6", "featheresp32", "esp32-s3-devkitc-1", "esp32-c3-devkitm-1"
)
TEMPLATE_REPOSITORY = "https://github.com/cwbrandsdal/nivalo-esp32.git"
TEMPLATE_PLACEHOLDER = "@NIVALO_SDK_COMMIT@"
COMMIT = re.compile(r"[0-9a-f]{40}")


def properties(path: Path) -> dict[str, str]:
    result: dict[str, str] = {}
    for raw in path.read_text(encoding="utf-8").splitlines():
        if raw and not raw.startswith("#") and "=" in raw:
            key, value = raw.split("=", 1)
            result[key] = value
    return result


def expected_tag(version: str) -> str:
    return f"v{version}"


def validate(tag: str, tree: Path = ROOT) -> str:
    manifest = json.loads((tree / "library.json").read_text(encoding="utf-8"))
    metadata = properties(tree / "library.properties")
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

    wanted = expected_tag(version)
    if tag != wanted:
        raise ValueError(f"tag {tag!r} does not match metadata; expected {wanted!r}")
    if not re.fullmatch(r"v[0-9]+\.[0-9]+\.[0-9]+(?:-[0-9A-Za-z.-]+)?", tag):
        raise ValueError("release tag is not version-shaped")
    return version


def release_identity() -> dict[str, str]:
    version = json.loads((ROOT / "library.json").read_text(encoding="utf-8"))["version"]
    tag = expected_tag(version)
    validate(tag)
    return {
        "version": version,
        "tag": tag,
        "archive": f"{PACKAGE}-{version}.tar.gz",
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


def ensure_device_stage(stage: Path, sdk_commit: str) -> None:
    standalone_config = stage / "examples/Esp32Only/platformio.ini"
    if not standalone_config.is_file():
        raise ValueError(f"device stage is missing {standalone_config.relative_to(stage)}")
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


def stage_marker() -> bytes:
    return f"nivalo registry stage v1: {PACKAGE}\n".encode("ascii")


def is_link(path: Path) -> bool:
    """A symlink, or on Windows a directory junction (which `is_symlink()` doesn't report)."""

    return path.is_symlink() or os.path.isjunction(path)


def ensure_replaceable(destination: Path) -> None:
    """Only a real directory this script staged is ever replaced or removed."""

    if not is_link(destination) and not destination.exists():
        return
    marker = destination / STAGE_MARKER
    if (
        is_link(destination)
        or not destination.is_dir()
        or is_link(marker)
        or not marker.is_file()
        or marker.read_bytes() != stage_marker()
    ):
        raise ValueError(
            f"{destination} exists and is not a package this script staged: move it away and stage again"
        )


def stage_package(tag: str, output: Path, release_commit: str) -> Path:
    """Build the package in a new directory inside `output`, verify it, then swap it into place.

    Any failure removes only that new directory, so a previously staged package stays as it was.
    """

    if is_link(output):
        raise ValueError(f"the stage output {output} is a symlink or junction: name a real directory")
    destination = output / PACKAGE
    ensure_replaceable(destination)
    output.mkdir(parents=True, exist_ok=True)
    building = Path(tempfile.mkdtemp(prefix=f".{PACKAGE}-new-", dir=output))
    try:
        build_package(tag, building, release_commit)
        ensure_safe_stage(building)
        (building / STAGE_MARKER).write_bytes(stage_marker())
        ensure_replaceable(destination)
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


def build_package(tag: str, destination: Path, release_commit: str) -> None:
    with tempfile.TemporaryDirectory(prefix="nivalo-release-tree-") as temporary:
        # Every staged file comes from the release commit's tree.
        tree = export_tree(release_commit, Path(temporary))
        validate(tag, tree)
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
        ensure_device_stage(destination, release_commit)


def git(*arguments: str) -> str:
    return subprocess.run(
        ["git", "-C", str(ROOT), *arguments], check=True, capture_output=True, text=True
    ).stdout.strip()


def main() -> None:
    parser = argparse.ArgumentParser()
    parser.add_argument("--tag")
    parser.add_argument(
        "--release-commit",
        help="the release commit, whose Git tree is staged and stamped into its template; must be this checkout's HEAD",
    )
    parser.add_argument("--identity-field", choices=("version", "tag", "archive"))
    parser.add_argument("--output", type=Path, default=ROOT / "dist/registry-stage")
    args = parser.parse_args()
    if args.identity_field:
        if args.tag:
            parser.error("--tag and --identity-field cannot be used together")
        print(release_identity()[args.identity_field])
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
    stage = stage_package(args.tag, Path(os.path.abspath(args.output)), args.release_commit)
    print(stage)


if __name__ == "__main__":
    main()
