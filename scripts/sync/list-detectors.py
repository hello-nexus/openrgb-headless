#!/usr/bin/env python3
"""Parse every REGISTER_*_DETECTOR* registration under Controllers/ and print a
sorted, stable, tab-separated table (macro kind, detector name, ID fields).
"""

from __future__ import annotations

import argparse
import re
import sys
from pathlib import Path

SOURCE_SUFFIXES = {".c", ".cc", ".cpp", ".cxx", ".h", ".hh", ".hpp", ".hxx"}

# Matches string literals, char literals, // comments, /* */ comments.
TOKEN_RE = re.compile(
    r'"(?:\\.|[^"\\])*"'
    r"|'(?:\\.|[^'\\])*'"
    r"|//[^\n]*"
    r"|/\*.*?\*/",
    re.DOTALL,
)

MACRO_START_RE = re.compile(r"\b(REGISTER_[A-Z0-9_]*DETECTOR[A-Z0-9_]*)\s*\(")

# Exact argument layouts after (name, func, ...) unless noted.
HID_SUFFIX_FIELDS: dict[str, tuple[str, ...]] = {
    "": ("vid", "pid"),
    "_I": ("vid", "pid", "interface"),
    "_IP": ("vid", "pid", "interface", "page"),
    "_IPU": ("vid", "pid", "interface", "page", "usage"),
    "_P": ("vid", "pid", "page"),
    "_PU": ("vid", "pid", "page", "usage"),
    "_I_ONLY": ("interface",),
    "_IP_ONLY": ("interface", "page"),
    "_IPU_ONLY": ("interface", "page", "usage"),
    "_P_ONLY": ("page",),
    "_PU_ONLY": ("page", "usage"),
    "_B": ("vid", "pid", "bus"),
    "_BP": ("vid", "pid", "bus", "page"),
    "_BPU": ("vid", "pid", "bus", "page", "usage"),
    "_B_ONLY": ("bus",),
    "_BP_ONLY": ("bus", "page"),
    "_BPU_ONLY": ("bus", "page", "usage"),
}


def strip_comments_and_defines(text: str) -> str:
    """Replace C/C++ comments with spaces (preserving line count) and blank out
    #define directives so macro definitions are not mistaken for invocations."""
    def repl(match: re.Match[str]) -> str:
        tok = match.group(0)
        if tok.startswith("//"):
            return " " * len(tok)
        if tok.startswith("/*"):
            return "".join("\n" if ch == "\n" else " " for ch in tok)
        return tok

    no_comments = TOKEN_RE.sub(repl, text)

    lines = no_comments.splitlines(keepends=True)
    out: list[str] = []
    in_define = False
    for line in lines:
        if not in_define and re.match(r"^\s*#\s*define\b", line):
            in_define = True
        if in_define:
            out.append("\n" if line.endswith("\n") else "")
            if not line.rstrip("\r\n").endswith("\\"):
                in_define = False
        else:
            out.append(line)
    return "".join(out)


def extract_balanced_args(text: str, open_paren_idx: int) -> tuple[str, int] | None:
    """Given the index of '(' in text, return (inner_text, close_paren_idx)."""
    depth = 0
    in_str = False
    in_chr = False
    escaped = False
    i = open_paren_idx
    n = len(text)
    while i < n:
        ch = text[i]
        if escaped:
            escaped = False
        elif in_str:
            if ch == "\\":
                escaped = True
            elif ch == '"':
                in_str = False
        elif in_chr:
            if ch == "\\":
                escaped = True
            elif ch == "'":
                in_chr = False
        else:
            if ch == '"':
                in_str = True
            elif ch == "'":
                in_chr = True
            elif ch == "(":
                depth += 1
            elif ch == ")":
                depth -= 1
                if depth == 0:
                    return text[open_paren_idx + 1 : i], i
        i += 1
    return None


