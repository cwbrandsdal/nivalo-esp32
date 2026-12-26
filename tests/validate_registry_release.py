#!/usr/bin/env python3
"""Exercise registry release validation and staging without network access."""

from __future__ import annotations

import importlib.util
import os
import shutil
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
import pack_registry_archive  # noqa: E402  (scripts/ is on sys.path once the release module loads)
# Staging exports this commit's tree and stamps it into the archived template.
RELEASE_COMMIT = subprocess.run(
    ["git", "-C", str(ROOT), "rev-parse", "HEAD"], check=True, capture_output=True, text=True
).stdout.strip()
# Files in the working directory that are not the commit's: an ignored build output and an
# untracked source. Neither may enter an archive.
STRAYS = (
    ROOT / "templates/platformio/src/build/local.cpp",
    ROOT / "src/stray_untracked.cpp",
)


def expect_rejected(tag: str) -> None:
    try:
        release.validate(tag)
    except ValueError:
        return
    raise AssertionError(f"release unexpectedly accepted {tag}")


def expect_stage_rejected(stage: Path) -> None:
    try:
        release.ensure_device_stage(stage, RELEASE_COMMIT)
    except ValueError:
        return
    raise AssertionError("unsafe device stage unexpectedly passed structural validation")


def stage_fails(tag: str, output: Path, expected: type[BaseException]) -> str:
    try:
        release.stage_package(tag, output, RELEASE_COMMIT)
    except expected as error:
        return str(error)
    raise AssertionError(f"staging {tag} into {output} unexpectedly succeeded")


def snapshot(stage: Path) -> dict[str, bytes]:
    return {path.relative_to(stage).as_posix(): path.read_bytes() for path in stage.rglob("*") if path.is_file()}


def assert_no_temporaries(output: Path) -> None:
    leftovers = sorted(path.name for path in output.iterdir() if path.name.startswith("."))
    assert not leftovers, f"staging left temporary directories in {output}: {leftovers}"


