#!/usr/bin/env python3
"""Verify that every entry in sync/known-devices.json resolves to a matching
detector registration in the provided --dump JSONL file(s).
"""

from __future__ import annotations

import argparse
import json
import sys
from pathlib import Path
from typing import Any

KIND_ID_FIELDS: dict[str, tuple[str, ...]] = {
    "hid": ("vid", "pid", "interface", "usage_page", "usage", "bus"),
    "hid_wrapped": ("vid", "pid", "interface", "usage_page", "usage", "bus"),
    "i2c_pci": ("ven_id", "dev_id", "subven_id", "subdev_id", "i2c_addr"),
    "i2c_dram": ("jedec_id", "dram_type"),
    "usb_serial": ("vid", "pid"),
    "i2c": (),
    "generic": (),
    "dynamic": (),
}


def load_dump(path: Path) -> list[dict[str, Any]]:
    rows: list[dict[str, Any]] = []
    for line_no, raw in enumerate(path.read_text(encoding="utf-8").splitlines(), start=1):
        line = raw.strip()
        if not line:
            continue
        try:
            obj = json.loads(line)
        except json.JSONDecodeError as exc:
            raise ValueError(f"{path}:{line_no}: invalid JSON: {exc}") from exc
        rows.append(obj)
    return rows


def registration_key(kind: str, name: str, obj: dict[str, Any]) -> tuple[Any, ...]:
    fields = KIND_ID_FIELDS.get(kind)
    if fields is None:
        raise ValueError(f"unknown detector kind: {kind}")
    return (kind, name, tuple(obj[f] for f in fields))


def format_entry(entry: dict[str, Any]) -> str:
    kind = entry.get("kind", "?")
    fields = KIND_ID_FIELDS.get(kind, ())
    parts: list[str] = []
    for f in fields:
        val = entry.get(f)
        if isinstance(val, int) and val >= 0 and f in (
            "vid",
            "pid",
            "usage_page",
            "usage",
            "ven_id",
            "dev_id",
            "subven_id",
            "subdev_id",
            "i2c_addr",
            "jedec_id",
            "dram_type",
        ):
            width = 2 if f in ("i2c_addr", "dram_type") else 4
            parts.append(f"{f}=0x{val:0{width}X}")
        else:
            parts.append(f"{f}={val}")
    id_str = " ".join(parts)
    device = entry.get("device", "")
    detector = entry.get("detector", "")
    suffix = f" ({id_str})" if id_str else ""
    return f"{device} -> [{kind}] {detector}{suffix}"


def index_dump(rows: list[dict[str, Any]]) -> tuple[set[tuple[Any, ...]], set[tuple[str, str]]]:
    exact: set[tuple[Any, ...]] = set()
    by_detector: set[tuple[str, str]] = set()
    for row in rows:
        kind = row["kind"]
        name = row["name"]
        exact.add(registration_key(kind, name, row))
        by_detector.add((kind, name))
    return exact, by_detector


def main() -> int:
    repo_root = Path(__file__).resolve().parents[2]
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument(
        "--known",
        default=str(repo_root / "sync" / "known-devices.json"),
        help="Path to known-devices.json",
    )
    parser.add_argument(
        "--dump",
        action="append",
        required=True,
        help="Candidate detector dump JSONL file (repeatable)",
    )
    parser.add_argument(
        "--baseline",
        action="append",
        default=[],
        help="Pre-sync committed dump(s) for the platform(s) in --dump; "
        "an entry applies to this platform when its (kind, detector) is in --baseline "
        "or absent from --other-dump",
    )
    parser.add_argument(
        "--other-dump",
        action="append",
        default=[],
        help="Committed dump(s) for other platforms, used to verify no known device "
        "vanished from every platform",
    )
    args = parser.parse_args()

    known_path = Path(args.known).resolve()
    if not known_path.is_file():
        print(f"error: known-devices file not found: {known_path}", file=sys.stderr)
        return 1

    try:
        entries = json.loads(known_path.read_text(encoding="utf-8"))
    except json.JSONDecodeError as exc:
        print(f"error: invalid JSON in {known_path}: {exc}", file=sys.stderr)
        return 1

    if not isinstance(entries, list):
        print(f"error: {known_path} must contain a JSON array", file=sys.stderr)
        return 1

    dump_exact: set[tuple[Any, ...]] = set()
    for dump_arg in args.dump:
        dump_path = Path(dump_arg).resolve()
        if not dump_path.is_file():
            print(f"error: dump file not found: {dump_path}", file=sys.stderr)
            return 1
        try:
            exact, _ = index_dump(load_dump(dump_path))
        except (ValueError, KeyError) as exc:
            print(f"error: {exc}", file=sys.stderr)
            return 1
        dump_exact |= exact

    baseline_detectors: set[tuple[str, str]] = set()
    has_baseline = len(args.baseline) > 0
    for base_arg in args.baseline:
        base_path = Path(base_arg).resolve()
        if not base_path.is_file():
            print(f"error: baseline dump not found: {base_path}", file=sys.stderr)
            return 1
        try:
            _, by_det = index_dump(load_dump(base_path))
        except (ValueError, KeyError) as exc:
            print(f"error: {exc}", file=sys.stderr)
            return 1
        baseline_detectors |= by_det

    other_exact: set[tuple[Any, ...]] = set()
    for other_arg in args.other_dump:
        other_path = Path(other_arg).resolve()
        if not other_path.is_file():
            print(f"error: other-dump file not found: {other_path}", file=sys.stderr)
            return 1
        try:
            exact, _ = index_dump(load_dump(other_path))
        except (ValueError, KeyError) as exc:
            print(f"error: {exc}", file=sys.stderr)
            return 1
        other_exact |= exact

    failures: list[str] = []
    checked = 0
    skipped = 0

    for idx, entry in enumerate(entries):
        if not isinstance(entry, dict):
            failures.append(f"entry #{idx}: not a JSON object")
            continue
        kind = entry.get("kind")
        detector = entry.get("detector")
        if kind not in KIND_ID_FIELDS or not isinstance(detector, str):
            failures.append(f"entry #{idx}: invalid kind or detector ({entry})")
            continue
        missing_fields = [f for f in KIND_ID_FIELDS[kind] if f not in entry]
        if missing_fields:
            failures.append(
                f"entry #{idx} ({entry.get('device', '?')}): missing ID fields {missing_fields}"
            )
            continue

        key = registration_key(kind, detector, entry)
        in_dump = key in dump_exact
        in_other = key in other_exact

        if has_baseline:
            applies_here = (kind, detector) in baseline_detectors
            if applies_here:
                checked += 1
                if not in_dump:
                    failures.append(format_entry(entry))
            else:
                if args.other_dump and not in_dump and not in_other:
                    checked += 1
                    failures.append(f"{format_entry(entry)} [missing from all platforms]")
                else:
                    skipped += 1
        else:
            checked += 1
            if not in_dump and not in_other:
                failures.append(format_entry(entry))

    if failures:
        print(
            f"error: {len(failures)} known device(s) did not resolve:",
            file=sys.stderr,
        )
        for msg in failures:
            print(f"  - {msg}", file=sys.stderr)
        return 1

    print(
        f"OK: {checked} known device(s) resolved"
        + (f" ({skipped} skipped as non-platform)." if skipped else ".")
    )
    return 0


if __name__ == "__main__":
    sys.exit(main())
