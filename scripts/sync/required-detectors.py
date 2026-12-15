#!/usr/bin/env python3
"""Collect every C# string literal from the Nexus service's OpenRGB detector
lists that matches a detector name in sync/detectors.lock, and print them sorted.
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

# Matches verbatim strings, regular strings, and comments so comments are skipped.
CS_TOKEN_RE = re.compile(
    r'@"(?P<verbatim>(?:""|[^"])*)"'
    r'|"(?P<regular>(?:\\.|[^"\\])*)"'
    r"|//[^\n]*"
    r"|/\*.*?\*/",
    re.DOTALL,
)


def load_lock_names(lock_path: Path) -> set[str]:
    names: set[str] = set()
    for line in lock_path.read_text(encoding="utf-8").splitlines():
        if not line:
            continue
        parts = line.split("\t")
        if len(parts) >= 2:
            names.add(parts[1])
    return names


def extract_cs_strings(text: str) -> set[str]:
    found: set[str] = set()
    for match in CS_TOKEN_RE.finditer(text):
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
        default=None,
        help="Path to sync/detectors.lock (default: <repo>/sync/detectors.lock)",
    )
    args = parser.parse_args()

    service_dir = Path(args.service).resolve()
    lock_path = (
        Path(args.lock).resolve()
        if args.lock
        else Path(__file__).resolve().parents[2] / "sync" / "detectors.lock"
    )

    if not lock_path.is_file():
        print(f"error: lock file not found: {lock_path}", file=sys.stderr)
        return 1

    known_detectors = load_lock_names(lock_path)
    matched: set[str] = set()

    for rel in SERVICE_FILES:
        src = service_dir / rel
        if not src.is_file():
            print(f"error: service file not found: {src}", file=sys.stderr)
            return 1
        literals = extract_cs_strings(src.read_text(encoding="utf-8", errors="replace"))
        matched.update(literals & known_detectors)

    for name in sorted(matched):
        print(name)
    return 0


if __name__ == "__main__":
    sys.exit(main())
