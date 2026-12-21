import re
import unittest
from pathlib import Path

REPO_ROOT = Path(__file__).resolve().parents[2]
WORKFLOW = (REPO_ROOT / ".github" / "workflows" / "headless.yml").read_text(encoding="utf-8")
FETCH = (REPO_ROOT / "scripts" / "sync" / "fetch-base-dump.py").read_text(encoding="utf-8")

COMPARE = "if: steps.base.outputs.status != 'none'"
REBUILD = "if: steps.base.outputs.status == 'rebuild'"


def steps():
    """(name, body) for every named step of the workflow."""
    parts = re.split(r"^      - name: (.+)$", WORKFLOW, flags=re.MULTILINE)
    return list(zip(parts[1::2], parts[2::2]))


class WorkflowWiring(unittest.TestCase):
    def named(self, fragment):
        found = [(name, body) for name, body in steps() if fragment in name]
        self.assertEqual(len(found), 2, f"expected one '{fragment}' step per OS job")
        return found

    def condition(self, body):
        lines = [l.strip() for l in body.splitlines() if l.strip().startswith("if:")]
        return lines[0] if lines else None

    def test_fetch_step_writes_only_the_statuses_the_workflow_handles(self):
        self.assertEqual(set(re.findall(r'write_outputs\(\w+, "(\w+)"\)', FETCH)), {"found", "rebuild", "none"})

    def test_fetch_and_dump_steps_always_run(self):
        for fragment in ("Fetch base detector dump", "Upload detector dump artifact"):
            for name, body in self.named(fragment):
                self.assertIsNone(self.condition(body), name)
        head_dumps = [body for name, body in steps() if name == "Dump detectors"]
        self.assertEqual(len(head_dumps), 2)
        for body in head_dumps:
            self.assertIsNone(self.condition(body))

    def test_diff_and_check_run_unless_there_is_nothing_to_compare(self):
        for fragment in ("Detector table diff", "Check protected detectors"):
            for name, body in self.named(fragment):
                self.assertEqual(self.condition(body), COMPARE, name)

    def test_check_gets_the_base_commit(self):
        for name, body in self.named("Check protected detectors"):
            self.assertIn("BASE_SHA: ${{ steps.base.outputs.base_sha }}", body, name)
            self.assertIn('--base-sha "$BASE_SHA"', body, name)

    def test_base_is_rebuilt_only_without_an_artifact(self):
        rebuild_steps = [(n, b) for n, b in steps() if "base commit" in n]
        self.assertGreaterEqual(len(rebuild_steps), 5)
        for name, body in rebuild_steps:
            self.assertEqual(self.condition(body), REBUILD, name)

    def test_no_step_may_fail_without_failing_the_job(self):
        self.assertNotIn("continue-on-error", WORKFLOW)


if __name__ == "__main__":
    unittest.main()