def split_args(arg_str: str) -> list[str]:
    """Split a comma-separated C++ argument list at top-level commas."""
    args: list[str] = []
    buf: list[str] = []
    depth = 0
    in_str = False
    in_chr = False
    escaped = False
    for ch in arg_str:
        if escaped:
            buf.append(ch)
            escaped = False
            continue
        if in_str:
            buf.append(ch)
            if ch == "\\":
                escaped = True
            elif ch == '"':
                in_str = False
            continue
        if in_chr:
            buf.append(ch)
            if ch == "\\":
                escaped = True
            elif ch == "'":
                in_chr = False
            continue
        if ch == '"':
            in_str = True
            buf.append(ch)
        elif ch == "'":
            in_chr = True
            buf.append(ch)
        elif ch in "([{":
            depth += 1
            buf.append(ch)
        elif ch in ")]}":
            depth -= 1
            buf.append(ch)
        elif ch == "," and depth == 0:
            args.append("".join(buf).strip())
            buf = []
        else:
            buf.append(ch)
    tail = "".join(buf).strip()
    if tail:
        args.append(tail)
    return args


def unquote_name(token: str) -> str:
    """Decode adjacent C string literals (e.g. "foo" "bar") or return raw token."""
    parts = re.findall(r'"((?:\\.|[^"\\])*)"', token)
    if parts and re.fullmatch(r'(?:"(?:\\.|[^"\\])*"\s*)+', token):
        joined = "".join(parts)
        return joined.replace('\\"', '"').replace("\\\\", "\\")
    return re.sub(r"\s+", " ", token)


def normalize_token(token: str) -> str:
    return re.sub(r"\s+", " ", token.strip())


def extract_string_defines(text: str) -> dict[str, str]:
    """Collect same-file #define NAME "string" macros so detector names defined
    as local string constants resolve to their registered detector name."""
    defines: dict[str, str] = {}
    for match in re.finditer(
        r'^\s*#\s*define\s+([A-Za-z_][A-Za-z0-9_]*)[ \t]+((?:"(?:\\.|[^"\\])*"\s*)+)(?://.*|/\*.*?\*/)?\s*$',
        text,
        re.MULTILINE,
    ):
        defines[match.group(1)] = unquote_name(match.group(2).strip())
    return defines


def resolve_name(token: str, string_defines: dict[str, str]) -> str:
    stripped = token.strip()
    if stripped in string_defines:
        return string_defines[stripped]
    parts = re.findall(r'"((?:\\.|[^"\\])*)"', stripped)
    if parts and re.fullmatch(r'(?:"(?:\\.|[^"\\])*"\s*)+', stripped):
        joined = "".join(parts)
        return joined.replace('\\"', '"').replace("\\\\", "\\")
    collapsed = re.sub(r"\s+", " ", stripped)
    return f"<{collapsed}>"