def main() -> None:
    identity = release.release_identity()
    assert release.validate(identity["tag"]) == identity["version"]
    expect_rejected(f"{identity['tag']}.unexpected")

    with tempfile.TemporaryDirectory() as temporary:
        output = Path(temporary)
        try:
            release.stage_package(identity["tag"], output / "unpinned", "main")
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
            device = release.stage_package(identity["tag"], output, RELEASE_COMMIT)
        finally:
            for path, directory in reversed(created):
                path.rmdir() if directory else path.unlink()
        for staged in (device / "templates/platformio/src/build", device / "src/stray_untracked.cpp"):
            assert not staged.exists(), f"a file outside the release commit was staged: {staged}"

        # The stage carries the script's marker, which never enters an archive.
        assert (device / release.STAGE_MARKER).read_bytes() == release.stage_marker()
        assert device / release.STAGE_MARKER not in pack_registry_archive.archive_members(device)

        # A replacement is built fresh beside the stage and swapped in. A failure at any point (an
        # invalid tag, a commit without the template, a late structural check) leaves the previous
        # stage exactly as it was, and nothing else behind.
        before = snapshot(device)
        stage_fails(f"{identity['tag']}.unexpected", output, ValueError)
        export_tree, ensure_device_stage = release.export_tree, release.ensure_device_stage

        def export_without_template(commit: str, destination: Path) -> Path:
            tree = export_tree(commit, destination)
            shutil.rmtree(tree / "templates")
            return tree

        def late_failure(*arguments: object) -> None:
            raise ValueError("a late structural check failed")

        for name, replacement in (("export_tree", export_without_template), ("ensure_device_stage", late_failure)):
            setattr(release, name, replacement)
            try:
                stage_fails(identity["tag"], output, Exception)
            finally:
                release.export_tree, release.ensure_device_stage = export_tree, ensure_device_stage
        assert snapshot(device) == before
        assert_no_temporaries(output)
        # A successful replacement swaps the new stage in and removes the previous one.
        device = release.stage_package(identity["tag"], output, RELEASE_COMMIT)
        assert snapshot(device) == before
        assert_no_temporaries(output)

        # Only a real directory this script staged is ever replaced: not one without its marker, nor a file, nor
        # one whose marker is another's.
        foreign = output / "foreign"
        (foreign / "device").mkdir(parents=True)
        (foreign / "device/keep.txt").write_text("not a stage\n", encoding="utf-8")
        file_output = output / "file"
        file_output.mkdir()
        (file_output / "device").write_text("a file\n", encoding="utf-8")
        other = output / "other-marker"
        (other / "device").mkdir(parents=True)
        (other / "device" / release.STAGE_MARKER).write_bytes(b"nivalo registry stage v1: another\n")
        for stage_output in (foreign, file_output, other):
            message = stage_fails(identity["tag"], stage_output, ValueError)
            assert "is not a" in message and "this script staged" in message, message
        assert (foreign / "device/keep.txt").read_text(encoding="utf-8") == "not a stage\n"
        assert (file_output / "device").read_text(encoding="utf-8") == "a file\n"
        for stage_output in (foreign, file_output, other):
            assert_no_temporaries(stage_output)

        # A symlinked output or destination is refused, and what it points at is left alone.
        real = output / "real"
        real.mkdir()
        (real / "keep.txt").write_text("keep\n", encoding="utf-8")
        linked_output = output / "linked-output"
        linked_destination = output / "linked-destination"
        linked_destination.mkdir()
        try:
            linked_output.symlink_to(real, target_is_directory=True)
            # The link points at a real, marked stage: refused all the same.
            (linked_destination / "device").symlink_to(device, target_is_directory=True)
        except OSError:
            if os.name != "nt":
                raise
            print("note: this Windows account can't create symlinks; the symlink cases run in CI")
        else:
            assert "symlink" in stage_fails(identity["tag"], linked_output, ValueError)
            assert "is not a" in stage_fails(identity["tag"], linked_destination, ValueError)
            # The command line refuses a linked --output too: it must not resolve the link first.
            cli = subprocess.run(
                [sys.executable, str(ROOT / "scripts/prepare_registry_release.py"),
                 "--tag", identity["tag"], "--release-commit", RELEASE_COMMIT, "--output", str(linked_output)],
                capture_output=True, text=True,
            )
            assert cli.returncode != 0 and "symlink" in cli.stderr, cli.stderr
            # Nor an --output with "..", which after a link names another directory than abspath() would.
            dotted = subprocess.run(
                [sys.executable, str(ROOT / "scripts/prepare_registry_release.py"),
                 "--tag", identity["tag"], "--release-commit", RELEASE_COMMIT,
                 "--output", str(linked_output / ".." / "out")],
                capture_output=True, text=True,
            )
            assert dotted.returncode != 0 and "'..'" in dotted.stderr, dotted.stderr
            assert not (output / "out").exists()
            assert sorted(path.name for path in real.iterdir()) == ["keep.txt"]
            assert snapshot(device) == before
            assert_no_temporaries(linked_destination)
        finally:
            for link in (linked_output, linked_destination / "device"):
                if link.is_symlink():
                    link.unlink()

        # On Windows a directory junction isn't a symlink to Path.is_symlink(); it is refused the same way.
        if os.name == "nt":
            junction_output = output / "junction-destination"
            junction_output.mkdir()
            junction = junction_output / "device"
            subprocess.run(["cmd", "/c", "mklink", "/J", str(junction), str(device)], check=True, capture_output=True)
            try:
                assert "is not a" in stage_fails(identity["tag"], junction_output, ValueError)
                assert os.path.isjunction(junction)
                assert snapshot(device) == before
                assert_no_temporaries(junction_output)
            finally:
                if os.path.isjunction(junction):
                    os.rmdir(junction)  # removes the junction only, never its target

        assert (device / "LICENSE").is_file()
        assert (device / "src/NivaloDevice.h").is_file()
        assert not (device / "tests").exists()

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
        release.ensure_device_stage(device, RELEASE_COMMIT)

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

        standalone_path = device / "examples/Esp32Only/platformio.ini"
        standalone = standalone_path.read_bytes()
        standalone_path.unlink()
        expect_stage_rejected(device)
        standalone_path.write_bytes(standalone)
        assert not any(path.is_symlink() for path in output.rglob("*"))

    print("validated fail-closed registry metadata, tags, and staging")


if __name__ == "__main__":
    main()
