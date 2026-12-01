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


class RenderedIdentityTests(unittest.TestCase):
    """The rendered src/nivalo_build_identity.cpp holds the render's own environment (#95) and identity, and nothing else (#80):
    a template whose copy already names a product (a project rendered into, say) never passes its
    values on to a render that names another or none."""

    def render(self, root: Path, *arguments: str) -> dict[str, str]:
        output = root / f"project-{len(list(root.iterdir()))}"
        subprocess.run(
            [sys.executable, str(root / "scripts/render_template.py"), "--output", str(output), "--sdk-path", str(ROOT),
             *arguments],
            check=True,
            capture_output=True,
        )
        text = (output / "src/nivalo_build_identity.cpp").read_text(encoding="utf-8")
        return dict(re.findall(r"^#define (NIVALO_\w+) (.+)$", text, re.MULTILINE))

    def test_a_render_replaces_the_values_it_finds(self) -> None:
        with tempfile.TemporaryDirectory() as temporary:
            root = Path(temporary)
            shutil.copytree(ROOT / "templates/platformio", root / "templates/platformio")
            (root / "scripts").mkdir()
            shutil.copy2(ROOT / "scripts/render_template.py", root / "scripts/render_template.py")
            (root / "templates/platformio/src/nivalo_build_identity.cpp").write_text(
                f'#define NIVALO_PRODUCT_ID "{STALE_PRODUCT}"\n#define NIVALO_SECURITY_VERSION 9\n'
                '#define NIVALO_IOT_FIRMWARE_VERSION "9.9.9"\n#include <NivaloBuildIdentity.h>\n',
                encoding="utf-8",
            )

            staging = {"NIVALO_IDENTITY_ENVIRONMENT_STAGING": "1"}
            self.assertEqual(self.render(root), staging, "a USB-only render kept another product's identity")
            self.assertEqual(
                self.render(root, "--board", "featheresp32", "--product-id", PRODUCT, "--security-version", "3"),
                {**staging, "NIVALO_PRODUCT_ID": f'"{PRODUCT}"', "NIVALO_SECURITY_VERSION": "3"},
            )
            self.assertEqual(self.render(root, "--firmware-version", "1.2.0"), {**staging, "NIVALO_IOT_FIRMWARE_VERSION": '"1.2.0"'})
            # #95: the file names the environment it was rendered for, and only that one.
            self.assertEqual(self.render(root, "--environment", "production"), {"NIVALO_IDENTITY_ENVIRONMENT_PRODUCTION": "1"})


if __name__ == "__main__":
    unittest.main()