def parse_macro(
    macro: str, args: list[str], string_defines: dict[str, str]
) -> tuple[str, str, str] | None:
    """Return (macro, name, formatted_id_fields) or None if unparseable."""
    if macro == "REGISTER_WOOTING_DETECTOR":
        if len(args) != 3:
            return None
        name = resolve_name(args[0], string_defines)
        fields = f"vid={normalize_token(args[1])} pid={normalize_token(args[2])}"
        return (macro, name, fields)

    if macro in ("REGISTER_I2C_BUS_DETECTOR", "REGISTER_DYNAMIC_I2C_BUS_DETECTOR"):
        if len(args) != 1:
            return None
        return (macro, normalize_token(args[0]), "")

    base = macro[:-9] if macro.endswith("_DISABLED") else macro

    if base in (
        "REGISTER_DETECTOR",
        "REGISTER_I2C_DETECTOR",
        "REGISTER_DYNAMIC_DETECTOR",
        "REGISTER_DYNAMIC_I2C_DETECTOR",
    ):
        if len(args) != 2:
            return None
        return (macro, resolve_name(args[0], string_defines), "")

    if base in ("REGISTER_I2C_DRAM_DETECTOR", "REGISTER_DYNAMIC_I2C_DRAM_DETECTOR"):
        if len(args) != 4:
            return None
        fields = f"jedec={normalize_token(args[2])} dram_type={normalize_token(args[3])}"
        return (macro, resolve_name(args[0], string_defines), fields)

    if base in ("REGISTER_I2C_PCI_DETECTOR", "REGISTER_DYNAMIC_I2C_PCI_DETECTOR"):
        if len(args) != 7:
            return None
        fields = (
            f"ven={normalize_token(args[2])} "
            f"dev={normalize_token(args[3])} "
            f"subven={normalize_token(args[4])} "
            f"subdev={normalize_token(args[5])} "
            f"addr={normalize_token(args[6])}"
        )
        return (macro, resolve_name(args[0], string_defines), fields)

    if base == "REGISTER_USB_SERIAL_DETECTOR":
        if len(args) != 4:
            return None
        fields = f"vid={normalize_token(args[2])} pid={normalize_token(args[3])}"
        return (macro, resolve_name(args[0], string_defines), fields)

    for prefix in (
        "REGISTER_HID_DETECTOR",
        "REGISTER_HID_WRAPPED_DETECTOR",
        "REGISTER_DYNAMIC_HID_DETECTOR",
    ):
        if base.startswith(prefix):
            suffix = base[len(prefix) :]
            field_names = HID_SUFFIX_FIELDS.get(suffix)
            if field_names is None:
                return None
            if len(args) != 2 + len(field_names):
                return None
            fields = " ".join(
                f"{fname}={normalize_token(val)}"
                for fname, val in zip(field_names, args[2:])
            )
            return (macro, resolve_name(args[0], string_defines), fields)

    return None


def scan_controllers(controllers_dir: Path) -> tuple[list[tuple[str, str, str]], list[str]]:
    entries: list[tuple[str, str, str]] = []
    unparsed: list[str] = []

    for path in sorted(controllers_dir.rglob("*")):
        if not path.is_file() or path.suffix.lower() not in SOURCE_SUFFIXES:
            continue
        raw = path.read_text(encoding="utf-8", errors="replace")
        string_defines = extract_string_defines(raw)
        cleaned = strip_comments_and_defines(raw)
        for match in MACRO_START_RE.finditer(cleaned):
            macro = match.group(1)
            open_idx = match.end() - 1
            balanced = extract_balanced_args(cleaned, open_idx)
            line_no = cleaned.count("\n", 0, match.start()) + 1
            rel = path.relative_to(controllers_dir.parent)
            if balanced is None:
                unparsed.append(f"{rel}:{line_no}: unterminated {macro}(...)")
                continue
            inner, _ = balanced
            args = split_args(inner)
            parsed = parse_macro(macro, args, string_defines)
            if parsed is None:
                unparsed.append(f"{rel}:{line_no}: unparseable {macro} with {len(args)} args")
                continue
            entries.append(parsed)

    entries.sort()
    return entries, unparsed


def main() -> int:
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument(
        "controllers",
        nargs="?",
        default=None,
        help="Path to Controllers/ directory (default: <repo>/Controllers)",
    )
    args = parser.parse_args()

    if args.controllers:
        controllers_dir = Path(args.controllers).resolve()
    else:
        controllers_dir = Path(__file__).resolve().parents[2] / "Controllers"

    if not controllers_dir.is_dir():
        print(f"error: Controllers directory not found: {controllers_dir}", file=sys.stderr)
        return 1

    entries, unparsed = scan_controllers(controllers_dir)
    if unparsed:
        for msg in unparsed:
            print(f"error: {msg}", file=sys.stderr)
        return 1

    for macro, name, fields in entries:
        if fields:
            print(f"{macro}\t{name}\t{fields}")
        else:
            print(f"{macro}\t{name}")
    return 0


if __name__ == "__main__":
    sys.exit(main())
