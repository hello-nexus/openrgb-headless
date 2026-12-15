import json
import subprocess
import sys
import tempfile
import unittest
from pathlib import Path

SCRIPT = Path(__file__).resolve().parents[2] / "scripts" / "sync" / "check-protected-detectors.py"
BASE_SHA = "b" * 40
OTHER_SHA = "e" * 40
KEYBOARD_NAME = "Required Keyboard"


def hid(name, pid, enabled=True):
    return {
        "kind": "hid", "name": name, "enabled_by_default": enabled,
        "vid": 0x1234, "pid": pid, "interface": 0, "usage_page": 1, "usage": 2, "bus": -1,
    }


KEYBOARD = hid(KEYBOARD_NAME, 0x0001)
KEYBOARD_ALT = hid(KEYBOARD_NAME, 0x0010)
MOUSE = hid("Required Mouse", 0x0002)
ANCHOR = hid("Known Anchor", 0x0003)
BASE = (KEYBOARD, KEYBOARD_ALT, MOUSE, ANCHOR)
KNOWN = [{
    "device": "Known Anchor", "detector": "Known Anchor", "kind": "hid",
    "vid": 0x1234, "pid": 0x0003, "interface": 0, "usage_page": 1, "usage": 2, "bus": -1,
}]

# Changes to "Required Keyboard", each as the registrations it has afterwards.
KEYBOARD_CHANGES = {
    "one registration dropped": [KEYBOARD_ALT],
    "the other registration dropped": [KEYBOARD],
    "detector gone": [],
    "new product id": [hid(KEYBOARD_NAME, 0x0077), KEYBOARD_ALT],
    "another new product id": [hid(KEYBOARD_NAME, 0x0088), KEYBOARD_ALT],
    "disabled by default": [hid(KEYBOARD_NAME, 0x0001, enabled=False), KEYBOARD_ALT],
    "new product id, disabled": [hid(KEYBOARD_NAME, 0x0077, enabled=False), KEYBOARD_ALT],
}


def ack(detector, base, head, base_commit=BASE_SHA):
    return json.dumps({"base_commit": base_commit, "detector": detector, "base": base, "head": head})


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

    def check(self, head, acks=(), base=BASE, base_sha=BASE_SHA):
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
        return subprocess.run(args, capture_output=True, text=True, check=False, timeout=60)

    def keyboard(self, change):
        return KEYBOARD_CHANGES[change] + [MOUSE, ANCHOR]

    def assert_passes(self, proc):
        self.assertEqual(proc.returncode, 0, proc.stdout + proc.stderr)

    def assert_fails(self, proc, *needles):
        self.assertEqual(proc.returncode, 1, proc.stdout + proc.stderr)
        for needle in needles:
            self.assertIn(needle, proc.stdout + proc.stderr)

    def printed_acknowledgements(self, proc):
        return [l for l in proc.stderr.splitlines() if l.startswith('{"base":')]

    def test_unchanged_and_added_registrations_pass(self):
        self.assert_passes(self.check(list(BASE)))
        self.assert_passes(self.check(list(BASE) + [hid("New Device", 0x0009), hid(KEYBOARD_NAME, 0x0099)]))

    def test_each_change_fails_with_its_reason(self):
        self.assert_fails(self.check(self.keyboard("detector gone")), "removed or renamed")
        self.assert_fails(self.check(self.keyboard("one registration dropped")), "re-identified")
        self.assert_fails(self.check(self.keyboard("new product id")), "re-identified")
        self.assert_fails(self.check(self.keyboard("disabled by default")), "disabled by default")

    def test_printed_line_acknowledges_its_own_change_and_no_other(self):
        for change in KEYBOARD_CHANGES:
            failed = self.check(self.keyboard(change))
            self.assert_fails(failed)
            lines = self.printed_acknowledgements(failed)
            self.assertEqual(len(lines), 1, change)
            self.assertEqual(json.loads(lines[0])["base_commit"], BASE_SHA)
            for other in KEYBOARD_CHANGES:
                with self.subTest(acknowledged=change, actual=other):
                    proc = self.check(self.keyboard(other), acks=lines)
                    if other == change:
                        self.assert_passes(proc)
                        self.assertRegex(proc.stdout, r", [12] required registration\(s\) unchanged, [12] acknowledged")
                    else:
                        self.assert_fails(proc, KEYBOARD_NAME)

    def test_acknowledgement_against_another_base_commit_is_ignored(self):
        entry = ack(KEYBOARD_NAME, [KEYBOARD, KEYBOARD_ALT], [], base_commit=OTHER_SHA)
        proc = self.check(self.keyboard("detector gone"), acks=[entry])
        self.assert_fails(proc, "removed or renamed", "It is ignored; delete it.")

    def test_acknowledged_change_stops_applying_once_it_is_in(self):
        entry = ack(KEYBOARD_NAME, [KEYBOARD, KEYBOARD_ALT], [KEYBOARD_ALT])
        landed = self.keyboard("one registration dropped")
        self.assert_passes(self.check(landed, acks=[entry]))
        # The next run compares against the commit that carries the change.
        proc = self.check([MOUSE, ANCHOR], acks=[entry], base=landed, base_sha=OTHER_SHA)
        self.assert_fails(proc, "removed or renamed", "It is ignored; delete it.")
        # The same change made again later, after a revert, is a new change.
        proc = self.check(landed, acks=[entry], base=BASE, base_sha=OTHER_SHA)
        self.assert_fails(proc, "re-identified")

    def test_acknowledgement_covers_only_its_own_detector(self):
        entry = ack(KEYBOARD_NAME, [KEYBOARD, KEYBOARD_ALT], [])
        proc = self.check([ANCHOR], acks=[entry])
        self.assert_fails(proc, "Required Mouse")
        self.assertNotIn("Required Keyboard (", proc.stderr)

    def test_acknowledgement_must_describe_the_base_registrations(self):
        head = self.keyboard("detector gone")
        partial_base = ack(KEYBOARD_NAME, [KEYBOARD], [])
        self.assert_fails(self.check(head, acks=[partial_base]), "removed or renamed")
        wrong_state = ack(KEYBOARD_NAME, [hid(KEYBOARD_NAME, 0x0001, enabled=False), KEYBOARD_ALT], [])
        self.assert_fails(self.check(head, acks=[wrong_state]), "removed or renamed")

    def test_malformed_acknowledgement_fails(self):
        bad_entries = (
            '{"kind":"hid","name":"Required Keyboard"}',
            ack(KEYBOARD_NAME, [KEYBOARD], [], base_commit="abc"),
            ack(KEYBOARD_NAME, [], []),
            ack(KEYBOARD_NAME, [MOUSE], []),
            ack(KEYBOARD_NAME, KEYBOARD, None),
            ack(KEYBOARD_NAME, [KEYBOARD, KEYBOARD_ALT], None),
            "nonsense",
        )
        for bad in bad_entries:
            with self.subTest(bad):
                self.assert_fails(self.check(list(BASE), acks=[bad]), "not an acknowledgement entry")

    def test_baseline_needs_the_base_commit(self):
        self.assert_fails(self.check(list(BASE), base_sha=None), "--base-sha")

    def test_known_device_failure_is_not_covered_by_an_acknowledgement(self):
        proc = self.check([KEYBOARD, KEYBOARD_ALT, MOUSE], acks=[ack("Known Anchor", [ANCHOR], [])])
        self.assert_fails(proc, "known device(s) did not resolve")


if __name__ == "__main__":
    unittest.main()
