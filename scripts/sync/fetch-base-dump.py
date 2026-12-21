#!/usr/bin/env python3
"""Resolve the base commit of a CI run and fetch its detector dump.

Base commit: the pre-push commit on a push, the base-branch parent of the merge
commit being built on a pull request, otherwise the merge base with the default
branch. BASE_SHA_OVERRIDE replaces any of them.

Writes two step outputs to $GITHUB_OUTPUT:
  base_sha  the resolved commit
  status    found    the dump was downloaded from a CI artifact into --out
            rebuild  no usable artifact; the workflow must build base_sha
            none     nothing to compare: the base is the commit being built, or
                     it is listed in sync/detector-comparison-start.txt and
                     its cli.cpp has no --dump-detectors

Only an artifact of a push run of this workflow on base_sha counts as its dump:
a pull_request run is filed under the pull request head but builds the merge
commit.

Runs inside GitHub Actions and needs the `gh` CLI with GH_TOKEN set.
"""

from __future__ import annotations

import argparse
import json
import os
import re
import shutil
import subprocess
import sys
import tempfile
from pathlib import Path
from typing import Any

ZERO_SHA = "0" * 40
SHA_RE = re.compile(r"^[0-9a-f]{40}$")
GH_TIMEOUT_SECONDS = 300
DUMP_OPTION = "--dump-detectors"
CLI_SOURCE_MARKER = "cli_pre_detection"


class GhError(RuntimeError):
    pass


def gh(args: list[str]) -> str:
    try:
        proc = subprocess.run(
            ["gh"] + args, capture_output=True, encoding="utf-8", check=False, timeout=GH_TIMEOUT_SECONDS
        )
    except subprocess.TimeoutExpired as exc:
        raise GhError(f"gh {' '.join(args)} timed out") from exc
    if proc.returncode != 0:
        raise GhError(f"gh {' '.join(args)} failed: {proc.stderr.strip()}")
    return proc.stdout


def gh_json(path: str) -> Any:
    return json.loads(gh(["api", path]))


def merge_base(repo: str, base: str, head: str) -> str:
    return gh_json(f"repos/{repo}/compare/{base}...{head}")["merge_base_commit"]["sha"]


def pull_request_base(repo: str, built_sha: str, pr_head_sha: str) -> str:
    parents = [p["sha"] for p in gh_json(f"repos/{repo}/git/commits/{built_sha}")["parents"]]
    if len(parents) != 2 or parents[1] != pr_head_sha:
        raise ValueError(
            f"{built_sha} is not the merge commit of pull request head {pr_head_sha} "
            f"(parents: {', '.join(parents) or 'none'})"
        )
    return parents[0]


def resolve_base(repo: str, event_name: str, event: dict[str, Any], built_sha: str) -> str:
    override = os.environ.get("BASE_SHA_OVERRIDE", "").strip().lower()
    if override:
        if not SHA_RE.match(override):
            raise ValueError("base_sha must be a full 40-character commit SHA")
        return override
    if event_name == "pull_request":
        return pull_request_base(repo, built_sha, event["pull_request"]["head"]["sha"])
    if event_name == "push":
        before = (event.get("before") or "").strip()
        if before and before != ZERO_SHA:
            return before
    return merge_base(repo, event["repository"]["default_branch"], built_sha)


def workflow_path(repo: str, workflow_ref: str) -> str:
    path = workflow_ref.split("@", 1)[0]
    prefix = f"{repo}/"
    if not path.startswith(prefix + ".github/workflows/"):
        raise ValueError(f"unexpected GITHUB_WORKFLOW_REF: {workflow_ref}")
    return path[len(prefix):]


def is_push_run_of(run: dict[str, Any], repo: str, workflow: str, sha: str) -> bool:
    return (
        run.get("event") == "push"
        and run.get("head_sha") == sha
        and run.get("path") == workflow
        and (run.get("head_repository") or {}).get("full_name") == repo
    )


def valid_dump(path: Path) -> bool:
    try:
        rows = [json.loads(l) for l in path.read_text(encoding="utf-8").splitlines() if l.strip()]
    except (OSError, ValueError):
        return False
    return len(rows) > 0 and all(
        isinstance(r, dict) and isinstance(r.get("kind"), str) and isinstance(r.get("name"), str) for r in rows
    )


