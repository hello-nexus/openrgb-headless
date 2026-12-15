#!/usr/bin/env python3
"""Compare the fork's patch against upstream before and after a sync merge and
print a Markdown checklist of every file whose fork delta changed.

Always exits 0: the output is a human review checklist, not a pass/fail gate.
"""

from __future__ import annotations

import argparse
import subprocess
import sys
from collections import defaultdict
from pathlib import Path


def git(repo: Path, *args: str, input_bytes: bytes | None = None) -> bytes:
    proc = subprocess.run(
        ["git", "-C", str(repo), *args],
        input=input_bytes,
        capture_output=True,
        check=False,
    )
    if proc.returncode != 0:
        err = proc.stderr.decode("utf-8", errors="replace").strip()
        raise RuntimeError(f"git {' '.join(args)} failed ({proc.returncode}): {err}")
    return proc.stdout


def merge_base(repo: Path, a: str, b: str) -> str:
    return git(repo, "merge-base", a, b).decode("utf-8").strip()


def changed_files(repo: Path, base: str, tip: str) -> set[str]:
    out = git(repo, "diff", "--name-only", "--diff-filter=d", "-z", base, tip)
    files: set[str] = set()
    for raw in out.split(b"\x00"):
        if not raw:
            continue
        path = raw.decode("utf-8", errors="surrogateescape")
        if path.startswith("qt/"):
            continue
        files.add(path)
    return files


def patch_id(repo: Path, base: str, tip: str, path: str) -> str:
    diff = git(repo, "diff", "--binary", "--no-color", "--no-ext-diff", base, tip, "--", path)
    if not diff:
        return ""
    out = git(repo, "patch-id", "--stable", input_bytes=diff).decode("utf-8").strip()
    return out.split()[0] if out else ""


def top_dir(path: str) -> str:
    if "/" not in path:
        return "(root)"
    return path.split("/", 1)[0] + "/"


def main() -> int:
    repo_default = str(Path(__file__).resolve().parents[2])
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--pre", required=True, help="Fork tip before the sync")
    parser.add_argument("--post", required=True, help="Fork tip after the sync")
    parser.add_argument("--upstream", required=True, help="Upstream ref")
    parser.add_argument("--repo", default=repo_default, help="Path to git repository")
    args = parser.parse_args()

    repo = Path(args.repo).resolve()

    try:
        old_up = merge_base(repo, args.pre, args.upstream)
        new_up = merge_base(repo, args.post, args.upstream)

        if old_up == new_up:
            print("not an upstream sync")
            return 0

        candidates = sorted(
            changed_files(repo, old_up, args.pre) | changed_files(repo, new_up, args.post)
        )

        flagged: list[str] = []
        for path in candidates:
            pre_id = patch_id(repo, old_up, args.pre, path)
            post_id = patch_id(repo, new_up, args.post, path)
            if pre_id != post_id:
                flagged.append(path)

        up_commits = (
            git(repo, "rev-list", "--count", f"{old_up}..{new_up}").decode("utf-8").strip()
        )
    except RuntimeError as exc:
        print(f"fork-delta could not run: {exc}")
        return 1
    print(f"## Fork-delta review ({len(flagged)} of {len(candidates)} files changed)")
    print()
    print(
        f"Upstream base moved `{old_up[:8]}` -> `{new_up[:8]}` "
        f"({up_commits} upstream commits)."
    )
    print()

    if not flagged:
        print("No fork patches changed across this sync.")
        return 0

    grouped: dict[str, list[str]] = defaultdict(list)
    for path in flagged:
        grouped[top_dir(path)].append(path)

    for group in sorted(grouped, key=lambda g: (g != "(root)", g)):
        print(f"### `{group}` ({len(grouped[group])})")
        print()
        for path in grouped[group]:
            print(f"- [ ] `{path}`")
        print()

    return 0


if __name__ == "__main__":
    sys.exit(main())
