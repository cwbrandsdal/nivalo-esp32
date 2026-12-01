from __future__ import annotations

import re
import shutil
import subprocess
import sys
import tempfile
import unittest
from pathlib import Path


ROOT = Path(__file__).resolve().parents[1]
STALE_PRODUCT = "11111111-1111-4111-8111-111111111111"
PRODUCT = "0b6f3c1e-8f0a-4d2b-9c3e-5a7d1f2e4b6c"
INCLUDE = "#include <NivaloBuildIdentity.h>\n"
STAGING = ("NIVALO_IDENTITY_ENVIRONMENT_STAGING", "1")


def defines(source: str) -> list[tuple[str, str]]:
    """Every active #define of a C++ source, in order, duplicates included: comments are dropped first (string literals
    are kept whole), and a directive may have spaces around its '#'."""
    # A comment becomes spaces, its line ends kept, so no two lines join.
    code = re.sub(r'"(?:\\.|[^"\\\n])*"|//[^\n]*|/\*.*?\*/',
                  lambda match: match.group(0) if match.group(0).startswith('"') else re.sub(r"[^\n]", " ", match.group(0)),
                  source, flags=re.DOTALL)
    return [(name, value.strip()) for name, value in
            re.findall(r"^[ \t]*#[ \t]*define[ \t]+(NIVALO_\w+)[ \t]+(.*?)[ \t]*$", code, re.MULTILINE)]


class RenderedIdentityTests(unittest.TestCase):
    """The rendered src/nivalo_build_identity.cpp holds the render's own environment (#95) and identity, and nothing else (#80):
    a template whose copy already names an environment and a product (a project rendered into, say) never passes them
    on to a render that names another or none."""

    def render(self, root: Path, *arguments: str) -> list[tuple[str, str]]:
        """Every active #define of the rendered identity file, in order, duplicates included."""
        output = root / f"project-{len(list(root.iterdir()))}"
        subprocess.run(
            [sys.executable, str(root / "scripts/render_template.py"), "--output", str(output), "--sdk-path", str(ROOT),
             *arguments],
            check=True,
            capture_output=True,
        )
        return defines((output / "src/nivalo_build_identity.cpp").read_text(encoding="utf-8"))

    def test_the_parser_reads_only_active_directives(self) -> None:
        source = ('#define NIVALO_A 1\n'
                  '  #  define NIVALO_B "x" // a comment\n'
                  '// #define NIVALO_C 1\n'
                  '/* #define NIVALO_D 1\n#define NIVALO_E 1 */\n'
                  '#define NIVALO_F "a//b" /* trailing */\n')
        self.assertEqual(defines(source), [("NIVALO_A", "1"), ("NIVALO_B", '"x"'), ("NIVALO_F", '"a//b"')])

    def test_a_render_replaces_the_values_it_finds(self) -> None:
        with tempfile.TemporaryDirectory() as temporary:
            root = Path(temporary)
            shutil.copytree(ROOT / "templates/platformio", root / "templates/platformio")
            (root / "scripts").mkdir()
            shutil.copy2(ROOT / "scripts/render_template.py", root / "scripts/render_template.py")
            # The shipped file, with its staging marker, and another product's values added (#99).
            identity = root / "templates/platformio/src/nivalo_build_identity.cpp"
            shipped = identity.read_text(encoding="utf-8")
            # Its marker is an active directive, the only one: a commented-out one would test nothing.
            self.assertEqual(defines(shipped), [STAGING])
            self.assertEqual(shipped.count(INCLUDE), 1)
            identity.write_text(
                shipped.replace(INCLUDE, f'#define NIVALO_PRODUCT_ID "{STALE_PRODUCT}"\n#define NIVALO_SECURITY_VERSION 9\n'
                                         f'#define NIVALO_IOT_FIRMWARE_VERSION "9.9.9"\n{INCLUDE}'),
                encoding="utf-8",
            )

            staging = [STAGING]
            self.assertEqual(self.render(root), staging, "a USB-only render kept another product's identity")
            self.assertEqual(
                self.render(root, "--board", "featheresp32", "--product-id", PRODUCT, "--security-version", "3"),
                staging + [("NIVALO_PRODUCT_ID", f'"{PRODUCT}"'), ("NIVALO_SECURITY_VERSION", "3")],
            )
            self.assertEqual(self.render(root, "--firmware-version", "1.2.0"), staging + [("NIVALO_IOT_FIRMWARE_VERSION", '"1.2.0"')])
            # #95: the file names the environment it was rendered for, and only that one: a production render replaces
            # the template's staging marker.
            production = self.render(root, "--environment", "production")
            markers = [name for name, _ in production if name.startswith("NIVALO_IDENTITY_ENVIRONMENT_")]
            self.assertEqual(markers, ["NIVALO_IDENTITY_ENVIRONMENT_PRODUCTION"], "a production render kept another marker")
            self.assertEqual(production, [("NIVALO_IDENTITY_ENVIRONMENT_PRODUCTION", "1")])


if __name__ == "__main__":
    unittest.main()
