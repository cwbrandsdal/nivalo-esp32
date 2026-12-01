#!/usr/bin/env python3
"""Render the starter PlatformIO template (templates/platformio) into a project that builds.

Fills in the template's [nivalo] values: the SDK (a pinned commit of this repository, or a local
checkout for CI and development) and the environment. Writes the build's identity into
src/nivalo_build_identity.cpp: for an image that can update over the air the product's firmware
identity, and the version label. Optionally keeps only one board's environment. The SDK itself
checks every value while it builds (src/NivaloBuildConfig.h); this script only refuses values it
could not write safely.

The repository's template names its SDK by a placeholder. A release archive's template already
names its release commit; it renders only with that commit (--sdk-commit may be left out), never
with another commit or a local checkout.

  python scripts/render_template.py --output my-project --sdk-commit <40-character SHA> \
      --environment production --product-id <firmware product ID> --security-version 3 \
      --firmware-version 1.2.0 --board esp32-c3-devkitm-1
"""

from __future__ import annotations

import argparse
import json
from pathlib import Path
import re
import shutil


ROOT = Path(__file__).resolve().parents[1]
TEMPLATE = ROOT / "templates" / "platformio"
# The build's identity (NIVALO_IDENTITY_SOURCE=1), written whole from the arguments: whatever the
# template's copy holds is replaced, never merged. The template ships the USB-only file.
IDENTITY_SOURCE = Path("src") / "nivalo_build_identity.cpp"
IDENTITY_HEADER = (
    '// This build\'s identity (README, "Build identity"): the product it updates and its security version,\n'
    "// both or neither (an image that installs over USB only), and its version label (0.0.0-dev without\n"
    "// one). Rendering the project writes this file; everything else builds the same for every release.\n"
)
IDENTITY_INCLUDE = "#include <NivaloBuildIdentity.h>\n"
REPOSITORY = "https://github.com/cwbrandsdal/nivalo-esp32.git"
PLACEHOLDER = "@NIVALO_SDK_COMMIT@"
SHA = re.compile(r"^[0-9a-f]{40}$")
UUID = re.compile(r"^[0-9a-f]{8}-[0-9a-f]{4}-[0-9a-f]{4}-[0-9a-f]{4}-[0-9a-f]{12}$")
SECTION = re.compile(r"^\[([^\]]+)\]\s*$")
VERSION = re.compile(r"^[0-9A-Za-z][0-9A-Za-z._+-]{0,63}$")


class RenderError(ValueError):
    pass


def replace_value(text: str, key: str, value: str) -> str:
    """Replace the one `key = ...` line of the [nivalo] section (with its continuation lines)."""

    pattern = re.compile(rf"^{re.escape(key)} =[^\n]*\n(?:[ \t]+[^\n]*\n)*", re.MULTILINE)
    if len(pattern.findall(text)) != 1:
        raise RenderError(f"the template has no single [nivalo] {key} value")
    return pattern.sub(lambda _: f"{key} ={value}\n", text, count=1)


def keep_board(text: str, board: str) -> str:
    """Keep [env:<board>] and drop the other boards' sections, each with the comments above it."""

    blocks: list[list[str]] = [[]]
    for line in text.splitlines(keepends=True):
        match = SECTION.match(line)
        if match:
            # The comment block right above a section header belongs to that section.
            current = blocks[-1]
            split = len(current)
            while split > 0 and current[split - 1].startswith(";"):
                split -= 1
            blocks[-1] = current[:split]
            blocks.append(current[split:] + [line])
        else:
            blocks[-1].append(line)
    names = [SECTION.match(next(l for l in block if SECTION.match(l))).group(1) for block in blocks[1:]]
    if f"env:{board}" not in names:
        raise RenderError(f"the template has no environment for board {board}")
    kept = blocks[:1] + [
        block for block, name in zip(blocks[1:], names) if not name.startswith("env:") or name == f"env:{board}"
    ]
    rendered = "".join("".join(block) for block in kept)
    return re.sub(r"^default_envs = .*$", f"default_envs = {board}", rendered, count=1, flags=re.MULTILINE)


def template_commit(text: str) -> str | None:
    """None for the repository's template (the placeholder), or the release commit it names."""

    sdk_lines = [line for line in text.splitlines() if line.startswith("sdk =")]
    if sdk_lines == [f"sdk = {REPOSITORY}#{PLACEHOLDER}"]:
        return None
    if len(sdk_lines) == 1 and sdk_lines[0].startswith(f"sdk = {REPOSITORY}#") and SHA.match(sdk_lines[0].rsplit("#", 1)[1]):
        return sdk_lines[0].rsplit("#", 1)[1]
    raise RenderError(
        f"the template's sdk must be {REPOSITORY}#{PLACEHOLDER} or a release commit, never a local or floating reference"
    )


