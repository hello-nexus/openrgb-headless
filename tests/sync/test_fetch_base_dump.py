import contextlib
import importlib.util
import io
import json
import os
import sys
import tempfile
import unittest
from pathlib import Path
from unittest import mock

REPO_ROOT = Path(__file__).resolve().parents[2]
REPO = "owner/fork"
WORKFLOW = ".github/workflows/headless.yml"
BASE = "b" * 40
BUILT = "c" * 40
PR_HEAD = "d" * 40
OTHER = "e" * 40
DUMP = '{"kind":"generic","name":"Some Device","enabled_by_default":true}\n'


def load_module():
    spec = importlib.util.spec_from_file_location(
        "fetch_base_dump", REPO_ROOT / "scripts" / "sync" / "fetch-base-dump.py"
    )
    module = importlib.util.module_from_spec(spec)
    spec.loader.exec_module(module)
    return module


fetch = load_module()


def run(run_id, event="push", head_sha=BASE, path=WORKFLOW, repo=REPO):
    return {
        "id": run_id,
        "event": event,
        "head_sha": head_sha,
        "path": path,
        "head_repository": {"full_name": repo},
    }


class FakeGh:
    """Stands in for the gh CLI: canned API replies and artifact contents per run."""

    def __init__(self, runs=(), artifacts=None, commits=None, merge_bases=None, cli_cpp=None):
        self.runs = list(runs)
        self.artifacts = artifacts or {}
        self.commits = commits or {}
        self.merge_bases = merge_bases or {}
        self.cli_cpp = cli_cpp or {}
        self.failing_downloads = set()
        self.calls = []

    def __call__(self, args):
        self.calls.append(list(args))
        if args[0] == "api" and "/contents/cli.cpp?ref=" in args[-1]:
            sha = args[-1].rsplit("=", 1)[1]
            if sha not in self.cli_cpp:
                raise fetch.GhError(f"gh api {args[-1]} failed: HTTP 404")
            return self.cli_cpp[sha]
        if args[0] == "api":
            return json.dumps(self.api(args[-1]))
        if args[:2] == ["run", "download"]:
            run_id = int(args[2])
            if run_id in self.failing_downloads:
                raise fetch.GhError("gh run download failed")
            name = args[args.index("--name") + 1]
            content = self.artifacts[run_id][name]
            target = Path(args[args.index("--dir") + 1]) / (name[: -len("-jsonl")] + ".jsonl")
            target.write_text(content, encoding="utf-8")
            return ""
        raise AssertionError(f"unexpected gh call: {args}")

    def api(self, path):
        runs_prefix = f"repos/{REPO}/actions/workflows/headless.yml/runs?"
        if path.startswith(runs_prefix):
            return {"workflow_runs": self.runs}
        if path.startswith(f"repos/{REPO}/actions/runs/") and "/artifacts" in path:
            run_id = int(path.split("/")[5])
            return {
                "artifacts": [
                    {"name": name, "expired": content is None}
                    for name, content in self.artifacts.get(run_id, {}).items()
                ]
            }
        if path.startswith(f"repos/{REPO}/git/commits/"):
            sha = path.rsplit("/", 1)[1]
            return {"sha": sha, "parents": [{"sha": p} for p in self.commits[sha]]}
        if path.startswith(f"repos/{REPO}/compare/"):
            return {"merge_base_commit": {"sha": self.merge_bases[path.rsplit("/", 1)[1]]}}
        raise fetch.GhError(f"gh api {path} failed: HTTP 404")

    def downloaded_runs(self):
        return [int(c[2]) for c in self.calls if c[:2] == ["run", "download"]]

    def api_paths(self):
        return [c[-1] for c in self.calls if c[0] == "api"]


