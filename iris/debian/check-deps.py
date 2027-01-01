#!/usr/bin/env python3
"""Verify dependency metadata of the actual built Iris Debian packages."""
import json
from pathlib import Path
import subprocess
import sys

root = Path(sys.argv[1])
lock = json.loads(Path("dependencies.lock.json").read_text())
qca = lock["qca"]["minimum_version"]
jdns = lock["jdns"]["minimum_version"]

def field(package, name):
    return subprocess.check_output(["dpkg-deb", "-f", str(package), name], text=True).strip()

def package(name):
    matches = list(root.glob(name + "_*.deb"))
    assert len(matches) == 1, matches
    return matches[0]

runtime = package("libiris-qt6-1")
dev = package("libiris-qt6-dev")
version = field(runtime, "Version")
assert field(dev, "Version") == version

def dependencies(package):
    return [entry.strip() for entry in field(package, "Depends").split(",")]

def require_single(entries, name, expected):
    actual = [entry for entry in entries if entry.split()[0] == name]
    assert actual == [expected], (name, actual, expected)

runtime_deps = dependencies(runtime)
dev_deps = dependencies(dev)
require_single(runtime_deps, "libqca3-qt6-3", f"libqca3-qt6-3 (>= {qca})")
require_single(runtime_deps, "libqjdns-qt6-3", f"libqjdns-qt6-3 (>= {jdns})")
require_single(dev_deps, "libqca3-qt6-dev", f"libqca3-qt6-dev (>= {qca})")
require_single(dev_deps, "libiris-qt6-1", f"libiris-qt6-1 (= {version})")
assert any(entry.split()[0] == "libpqomemo0" for entry in runtime_deps), runtime_deps
assert not any(entry.startswith("libpqomemo") for entry in dev_deps), dev_deps
assert any(entry.startswith("libc6 ") for entry in runtime_deps), runtime_deps
print("Iris Debian dependency metadata verified")
