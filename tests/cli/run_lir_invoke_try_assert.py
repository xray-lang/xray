"""Exercise typed error calls through the register VM and a generated native executable."""

from __future__ import annotations

import argparse
import json
import os
from concurrent.futures import ThreadPoolExecutor
from pathlib import Path
import re
import stat
import sys
import tempfile

sys.path.insert(0, str(Path(__file__).resolve().parents[1] / "lib"))
from xraytest.library_probe import library_probe
from xraytest.lir_refusal import paranoid_build, publish_refusal, read_catalogue, valid_lowering_refusal
from xraytest import proc
from xraytest.artifacts import attempt_folder, run_attempt
from xraytest.build_limits import MODULE_BUILD_SECONDS, PRODUCT_SECONDS, native_build_seconds
from xraytest.diagnostics import fixture_stderr, stdlib_site
from xraytest.overflow import overflow_checks


RECORD_TIME = re.compile(rb"\b\d{4}-\d{2}-\d{2}T\d{2}:\d{2}:\d{2}\.\d{3}Z")


def main() -> None:
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--binary", type=Path, required=True)
    parser.add_argument("--root", type=Path, required=True)
    parser.add_argument("--output", type=Path, required=True)
    parser.add_argument("--compiler", help="Use this native C provider")
    parser.add_argument("--fixtures", type=Path, default=Path("tests/fixtures/lir_cli/invoke_try_assert"),
                        help="Fixture directory relative to the source root")
    parser.add_argument("--case", action="append", default=[], help="Run only these named cases")
    parser.add_argument("--jobs", type=int, choices=(1, 2), default=1,
                        help="Number of independent fixture groups to run concurrently")
    args = parser.parse_args()
    root, binary = args.root.resolve(), args.binary.resolve()
    fixtures = root / args.fixtures
    try:
        cases = read_catalogue(fixtures / "cases.json")
    except ValueError as exc:
        parser.error(str(exc))
    if not cases:
        parser.error("Error call fixtures and cases.json must match exactly")
    variant_sources = any("source" in case for case in cases.values())
    if any("lowering_error" in case and (variant_sources or "source_error" in case) for case in cases.values()):
        parser.error("A lowering refusal requires its own entry fixture and successful Source checking")
    if variant_sources:
        for case in cases.values():
            filename = case.get("source", "")
            source = Path(filename)
            if source.name != filename or source.suffix != ".xr" or not (fixtures / source).is_file():
                parser.error("Each runtime variant must name an existing entry fixture")
    elif set(cases) != {path.stem for path in fixtures.glob("*.xr")}:
        parser.error("Error call fixtures and cases.json must match exactly")
    for name, case in cases.items():
        if "temp_directories" in case and (type(case["temp_directories"]) is not int or
                                          case["temp_directories"] < 1 or "source_error" in case):
            parser.error(f"{name} must specify a positive directory count for a runtime case")
        if "setup" in case and case is not next(iter(cases.values())):
            parser.error("Only the first variant of a source may declare its host fixture setup")
    unknown = set(args.case) - cases.keys()
    if unknown:
        parser.error("Unknown error call cases: " + ", ".join(sorted(unknown)))
    by_source = {}
    for name, case in cases.items():
        if not args.case or name in args.case:
            source = fixtures / case.get("source", f"{name}.xr")
            by_source.setdefault(source, []).append((name, case))

    has_refusals = any("lowering_error" in variants[0][1] for variants in by_source.values())
    paranoid = paranoid_build(binary) if has_refusals else False
    args.output.mkdir(parents=True, exist_ok=True)
    environment = dict(os.environ, XRAY_STDLIB_PATH=str(root / "stdlib"), NO_COLOR="1", XRAY_BACKTRACE="0")
    if os.name == "nt":
        environment["PATH"] = str(binary.parent) + os.pathsep + environment.get("PATH", "")
    for case in cases.values():
        for variable in case.get("set_env", {}):
            environment.pop(variable, None)
    # Keep every variant of a source with its setup and executable. Each group
    # owns its files and its failures. Report them in a deterministic order.
    jobs = min(args.jobs, len(by_source))
    sources = sorted(by_source) if jobs > 1 else list(by_source)
    groups = [(attempt_folder("try-assert-", args.output.resolve()), sources[i::jobs])
              for i in range(jobs)]

    def exercise(group):
        directory, paths = group
        return run_sources(root, binary, args.compiler, directory, environment, variant_sources,
                           paranoid, ((path, by_source[path]) for path in paths))

    if jobs == 1:
        results = [exercise(groups[0])]
    else:
        with ThreadPoolExecutor(max_workers=jobs) as pool:
            pending = [pool.submit(exercise, group) for group in groups]
        # A worker exception must not hide another group's diagnostics.
        results = [job.result() if job.exception() is None else job.exception() for job in pending]
    failed = 0
    errors = []
    for (directory, _), failures in zip(groups, results, strict=True):
        if isinstance(failures, BaseException):
            errors.append(failures)
            continue
        for failure in failures:
            print(repr(failure), file=sys.stderr)
        if failures:
            print(f"artifacts: {directory}", file=sys.stderr)
            failed += len(failures)
    if len(errors) == 1:
        raise errors[0]
    if errors:
        raise BaseExceptionGroup("fixture workers failed", errors)
    if failed:
        raise SystemExit(f"{failed} error call checks failed")
    print("Error call exits, output and any requested VM trace match expectations")