class Harness(unittest.TestCase):
    def setUp(self):
        self.tmp = tempfile.TemporaryDirectory()
        self.addCleanup(self.tmp.cleanup)
        self.dir = Path(self.tmp.name)
        self.out = self.dir / "base.jsonl"

    def use(self, fake):
        patcher = mock.patch.object(fetch, "gh", fake)
        patcher.start()
        self.addCleanup(patcher.stop)
        return fake

    def run_main(self, fake, event_name, event, built_sha=BUILT, override="", start=None):
        self.use(fake)
        event_path = self.dir / "event.json"
        event_path.write_text(json.dumps(event), encoding="utf-8")
        output_path = self.dir / "output.txt"
        output_path.write_text("", encoding="utf-8")
        start_path = self.dir / "start.txt"
        if start is not None:
            start_path.write_text(start, encoding="utf-8")
        env = {
            "GITHUB_REPOSITORY": REPO,
            "GITHUB_EVENT_NAME": event_name,
            "GITHUB_SHA": built_sha,
            "GITHUB_WORKFLOW_REF": f"{REPO}/{WORKFLOW}@refs/heads/headless",
            "GITHUB_EVENT_PATH": str(event_path),
            "GITHUB_OUTPUT": str(output_path),
            "BASE_SHA_OVERRIDE": override,
        }
        argv = ["fetch-base-dump.py", "--platform", "linux", "--out", str(self.out),
                "--comparison-start", str(start_path)]
        stdout, stderr = io.StringIO(), io.StringIO()
        with mock.patch.dict(os.environ, env), mock.patch.object(sys, "argv", argv):
            os.environ.pop("GITHUB_STEP_SUMMARY", None)
            with contextlib.redirect_stdout(stdout), contextlib.redirect_stderr(stderr):
                code = fetch.main()
        outputs = dict(line.split("=", 1) for line in output_path.read_text().splitlines())
        return code, outputs, stdout.getvalue() + stderr.getvalue()


class ArtifactSource(Harness):
    def download(self, fake):
        self.use(fake)
        with contextlib.redirect_stdout(io.StringIO()):
            return fetch.download_artifact(REPO, WORKFLOW, BASE, "linux", self.out)

    def test_pull_request_run_filed_under_the_base_commit_is_never_used(self):
        fake = FakeGh(
            runs=[run(150, event="pull_request"), run(100)],
            artifacts={
                150: {"detectors-linux-jsonl": '{"kind":"generic","name":"Merge Result"}\n'},
                100: {"detectors-linux-jsonl": DUMP},
            },
        )
        self.assertTrue(self.download(fake))
        self.assertEqual(fake.downloaded_runs(), [100])
        self.assertEqual(self.out.read_text(), DUMP)

    def test_no_push_run_means_no_artifact(self):
        for label, other in {
            "pull_request": run(150, event="pull_request"),
            "workflow_dispatch": run(151, event="workflow_dispatch"),
            "other workflow": run(152, path=".github/workflows/other.yml"),
            "other repository": run(153, repo="someone/fork"),
            "other commit": run(154, head_sha=OTHER),
        }.items():
            with self.subTest(label):
                fake = FakeGh(runs=[other], artifacts={other["id"]: {"detectors-linux-jsonl": DUMP}})
                self.assertFalse(self.download(fake))
                self.assertEqual(fake.downloaded_runs(), [])
                self.assertFalse(self.out.exists())

    def test_query_is_scoped_to_this_workflow_and_push_events(self):
        fake = FakeGh()
        self.assertFalse(self.download(fake))
        self.assertEqual(
            fake.api_paths(),
            [f"repos/{REPO}/actions/workflows/headless.yml/runs?head_sha={BASE}&event=push&per_page=100"],
        )

    def test_newest_push_run_with_a_live_artifact_wins(self):
        fake = FakeGh(
            runs=[run(100), run(300), run(200)],
            artifacts={
                300: {"detectors-linux-jsonl": None},
                200: {"detectors-linux-jsonl": DUMP},
                100: {"detectors-linux-jsonl": '{"kind":"generic","name":"Older"}\n'},
            },
        )
        self.assertTrue(self.download(fake))
        self.assertEqual(fake.downloaded_runs(), [200])

    def test_unusable_artifact_is_skipped(self):
        for content in ("not a dump\n", '"a json string"\n', '{"kind":"generic"}\n', ""):
            with self.subTest(content):
                fake = FakeGh(runs=[run(100)], artifacts={100: {"detectors-linux-jsonl": content}})
                self.assertFalse(self.download(fake))
                self.assertFalse(self.out.exists())

    def test_failed_download_falls_through_to_an_older_push_run(self):
        fake = FakeGh(runs=[run(100), run(200)], artifacts={
            200: {"detectors-linux-jsonl": DUMP},
            100: {"detectors-linux-jsonl": DUMP},
        })
        fake.failing_downloads = {200}
        self.assertTrue(self.download(fake))
        self.assertEqual(fake.downloaded_runs(), [200, 100])

    def test_workflow_path_comes_from_the_workflow_ref(self):
        ref = f"{REPO}/{WORKFLOW}@refs/pull/7/merge"
        self.assertEqual(fetch.workflow_path(REPO, ref), WORKFLOW)
        with self.assertRaises(ValueError):
            fetch.workflow_path(REPO, f"someone/else/{WORKFLOW}@refs/heads/x")