def download_artifact(repo: str, workflow: str, base_sha: str, platform: str, out: Path) -> bool:
    name = f"detectors-{platform}-jsonl"
    listed = gh_json(
        f"repos/{repo}/actions/workflows/{Path(workflow).name}/runs"
        f"?head_sha={base_sha}&event=push&per_page=100"
    )["workflow_runs"]
    runs = [r for r in listed if is_push_run_of(r, repo, workflow, base_sha)]
    for run in sorted(runs, key=lambda r: r["id"], reverse=True):
        artifacts = gh_json(f"repos/{repo}/actions/runs/{run['id']}/artifacts?per_page=100")["artifacts"]
        if not any(a["name"] == name and not a["expired"] for a in artifacts):
            continue
        with tempfile.TemporaryDirectory() as tmp:
            try:
                gh(["run", "download", str(run["id"]), "--repo", repo, "--name", name, "--dir", tmp])
            except GhError as exc:
                print(f"note: could not download {name} from run {run['id']}: {exc}")
                continue
            candidate = Path(tmp) / f"detectors-{platform}.jsonl"
            if not valid_dump(candidate):
                print(f"note: {name} from run {run['id']} is not a usable dump")
                continue
            shutil.copyfile(candidate, out)
            report(f"Base dump for `{base_sha}` taken from the `{name}` artifact of push run {run['id']}.")
            return True
    return False


def load_comparison_start(path: Path) -> set[str]:
    if not path.is_file():
        return set()
    shas = {
        line.strip().lower()
        for line in path.read_text(encoding="utf-8").splitlines()
        if line.strip() and not line.strip().startswith("#")
    }
    bad = sorted(s for s in shas if not SHA_RE.match(s))
    if bad:
        raise ValueError(f"{path}: not a full commit SHA: {', '.join(bad)}")
    return shas


def lacks_dump_option(repo: str, sha: str) -> bool:
    source = gh(["api", "-H", "Accept: application/vnd.github.raw", f"repos/{repo}/contents/cli.cpp?ref={sha}"])
    if CLI_SOURCE_MARKER not in source:
        raise ValueError(f"cli.cpp of {sha} was not returned as source text")
    return DUMP_OPTION not in source


def report(message: str, level: str = "") -> None:
    print(f"::{level}::{message}" if level else message)
    summary_path = os.environ.get("GITHUB_STEP_SUMMARY")
    if summary_path:
        with open(summary_path, "a", encoding="utf-8") as fh:
            fh.write(message + "\n\n")


def write_outputs(base_sha: str, status: str) -> None:
    output_path = os.environ.get("GITHUB_OUTPUT")
    lines = f"base_sha={base_sha}\nstatus={status}\n"
    if output_path:
        with open(output_path, "a", encoding="utf-8") as fh:
            fh.write(lines)
    else:
        sys.stdout.write(lines)


def main() -> int:
    repo_root = Path(__file__).resolve().parents[2]
    parser = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    parser.add_argument("--platform", required=True, choices=["linux", "windows"])
    parser.add_argument("--out", required=True, help="Where to write the base dump")
    parser.add_argument(
        "--comparison-start",
        default=str(repo_root / "sync" / "detector-comparison-start.txt"),
        help="Path to detector-comparison-start.txt",
    )
    args = parser.parse_args()

    try:
        repo = os.environ["GITHUB_REPOSITORY"]
        event_name = os.environ["GITHUB_EVENT_NAME"]
        built_sha = os.environ["GITHUB_SHA"]
        workflow = workflow_path(repo, os.environ["GITHUB_WORKFLOW_REF"])
        with open(os.environ["GITHUB_EVENT_PATH"], encoding="utf-8") as fh:
            event = json.load(fh)

        base_sha = resolve_base(repo, event_name, event, built_sha)
        if base_sha == built_sha:
            report("Detector comparison: nothing to compare, the base commit is the commit being built.", "notice")
            write_outputs(base_sha, "none")
            return 0
        if base_sha in load_comparison_start(Path(args.comparison_start)):
            if lacks_dump_option(repo, base_sha):
                report(
                    f"Detector comparison NOT run: base commit `{base_sha}` is listed in "
                    f"sync/detector-comparison-start.txt and has no {DUMP_OPTION}.",
                    "warning",
                )
                write_outputs(base_sha, "none")
                return 0
            report(
                f"sync/detector-comparison-start.txt lists `{base_sha}`, which has {DUMP_OPTION}. "
                "The entry is ignored; delete it.",
                "warning",
            )
        if download_artifact(repo, workflow, base_sha, args.platform, Path(args.out)):
            write_outputs(base_sha, "found")
            return 0
        report(f"No push run of `{workflow}` on base commit `{base_sha}` has a usable dump artifact; rebuilding it.")
        write_outputs(base_sha, "rebuild")
        return 0
    except (GhError, KeyError, ValueError, OSError) as exc:
        print(f"::error::could not resolve the base detector dump: {exc}", file=sys.stderr)
        return 1


if __name__ == "__main__":
    sys.exit(main())
