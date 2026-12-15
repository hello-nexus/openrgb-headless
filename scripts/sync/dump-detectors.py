#!/usr/bin/env python3
"""Run a built OpenRGB binary with --dump-detectors and write the dump with LF
line endings. Takes the first --exe that exists.
"""

from __future__ import annotations

import argparse
import subprocess
import sys
from pathlib import Path


def main() -> int:
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--exe", action="append", required=True, help="Candidate binary path (repeatable)")
    parser.add_argument("--out", required=True, help="Where to write the dump")
    args = parser.parse_args()

    exe = next((Path(p) for p in args.exe if Path(p).is_file()), None)
    if exe is None:
        print(f"error: no binary found at: {', '.join(args.exe)}", file=sys.stderr)
        return 1

    proc = subprocess.run([str(exe.resolve()), "--dump-detectors"], capture_output=True, check=False)
    sys.stderr.buffer.write(proc.stderr)
    if proc.returncode != 0:
        print(f"error: {exe} --dump-detectors exited {proc.returncode}", file=sys.stderr)
        return 1
    dump = proc.stdout.replace(b"\r\n", b"\n")
    if not dump.strip():
        print(f"error: {exe} --dump-detectors printed nothing", file=sys.stderr)
        return 1
    Path(args.out).write_bytes(dump)
    print(f"{exe}: {dump.count(10)} detector registration(s) written to {args.out}")
    return 0


if __name__ == "__main__":
    sys.exit(main())
