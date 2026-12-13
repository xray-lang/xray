"""Check failure propagation in the runtime archive and the linked CLI."""
import argparse
import os
from pathlib import Path
import re
import subprocess
import sys

sys.path.insert(0, str(Path(__file__).resolve().parents[1] / "lib"))
from xraytest.binary import find_dumpbin, find_nm


# Accept COFF import decoration, Mach-O's extra underscore, fortified
# libc spellings and versioned ELF imports. Exclude unrelated substrings.
JUMP = re.compile(rb"(?<![\w])(?:__imp_)?_*(?:sig)?(?:setjmp|longjmp)(?:_chk)?(?![\w])")
SOURCE = re.compile(rb"setjmp|longjmp|XRT_SETJMP|XRT_LONGJMP")


def inspect(path, archive, logs):
    if not path.is_file():
        raise SystemExit(f"missing artifact {path}")
    if os.name == "nt":
        tool = find_dumpbin()
        flags = ["/nologo", "/symbols" if archive else "/imports"]
        marker = b"UNDEF" if archive else b".dll"
    else:
        tool = find_nm()
        flags = ["-u"]
        marker = None
    if not tool:
        raise SystemExit("missing symbol inspection tool")
    result = subprocess.run([tool, *flags, path], capture_output=True, timeout=90)
    (logs / (path.name + ".stdout")).write_bytes(result.stdout)
    (logs / (path.name + ".stderr")).write_bytes(result.stderr)
    if result.returncode or not result.stdout.strip() or (marker and marker.lower() not in result.stdout.lower()):
        raise SystemExit(f"cannot verify symbols of {path} with {tool}, see {logs}")
    rows = result.stdout.splitlines()
    if os.name == "nt" and archive:
        rows = [line for line in rows if b"UNDEF" in line]
    return [f"{path.name}: {line!r}" for line in rows if JUMP.search(line)]


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("bootstrap", type=Path)
    parser.add_argument("archive", type=Path)
    parser.add_argument("cli", type=Path)
    parser.add_argument("logs", type=Path)
    args = parser.parse_args()
    args.logs.mkdir(parents=True, exist_ok=True)
    failures = inspect(args.archive, True, args.logs) + inspect(args.cli, False, args.logs)
    if args.bootstrap.resolve() != args.archive.resolve():
        failures.extend(inspect(args.bootstrap, True, args.logs))
    root = Path(__file__).resolve().parents[2]
    for directory in ("src", "include"):
        for path in sorted((root / directory).rglob("*")):
            if path.is_file() and SOURCE.search(path.read_bytes()):
                failures.append(str(path.relative_to(root)))
    if failures:
        raise SystemExit("unexpected nonlocal jumps\n" + "\n".join(failures))
    print(f"Verified sources and undefined symbols in {args.bootstrap}, {args.archive} and {args.cli}")


if __name__ == "__main__":
    main()
