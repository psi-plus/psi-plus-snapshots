"""Validate the immutable-tag packaging boundary and shared SDK inputs."""
import json
from pathlib import Path
import unittest

ROOT = Path(__file__).resolve().parents[2]


class MacSdkTests(unittest.TestCase):
    def test_macos_release_workflow_uses_separate_infrastructure_revision(self):
        workflows = ROOT / ".github/workflows"
        for caller in ("packages.yml", "rtp-regressions.yml"):
            workflow = (workflows / caller).read_text()
            self.assertIn("uses: ./.github/workflows/macos.yml", workflow)
            self.assertNotIn("runs-on: macos-", workflow)
        self.assertIn("source_ref: ${{ inputs.source_ref }}", (workflows / "packages.yml").read_text())
        macos = (workflows / "macos.yml").read_text()
        self.assertIn("runs-on: ubuntu-24.04", macos)
        self.assertIn("ref: ${{ inputs.source_ref || github.sha }}", macos)
        self.assertIn("ref: ${{ github.workflow_sha }}", macos)
        self.assertIn("Ri0n/ci-toolkit/actions/setup-osxcross@", macos)
        self.assertIn("Ri0n/ci-toolkit/actions/prepare-macos-gstreamer@", macos)
        self.assertNotIn("brew install", macos)
        for arch in ("arm64", "x86_64"):
            self.assertIn(f"name: psimedia-qt6-macos-{arch}", macos)

    def test_sdk_lock(self):
        lock = json.loads((ROOT / ".github/macos-sdk.lock.json").read_text())
        self.assertEqual(lock["gstreamer"]["architecture"], "universal")
        self.assertEqual(lock["libsrtp"]["crypto_backend"], "openssl")
        self.assertRegex(lock["libsrtp"]["commit"], r"^[0-9a-f]{40}$")
        for sdk in ("gstreamer", "openssl"):
            for digest in lock[sdk]["sha256"].values():
                self.assertRegex(digest, r"^[0-9a-f]{64}$")


if __name__ == "__main__":
    unittest.main()
