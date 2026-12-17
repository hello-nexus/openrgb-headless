import subprocess
import sys
import tempfile
import unittest
from pathlib import Path

SCRIPT = Path(__file__).resolve().parents[2] / "scripts" / "sync" / "check-required-detectors.py"


class RequiredDetectorNames(unittest.TestCase):
    def setUp(self):
        self.tmp = tempfile.TemporaryDirectory()
        self.addCleanup(self.tmp.cleanup)
        self.dir = Path(self.tmp.name)
        controller = self.dir / "Controllers" / "FooController"
        controller.mkdir(parents=True)
        (controller / "FooControllerDetect.cpp").write_text(
            'REGISTER_HID_DETECTOR("Registered Device", DetectFoo, 0x1234, 0x5678);\n', encoding="utf-8"
        )

    def check(self, required, acknowledged):
        (self.dir / "required.txt").write_text("".join(n + "\n" for n in required), encoding="utf-8")
        (self.dir / "acknowledged.txt").write_text("".join(n + "\n" for n in acknowledged), encoding="utf-8")
        return subprocess.run(
            [
                sys.executable, str(SCRIPT),
                "--required", str(self.dir / "required.txt"),
                "--acknowledged", str(self.dir / "acknowledged.txt"),
                "--controllers", str(self.dir / "Controllers"),
            ],
            capture_output=True, text=True, check=False, timeout=60,
        )

    def test_missing_required_name_needs_an_acknowledgement(self):
        self.assertEqual(self.check(["Registered Device", "Removed Device"], []).returncode, 1)
        self.assertEqual(self.check(["Registered Device", "Removed Device"], ["Removed Device"]).returncode, 0)

    def test_acknowledgement_fails_once_the_name_is_no_longer_required(self):
        proc = self.check(["Registered Device"], ["Removed Device"])
        self.assertEqual(proc.returncode, 1, proc.stdout + proc.stderr)
        self.assertIn("acknowledge nothing", proc.stderr)

    def test_acknowledgement_of_a_registered_detector_fails(self):
        proc = self.check(["Registered Device"], ["Registered Device"])
        self.assertEqual(proc.returncode, 1, proc.stdout + proc.stderr)
        self.assertIn("acknowledge nothing", proc.stderr)


if __name__ == "__main__":
    unittest.main()
