#!/usr/bin/env python3
"""Compare two detector dump JSONL files (--base and --head) and print a
Markdown summary of added, removed, renamed, re-identified, and default-changed
registrations.

Always exits 0: pass/fail checks live in the dump freshness check and
check-known-devices.py.
"""

from __future__ import annotations

import argparse
import json
import sys
from collections import Counter, defaultdict
from pathlib import Path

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

HEX4_FIELDS = {
    "vid",
    "pid",
    "usage_page",
    "usage",
    "ven_id",
    "dev_id",
    "subven_id",
    "subdev_id",
    "jedec_id",
}
HEX2_FIELDS = {"i2c_addr", "dram_type"}


def load_dump(
    path: Path,
) -> tuple[
    Counter[tuple[str, str, tuple[int, ...]]],
    dict[tuple[str, str, tuple[int, ...]], list[bool]],
]:
    counts: Counter[tuple[str, str, tuple[int, ...]]] = Counter()
    defaults: dict[tuple[str, str, tuple[int, ...]], list[bool]] = defaultdict(list)
    for line_no, raw in enumerate(path.read_text(encoding="utf-8").splitlines(), start=1):
        line = raw.strip()
        if not line:
            continue
        obj = json.loads(line)
        kind = obj["kind"]
        name = obj["name"]
        fields = KIND_ID_FIELDS.get(kind)
        if fields is None:
            raise ValueError(f"{path}:{line_no}: unknown kind {kind!r}")
        ids = tuple(int(obj[f]) for f in fields)
        key = (kind, name, ids)
        counts[key] += 1
        if "enabled_by_default" in obj:
            defaults[key].append(bool(obj["enabled_by_default"]))
    return counts, defaults


def load_known(path: Path) -> dict[tuple[str, str, tuple[int, ...]], list[str]]:
    by_key: dict[tuple[str, str, tuple[int, ...]], list[str]] = defaultdict(list)
    entries = json.loads(path.read_text(encoding="utf-8"))
    for entry in entries:
        kind = entry["kind"]
        detector = entry["detector"]
        fields = KIND_ID_FIELDS[kind]
        ids = tuple(int(entry[f]) for f in fields)
        by_key[(kind, detector, ids)].append(entry.get("device", detector))
    return by_key


def format_ids(kind: str, ids: tuple[int, ...]) -> str:
    fields = KIND_ID_FIELDS[kind]
    parts: list[str] = []
    for f, val in zip(fields, ids):
        if val < 0:
            continue
        if f in HEX4_FIELDS:
            parts.append(f"{f}=0x{val:04X}")
        elif f in HEX2_FIELDS:
            parts.append(f"{f}=0x{val:02X}")
        else:
            parts.append(f"{f}={val}")
    return " ".join(parts) if parts else "(no IDs)"


def known_tag(
    known: dict[tuple[str, str, tuple[int, ...]], list[str]],
    key: tuple[str, str, tuple[int, ...]],
) -> str:
    devices = known.get(key)
    if not devices:
        return ""
    sample = ", ".join(devices[:2])
    if len(devices) > 2:
        sample += f" (+{len(devices) - 2} more)"
    return f" **[KNOWN: {sample}]**"


def expand_counter(
    diff: Counter[tuple[str, str, tuple[int, ...]]],
) -> list[tuple[str, str, tuple[int, ...]]]:
    items: list[tuple[str, str, tuple[int, ...]]] = []
    for key in sorted(diff):
        items.extend([key] * diff[key])
    return items


def format_bool_list(vals: list[bool]) -> str:
    uniq = sorted(set(vals))
    return "/".join("true" if v else "false" for v in uniq)


