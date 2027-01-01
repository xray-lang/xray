"""Check failure propagation in the runtime archive and the linked CLI."""
import argparse
import hashlib
import json
import os
from pathlib import Path
import re
import subprocess
import sys

sys.path.insert(0, str(Path(__file__).resolve().parents[1] / "lib"))
from xraytest.binary import find_dumpbin, find_nm


# Accept COFF import decoration, Mach-O's extra underscore, fortified
# libc spellings and versioned ELF imports. Exclude unrelated substrings.
DECORATION = rb"(?<!\w)(?:__imp_)?_*"
JUMP = re.compile(DECORATION + rb"(?:(?:sig|builtin_|intrinsic_)?(?:setjmp(?:3|ex)?|longjmp))(?:_chk)?(?!\w)")
REMOVED = rb"xrt_exec_(?:raise|leave|bridge|check_outside)"
ENTRY = re.compile(DECORATION + REMOVED + rb"(?!\w)")
SOURCE = re.compile(rb"setjmp|longjmp|jmp_buf|XRT_SETJMP|XRT_LONGJMP|XRT_EXECUTION_HOST_BOUNDARY|"
                    rb"XRT_STATUS_(?:PANIC|FATAL)|" + REMOVED + rb"(?!\w)")


def inspect(path, role, logs, jumps=True):
    if not path.is_file():
        raise SystemExit(f"missing artifact {path}")
    archive = role != "cli"
    if os.name == "nt":
        tool = find_dumpbin()
        flags = ["/nologo", "/symbols"] if archive else ["/nologo", "/imports", "/exports"]
        marker = b"UNDEF" if archive else b".dll"
    else:
        tool = find_nm()
        # Read definitions too: a static runtime can satisfy a retired
        # entry locally, leaving no undefined reference after linking.
        flags = []
        marker = b" U "
    if not tool:
        raise SystemExit("missing symbol inspection tool")
    command = [tool, *flags, str(path)]
    result = subprocess.run(command, capture_output=True, timeout=90)
    (logs / (role + ".stdout")).write_bytes(result.stdout)
    (logs / (role + ".stderr")).write_bytes(result.stderr)
    digest = hashlib.sha256()
    with path.open("rb") as stream:
        for data in iter(lambda: stream.read(1024 * 1024), b""):
            digest.update(data)
    receipt = dict(command=command, sha256=digest.hexdigest(), status=result.returncode)
    (logs / (role + ".json")).write_text(json.dumps(receipt, indent=2) + "\n", encoding="utf-8")
    if result.returncode or marker.lower() not in result.stdout.lower():
        raise SystemExit(f"cannot verify symbols of {path} with {tool}, see {logs}")
    failures = []
    for line in result.stdout.splitlines():
        # Sanitizer executables may define libc interceptors themselves.
        # Only an import shows that this code jumps. The removed Xray entries
        # must also be absent from the definitions of both archives.
        imported = (not archive or b"UNDEF" in line) if os.name == "nt" else re.search(rb"\b[Uwv]\s+", line)
        if ENTRY.search(line) or (jumps and imported and JUMP.search(line)):
            failures.append(f"{role}: {line!r}")
    print(f"{role} {path.name} SHA256 {digest.hexdigest()}")
    return failures


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("bootstrap", type=Path)
    parser.add_argument("archive", type=Path)
    parser.add_argument("cli", type=Path)
    parser.add_argument("logs", type=Path)
    args = parser.parse_args()
    args.logs.mkdir(parents=True, exist_ok=True)
    # An archive of its own holds OpenSSL too, which jumps in a part that Xray
    # never calls. The sources below show that no file of Xray jumps.
    alone = args.bootstrap.resolve() == args.archive.resolve()
    failures = inspect(args.archive, "archive", args.logs, alone) + inspect(args.cli, "cli", args.logs, alone)
    if not alone:
        failures.extend(inspect(args.bootstrap, "bootstrap", args.logs))
    root = Path(__file__).resolve().parents[2]
    for directory in ("src", "include", "stdlib", "tests"):
        for path in sorted((root / directory).rglob("*")):
            if directory == "tests" and path.suffix not in {".c", ".h"}:
                continue
            if path.is_file() and (match := SOURCE.search(path.read_bytes())):
                failures.append(f"{path.relative_to(root)}: {match.group().decode('ascii')}")
    if failures:
        raise SystemExit("retired failure entry or nonlocal jump\n" + "\n".join(failures))
    print("Verified sources, jump imports and retired execution entries")


if __name__ == "__main__":
    main()
