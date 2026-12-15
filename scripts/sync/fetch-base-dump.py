#!/usr/bin/env python3
"""Resolve the base commit of a CI run and fetch its detector dump.

Base commit: the pre-push commit on a push, the merge base on a pull request,
the merge base with the default branch on a manual run (or BASE_SHA_OVERRIDE).

Writes two step outputs to $GITHUB_OUTPUT:
  base_sha  the resolved commit, empty when there is none
  status    found    the dump was downloaded from a CI artifact into --out
            rebuild  no usable artifact; the workflow must build base_sha
            none     nothing to compare against (see the notice in the log)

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
from typing import Any, Optional

ZERO_SHA = "0" * 40
SHA_RE = re.compile(r"^[0-9a-f]{40}$")
DUMP_OPTION = "--dump-detectors"


class GhError(RuntimeError):
    def __init__(self, message: str, not_found: bool = False):
        super().__init__(message)
        self.not_found = not_found


def gh(args: list[str]) -> str:
    proc = subprocess.run(["gh"] + args, capture_output=True, text=True, check=False)
    if proc.returncode != 0:
        err = proc.stderr.strip()
        raise GhError(f"gh {' '.join(args)} failed: {err}", not_found="HTTP 404" in err)
    return proc.stdout


def gh_json(path: str) -> Any:
    return json.loads(gh(["api", path]))


def merge_base(repo: str, base: str, head: str) -> str:
    return gh_json(f"repos/{repo}/compare/{base}...{head}")["merge_base_commit"]["sha"]


def resolve_base(repo: str, event_name: str, event: dict[str, Any], head_sha: str) -> Optional[str]:
    override = os.environ.get("BASE_SHA_OVERRIDE", "").strip().lower()
    if override:
        if not SHA_RE.match(override):
            raise ValueError("base_sha must be a full 40-character commit SHA")
        return override
    if event_name == "push":
        before = (event.get("before") or "").strip()
        if not before or before == ZERO_SHA:
            return None
        return before
    if event_name == "pull_request":
        pr = event["pull_request"]
        return merge_base(repo, pr["base"]["sha"], pr["head"]["sha"])
    default_branch = event["repository"]["default_branch"]
    return merge_base(repo, default_branch, head_sha)


def valid_dump(path: Path) -> bool:
    try:
        lines = [l for l in path.read_text(encoding="utf-8").splitlines() if l.strip()]
        for line in lines:
            json.loads(line)
        return len(lines) > 0
    except (OSError, ValueError):
        return False


def download_artifact(repo: str, base_sha: str, platform: str, out: Path) -> bool:
    name = f"detectors-{platform}-jsonl"
    runs = gh_json(f"repos/{repo}/actions/runs?head_sha={base_sha}&per_page=100")["workflow_runs"]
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
            print(f"Base dump for {base_sha} taken from the {name} artifact of run {run['id']}.")
            return True
    return False


def base_has_dump_option(repo: str, base_sha: str) -> bool:
    try:
        source = gh(["api", "-H", "Accept: application/vnd.github.raw", f"repos/{repo}/contents/cli.cpp?ref={base_sha}"])
    except GhError as exc:
        if exc.not_found:
            return False
        raise
    return DUMP_OPTION in source


def write_outputs(base_sha: str, status: str) -> None:
    output_path = os.environ.get("GITHUB_OUTPUT")
    lines = f"base_sha={base_sha}\nstatus={status}\n"
    if output_path:
        with open(output_path, "a", encoding="utf-8") as fh:
            fh.write(lines)
    else:
        sys.stdout.write(lines)


def main() -> int:
    parser = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    parser.add_argument("--platform", required=True, choices=["linux", "windows"])
    parser.add_argument("--out", required=True, help="Where to write the base dump")
    args = parser.parse_args()

    repo = os.environ["GITHUB_REPOSITORY"]
    event_name = os.environ["GITHUB_EVENT_NAME"]
    head_sha = os.environ["GITHUB_SHA"]
    with open(os.environ["GITHUB_EVENT_PATH"], encoding="utf-8") as fh:
        event = json.load(fh)
    if event_name == "pull_request":
        head_sha = event["pull_request"]["head"]["sha"]

    try:
        base_sha = resolve_base(repo, event_name, event, head_sha)
        if base_sha is None:
            print("::notice::Detector comparison skipped: this push has no previous commit.")
            write_outputs("", "none")
            return 0
        if base_sha == head_sha:
            print("::notice::Detector comparison skipped: the base commit is the commit being built.")
            write_outputs(base_sha, "none")
            return 0
        if download_artifact(repo, base_sha, args.platform, Path(args.out)):
            write_outputs(base_sha, "found")
            return 0
        if base_has_dump_option(repo, base_sha):
            print(f"No usable dump artifact for base commit {base_sha}; it will be rebuilt.")
            write_outputs(base_sha, "rebuild")
            return 0
        print(
            f"::notice::Detector comparison skipped: base commit {base_sha} predates {DUMP_OPTION} "
            "and cannot produce a dump."
        )
        write_outputs(base_sha, "none")
        return 0
    except (GhError, KeyError, ValueError) as exc:
        print(f"::error::could not resolve the base detector dump: {exc}", file=sys.stderr)
        return 1


if __name__ == "__main__":
    sys.exit(main())
