#!/usr/bin/env python3
"""Compare the relative file paths in a staged bundle directory against a
committed bundle list (sync/bundle-<platform>.txt).
"""

from __future__ import annotations

import argparse
import sys
from pathlib import Path


def main() -> int:
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--expected", required=True, help="Committed bundle list file")
    parser.add_argument("--bundle", required=True, help="Staged bundle directory")
    args = parser.parse_args()

    expected_path = Path(args.expected).resolve()
    bundle_dir = Path(args.bundle).resolve()

    if not expected_path.is_file():
        print(f"error: expected bundle list not found: {expected_path}", file=sys.stderr)
        return 1
    if not bundle_dir.is_dir():
        print(f"error: staged bundle directory not found: {bundle_dir}", file=sys.stderr)
        return 1

    expected = sorted(
        line.strip()
        for line in expected_path.read_text(encoding="utf-8").splitlines()
        if line.strip()
    )
    actual = sorted(
        p.relative_to(bundle_dir).as_posix()
        for p in bundle_dir.rglob("*")
        if p.is_file()
    )

    if actual == expected:
        print(f"OK: bundle matches {args.expected} ({len(actual)} files).")
        return 0

    expected_set = set(expected)
    actual_set = set(actual)
    added = sorted(actual_set - expected_set)
    removed = sorted(expected_set - actual_set)

    print(f"error: staged bundle differs from {args.expected}:", file=sys.stderr)
    for path in added:
        print(f"  + {path}", file=sys.stderr)
    for path in removed:
        print(f"  - {path}", file=sys.stderr)
    print(
        f"If this bundle change is intended, update {args.expected} in the same pull request.",
        file=sys.stderr,
    )
    return 1


if __name__ == "__main__":
    sys.exit(main())