class BaseCommit(Harness):
    def resolve(self, fake, event_name, event, override=""):
        self.use(fake)
        with mock.patch.dict(os.environ, {"BASE_SHA_OVERRIDE": override}):
            return fetch.resolve_base(REPO, event_name, event, BUILT)

    def pr_event(self, payload_base=OTHER):
        return {
            "pull_request": {"base": {"sha": payload_base}, "head": {"sha": PR_HEAD}},
            "repository": {"default_branch": "headless"},
        }

    def test_pull_request_base_is_the_first_parent_of_the_built_merge_commit(self):
        fake = FakeGh(commits={BUILT: [BASE, PR_HEAD]})
        self.assertEqual(self.resolve(fake, "pull_request", self.pr_event()), BASE)
        self.assertFalse(any("/compare/" in p for p in fake.api_paths()))

    def test_pull_request_fails_when_the_built_commit_is_not_the_merge_commit(self):
        for parents in ([BASE, OTHER], [BASE], [BASE, PR_HEAD, OTHER]):
            with self.subTest(parents=parents):
                with self.assertRaises(ValueError):
                    self.resolve(FakeGh(commits={BUILT: parents}), "pull_request", self.pr_event())

    def test_push_base_is_the_previous_commit(self):
        event = {"before": BASE, "repository": {"default_branch": "headless"}}
        self.assertEqual(self.resolve(FakeGh(), "push", event), BASE)

    def test_new_branch_push_and_manual_run_use_the_merge_base_with_the_default_branch(self):
        fake = FakeGh(merge_bases={f"headless...{BUILT}": BASE})
        new_branch = {"before": "0" * 40, "repository": {"default_branch": "headless"}}
        self.assertEqual(self.resolve(fake, "push", new_branch), BASE)
        manual = {"repository": {"default_branch": "headless"}}
        self.assertEqual(self.resolve(fake, "workflow_dispatch", manual), BASE)

    def test_override_replaces_any_base_and_must_be_a_full_sha(self):
        self.assertEqual(self.resolve(FakeGh(), "pull_request", self.pr_event(), override=OTHER), OTHER)
        with self.assertRaises(ValueError):
            self.resolve(FakeGh(), "push", {"before": BASE}, override="abc123")


