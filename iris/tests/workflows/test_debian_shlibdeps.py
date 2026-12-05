"""Exercise the real debhelper dependency recipe without building Iris."""
import json
import os
from pathlib import Path
import shutil
import subprocess
import tempfile
import unittest

ROOT = Path(__file__).resolve().parents[2]


@unittest.skipUnless(shutil.which("make") and Path("/usr/share/dpkg/pkg-info.mk").is_file(),
                     "GNU make and dpkg development files required")
class DebianShlibdeps(unittest.TestCase):
    def test_dependency_floors_are_expanded_by_the_shell(self):
        with tempfile.TemporaryDirectory() as directory:
            root = Path(directory)
            debian = root / "debian"
            debian.mkdir()
            shutil.copyfile(ROOT / "debian/rules", debian / "rules")
            shutil.copyfile(ROOT / "debian/changelog", debian / "changelog")
            versions = {"qca": {"minimum_version": "3.2.7"},
                        "jdns": {"minimum_version": "3.1.8"}}
            (root / "dependencies.lock.json").write_text(json.dumps(versions))
            stub = root / "dh_shlibdeps"
            stub.write_text("#!/bin/sh\nset -eu\ncp debian/shlibs.local observed-shlibs\n")
            stub.chmod(0o755)
            env = dict(os.environ, PATH=str(root) + os.pathsep + os.environ["PATH"])
            result = subprocess.run(["make", "-f", "debian/rules", "override_dh_shlibdeps"],
                                    cwd=root, env=env, text=True, capture_output=True, timeout=30)
            self.assertEqual(result.returncode, 0, result.stdout + result.stderr)
            self.assertEqual((root / "observed-shlibs").read_text().splitlines(), [
                "libqca3-qt6 3 libqca3-qt6-3 (>= 3.2.7)",
                "libqjdns-qt6 3 libqjdns-qt6-3 (>= 3.1.8)",
            ])
            self.assertFalse((debian / "shlibs.local").exists())


if __name__ == "__main__":
    unittest.main()