def run_sources(root, binary, compiler, work, environment, variant_sources, paranoid, sources):
    failures = []

    def run(label, command, *, trace=False, set_env=None, timeout=30):
        child_env = environment.copy()
        if set_env is not None:
            child_env.update(set_env)
        if trace:
            child_env["XRAY_BACKTRACE"] = "1"
        result = proc.run(command, cwd=work, env=child_env, timeout=timeout)
        (work / f"{label}.stdout").write_bytes(result.stdout)
        (work / f"{label}.stderr").write_bytes(result.stderr)
        row = {"argv": result.argv, "exit": result.returncode, "timed_out": result.timed_out}
        if set_env is not None:
            row["set_env"] = set_env
        (work / f"{label}.json").write_text(json.dumps(row, indent=2) + "\n", encoding="utf-8")
        if result.timed_out:
            failures.append((label, "timed out"))
        return result.returncode, result.stdout, stdlib_site(result.stderr)

    def run_fixture(label, command, case, *, trace=False):
        expected = case.get("temp_directories")
        if expected is None:
            code, out, err = run(label, command, trace=trace, set_env=case.get("set_env"))
            if case.get("record_times"):
                # Each time in the output is another one; its form is not.
                out, err = RECORD_TIME.sub(b"TIME", out), RECORD_TIME.sub(b"TIME", err)
            return code, out, err

        with tempfile.TemporaryDirectory(prefix="temp-dir-", dir=work) as directory:
            host_root = Path(directory)
            set_env = dict(case.get("set_env", {}), TMPDIR=directory, TMP=directory, TEMP=directory)
            result = run(label, command, trace=trace, set_env=set_env)
            children = []
            for child in sorted(host_root.iterdir()):
                info = child.lstat()
                reparse = getattr(info, "st_file_attributes", 0) & stat.FILE_ATTRIBUTE_REPARSE_POINT
                real_directory = stat.S_ISDIR(info.st_mode) and not reparse
                children.append({"name": child.name, "empty_directory": real_directory and not any(child.iterdir())})
            if len(children) != expected or not all(child["empty_directory"] for child in children):
                failures.append((label, "created temporary directories", children, expected))
        audit = {"root": directory, "expected": expected, "children": children}
        (work / f"{label}.temp-directories.json").write_text(json.dumps(audit, indent=2) + "\n", encoding="utf-8")
        return result

    def build_native(label, source, executable):
        command = [binary, "build", overflow_checks(source), source, "-o", executable]
        if compiler:
            command += ["--cc", compiler]
        return run(label + "-build", command, timeout=build_seconds)

    identity = run("version", [binary, "--version", "--json"])
    if identity[0] or identity[2]:
        raise SystemExit(f"could not identify xray; artifacts: {work}")

    stdout_key, stderr_key = ("stdout_utf8", "stderr_utf8") if variant_sources else ("stdout", "stderr")
    for source, variants in sources:
        label = source.stem
        first_name, first_case = variants[0]
        whole_module = "stdlib_module" in first_case or first_case.get("whole_module", False)
        ordinary = MODULE_BUILD_SECONDS if whole_module else PRODUCT_SECONDS
        build_seconds = native_build_seconds(binary, ordinary)
        if "stdlib_module" in first_case:
            # A same-module fixture exercises private transitions without exposing a test API.
            module = first_case["stdlib_module"]
            module_source = root / "stdlib" / module / f"{module}.xr"
            source = library_probe(work, label, module_source.read_bytes(), source.read_bytes())
        lowering_error = first_case.get("lowering_error")
        native_lowering_error = first_case.get("native_lowering_error")
        products = work
        if lowering_error is not None or native_lowering_error is not None:
            products = work / f"{label}-products"
            products.mkdir()
        generated = products / f"{label}.c"
        executable = products / (label + (".exe" if os.name == "nt" else ""))
        if "directory_link" in first_case:
            target, link = first_case["directory_link"]
            (work / target).mkdir()
            if os.name == "nt":
                result = proc.run(["cmd", "/c", "mklink", "/J", link, target], cwd=work, env=environment, timeout=30)
                if result.returncode:
                    raise RuntimeError(f"Could not create fixture junction: {result.stderr!r}")
            else:
                (work / link).symlink_to(target, target_is_directory=True)
        for index, command in enumerate(first_case.get("setup", [])):
            setup = proc.run([str(part) for part in command], cwd=work, env=environment, timeout=30)
            (work / f"{label}-setup-{index}.json").write_text(
                json.dumps({"argv": setup.argv, "exit": setup.returncode}, indent=2) + "\n",
                encoding="utf-8")
            if setup.returncode:
                failures.append((first_name, "host fixture setup", command, setup.stderr))
        checks = overflow_checks(source)
        checked = run(label + "-check", [binary, "check", source])
        vm_results = {
            name: run_fixture(name + "-vm", [binary, "run", checks, source], case)
            for name, case in variants
        }
        # The emitted C is the one of a release build, which has no overflow checks.
        emitted = run(label + "-c", [binary, "build", "-c", source, "-o", generated], timeout=build_seconds)
        if not variant_sources and "source_error" in first_case:
            # The mistake may stand in a library file that the source imports.
            place = first_case.get("source_error_file", source.name)
            expected = (place + first_case["source_error"]).encode("utf-8")
            lines = checked[2].splitlines()
            if checked[0] != 1 or checked[1] or not lines or not lines[0].endswith(expected):
                failures.append((first_name, "Source diagnostic", checked, expected))
            vm = vm_results[first_name]
            built = build_native(label, source, executable)
            if vm != checked or emitted != checked or built != checked or generated.exists() or executable.exists():
                failures.append((first_name, "both backends must preserve the Source refusal",
                                 checked, vm, emitted, built))
            continue
        if lowering_error is not None:
            expected = (1, b"", f"{source}{lowering_error}\n".encode("utf-8"))
            built = build_native(label, source, executable)
            if checked != (0, b"", b""):
                failures.append((label, "Source acceptance before lowering refusal", checked))
            for phase, actual in (("VM", vm_results[first_name]), ("C emission", emitted), ("native build", built)):
                if not valid_lowering_refusal(source, lowering_error, actual, paranoid=paranoid):
                    detail = ("paranoid abort at a lowering site", expected[2]) if paranoid else expected
                    failures.append((label, phase + " lowering refusal", actual, detail))
            if vm_results[first_name] != emitted or emitted != built:
                failures.append((label, "inconsistent lowering refusal", vm_results[first_name], emitted, built))
            artifacts = sorted(path.name for path in products.iterdir())
            if artifacts:
                failures.append((label, "lowering refusal published artifacts", artifacts))
            if (paranoid and not artifacts and checked == (0, b"", b"") and vm_results[first_name] == emitted == built
                    and valid_lowering_refusal(source, lowering_error, built, paranoid=True)):
                key = "fixture/" + source.relative_to(root).as_posix()
                publish_refusal(key, source, source, lowering_error, built[2])
            continue

        expected_results = {
            name: (case["exit"], case[stdout_key].encode("utf-8"), fixture_stderr(case[stderr_key], source))
            for name, case in variants
        }
        if checked != (0, b"", b""):
            failures.append((label, "Source acceptance", checked))
        for name, case in variants:
            expected, vm = expected_results[name], vm_results[name]
            if vm != expected:
                failures.append((name, "VM result", vm, expected))
            if "trace" in case:
                traced = run_fixture(name + "-vm-trace", [binary, "run", checks, source], case, trace=True)
                frames = "".join(f"    at {source}:{line}:{column}\n" for line, column in case["trace"])
                trace_stderr = expected[2] + ("Stack trace:\n" + frames).encode("utf-8")
                trace_expected = (expected[0], expected[1], trace_stderr)
                if traced != trace_expected:
                    failures.append((name, "VM opt-in trace", traced, trace_expected))
        if native_lowering_error is not None:
            expected = (1, b"", f"{source}{native_lowering_error}\n".encode("utf-8"))
            built = build_native(label, source, executable)
            if emitted != expected or built != expected or any(products.iterdir()):
                failures.append((label, "native lowering refusal", emitted, built, expected))
            continue
        if emitted[0] or not generated.is_file():
            failures.append((label, "C emission", emitted))
            if not variant_sources:
                continue
        elif b"({" in generated.read_bytes():
            failures.append((label, "C output contains a GNU statement expression"))
        if generated.is_file():
            # Optional exact occurrence counts pin the emitted shape of a source.
            emitted_text = generated.read_bytes().decode("utf-8", errors="replace")
            for needle, count in first_case.get("c_count", {}).items():
                if emitted_text.count(needle) != count:
                    failures.append((label, "generated C occurrence count", needle, emitted_text.count(needle), count))

        built = build_native(label, source, executable)
        if built[0] or not executable.is_file():
            failures.append((label, "native build", built))
            continue
        for name, case in variants:
            native = run_fixture(name + "-native", [executable], case)
            vm, expected = vm_results[name], expected_results[name]
            if native != expected or native != vm:
                failures.append((name, "native result and VM parity", native, vm, expected))

    return failures


if __name__ == "__main__":
    raise SystemExit(run_attempt(main))
