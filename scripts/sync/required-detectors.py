#!/usr/bin/env python3
"""Collect every C# string literal from the Nexus service's OpenRGB detector
lists that matches a detector name in any of the given sync/detectors.lock
files, and print them sorted.
"""

from __future__ import annotations

import argparse
import re
import sys
from pathlib import Path

SERVICE_FILES = (
    "src/Lighting/Rgb/NativeDetectorClaims.cs",
    "src/Lighting/Rgb/OpenRgbLegacyGpuI2cDetectors.cs",
    "src/Lighting/Rgb/OpenRgbAmdGpuI2cDetectors.cs",
    "src/Lighting/Rgb/OpenRgbGamepadDefaults.cs",
    "src/Lighting/Rgb/OpenRgbProcessManager.cs",
    "src/Cooling/LiquidctlOwnership.cs",
)

# Matches comments, C# raw string literal openers ("""), verbatim strings (@"..."),
# regular strings ("..."), and char literals ('...') in source order.
CS_TOKEN_RE = re.compile(
    r"//[^\n]*"
    r"|/\*.*?\*/"
    r'|(?P<raw>"{3,})'
    r'|@"(?P<verbatim>(?:""|[^"])*)"'
    r'|"(?P<regular>(?:\\.|[^"\\])*)"'
    r"|'(?:\\.|[^'\\])*'",
    re.DOTALL,
)


def load_lock_names(lock_paths: list[Path]) -> set[str]:
    names: set[str] = set()
    for lock_path in lock_paths:
        for line in lock_path.read_text(encoding="utf-8").splitlines():
            if not line:
                continue
            parts = line.split("\t")
            if len(parts) >= 2:
                names.add(parts[1])
    return names


def extract_cs_strings(text: str, source_label: str) -> set[str]:
    found: set[str] = set()
    for match in CS_TOKEN_RE.finditer(text):
        if match.group("raw") is not None:
            line_no = text.count("\n", 0, match.start()) + 1
            raise ValueError(
                f"{source_label}:{line_no}: unsupported C# raw string literal (\"\"\"); "
                "update scripts/sync/required-detectors.py before relying on its output"
            )
        v = match.group("verbatim")
        if v is not None:
            found.add(v.replace('""', '"'))
            continue
        r = match.group("regular")
        if r is not None:
            found.add(r.replace('\\"', '"').replace("\\\\", "\\"))
    return found


def main() -> int:
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument(
        "--service",
        required=True,
        help="Path to a nexus-service checkout",
    )
    parser.add_argument(
        "--lock",
        action="append",
        dest="locks",
        default=None,
        help="Path to a detectors.lock file (repeatable; default: <repo>/sync/detectors.lock)",
    )
    args = parser.parse_args()

    service_dir = Path(args.service).resolve()
    if args.locks:
        lock_paths = [Path(p).resolve() for p in args.locks]
    else:
        lock_paths = [Path(__file__).resolve().parents[2] / "sync" / "detectors.lock"]

    for lock_path in lock_paths:
        if not lock_path.is_file():
            print(f"error: lock file not found: {lock_path}", file=sys.stderr)
            return 1

    known_detectors = load_lock_names(lock_paths)
    matched: set[str] = set()

    for rel in SERVICE_FILES:
        src = service_dir / rel
        if not src.is_file():
            print(f"error: service file not found: {src}", file=sys.stderr)
            return 1
        try:
            literals = extract_cs_strings(
                src.read_text(encoding="utf-8", errors="replace"), rel
            )
        except ValueError as exc:
            print(f"error: {exc}", file=sys.stderr)
            return 1
        matched.update(literals & known_detectors)

    for name in sorted(matched):
        print(name)
    return 0


if __name__ == "__main__":
    sys.exit(main())