class Status(Harness):
    PUSH = {"before": BASE, "repository": {"default_branch": "headless"}}

    def test_base_without_a_dump_artifact_is_rebuilt_never_skipped(self):
        code, outputs, _ = self.run_main(FakeGh(), "push", self.PUSH)
        self.assertEqual((code, outputs), (0, {"base_sha": BASE, "status": "rebuild"}))

    def test_rebuild_does_not_depend_on_any_file_of_the_base_commit(self):
        fake = FakeGh()
        self.run_main(fake, "push", self.PUSH)
        self.assertFalse(any("/contents/" in p for p in fake.api_paths()))

    OLD_CLI = 'unsigned int cli_pre_detection(int argc, char* argv[])\nhelp_text += "--version";\n'
    NEW_CLI = OLD_CLI + 'if(strcmp(argv[idx], "--dump-detectors") == 0)\n'

    def test_listed_start_commit_without_the_option_is_the_only_skipped_base_and_warns(self):
        start = f"# comment\n{BASE}\n"
        fake = FakeGh(cli_cpp={BASE: self.OLD_CLI, OTHER: self.OLD_CLI})
        code, outputs, log = self.run_main(fake, "push", self.PUSH, start=start)
        self.assertEqual((code, outputs), (0, {"base_sha": BASE, "status": "none"}))
        self.assertIn("::warning::Detector comparison NOT run", log)

        other_push = {"before": OTHER, "repository": {"default_branch": "headless"}}
        code, outputs, _ = self.run_main(fake, "push", other_push, start=start)
        self.assertEqual((code, outputs), (0, {"base_sha": OTHER, "status": "rebuild"}))

    def test_change_cannot_exempt_itself_by_listing_a_base_that_has_the_option(self):
        fake = FakeGh(
            runs=[run(100)],
            artifacts={100: {"detectors-linux-jsonl": DUMP}},
            cli_cpp={BASE: self.NEW_CLI},
        )
        code, outputs, log = self.run_main(fake, "push", self.PUSH, start=f"{BASE}\n")
        self.assertEqual((code, outputs), (0, {"base_sha": BASE, "status": "found"}))
        self.assertIn("The entry is ignored; delete it.", log)

        code, outputs, _ = self.run_main(FakeGh(cli_cpp={BASE: self.NEW_CLI}), "push", self.PUSH, start=f"{BASE}\n")
        self.assertEqual((code, outputs), (0, {"base_sha": BASE, "status": "rebuild"}))

    def test_listed_base_whose_source_cannot_be_read_fails(self):
        for label, cli_cpp in {"missing": {}, "not source text": {BASE: '{"content":"aGVscA=="}'}}.items():
            with self.subTest(label):
                code, outputs, log = self.run_main(FakeGh(cli_cpp=cli_cpp), "push", self.PUSH, start=f"{BASE}\n")
                self.assertEqual((code, outputs), (1, {}))
                self.assertIn("::error::", log)

    def test_malformed_start_file_fails(self):
        code, _, log = self.run_main(FakeGh(), "push", self.PUSH, start="e73e4268\n")
        self.assertEqual(code, 1)
        self.assertIn("::error::", log)

    def test_base_equal_to_the_built_commit_has_nothing_to_compare(self):
        fake = FakeGh(merge_bases={f"headless...{BUILT}": BUILT})
        code, outputs, _ = self.run_main(fake, "workflow_dispatch", {"repository": {"default_branch": "headless"}})
        self.assertEqual((code, outputs), (0, {"base_sha": BUILT, "status": "none"}))

    def test_push_run_artifact_is_found(self):
        fake = FakeGh(runs=[run(100)], artifacts={100: {"detectors-linux-jsonl": DUMP}})
        code, outputs, _ = self.run_main(fake, "push", self.PUSH)
        self.assertEqual((code, outputs), (0, {"base_sha": BASE, "status": "found"}))
        self.assertEqual(self.out.read_text(), DUMP)

    def test_pull_request_compares_against_its_base_commit_end_to_end(self):
        fake = FakeGh(
            runs=[run(150, event="pull_request"), run(100)],
            artifacts={
                150: {"detectors-linux-jsonl": '{"kind":"generic","name":"Merge Result"}\n'},
                100: {"detectors-linux-jsonl": DUMP},
            },
            commits={BUILT: [BASE, PR_HEAD]},
        )
        event = {
            "pull_request": {"base": {"sha": OTHER}, "head": {"sha": PR_HEAD}},
            "repository": {"default_branch": "headless"},
        }
        code, outputs, _ = self.run_main(fake, "pull_request", event)
        self.assertEqual((code, outputs), (0, {"base_sha": BASE, "status": "found"}))
        self.assertEqual(self.out.read_text(), DUMP)

    def test_api_failure_fails_the_step(self):
        code, outputs, log = self.run_main(FakeGh(), "pull_request", {
            "pull_request": {"base": {"sha": OTHER}, "head": {"sha": PR_HEAD}},
            "repository": {"default_branch": "headless"},
        })
        self.assertEqual((code, outputs), (1, {}))
        self.assertIn("::error::", log)


if __name__ == "__main__":
    unittest.main()
