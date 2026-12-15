#!/usr/bin/env python3
"""Verify that every detector name listed in sync/required-detectors.txt is still
registered in a fresh run of scripts/sync/list-detectors.py, unless explicitly
listed in sync/acknowledged-removals.txt. An acknowledged name that is not a
missing required detector fails too, so entries are deleted once used.
"""

from __future__ import annotations

import argparse
import subprocess
import sys
from pathlib import Path


def load_name_list(path: Path) -> list[str]:
    return [
        line.strip()
        for line in path.read_text(encoding="utf-8").splitlines()
        if line.strip() and not line.strip().startswith("#")
    ]


def main() -> int:
    repo_root = Path(__file__).resolve().parents[2]
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument(
        "--required",
        default=str(repo_root / "sync" / "required-detectors.txt"),
        help="Path to required-detectors.txt",
    )
    parser.add_argument(
        "--acknowledged",
        default=str(repo_root / "sync" / "acknowledged-removals.txt"),
        help="Path to acknowledged-removals.txt",
    )
    parser.add_argument(
        "--controllers",
        default=str(repo_root / "Controllers"),
        help="Path to Controllers/ directory",
    )
    args = parser.parse_args()

    req_path = Path(args.required).resolve()
    if not req_path.is_file():
        print(f"error: required detectors file not found: {req_path}", file=sys.stderr)
        return 1

    ack_path = Path(args.acknowledged).resolve()
    acknowledged: set[str] = set()
    if ack_path.is_file():
        acknowledged = set(load_name_list(ack_path))

    required = load_name_list(req_path)

    list_script = Path(__file__).resolve().parent / "list-detectors.py"
    proc = subprocess.run(
        [sys.executable, str(list_script), args.controllers],
        capture_output=True,
        text=True,
        check=False,
    )
    if proc.returncode != 0:
        sys.stderr.write(proc.stderr)
        print("error: list-detectors.py failed", file=sys.stderr)
        return proc.returncode

    present: set[str] = set()
    for line in proc.stdout.splitlines():
        parts = line.split("\t")
        if len(parts) >= 2:
            present.add(parts[1])

    missing = [name for name in required if name not in present]
    unacknowledged = [name for name in missing if name not in acknowledged]
    acked_missing = [name for name in missing if name in acknowledged]
    stale = sorted(acknowledged - set(missing))

    for name in acked_missing:
        print(f"note: acknowledged missing required detector: {name}")

    if unacknowledged:
        print(
            f"error: {len(unacknowledged)} required detector(s) missing from Controllers/:",
            file=sys.stderr,
        )
        for name in unacknowledged:
            print(f"  - {name}", file=sys.stderr)
        print(
            "If this rename/removal is intentional, add the old name to "
            "sync/acknowledged-removals.txt and update nexus-service in the same submodule bump.",
            file=sys.stderr,
        )
        return 1

    if stale:
        print(
            f"error: {len(stale)} name(s) in sync/acknowledged-removals.txt acknowledge nothing "
            "(the detector is registered, or it is no longer in sync/required-detectors.txt). "
            "Delete them:",
            file=sys.stderr,
        )
        for name in stale:
            print(f"  - {name}", file=sys.stderr)
        return 1

    print(
        f"OK: all {len(required) - len(acked_missing)} active required detectors are registered"
        + (f" ({len(acked_missing)} acknowledged removal(s))." if acked_missing else ".")
    )
    return 0


if __name__ == "__main__":
    sys.exit(main())
