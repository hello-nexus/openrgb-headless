#!/usr/bin/env python3
"""Verify that every detector name listed in sync/required-detectors.txt is still
registered in a fresh run of scripts/sync/list-detectors.py.
"""

from __future__ import annotations

import argparse
import subprocess
import sys
from pathlib import Path


def main() -> int:
    repo_root = Path(__file__).resolve().parents[2]
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument(
        "--required",
        default=str(repo_root / "sync" / "required-detectors.txt"),
        help="Path to required-detectors.txt",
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

    required = [
        line.strip()
        for line in req_path.read_text(encoding="utf-8").splitlines()
        if line.strip() and not line.strip().startswith("#")
    ]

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
    if missing:
        print(
            f"error: {len(missing)} required detector(s) missing from Controllers/:",
            file=sys.stderr,
        )
        for name in missing:
            print(f"  - {name}", file=sys.stderr)
        return 1

    print(f"OK: all {len(required)} required detectors are registered.")
    return 0


if __name__ == "__main__":
    sys.exit(main())
