#!/usr/bin/env python3
"""Select additional Iris CI suites from changed repository paths.

Ordinary smoke/protocol tests are unconditional. This module is deliberately
independent of GitHub Actions so selection can be tested without an API.
"""
from fnmatch import fnmatchcase
import argparse
import os
import subprocess


COMMON = (
    "CMakeLists.txt", "src/CMakeLists.txt", "src/xmpp/CMakeLists.txt",
    "dependencies.lock.json", "cmake/*", ".github/actions/load-dependencies/*",
    ".github/workflows/jingle-filter.yml", "admin/select-ci-tests.py",
    "tests/workflows/test_ci_selection.py",
)
CORE = (
    "src/xmpp/xmpp-core/*", "src/xmpp/jid/*",
    "src/xmpp/xmpp-im/client.cpp", "src/xmpp/xmpp-im/xmpp_client.h",
    "src/xmpp/xmpp-im/xmpp_task*", "src/xmpp/xmpp-im/types.cpp",
    "src/xmpp/xmpp-im/xmpp_message.h", "src/xmpp/xmpp-im/xmpp_xmlcommon*",
)
PUBSUB = (
    "src/xmpp/xmpp-im/*pubsub*", "src/xmpp/xmpp-im/*pep*",
    "src/xmpp/xmpp-im/xmpp_discoitem*", "src/xmpp/xmpp-im/xmpp_caps*",
    "src/xmpp/xmpp-im/xmpp_serverinfomanager*",
)
JINGLE = (
    "3rdparty/QNatPortMapper", "3rdparty/QNatPortMapper/*",
    "src/xmpp/xmpp-im/jingle*", "src/xmpp/xmpp-im/*stun*",
    "src/xmpp/xmpp-im/*turn*", "src/xmpp/xmpp-im/*ice*",
    "src/xmpp/xmpp-im/*s5b*", "src/xmpp/xmpp-im/*ibb*",
    "src/xmpp/xmpp-im/*filetransfer*", "src/xmpp/xmpp-im/*file-sharing*",
    "src/xmpp/xmpp-im/xmpp_externalservicediscovery*",
    "src/xmpp/xmpp-im/xmpp_encryption*", "src/xmpp/xmpp-im/xmpp_hash*",
    "src/xmpp/xmpp-im/xmpp_caps*", "src/xmpp/xmpp-im/xmpp_features*",
    "src/xmpp/xmpp-im/xmpp_discoitem*", "src/irisnet/*",
    "tests/jingle/*", ".github/workflows/jingle.yml",
)
JINGLEPUB = (
    "src/xmpp/xmpp-im/jingle-pub*", "src/xmpp/xmpp-im/jingle.cpp",
    "src/xmpp/xmpp-im/jingle.h", "src/xmpp/xmpp-im/jingle-session*",
    "tests/integration/jinglepub-prosody/*", "tests/integration/prosody-common/*",
    ".github/workflows/jinglepub-prosody.yml", ".github/workflows/ci.yml",
    "tests/integration/prosody-common/run.sh",
)
OMEMO = (
    "admin/install-pqomemo-debs.sh", "src/xmpp/xmpp-im/xmpp_pqomemo*", "include/iris/*pqomemo.h", "tests/message/pqomemo.cpp",
    "src/xmpp/xmpp-im/xmpp_omemo*", "src/xmpp/xmpp-im/xmpp_encryption*",
    "src/xmpp/xmpp-im/xmpp_sce*", "src/xmpp/xmpp-im/jingle-*omemo*",
    "src/xmpp/xmpp-im/jingle-jet*", "src/xmpp/xmpp-im/jingle-dtls*",
    "src/xmpp/xmpp-im/xmpp_mam*", "src/xmpp/xmpp-im/xmpp_carbons*",
    "src/xmpp/xmpp-im/xmpp_forwarding*", "src/xmpp/xmpp-im/xmpp_rtt*",
    "src/xmpp/xmpp-im/*muc*", "src/xmpp/xmpp-im/xmpp_file-sharing*",
    "tests/integration/omemo-prosody/*", "tests/jingle/*omemo*",
    "tests/integration/prosody-common/run.sh",
    "tests/muc/omemo.cpp", "tests/mam/omemo.cpp",
    "tests/message/rttomemo.cpp", "tests/message/encryptionstream.cpp",
    "tests/jingle/CMakeLists.txt", "tests/muc/CMakeLists.txt",
    "tests/mam/CMakeLists.txt", "tests/message/CMakeLists.txt",
    ".github/workflows/omemo-prosody.yml", ".github/workflows/ci.yml",
)
EXTENDED_JINGLE = (
    "tests/jingle/*", ".github/workflows/jingle.yml",
)
# These historical tests live under tests/jingle but are baseline protocol
# regressions, not media/sanitizer/Arch fixtures.
BASELINE_JINGLE_TESTS = (
    "tests/jingle/coreprotocolerrors.cpp", "tests/jingle/ownresourcecaps.cpp",
    "tests/jingle/extdiscoaddress.cpp",
)


def matches(paths, patterns):
    return any(fnmatchcase(path, pattern) for path in paths for pattern in patterns)


def select(paths, *, manual=False):
    paths = tuple(paths)
    jingle_paths = tuple(path for path in paths if path not in BASELINE_JINGLE_TESTS)
    return {
        "jingle": manual or matches(jingle_paths, COMMON + CORE + JINGLE),
        "jinglepub": manual or matches(paths, COMMON + CORE + PUBSUB + JINGLEPUB),
        "omemo": manual or matches(paths, COMMON + CORE + PUBSUB + OMEMO),
        "extended": manual or matches(jingle_paths, COMMON + EXTENDED_JINGLE),
    }


def changed_paths(event, event_name):
    pr = event.get("pull_request")
    if pr:
        args = ("diff", "--name-only", "-z", pr["base"]["sha"] + "..." + pr["head"]["sha"])
    elif event_name == "push":
        before, after = event["before"], event["after"]
        args = ("show", "--pretty=format:", "--name-only", "-z", after) if before == "0" * 40 else (
            "diff", "--name-only", "-z", before, after)
    else:
        raise ValueError("Unsupported event " + event_name)
    return subprocess.check_output(["git", *args]).decode("utf-8", errors="replace").split("\0")


def main():
    import json
    parser = argparse.ArgumentParser()
    parser.add_argument("--suite", choices=("jingle", "jinglepub", "omemo"), required=True)
    args = parser.parse_args()
    event_name = os.environ["GITHUB_EVENT_NAME"]
    with open(os.environ["GITHUB_EVENT_PATH"], encoding="utf-8") as handle:
        event = json.load(handle)
    try:
        paths = [] if event_name == "workflow_dispatch" else changed_paths(event, event_name)
        selected = select(paths, manual=event_name == "workflow_dispatch")
    except (subprocess.CalledProcessError, KeyError, ValueError) as error:
        # Do not silently skip tests if the comparison base is unavailable.
        print("Cannot determine changed files; selecting all:", error)
        selected = select([], manual=True)
    print("Selected CI suites:", selected)
    with open(os.environ["GITHUB_OUTPUT"], "a", encoding="utf-8") as handle:
        handle.write("run=" + str(selected[args.suite]).lower() + "\n")
        for name in ("extended", "jinglepub", "omemo"):
            handle.write(name + "=" + str(selected[name]).lower() + "\n")


if __name__ == "__main__":
    main()