def run_diff(args: argparse.Namespace) -> int:
    base_path = Path(args.base).resolve()
    head_path = Path(args.head).resolve()
    if not base_path.is_file():
        print(f"## {args.title}")
        print()
        print(f"Warning: base dump not found: `{base_path}`.")
        return 0
    if not head_path.is_file():
        print(f"## {args.title}")
        print()
        print(f"Warning: head dump not found: `{head_path}`.")
        return 0

    base_counts, base_defaults = load_dump(base_path)
    head_counts, head_defaults = load_dump(head_path)

    known: dict[tuple[str, str, tuple[int, ...]], list[str]] = {}
    if args.known:
        known_path = Path(args.known).resolve()
        if known_path.is_file():
            known = load_known(known_path)

    removed_list = expand_counter(base_counts - head_counts)
    added_list = expand_counter(head_counts - base_counts)

    # 1. Renamed: same (kind, ids) with non-empty ids, different name.
    added_by_id: dict[tuple[str, tuple[int, ...]], list[int]] = defaultdict(list)
    for idx, (kind, _name, ids) in enumerate(added_list):
        if ids:
            added_by_id[(kind, ids)].append(idx)

    used_removed: set[int] = set()
    used_added: set[int] = set()
    renamed: list[tuple[str, str, str, tuple[int, ...]]] = []

    for r_idx, (kind, old_name, ids) in enumerate(removed_list):
        if not ids:
            continue
        candidates = added_by_id.get((kind, ids))
        if candidates:
            a_idx = candidates.pop(0)
            new_name = added_list[a_idx][1]
            renamed.append((kind, old_name, new_name, ids))
            used_removed.add(r_idx)
            used_added.add(a_idx)

    # 2. Re-identified: same (kind, name), different ids.
    added_by_name: dict[tuple[str, str], list[int]] = defaultdict(list)
    for idx, (kind, name, _ids) in enumerate(added_list):
        if idx not in used_added:
            added_by_name[(kind, name)].append(idx)

    reidentified: list[tuple[str, str, tuple[int, ...], tuple[int, ...]]] = []
    for r_idx, (kind, name, old_ids) in enumerate(removed_list):
        if r_idx in used_removed:
            continue
        candidates = added_by_name.get((kind, name))
        if candidates:
            a_idx = candidates.pop(0)
            new_ids = added_list[a_idx][2]
            reidentified.append((kind, name, old_ids, new_ids))
            used_removed.add(r_idx)
            used_added.add(a_idx)

    removed = [item for idx, item in enumerate(removed_list) if idx not in used_removed]
    added = [item for idx, item in enumerate(added_list) if idx not in used_added]

    # 3. Default changed: same (kind, name, ids) present in both, enabled_by_default differs.
    default_changed: list[tuple[str, str, tuple[int, ...], list[bool], list[bool]]] = []
    for key in sorted(set(base_counts.keys()) & set(head_counts.keys())):
        b_vals = sorted(base_defaults.get(key, []))
        h_vals = sorted(head_defaults.get(key, []))
        if b_vals != h_vals:
            default_changed.append((key[0], key[1], key[2], b_vals, h_vals))

    print(
        f"## {args.title} "
        f"(+{len(added)} added, -{len(removed)} removed, "
        f"{len(renamed)} renamed, {len(reidentified)} re-identified, "
        f"{len(default_changed)} default changed)"
    )
    print()

    if not (added or removed or renamed or reidentified or default_changed):
        print("No detector registrations changed.")
        return 0

    if removed:
        print(f"### Removed ({len(removed)})")
        print()
        for kind, name, ids in removed:
            tag = known_tag(known, (kind, name, ids))
            print(f"- `{kind}` `{name}` ({format_ids(kind, ids)}){tag}")
        print()

    if renamed:
        print(f"### Renamed ({len(renamed)})")
        print()
        for kind, old_name, new_name, ids in renamed:
            tag = known_tag(known, (kind, old_name, ids))
            print(f"- `{kind}` `{old_name}` -> `{new_name}` ({format_ids(kind, ids)}){tag}")
        print()

    if reidentified:
        print(f"### Re-identified ({len(reidentified)})")
        print()
        for kind, name, old_ids, new_ids in reidentified:
            tag = known_tag(known, (kind, name, old_ids))
            print(
                f"- `{kind}` `{name}`: "
                f"`{format_ids(kind, old_ids)}` -> `{format_ids(kind, new_ids)}`{tag}"
            )
        print()

    if default_changed:
        print(f"### Default changed ({len(default_changed)})")
        print()
        for kind, name, ids, old_vals, new_vals in default_changed:
            tag = known_tag(known, (kind, name, ids))
            print(
                f"- `{kind}` `{name}` ({format_ids(kind, ids)}): "
                f"enabled_by_default `{format_bool_list(old_vals)}` -> `{format_bool_list(new_vals)}`{tag}"
            )
        print()

    if added:
        print(f"### Added ({len(added)})")
        print()
        for kind, name, ids in added:
            tag = known_tag(known, (kind, name, ids))
            print(f"- `{kind}` `{name}` ({format_ids(kind, ids)}){tag}")
        print()

    return 0


def main() -> int:
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--base", required=True, help="Base detector dump JSONL")
    parser.add_argument("--head", required=True, help="Head detector dump JSONL")
    parser.add_argument(
        "--known",
        default=None,
        help="Optional known-devices.json to mark affected known devices",
    )
    parser.add_argument(
        "--title",
        default="Detector table diff",
        help="Markdown heading title",
    )
    args = parser.parse_args()

    try:
        return run_diff(args)
    except Exception as exc:
        print(f"## {args.title}")
        print()
        print(f"Warning: detector diff failed ({type(exc).__name__}: {exc}).")
        return 0


if __name__ == "__main__":
    sys.exit(main())