def render(arguments: argparse.Namespace) -> tuple[str, str]:
    """The rendered platformio.ini and src/nivalo_build_identity.cpp."""

    text = (TEMPLATE / "platformio.ini").read_text(encoding="utf-8")
    released = template_commit(text)
    if released is not None:
        # A release's template builds against its own commit only.
        if arguments.sdk_path is not None or arguments.sdk_commit not in (None, released):
            raise RenderError(f"this template belongs to SDK commit {released}: render it with that commit only")
        arguments.sdk_commit = released
    elif arguments.sdk_commit is None and arguments.sdk_path is None:
        raise RenderError("give --sdk-commit (the release's full commit SHA) or --sdk-path (a local checkout)")
    if arguments.sdk_commit is not None:
        if not SHA.match(arguments.sdk_commit):
            raise RenderError("--sdk-commit must be a full 40-character lowercase commit SHA")
        sdk = f" {REPOSITORY}#{arguments.sdk_commit}"
    else:
        sdk = f" symlink://{Path(arguments.sdk_path).resolve().as_posix()}"
    text = replace_value(text, "sdk", sdk)
    text = replace_value(text, "environment_flag", f" -DNIVALO_ENVIRONMENT_{arguments.environment.upper()}=1")

    # The environment the identity is for (#95): NivaloBuildIdentity.h refuses it in another one's build.
    defines = f"#define NIVALO_IDENTITY_ENVIRONMENT_{arguments.environment.upper()} 1\n"
    if (arguments.product_id is None) != (arguments.security_version is None):
        raise RenderError("give --product-id and --security-version together, or neither for a USB-only image")
    if arguments.product_id is not None:
        # A product's firmware identity belongs to one board and its wiring: never several at once.
        if arguments.board is None:
            raise RenderError("a product-bound render needs --board: one firmware identity per board and wiring")
        if not UUID.match(arguments.product_id):
            raise RenderError("--product-id must be the product's lowercase firmware product UUID")
        if not 1 <= arguments.security_version <= 2147483647:
            raise RenderError("--security-version must be from 1 to 2147483647")
        defines += f'#define NIVALO_PRODUCT_ID "{arguments.product_id}"\n'
        defines += f"#define NIVALO_SECURITY_VERSION {arguments.security_version}\n"
    if arguments.firmware_version is not None:
        # The console and Nivalo Build take the same labels: no space, quote or backslash.
        if not VERSION.match(arguments.firmware_version):
            raise RenderError("--firmware-version takes 1-64 letters, digits and . _ + -, such as 1.2.0")
        defines += f'#define NIVALO_IOT_FIRMWARE_VERSION "{arguments.firmware_version}"\n'
    identity = IDENTITY_HEADER + defines + IDENTITY_INCLUDE

    if arguments.board is not None:
        text = keep_board(text, arguments.board)
    return text, identity


def main() -> int:
    parser = argparse.ArgumentParser(description=__doc__.splitlines()[0])
    parser.add_argument("--output", type=Path, required=True, help="new project directory (must not exist)")
    sdk = parser.add_mutually_exclusive_group()
    sdk.add_argument("--sdk-commit", help="full commit SHA of the SDK release")
    sdk.add_argument("--sdk-path", help="local SDK checkout, for CI and development")
    parser.add_argument("--environment", choices=("staging", "production"), default="staging")
    parser.add_argument("--product-id")
    parser.add_argument("--security-version", type=int)
    parser.add_argument("--firmware-version")
    parser.add_argument("--board", help="keep only this PlatformIO environment, for example featheresp32")
    arguments = parser.parse_args()
    try:
        text, identity = render(arguments)
    except (RenderError, OSError) as error:
        raise SystemExit(f"render_template: {error}")
    if arguments.output.exists():
        raise SystemExit(f"render_template: {arguments.output} already exists")
    shutil.copytree(TEMPLATE, arguments.output, ignore=shutil.ignore_patterns(".pio"))
    (arguments.output / "platformio.ini").write_text(text, encoding="utf-8", newline="\n")
    (arguments.output / IDENTITY_SOURCE).write_text(identity, encoding="utf-8", newline="\n")
    if arguments.board is not None:
        manifest = json.loads((TEMPLATE / "nivalo.json").read_text(encoding="utf-8"))
        manifest["board"] = arguments.board
        (arguments.output / "nivalo.json").write_text(
            json.dumps(manifest, separators=(",", ":")) + "\n", encoding="utf-8", newline="\n"
        )
    print(f"rendered {arguments.output}")
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
