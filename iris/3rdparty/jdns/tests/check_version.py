"""Exercise the JDNS version resolver in a disposable repository and archive."""
import shutil
import subprocess
import tempfile
import unittest
from pathlib import Path

ROOT = Path(__file__).resolve().parents[1]
MODULE = "cmake/modules/JDnsVersion.cmake"


class VersionTest(unittest.TestCase):
    def setUp(self):
        directory = tempfile.TemporaryDirectory()
        self.addCleanup(directory.cleanup)
        self.repo = Path(directory.name)
        for name in (MODULE, ".archive-version", ".gitattributes"):
            (self.repo / name).parent.mkdir(parents=True, exist_ok=True)
            shutil.copy(ROOT / name, self.repo / name)
        self.git("init", "-q")
        self.git("config", "user.email", "test@example.invalid")
        self.git("config", "user.name", "JDNS test")
        self.git("add", ".")
        self.git("commit", "-qm", "release")
        self.git("tag", "v3.7.12")
        self.git("commit", "-qm", "development", "--allow-empty")
        self.git("tag", "v3.8.0-rc1")

    def git(self, *args):
        subprocess.run(["git", *args], cwd=self.repo, check=True)

    def resolve(self, expected, *options, cwd=None):
        result = subprocess.run(["cmake", *options, "-P", MODULE], cwd=cwd or self.repo,
                                capture_output=True, text=True)
        if expected is None:
            self.assertNotEqual(result.returncode, 0)
            self.assertIn("JDNS version", result.stderr)
        else:
            self.assertEqual(result.returncode, 0, result.stderr)
            self.assertEqual(result.stdout.strip(), expected)

    def test_precedence(self):
        self.resolve("3.7.12")
        (self.repo / ".archive-version").write_text("v3.8.0\n")
        self.resolve("3.8.0")
        (self.repo / ".version").write_text("3.9.0\r\n")
        self.resolve("3.9.0")
        self.resolve("3.10.0", "-DJDNS_VERSION=v3.10.0")
        self.resolve(None, "-DJDNS_VERSION=bad")
        for value in ("", "3.1", "3.5.0\n3.5.1", "v3.1.1-rc1"):
            (self.repo / ".version").write_text(value)
            self.resolve(None)

    def test_archive_and_vendor_tree(self):
        archive = self.repo / "archive.zip"
        self.git("archive", "--format=zip", "-o", str(archive), "HEAD")
        source = self.repo / "vendor"
        shutil.unpack_archive(archive, source)
        self.assertEqual((source / ".archive-version").read_text().strip(), "v3.7.12")
        self.resolve("3.7.12", cwd=source)
        shutil.copy(ROOT / ".archive-version", source)
        self.resolve(None, cwd=source)  # No accidental parent repository lookup.
        self.resolve("3.8.0", "-DJDNS_VERSION=3.8.0", cwd=source)

    def test_reconfigure(self):
        (self.repo / "CMakeLists.txt").write_text(
            'cmake_minimum_required(VERSION 3.19)\ninclude(' + MODULE + ')\n'
            'jdns_detect_version(jdns_version)\nproject(jdns VERSION "${jdns_version}" LANGUAGES NONE)\n'
            'file(WRITE "${CMAKE_BINARY_DIR}/version" "${PROJECT_VERSION}")\n')
        for version in ("3.7.12", "3.8.0"):
            if version == "3.8.0":
                self.git("tag", "v3.8.0")
            subprocess.run(["cmake", "-S", ".", "-B", "build"], cwd=self.repo, check=True)
            self.assertEqual((self.repo / "build/version").read_text(), version)


if __name__ == "__main__":
    unittest.main()
