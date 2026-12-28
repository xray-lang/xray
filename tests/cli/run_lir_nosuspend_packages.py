"""Verify source nosuspend obligations using actual locked packages and both backends."""

import argparse
import gzip
import hashlib
import io
import json
import os
from pathlib import Path
import subprocess
import sys
import tarfile

sys.path.insert(0, str(Path(__file__).resolve().parents[1] / "lib"))
from xraytest.artifacts import attempt_folder, run_attempt


CASES = (
    ("file_local", "final", "base", b"1\n", None),
    ("library_closed", "final", "child", None, "closed"),
    ("open_descendant", "descendant", "base", None, "dispatch"),
    ("ordinary", "ordinary", "child", b"2\n", None),
    ("closed_subclass", "ordinary", "closed_subclass", b"1\n", None),
    ("open_without_override", "open", "base", None, "dispatch"),
    ("open_with_override", "open", "child", None, "dispatch"),
    ("inherited_promise", "promised", "child", b"2\n", None),
    ("suspending_override", "promised", "suspending", None, "override"),
    ("obsolete_manifest", "open", "child", None, "dispatch"),
    ("bad_lock_checksum", "ordinary", "child", None, "checksum"),
)

OLD_DECLARATIONS = b"""[declarations]
version = 1
[[declarations.function]]
module = "src/main.xr"
owner = "Base"
name = "value"
no_suspend = true
"""


def install_package(profile, provider, obsolete_manifest):
    files = {"src/main.xr": provider}
    if obsolete_manifest:
        files["xray.toml"] = OLD_DECLARATIONS
    cache = profile / ".xray/cache"
    package = profile / ".xray/packages/fixture/dispatch/1.0.0"
    cache.mkdir(parents=True)
    archive = cache / "fixture-dispatch-1.0.0.tar.gz"
    with archive.open("xb") as output:
        with gzip.GzipFile(filename="", fileobj=output, mode="wb", mtime=0) as encoded:
            with tarfile.open(fileobj=encoded, mode="w") as tar:
                for relative, source in files.items():
                    installed = package / relative
                    installed.parent.mkdir(parents=True, exist_ok=True)
                    installed.write_bytes(source)
                    member = tarfile.TarInfo(relative)
                    member.size, member.mode = len(source), 0o644
                    tar.addfile(member, io.BytesIO(source))
    return hashlib.sha256(archive.read_bytes()).hexdigest(), package / "src/main.xr"


def diagnostic_matches(reason, stderr, provider, entry):
    if reason == "closed":
        return stderr.startswith(
            f"{entry}:3:7: error: E0350: the library does not open class 'Base' for inheritance. "
            "Store a 'Base' in a field and write your own methods".encode())
    if reason == "checksum":
        return stderr.startswith(f"{entry}:1:1: error: package 'fixture/dispatch' has no valid entry in the lock file".encode())
    path, marker, expected = {
        "dispatch": (provider, b"// rejected dispatch", b"another package may override this method, so the method itself must be declared nosuspend"),
        "override": (entry, b"// rejected override", b"a nosuspend function must not suspend: "),
    }[reason]
    line = next(index for index, row in enumerate(path.read_bytes().splitlines(), 1) if marker in row)
    first = stderr.splitlines()[0] if stderr else b""
    return first.startswith(f"{path}:{line}:".encode()) and expected in first


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--binary", type=Path, required=True)
    parser.add_argument("--root", type=Path, required=True)
    parser.add_argument("--output", type=Path, required=True)
    parser.add_argument("--compiler", required=True)
    args = parser.parse_args()
    root, binary, output = args.root.resolve(), args.binary.resolve(), args.output.resolve()
    sys.path.insert(0, str(root / "scripts"))
    from xray_process import run_child

    fixtures = root / "tests/fixtures/lir_cli/nosuspend_packages"
    output.mkdir(parents=True, exist_ok=True)
    work = attempt_folder("dispatch-", output)
    environment = dict(os.environ, XRAY_STDLIB_PATH=str(root / "stdlib"), NO_COLOR="1", XRAY_BACKTRACE="0")
    if os.name == "nt":
        environment["PATH"] = str(binary.parent) + os.pathsep + environment.get("PATH", "")

    records = []
    failures = []

    def run(cwd, profile, phase, command):
        argv = list(map(str, command))
        out, err = cwd / f"{phase}.stdout", cwd / f"{phase}.stderr"
        # The package resolver gets a private installed package cache in the child.
        child_environment = dict(environment, HOME=str(profile), USERPROFILE=str(profile))
        with out.open("xb") as stdout, err.open("xb") as stderr:
            status = run_child(argv, cwd=cwd, env=child_environment, stdin=subprocess.DEVNULL,
                               stdout=stdout, stderr=stderr, timeout=30)
        recorded = {"case": cwd.name, "phase": phase, "argv": argv, "exit": status,
                    "state": "TERMINAL_DRAINED"}
        for stream, path in (("stdout", out), ("stderr", err)):
            recorded[stream] = {"path": str(path), "sha256": hashlib.sha256(path.read_bytes()).hexdigest()}
        records.append(recorded)
        (work / "result.json").write_text(json.dumps(records, indent=2) + "\n", encoding="utf-8")
        return status, out.read_bytes(), err.read_bytes()

    for name, provider_name, consumer_name, expected, reason in CASES:
        cwd, entry_name = work / name, "main.xr"
        cwd.mkdir()
        profile = cwd / "resolver"
        contents = (fixtures / f"provider_{provider_name}.xr").read_bytes()
        digest, provider = install_package(profile, contents, name == "obsolete_manifest")
        lock_digest = "0" * 64 if reason == "checksum" else digest
        (cwd / "xray.lock").write_text(
            '[package.fixture/dispatch]\nversion = "1.0.0"\n'
            f'checksum = "sha256:{lock_digest}"\ndependencies = []\n', encoding="utf-8", newline="\n")
        (cwd / "xray.toml").write_text(
            '[package]\nname = "fixture/consumer"\nversion = "1.0.0"\nmain = "main.xr"\n',
            encoding="utf-8", newline="\n")
        entry = cwd / entry_name
        entry.write_bytes((fixtures / f"consumer_{consumer_name}.xr").read_bytes())
        executable = cwd / ("product.exe" if os.name == "nt" else "product")
        check = run(cwd, profile, "check", [binary, "check", entry])
        vm = run(cwd, profile, "vm", [binary, "run", entry])
        built = run(cwd, profile, "build", [
            binary, "build", "--native", entry, "-o", executable, "--cc", args.compiler,
        ])
        if reason:
            expected_rejection = (1, b"", check[2].splitlines(keepends=True)[0]) if reason == "checksum" and check[2] else check
            if (check[:2] != (1, b"") or not diagnostic_matches(reason, check[2], provider, entry)
                    or vm != expected_rejection or built != expected_rejection or executable.exists()):
                failures.append((name, "expected matching rejection at the intended site", check, vm, built))
            continue
        if built[0] or built[2] or not executable.is_file():
            failures.append((name, "required native product", built))
            continue
        native = run(cwd, profile, "native", [executable])
        if check != (0, b"", b"") or vm != (0, expected, b"") or native != vm:
            failures.append((name, "expected exact VM and native output", check, vm, native))

    if failures:
        for failure in failures:
            print(repr(failure), file=sys.stderr)
        raise SystemExit(f"Package dispatch failures: {len(failures)}. Artifacts: {work}")
    print(f"Package dispatch cases: {len(CASES)}")


if __name__ == "__main__":
    raise SystemExit(run_attempt(main))