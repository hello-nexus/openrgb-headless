#!/usr/bin/env python3
"""Fail when a protected detector registration is lost.

Protected registrations are the entries of sync/known-devices.json and, when
--baseline is given, every baseline registration whose detector name is listed
in sync/required-detectors.txt.

With --baseline (one platform): a protected registration present in the
baseline must still be present in --dump and must not have become disabled by
default. Without --baseline: every known device must resolve in at least one
--dump.

An intentional change is acknowledged by editing sync/known-devices.json (known
devices) or by an entry in sync/acknowledged-detector-changes.txt (detectors
the service relies on). An entry names the base commit and every registration
of the detector at that commit and in the build, and applies only when all
three are exactly what the run sees.
"""

from __future__ import annotations

import argparse
import json
import os
import re
import sys
from collections import defaultdict
from pathlib import Path
from typing import Any, NamedTuple

SHA_RE = re.compile(r"^[0-9a-f]{40}$")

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


def format_registration(key: tuple[Any, ...]) -> str:
    kind, name, ids = key
    entry = {"kind": kind, "detector": name, "device": name}
    entry.update(zip(KIND_ID_FIELDS[kind], ids))
    return format_entry(entry).split(" -> ", 1)[1]


def registration(key: tuple[Any, ...], enabled: bool) -> dict[str, Any]:
    kind, name, ids = key
    obj: dict[str, Any] = {"kind": kind, "name": name, "enabled_by_default": enabled}
    obj.update(zip(KIND_ID_FIELDS[kind], ids))
    return obj


def detector_states(flags: dict[tuple[Any, ...], set[bool]]) -> dict[str, set[tuple[Any, ...]]]:
    by_name: dict[str, set[tuple[Any, ...]]] = defaultdict(set)
    for key, enabled in flags.items():
        by_name[key[1]].add((key, any(enabled)))
    return by_name


def acknowledgement_line(base_sha: str, name: str, base: Any, head: Any) -> str:
    def rows(state: Any) -> list[dict[str, Any]]:
        return sorted((registration(k, e) for k, e in state), key=lambda r: json.dumps(r, sort_keys=True))

    entry = {"base_commit": base_sha, "detector": name, "base": rows(base), "head": rows(head)}
    return json.dumps(entry, sort_keys=True, separators=(",", ":"))


def load_name_list(path: Path) -> set[str]:
    return {
        line.strip()
        for line in path.read_text(encoding="utf-8").splitlines()
        if line.strip() and not line.strip().startswith("#")
    }


class Acknowledgement(NamedTuple):
    line_no: int
    base_commit: str
    detector: str
    base: Any
    head: Any


def parse_state(rows: Any, detector: str) -> Any:
    if not isinstance(rows, list):
        raise ValueError('"base" and "head" must be lists of registrations')
    state = set()
    for row in rows:
        if not isinstance(row, dict) or row.get("name") != detector:
            raise ValueError(f'every registration must be an object with "name" equal to "{detector}"')
        state.add((registration_key(row["kind"], detector, row), bool(row.get("enabled_by_default", True))))
    return frozenset(state)


def load_acknowledged_changes(path: Path) -> list[Acknowledgement]:
    entries: list[Acknowledgement] = []
    for line_no, raw in enumerate(path.read_text(encoding="utf-8").splitlines(), start=1):
        line = raw.strip()
        if not line or line.startswith("#"):
            continue
        try:
            obj = json.loads(line)
            if not isinstance(obj, dict) or set(obj) != {"base_commit", "detector", "base", "head"}:
                raise ValueError('expected exactly the keys "base_commit", "detector", "base" and "head"')
            base_commit, detector = obj["base_commit"], obj["detector"]
            if not isinstance(base_commit, str) or not SHA_RE.match(base_commit):
                raise ValueError("base_commit must be a full lowercase commit SHA")
            if not isinstance(detector, str) or not detector:
                raise ValueError("detector must be a detector name")
            base = parse_state(obj["base"], detector)
            head = parse_state(obj["head"], detector)
            if not base:
                raise ValueError('"base" must list at least one registration')
        except (json.JSONDecodeError, KeyError, TypeError, ValueError) as exc:
            raise ValueError(f"{path}:{line_no}: not an acknowledgement entry: {exc}") from exc
        entries.append(Acknowledgement(line_no, base_commit, detector, base, head))
    return entries


