import json
import subprocess
import sys
import tempfile
import unittest
from pathlib import Path

SCRIPT = Path(__file__).resolve().parents[2] / "scripts" / "sync" / "check-protected-detectors.py"
BASE_SHA = "b" * 40
OTHER_SHA = "e" * 40


def hid(name, pid, enabled=True):
    return {
        "kind": "hid", "name": name, "enabled_by_default": enabled,
        "vid": 0x1234, "pid": pid, "interface": 0, "usage_page": 1, "usage": 2, "bus": -1,
    }


KEYBOARD = hid("Required Keyboard", 0x0001)
MOUSE = hid("Required Mouse", 0x0002)
ANCHOR = hid("Known Anchor", 0x0003)
KNOWN = [{
    "device": "Known Anchor", "detector": "Known Anchor", "kind": "hid",
    "vid": 0x1234, "pid": 0x0003, "interface": 0, "usage_page": 1, "usage": 2, "bus": -1,
}]


def ack(base, head, base_commit=BASE_SHA):
    return json.dumps({"base_commit": base_commit, "base": base, "head": head})


class ProtectedDetectors(unittest.TestCase):
    def setUp(self):
        self.tmp = tempfile.TemporaryDirectory()
        self.addCleanup(self.tmp.cleanup)
        self.dir = Path(self.tmp.name)

    def write(self, name, text):
        path = self.dir / name
        path.write_text(text, encoding="utf-8")
        return str(path)

    def dump(self, name, rows):
        return self.write(name, "".join(json.dumps(r, sort_keys=True) + "\n" for r in rows))

    def check(self, head, acks=(), base=(KEYBOARD, MOUSE, ANCHOR), base_sha=BASE_SHA, extra=()):
        args = [
            sys.executable, str(SCRIPT),
            "--known", self.write("known.json", json.dumps(KNOWN)),
            "--required", self.write("required.txt", "Required Keyboard\nRequired Mouse\n"),
            "--acknowledged-changes", self.write("acks.txt", "".join(a + "\n" for a in acks)),
            "--dump", self.dump("head.jsonl", head),
            "--baseline", self.dump("base.jsonl", base),
        ]
        if base_sha is not None:
            args += ["--base-sha", base_sha]
        return subprocess.run(args + list(extra), capture_output=True, text=True, check=False, timeout=60)

    def assert_passes(self, proc):
        self.assertEqual(proc.returncode, 0, proc.stdout + proc.stderr)

    def assert_fails(self, proc, *needles):
        self.assertEqual(proc.returncode, 1, proc.stdout + proc.stderr)
        for needle in needles:
            self.assertIn(needle, proc.stdout + proc.stderr)

    def printed_acknowledgements(self, proc):
        return [l for l in proc.stderr.splitlines() if l.startswith('{"base":')]

    def test_unchanged_and_added_registrations_pass(self):
        self.assert_passes(self.check([KEYBOARD, MOUSE, ANCHOR]))
        self.assert_passes(self.check([KEYBOARD, MOUSE, ANCHOR, hid("New Device", 0x0009)]))

    def test_each_change_fails_and_its_printed_line_acknowledges_exactly_it(self):
        heads = {
            "removed or renamed": [MOUSE, ANCHOR],
            "re-identified": [hid("Required Keyboard", 0x0077), MOUSE, ANCHOR],
            "disabled by default": [hid("Required Keyboard", 0x0001, enabled=False), MOUSE, ANCHOR],
        }
        for reason, head in heads.items():
            with self.subTest(reason):
                failed = self.check(head)
                self.assert_fails(failed, reason)
                lines = self.printed_acknowledgements(failed)
                self.assertEqual(len(lines), 1)
                self.assertEqual(json.loads(lines[0])["base_commit"], BASE_SHA)
                self.assert_passes(self.check(head, acks=lines))

    def test_acknowledgement_against_another_base_commit_is_ignored(self):
        head = [MOUSE, ANCHOR]
        proc = self.check(head, acks=[ack(KEYBOARD, None, base_commit=OTHER_SHA)])
        self.assert_fails(proc, "removed or renamed", "It is ignored; delete it.")

    def test_acknowledged_change_stops_applying_once_it_is_in(self):
        entry = ack(KEYBOARD, None)
        self.assert_passes(self.check([MOUSE, ANCHOR], acks=[entry]))
        # The next run compares against the commit that carries the change.
        proc = self.check([ANCHOR], acks=[entry], base=(MOUSE, ANCHOR), base_sha=OTHER_SHA)
        self.assert_fails(proc, "Required Mouse", "It is ignored; delete it.")

    def test_acknowledged_removal_does_not_cover_a_disable(self):
        head = [hid("Required Keyboard", 0x0001, enabled=False), MOUSE, ANCHOR]
        self.assert_fails(self.check(head, acks=[ack(KEYBOARD, None)]), "disabled by default")

    def test_acknowledged_disable_does_not_cover_a_removal_or_new_ids(self):
        disable = ack(KEYBOARD, hid("Required Keyboard", 0x0001, enabled=False))
        self.assert_fails(self.check([MOUSE, ANCHOR], acks=[disable]), "removed or renamed")
        reidentified = [hid("Required Keyboard", 0x0077), MOUSE, ANCHOR]
        self.assert_fails(self.check(reidentified, acks=[disable]), "re-identified")

    def test_acknowledged_replacement_needs_exactly_that_replacement(self):
        replacement = hid("Required Keyboard", 0x0077)
        entry = ack(KEYBOARD, replacement)
        self.assert_passes(self.check([replacement, MOUSE, ANCHOR], acks=[entry]))
        self.assert_fails(self.check([hid("Required Keyboard", 0x0088), MOUSE, ANCHOR], acks=[entry]), "re-identified")
        self.assert_fails(self.check([MOUSE, ANCHOR], acks=[entry]), "removed or renamed")
        disabled_replacement = [hid("Required Keyboard", 0x0077, enabled=False), MOUSE, ANCHOR]
        self.assert_fails(self.check(disabled_replacement, acks=[entry]), "re-identified")

    def test_acknowledgement_covers_only_its_own_registration(self):
        proc = self.check([ANCHOR], acks=[ack(KEYBOARD, None)])
        self.assert_fails(proc, "Required Mouse")
        self.assertNotIn("Required Keyboard [", proc.stderr)

    def test_acknowledgement_must_describe_the_base_state(self):
        wrong_state = ack(hid("Required Keyboard", 0x0001, enabled=False), None)
        self.assert_fails(self.check([MOUSE, ANCHOR], acks=[wrong_state]), "removed or renamed")

    def test_malformed_acknowledgement_fails(self):
        for bad in ('{"kind":"hid","name":"Required Keyboard"}', ack(KEYBOARD, None, base_commit="abc"), "nonsense"):
            with self.subTest(bad):
                self.assert_fails(self.check([KEYBOARD, MOUSE, ANCHOR], acks=[bad]), "not an acknowledgement entry")

    def test_baseline_needs_the_base_commit(self):
        self.assert_fails(self.check([KEYBOARD, MOUSE, ANCHOR], base_sha=None), "--base-sha")

    def test_known_device_failure_is_not_covered_by_an_acknowledgement(self):
        proc = self.check([KEYBOARD, MOUSE], acks=[ack(ANCHOR, None)])
        self.assert_fails(proc, "known device(s) did not resolve")


if __name__ == "__main__":
    unittest.main()
