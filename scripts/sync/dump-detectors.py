#!/usr/bin/env python3
"""Run a built OpenRGB binary with --dump-detectors and write the dump with LF
line endings. Takes the first --exe that exists. Fails when the output is not a
detector dump, which is what a binary without the option prints.
"""

from __future__ import annotations

import argparse
import json
import subprocess
import sys
from pathlib import Path


def is_registration(line: bytes) -> bool:
    try:
        obj = json.loads(line)
    except ValueError:
        return False
    return isinstance(obj, dict) and isinstance(obj.get("kind"), str) and isinstance(obj.get("name"), str)


def main() -> int:
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--exe", action="append", required=True, help="Candidate binary path (repeatable)")
    parser.add_argument("--out", required=True, help="Where to write the dump")
    parser.add_argument("--timeout", type=float, default=300, help="Seconds before the binary is killed")
    args = parser.parse_args()

    exe = next((Path(p) for p in args.exe if Path(p).is_file()), None)
    if exe is None:
        print(f"error: no binary found at: {', '.join(args.exe)}", file=sys.stderr)
        return 1

    try:
        proc = subprocess.run(
            [str(exe.resolve()), "--dump-detectors"], capture_output=True, check=False, timeout=args.timeout
        )
    except subprocess.TimeoutExpired:
        print(f"error: {exe} --dump-detectors did not exit within {args.timeout:g} s", file=sys.stderr)
        return 1
    sys.stderr.buffer.write(proc.stderr)
    if proc.returncode != 0:
        print(f"error: {exe} --dump-detectors exited {proc.returncode}", file=sys.stderr)
        return 1
    dump = proc.stdout.replace(b"\r\n", b"\n")
    lines = [l for l in dump.split(b"\n") if l.strip()]
    if not lines or not all(is_registration(l) for l in lines):
        print(
            f"error: {exe} --dump-detectors did not print a detector dump "
            "(a build without the option prints its help text)",
            file=sys.stderr,
        )
        return 1
    Path(args.out).write_bytes(dump)
    print(f"{exe}: {len(lines)} detector registration(s) written to {args.out}")
    return 0


if __name__ == "__main__":
    sys.exit(main())
