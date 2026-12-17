import os
import subprocess
import sys
import tempfile
import unittest
from pathlib import Path

SCRIPT = Path(__file__).resolve().parents[2] / "scripts" / "sync" / "dump-detectors.py"
DUMP_LINE = '{"enabled_by_default":true,"kind":"generic","name":"Some Device"}'


@unittest.skipIf(os.name == "nt", "the stand-in binaries are POSIX shell scripts")
class DumpDetectors(unittest.TestCase):
    def setUp(self):
        self.tmp = tempfile.TemporaryDirectory()
        self.addCleanup(self.tmp.cleanup)
        self.dir = Path(self.tmp.name)
        self.out = self.dir / "dump.jsonl"

    def dump(self, body, timeout="30"):
        exe = self.dir / "openrgb"
        exe.write_text("#!/bin/sh\n" + body, encoding="utf-8")
        exe.chmod(0o755)
        return subprocess.run(
            [sys.executable, str(SCRIPT), "--exe", str(exe), "--out", str(self.out), "--timeout", timeout],
            capture_output=True, text=True, check=False, timeout=60,
        )

    def assert_fails(self, proc, needle):
        self.assertEqual(proc.returncode, 1, proc.stdout + proc.stderr)
        self.assertIn(needle, proc.stderr)
        self.assertFalse(self.out.exists())

    def test_dump_is_written_with_lf_line_endings(self):
        proc = self.dump(f"printf '%s\\r\\n' '{DUMP_LINE}' '{DUMP_LINE}'\n")
        self.assertEqual(proc.returncode, 0, proc.stderr)
        self.assertEqual(self.out.read_bytes(), (DUMP_LINE + "\n").encode() * 2)

    def test_binary_without_the_option_fails(self):
        # A build that predates --dump-detectors prints an error and its help text, then exits 0.
        proc = self.dump("echo 'Error: Invalid option: --dump-detectors'\necho 'Options:'\n")
        self.assert_fails(proc, "did not print a detector dump")

    def test_empty_output_fails(self):
        self.assert_fails(self.dump("exit 0\n"), "did not print a detector dump")

    def test_non_zero_exit_fails(self):
        self.assert_fails(self.dump(f"echo '{DUMP_LINE}'\nexit 3\n"), "exited 3")

    def test_binary_that_does_not_exit_fails(self):
        self.assert_fails(self.dump("exec sleep 30\n", timeout="1"), "did not exit")

    def test_missing_binary_fails(self):
        proc = subprocess.run(
            [sys.executable, str(SCRIPT), "--exe", str(self.dir / "absent"), "--out", str(self.out)],
            capture_output=True, text=True, check=False, timeout=60,
        )
        self.assert_fails(proc, "no binary found")


if __name__ == "__main__":
    unittest.main()