def index_dump(
    rows: list[dict[str, Any]],
) -> tuple[dict[tuple[Any, ...], set[bool]], int]:
    by_key: dict[tuple[Any, ...], set[bool]] = defaultdict(set)
    for row in rows:
        kind = row["kind"]
        name = row["name"]
        key = registration_key(kind, name, row)
        by_key[key].add(bool(row.get("enabled_by_default", True)))
    return by_key, len(rows)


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
        help="Dump of the base commit for the platform in --dump; a protected "
        "registration applies to this platform when it is in --baseline",
    )
    parser.add_argument(
        "--required",
        default=str(repo_root / "sync" / "required-detectors.txt"),
        help="Path to required-detectors.txt (used only with --baseline)",
    )
    parser.add_argument(
        "--base-sha",
        default="",
        help="Commit the --baseline dump was built from (required with --baseline)",
    )
    parser.add_argument(
        "--acknowledged-changes",
        default=str(repo_root / "sync" / "acknowledged-detector-changes.txt"),
        help="Path to acknowledged-detector-changes.txt",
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
    if len(entries) == 0:
        print(f"error: {known_path} contains no entries", file=sys.stderr)
        return 1

    dump_flags: dict[tuple[Any, ...], set[bool]] = defaultdict(set)
    for dump_arg in args.dump:
        dump_path = Path(dump_arg).resolve()
        if not dump_path.is_file():
            print(f"error: dump file not found: {dump_path}", file=sys.stderr)
            return 1
        try:
            indexed, _ = index_dump(load_dump(dump_path))
        except (ValueError, KeyError) as exc:
            print(f"error: {exc}", file=sys.stderr)
            return 1
        for k, flags in indexed.items():
            dump_flags[k] |= flags

    baseline_flags: dict[tuple[Any, ...], set[bool]] = defaultdict(set)
    baseline_exact: set[tuple[Any, ...]] = set()
    has_baseline = len(args.baseline) > 0
    for base_arg in args.baseline:
        base_path = Path(base_arg).resolve()
        if not base_path.is_file():
            print(f"error: baseline dump not found: {base_path}", file=sys.stderr)
            return 1
        try:
            indexed, row_count = index_dump(load_dump(base_path))
        except (ValueError, KeyError) as exc:
            print(f"error: {exc}", file=sys.stderr)
            return 1
        if row_count == 0:
            print(f"error: baseline dump is empty: {base_path}", file=sys.stderr)
            return 1
        baseline_exact |= set(indexed.keys())
        for k, flags in indexed.items():
            baseline_flags[k] |= flags

    required_names: set[str] = set()
    acknowledgements: list[Acknowledgement] = []
    changes_path = Path(args.acknowledged_changes).resolve()
    if has_baseline:
        if not SHA_RE.match(args.base_sha):
            print("error: --baseline needs --base-sha with the full commit SHA of the base", file=sys.stderr)
            return 1
        required_path = Path(args.required).resolve()
        if not required_path.is_file():
            print(f"error: required detectors file not found: {required_path}", file=sys.stderr)
            return 1
        required_names = load_name_list(required_path)
        if not required_names:
            print(f"error: {required_path} contains no detector names", file=sys.stderr)
            return 1
        if changes_path.is_file():
            try:
                acknowledgements = load_acknowledged_changes(changes_path)
            except ValueError as exc:
                print(f"error: {exc}", file=sys.stderr)
                return 1
        annotation = "::warning::" if os.environ.get("GITHUB_ACTIONS") else "warning: "
        for ack in acknowledgements:
            if ack.base_commit != args.base_sha:
                print(
                    f"{annotation}{changes_path.name} line {ack.line_no} acknowledges a change against "
                    f"{ack.base_commit}, not against this run's base {args.base_sha}. It is ignored; delete it."
                )

    failures: list[str] = []
    required_failures: list[str] = []
    required_lines: list[str] = []
    required_checked = 0
    acknowledged_count = 0
    base_states = detector_states(baseline_flags)
    head_states = detector_states(dump_flags)
    changed: dict[str, list[str]] = defaultdict(list)
    for key in sorted(baseline_exact):
        name = key[1]
        if name not in required_names:
            continue
        required_checked += 1
        if key not in dump_flags:
            reason = "re-identified" if name in head_states else "removed or renamed"
        elif any(baseline_flags[key]) and not any(dump_flags[key]):
            reason = "disabled by default"
        else:
            continue
        changed[name].append(f"{format_registration(key)} [{reason}]")

    used: set[int] = set()
    for name, messages in changed.items():
        base_state = frozenset(base_states[name])
        head_state = frozenset(head_states.get(name, ()))
        matching = [
            ack.line_no
            for ack in acknowledgements
            if (ack.base_commit, ack.detector, ack.base, ack.head) == (args.base_sha, name, base_state, head_state)
        ]
        if matching:
            used.update(matching)
            acknowledged_count += len(messages)
            for message in messages:
                print(f"note: acknowledged change: {message}")
            continue
        required_failures.extend(messages)
        required_lines.append(acknowledgement_line(args.base_sha, name, base_state, head_state))

    for ack in acknowledgements:
        if ack.base_commit == args.base_sha and ack.line_no not in used:
            print(f"note: {changes_path.name} line {ack.line_no} matches no change in this comparison")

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
        allow_disabled = entry.get("enabled_by_default") is False
        in_dump = key in dump_flags

        if has_baseline:
            applies_here = key in baseline_exact
            if applies_here:
                checked += 1
                if not in_dump:
                    failures.append(format_entry(entry))
                elif not allow_disabled and not any(dump_flags[key]):
                    failures.append(f"{format_entry(entry)} [disabled by default]")
            else:
                skipped += 1
        else:
            checked += 1
            if not in_dump:
                failures.append(format_entry(entry))
            elif not allow_disabled and not any(dump_flags[key]):
                failures.append(f"{format_entry(entry)} [disabled by default]")

    if failures:
        print(
            f"error: {len(failures)} known device(s) did not resolve:",
            file=sys.stderr,
        )
        for msg in failures:
            print(f"  - {msg}", file=sys.stderr)
        print(
            "If the change is intentional, update or remove the entry in "
            "sync/known-devices.json in the same commit.",
            file=sys.stderr,
        )

    if required_failures:
        print(
            f"error: {len(required_failures)} registration(s) of detectors the service "
            "relies on changed:",
            file=sys.stderr,
        )
        for msg in required_failures:
            print(f"  - {msg}", file=sys.stderr)
        print(
            "If the change is intentional, paste these lines into "
            "sync/acknowledged-detector-changes.txt in the same commit. Each covers exactly "
            f"this change of one detector against base {args.base_sha}:",
            file=sys.stderr,
        )
        for line in required_lines:
            print(line, file=sys.stderr)

    if failures or required_failures:
        return 1

    print(
        f"OK: {checked} known device(s) resolved"
        + (f" ({skipped} skipped as non-platform)" if skipped else "")
        + (f", {required_checked - acknowledged_count} required registration(s) unchanged" if has_baseline else "")
        + (f", {acknowledged_count} acknowledged change(s)" if acknowledged_count else "")
        + "."
    )
    return 0


if __name__ == "__main__":
    sys.exit(main())
