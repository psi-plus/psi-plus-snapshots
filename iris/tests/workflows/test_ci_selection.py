"""Test the same path selector used by CI."""
import importlib.util
from pathlib import Path
import unittest

spec = importlib.util.spec_from_file_location(
    "select_ci_tests", Path(__file__).resolve().parents[2] / "admin/select-ci-tests.py")
selector = importlib.util.module_from_spec(spec)
spec.loader.exec_module(selector)


class Selection(unittest.TestCase):
    def check(self, paths, **expected):
        actual = selector.select(paths)
        self.assertEqual(actual, dict.fromkeys(actual, False) | expected)

    def test_unrelated_changes_only_run_baseline(self):
        self.check(["README.md", "docs/xep-audit.md", "src/xmpp/xmpp-im/xmpp_vcard4.cpp"])

    def test_mapper_routes_to_jingle(self):
        self.check(["3rdparty/QNatPortMapper"], jingle=True)

    def test_extdisco_routes_to_jingle(self):
        self.check(["src/xmpp/xmpp-im/xmpp_externalservicediscovery.cpp"], jingle=True)

    def test_pqomemo_routes_to_omemo(self):
        for path in ("src/xmpp/xmpp-im/xmpp_pqomemo_payload_p.h", "include/iris/xmpp_pqomemo.h",
                     "tests/message/pqomemo.cpp", "admin/install-pqomemo-debs.sh"):
            self.check([path], omemo=True)

    def test_omemo_routes_to_omemo(self):
        self.check(["src/xmpp/xmpp-im/xmpp_omemo.cpp"], omemo=True)

    def test_pubsub_routes_to_relevant_live_tests(self):
        self.check(["src/xmpp/xmpp-im/xmpp_pubsub.cpp"], jinglepub=True, omemo=True)

    def test_shared_client_routes_to_all_relevant_suites(self):
        self.check(["src/xmpp/xmpp-im/client.cpp"], jingle=True, jinglepub=True, omemo=True)

    def test_jingle_source_does_not_run_expensive_variants(self):
        self.check(["src/xmpp/xmpp-im/jingle-ice.cpp"], jingle=True)

    def test_baseline_tests_do_not_trigger_media_variants(self):
        self.check(["tests/jingle/extdiscoaddress.cpp", "tests/jingle/coreprotocolerrors.cpp",
                    "tests/jingle/ownresourcecaps.cpp", "tests/integration/stanza-prosody/client.cpp"])

    def test_jingle_test_change_runs_expensive_variants(self):
        self.check(["tests/jingle/sctplifecycle.cpp"], jingle=True, extended=True)

    def test_specialized_prosody_test_change(self):
        self.check(["tests/integration/jinglepub-prosody/client.cpp"], jinglepub=True)
        self.check(["tests/integration/omemo-prosody/client.cpp"], omemo=True)

    def test_common_build_change(self):
        self.check(["dependencies.lock.json"], jingle=True, jinglepub=True, omemo=True, extended=True)

    def test_manual_runs_everything(self):
        self.assertTrue(all(selector.select([], manual=True).values()))
