#!/usr/bin/env python3
"""What a program needs from the files around it, and what the commands make of them.

    run_projects.py --binary build/xray --output build/projects --runtime-library LIBRARY [CHECK...]

Here are the settings, packages and C functions of a project, the edits of a module, a
compiler without its library, programs of a size that nobody writes by hand, and the options of
`build`. All programs are compiled at once, into as few images as possible. CHECK
selects the checks whose names contain it.
"""

from __future__ import annotations

import argparse
import gzip
import hashlib
import io
import json
import os
import re
import shutil
import sys
import tarfile
from functools import partial
from pathlib import Path

HERE = Path(__file__).resolve().parent
ROOT = HERE.parents[1]
sys.path[:0] = [str(HERE), str(ROOT / "tests/lib")]
import overflow_model  # noqa: E402
from xraytest import proc  # noqa: E402
from xraytest.artifacts import attempt_folder, run_attempt  # noqa: E402
from xraytest.products import BACKENDS, build_products, run_checks, same  # noqa: E402
from xraytest.toolchain import install_native_runtime  # noqa: E402

FIXTURES = ROOT / "tests/fixtures/lir_cli"
BOM = b"\xef\xbb\xbf"
SCALARS = ("i8", "i16", "i32", "i64", "u8", "u16", "u32", "u64")

# Name, provider package, consumer, and the output or the refusal.
PACKAGES = (
    ("file_local", "final", "base", "1\n"),
    ("library_closed", "final", "child", "closed"),
    ("open_descendant", "descendant", "base", "1\n"),
    ("ordinary", "ordinary", "child", "2\n"),
    ("closed_subclass", "ordinary", "closed_subclass", "1\n"),
    ("open_without_override", "open", "base", "1\n"),
    ("open_with_override", "open", "child", "2\n"),
    ("inherited_promise", "promised", "child", "2\n"),
    ("suspending_override", "promised", "suspending", "override"),
    ("suspending_override_unpromised", "open", "suspending", "override"),
)
# A manifest cannot promise what the source does not say, so this changes nothing.
OLD_DECLARATIONS = b"""[declarations]
version = 1
[[declarations.function]]
module = "src/main.xr"
owner = "Base"
name = "value"
no_suspend = true
"""

# The setting of the project, the option of the command, the exit code, and whether the
# overflow is reported.
SETTINGS = ((None, None, 0, False), ("off", None, 0, False), ("report", None, 0, True), ("panic", None, 1, True),
            ("panic", "off", 0, False), ("off", "report", 0, True))
OVERFLOW = "fn id<T>(x: move T) -> T { return x }\nprint(id(9223372036854775807) + 1)\n"

# Paths below the fixtures; those with a `.fmt` beside them are written in another way.
FORMATTED = ("basics/task_discard_types", "basics/task_local_provide_format", "unsafe_fn/accepted",
             "unsafe_fn/provider")
UNFORMATTED = ("format/nested_types", "format/callable_domains")


def write(path: Path, text: str | bytes) -> Path:
    path.parent.mkdir(parents=True, exist_ok=True)
    path.write_bytes(text if isinstance(text, bytes) else text.encode("utf-8"))
    return path


class Suite:
    def __init__(self, args, folder: Path):
        self.binary, self.runtime_library, self.folder = args.binary.resolve(), args.runtime_library, folder
        # A program finds its packages, and the compiler its settings, below this folder.
        self.home = folder / "home"
        self.environment = {name: value for name, value in os.environ.items()
                            if name not in ("XRAY_STDLIB_PATH", "XRAY_WORKERS")}
        private = dict.fromkeys(("HOME", "USERPROFILE", "LOCALAPPDATA", "XDG_CACHE_HOME", "XDG_CONFIG_HOME"),
                                str(self.home))
        self.environment |= private | {"NO_COLOR": "1", "XRAY_BACKTRACE": "0"}
        if os.name == "nt":
            self.environment["PATH"] = str(self.binary.parent) + os.pathsep + self.environment["PATH"]
        self.library = dict(self.environment, XRAY_STDLIB_PATH=str(ROOT / "stdlib"))
        # Linux starts no program that is open for writing, and a child of another thread
        # may hold the copy open for a moment. So copy before the checks run at once.
        self.compilers = {name: self.moved(name) for name in ("library", "runtime")}

    def xray(self, *arguments, cwd: Path | None = None, binary: Path | None = None,
             environment: dict | None = None) -> tuple[int, str, str]:
        result = proc.run([binary or self.binary, *arguments], cwd=cwd or self.folder,
                          env=environment or self.library, timeout=120)
        assert not result.timed_out, f"{result.argv} timed out"
        return tuple(text.replace("\r\n", "\n") if isinstance(text, str) else text for text in (
            result.returncode, result.stdout_text(), result.stderr_text()))

    def everywhere(self, source: Path, expected: tuple[int, str, str]) -> None:
        """Check, run and build report the same, and the build writes nothing."""
        output = source.with_suffix(".rejected.c")
        for command in (["check", source], ["run", source], ["build", "-c", source, "-o", output]):
            same((command[0], self.xray(*command, cwd=source.parent)), (command[0], expected))
        assert not output.exists()

    # Programs whose result both backends have to show.

    def programs(self) -> tuple[dict[str, Path], dict[str, tuple[str, ...]], dict[str, tuple]]:
        sources, options, results = {}, {}, {}

        def add(name: str, source: Path, result: tuple, *given: str) -> None:
            sources[name], options[name], results[name] = source, given, result

        for name, text, output in capacity_programs(self.folder):
            add(name, text, (0, output, ""))
        for name, model in overflow_model.programs().items():
            source = write(self.folder / f"{name}.xr", "\n".join(model.lines) + "\n")
            output = "".join(f"{line}\n" for line in model.output)
            reports = "".join(f"{line}\n" for line in sorted(f"{source}:{report}" for report in model.reports))
            add(f"{name}-off", source, (0, output, ""), "--overflow-checks=off")
            add(f"{name}-report", source, (0, output, reports), "--overflow-checks=report")
        for index, (setting, option, code, reported) in enumerate(SETTINGS):
            source = write(self.folder / f"setting{index}/main.xr", OVERFLOW)
            write(source.with_name("xray.toml"), (f'overflow-checks = "{setting}"\n' if setting else "")
                  + '[project]\nname = "overflowing"\n')
            report = f"{source}:2:31: integer overflow (i64): 9223372036854775807 + 1 -> -9223372036854775808\n"
            add(f"setting-{setting}-option-{option}", source, (
                code, "" if code else "-9223372036854775808\n",
                "" if not reported else f"[Uncaught Panic] E0422: {report}" if code else report),
                *([f"--overflow-checks={option}"] if option else []))
        self.install_packages()
        for name, _, _, result in PACKAGES:
            if result.endswith("\n"):
                add(f"package-{name}", self.folder / f"consumers/{name}.xr", (0, result, ""))
        return sources, options, results

    def check_result(self, product, expected: tuple[int, str, str]) -> None:
        result = proc.run(product.command, cwd=self.folder, env=product.environment, timeout=120)
        errors = result.stderr_text().replace("\r\n", "\n")
        if expected[0] == 0:
            errors = "".join(sorted(errors.splitlines(keepends=True)))
        same((result.returncode, result.stdout_text().replace("\r\n", "\n"), errors), expected)

    # Packages and what one promises to another.

    def install_packages(self) -> None:
        """Every provider is a package in the cache, and one project may use them all."""
        lock = []
        for provider in sorted({provider for _, provider, _, _ in PACKAGES}):
            files = {"src/main.xr": (FIXTURES / f"override_packages/provider_{provider}.xr").read_bytes()}
            if provider == "open":
                files["xray.toml"] = OLD_DECLARATIONS
            data = io.BytesIO()
            with gzip.GzipFile(filename="", fileobj=data, mode="wb", mtime=0) as packed, \
                    tarfile.open(fileobj=packed, mode="w") as archive:
                for name, text in files.items():
                    write(self.home / f".xray/packages/fixture/{provider}/1.0.0/{name}", text)
                    member = tarfile.TarInfo(name)
                    member.size, member.mode = len(text), 0o644
                    archive.addfile(member, io.BytesIO(text))
            write(self.home / f".xray/cache/fixture-{provider}-1.0.0.tar.gz", data.getvalue())
            digest = hashlib.sha256(data.getvalue()).hexdigest()
            lock.append(f'[package.fixture/{provider}]\nversion = "1.0.0"\nchecksum = "sha256:{digest}"\n'
                        "dependencies = []\n")
        project = self.folder / "consumers"
        write(project / "xray.lock", "".join(lock))
        write(project / "xray.toml", '[package]\nname = "fixture/consumer"\nversion = "1.0.0"\nmain = "ordinary.xr"\n')
        for name, provider, consumer, _ in PACKAGES:
            text = (FIXTURES / f"override_packages/consumer_{consumer}.xr").read_text(encoding="utf-8")
            assert text.count('"fixture/dispatch"') == 1
            write(project / f"{name}.xr", text.replace("fixture/dispatch", f"fixture/{provider}"))

    def check_package(self, name: str, reason: str) -> None:
        entry = self.folder / f"consumers/{name}.xr"
        code, output, errors = self.xray("check", entry, cwd=entry.parent)
        if reason.endswith("\n"):
            same((code, output, errors), (0, "", ""))
            return
        if reason == "closed":
            place, text = f"{entry}:3:7", ("the library does not open class 'Base' for inheritance. "
                                           "Store a 'Base' in a field and write your own methods")
        else:
            place, text = marked(entry, "// rejected override"), (
                "E0385: the method that `value` overrides never suspends. Remove the wait: ")
        same((code, output), (1, ""))
        assert errors.startswith(f"{place}:") and text in errors.splitlines()[0], errors
        self.everywhere(entry, (code, output, errors))

    # The C functions of a project. A virtual machine has to be given their image first.

    def check_c_functions(self) -> None:
        """Views and pointers, also those of an imported module, change nothing for them."""
        work = self.folder / "c-functions"
        for name in ("xray.toml", "main.xr", "fixture.c"):
            write(work / name, (FIXTURES / "native_package" / name).read_bytes())
        product = work / "main.exe"
        same(self.xray("check", "main.xr", cwd=work), (0, "", ""))
        same(self.xray("build", "main.xr", "-o", product, cwd=work), (0, f"Built: {product}\n", ""))
        result = proc.run([product], cwd=work, env=self.library, timeout=60)
        same((result.returncode, result.stdout_text().replace("\r\n", "\n"), result.stderr),
             (0, "6\n10\n[1, 4, 6, 4]\n30\ntrue\n", b""))

    # The modules of a program that changes on disk.

    def check_edits(self) -> None:
        source = ROOT / "tests/lir/programs/h6-module-interface"
        work = self.folder / "edits"
        entry, adapter = (write(work / name, (source / name).read_bytes()) for name in ("main.xr", "adapter.xr"))
        original = (source / "leaf.xr").read_bytes()
        index, sibling = write(work / "leaf/index.xr", original), work / "leaf.xr"

        def generated(selected: Path, output: str) -> bytes:
            code, report, errors = self.xray("deps", "--json", entry)
            same((code, json.loads(report), errors), (0, {
                "entry": str(entry), "stdlib": [], "packages": [], "local_modules": [str(selected), str(adapter)]}, ""))
            same(self.xray("check", entry), (0, "", ""))
            same(self.xray("run", entry), (0, output, ""))
            same(self.xray("build", "-c", entry, "-o", work / "main.c"), (0, f"Generated: {work / 'main.c'}\n", ""))
            return (work / "main.c").read_bytes()

        texts = [generated(index, "42\n")]
        # The same signature, size and time of modification, and another body.
        stamp = index.stat()
        index.write_bytes(original.replace(b"left + right", b"left+right+1"))
        os.utime(index, ns=(stamp.st_atime_ns, stamp.st_mtime_ns))
        same((index.stat().st_size, index.stat().st_mtime_ns), (stamp.st_size, stamp.st_mtime_ns))
        texts.append(generated(index, "43\n"))
        # A new sibling goes before the index of the folder, also when it is wrong.
        write(sibling, original.replace(b"left + right", b"left+right+2"))
        texts.append(generated(sibling, "44\n"))
        write(sibling, "export fn combine(left:i64)->i64 {return left}\n")
        error = f"{adapter}:4:12: error: E0355: too many call arguments\n"
        same(self.xray("deps", "--json", entry), (
            1, "", f"xray deps: {error}\nxray deps: dependency analysis failed for '{entry}'\n"))
        self.everywhere(entry, (1, "", error))
        sibling.unlink()
        texts.append(generated(index, "43\n"))
        assert texts[1] == texts[3] and len(set(texts)) == 3

    # A compiler that was moved away from its library and its runtime.

    def moved(self, name: str) -> Path:
        prefix = self.folder / f"{name} with 空格"
        (prefix / "bin").mkdir(parents=True)
        for library in self.binary.parent.glob("clang_rt.*.dll"):
            shutil.copy2(library, prefix / "bin")
        return Path(shutil.copy2(self.binary, prefix / "bin"))

    def check_library_discovery(self) -> None:
        """The compiler finds a library by itself, but a named folder is the only choice."""
        xray = self.compilers["library"]
        work = xray.parents[1] / "work"
        source = write(work / "embedded.xr", "import math\nprint(math.sqrt(16.0))\n")
        same(self.xray("run", source, cwd=work, binary=xray, environment=self.environment), (0, "4.0\n", ""))
        missing = work / "missing"
        error = ("source path lookup failed (stage=4 status=not-found io=2)\n  standard library locations tried:\n"
                 f"    {missing}\n  hint: set XRAY_STDLIB_PATH to the standard library directory\n")
        named = dict(self.environment, XRAY_STDLIB_PATH=str(missing))
        for command in (["run", source], ["build", "-c", source, "-o", work / "main.c"]):
            same(self.xray(*command, cwd=work, binary=xray, environment=named), (1, "", error))
        assert not (work / "main.c").exists()

    def check_runtime_discovery(self) -> None:
        xray = self.compilers["runtime"]
        prefix = xray.parents[1]
        source = write(prefix / "main.xr", 'const values = [20, 22]\nconst names = {"sum": values[0] + values[1]}\n'
                                           'print(names["sum"])\n')
        product = prefix / "main.exe"

        def refused(text: str) -> None:
            code, output, errors = self.xray("build", source, "-o", product, binary=xray)
            assert code == 1 and not output and text in errors and not product.exists(), (code, output, errors)

        refused("native runtime")
        runtime = install_native_runtime(self.binary.parent, prefix, prefix / "log")
        same((runtime / self.runtime_library.name).read_bytes(), self.runtime_library.read_bytes())
        header = runtime / "include/xray_native_array.h"
        header.rename(header.with_suffix(".hidden"))
        refused("native runtime inputs are unavailable")
        header.with_suffix(".hidden").rename(header)
        same(self.xray("build", source, "-o", product, binary=xray), (0, f"Built: {product}\n", ""))
        result = proc.run([product], cwd=prefix, timeout=60)
        same((result.returncode, result.stdout_text(), result.stderr), (0, "42\n", b""))

    # The text of a program.

    def check_mark_at_the_start(self) -> None:
        """A byte order mark is no part of the program, but only at its start."""
        work = self.folder / "mark"
        texts = []
        for start in (BOM, b""):
            source = write(work / "main.xr", start + b'print("bom")\n')
            same(self.xray("run", source), (0, "bom\n", ""))
            same(self.xray("build", "-c", source, "-o", work / "main.c"), (0, f"Generated: {work / 'main.c'}\n", ""))
            texts.append((work / "main.c").read_bytes())
        same(texts[0], texts[1])
        source = write(work / "located.xr", BOM + b"var value = missing_symbol\n")
        same(self.xray("run", source), (
            1, "", f"{source}:1:13: error: E0351: there is no value with this name here: `missing_symbol`\n"))
        code, output, errors = self.xray("run", write(work / "inner.xr", b"print(1)\n" + BOM + b"print(2)\n"))
        assert (code, output) == (1, "") and ":2:1: error:" in errors, (code, output, errors)

    def check_format(self, name: str) -> None:
        """A program keeps its meaning and its promises, and a second pass changes nothing."""
        source = FIXTURES / f"{name}.xr"
        if name in UNFORMATTED:
            source = write(self.folder / f"{source.stem}.xr", source.read_bytes())
            same(self.xray("fmt", source)[0], 0)
            same(source.read_bytes(), (FIXTURES / f"{name}.fmt").read_bytes())
            same(self.xray("check", source), (0, "", ""))
        same(self.xray("fmt", "--check", source)[0], 0)

    # The options of the commands.

    def check_help(self) -> None:
        texts = [self.xray(*command) for command in (["help", "build"], ["build", "--help"])]
        same(texts[0], texts[1])
        same(set(re.findall(r"--([a-z][a-z-]*)", texts[0][1])),
             {"output", "c-only", "cc", "native", "verbose", "overflow-checks", "help"})
        text = self.xray("help", "toolchain")[1]
        assert all(option in text for option in ("--provider", "--profile", "--cc")), text

    def check_verbose(self) -> None:
        """Each spelling writes the same C, and only a verbose one says what may wait."""
        source, output = write(self.folder / "plain/main.xr", "print(42)\n"), self.folder / "plain/main.c"
        texts, reports = [], []
        for command in (["build", "--c-only"], ["build", "--c-only", "--verbose"], ["build", "-N", "-c", "-v"],
                        ["--verbose", "build", "--c-only"]):
            code, printed, report = self.xray(*command, source, "-o", output)
            same((code, printed), (0, f"Generated: {output}\n"))
            texts.append(output.read_bytes())
            reports.append(report)
        same(len(set(texts)), 1)
        assert b"int64_t xray_lir_entry(void)" in texts[0] and b"int main(void)" in texts[0]
        same((reports[0], reports[1:]), ("", [reports[1]] * 3))
        assert re.fullmatch(r"functions that can wait: 0 of [1-9]\d*\n", reports[1]), reports[1]
        product = self.folder / "plain/main.exe"
        code, printed, report = self.xray("build", "--verbose", source, "-o", product)
        same((code, printed), (0, f"Built: {product}\n"))
        assert report.startswith(reports[1]) and "C compiler " in report, report
        # Both instances of a generic function wait only if their callback does. The one function is reported once.
        instances = FIXTURES / "suspend_report/instances.xr"
        report = self.xray("build", "-c", "-v", instances, "-o", output)[2]
        assert re.fullmatch(re.escape(f"{instances}:1:4: can wait: `wait`, which may suspend, line 2\n"
                                      f"{instances}:5:4: can wait if `f` does: `apply`\n")
                            + r"functions that can wait: 3 of [1-9]\d*\n", report), report

    def check_refused_builds(self) -> None:
        """A build that fails leaves the earlier file as it is."""
        work = self.folder / "refused"
        source = write(work / "main.xr", "print(42)\n")
        wrong = write(work / "wrong.xr", "print(missingValue)\n")
        kept = b"an earlier file\x00\xff"
        output = write(work / "output", kept)
        error = f"{wrong}:1:7: error: E0351: there is no value with this name here: `missingValue`\n"
        same(self.xray("run", wrong), (1, "", error))
        for options, given, code, text in (
                ([], wrong, 1, error), (["-c"], wrong, 1, error), (["--opt=2"], source, 2, "unknown option"),
                (["-c", "--cc", "unused"], source, 1, "unsupported build option --cc"),
                (["--native", "--cc", work / "missing"], source, 1, "host compiler discovery failed"),
                (["--overflow-checks=loud"], source, 2, "")):
            result = self.xray("build", *options, given, "-o", output)
            assert result[:2] == (code, "") and text in result[2] and result[2], (options, result)
            same(output.read_bytes(), kept)
        for option in ("--output", "--cc"):
            same(self.xray("build", source, option)[0], 2)
        result = self.xray("test")
        assert result[:2] == (2, "") and "requires at least one file or directory" in result[2], result
        for setting in ('"loud"', "true"):
            write(work / "xray.toml", f'overflow-checks = {setting}\n[project]\nname = "main"\n')
            result = self.xray("run", source, cwd=work)
            assert result[0] and "overflow-checks must be" in result[2], result

    def check_toolchain(self) -> None:
        code, output, errors = self.xray("toolchain", "probe", "--json")
        probe = json.loads(output)
        same((code, errors, probe["ready"]), (0, "", True))
        if os.name != "nt":
            assert probe["stage"] == "complete" and probe["target"] and probe["compilerRequest"] is None, probe
            same(self.xray("toolchain", "probe", "--provider", "msvc", "--json")[0], 3)
        code, output, errors = self.xray("toolchain", "probe", "--provider", "zig", "--json")
        same((code, json.loads(output)["ready"]), (3, False))
        assert "cannot resolve native compiler preferences" in errors, errors
        assert not list(self.home.rglob("toolchains.toml"))

    def check_test_overflow(self, mode: str, reported: bool, passes: bool) -> None:
        """The process of a test keeps the setting of the command that started it."""
        source = write(self.folder / f"tests/{mode}_test.xr", "fn id<T>(x: move T) -> T { return x }\n@test\n"
                       "fn wraps() {\n    assert(id(9223372036854775807) + 1 < 0)\n}\n")
        code, output, errors = self.xray("test", f"--overflow-checks={mode}", source)
        same((code == 0, "integer overflow (i64)" in output + errors), (passes, reported))


def marked(path: Path, marker: str) -> str:
    """The place of the line that ends with MARKER."""
    line, = (number for number, text in enumerate(path.read_text(encoding="utf-8").splitlines(), 1) if marker in text)
    return f"{path}:{line}"


def capacity_programs(folder: Path):
    """Programs of a size that nobody writes by hand, with their output."""
    texts = {
        "many_generic_instances": (
            "".join(f"fn genericFn{i}<T>()->i64{{return {i}}}\n" for i in range(16))
            + "".join(f"print(genericFn{i}<{kind}>())\n" for i in range(16) for kind in SCALARS),
            "".join(f"{i}\n" * len(SCALARS) for i in range(16))),
        "many_functions": ("".join(f"fn capacityFn{i}()->i64{{return {i}}}\n" for i in range(1100))
                           + "print(capacityFn1099())\n", "1099\n"),
        # A stored tag that is too narrow makes the last variant equal to the first one.
        "many_variants": ("enum Big {\n" + "".join(f"V{i},\n" for i in range(65537)) + "}\nfn pick(value:Big)->i64{\n"
                          "return match(value){ Big.V0=>1, Big.V65536=>2, _=>3 }\n}\n"
                          "print(pick(Big.V0), pick(Big.V65536), pick(Big.V1))\n", "1 2 3\n"),
        "many_blocks": ("fn choose(value:i64)->i64{\n" + "".join(f"if(value=={i}){{return {i}}}\n" for i in range(2100))
                        + "return -1\n}\nprint(choose(2099))\n", "2099\n"),
    }
    for name, (text, output) in texts.items():
        yield name, write(folder / f"{name}.xr", text), output
    modules = folder / "modules"
    for index in range(1025):
        write(modules / f"module{index}.xr", "\n")
    yield "many_modules", write(modules / "entry.xr", "".join(
        f'import "./module{i}" as capacityMod{i}\n' for i in range(1025)) + "print(1)\n"), "1\n"


def main() -> int:
    parser = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    parser.add_argument("--binary", type=Path, required=True)
    parser.add_argument("--output", type=Path, required=True)
    parser.add_argument("--runtime-library", type=Path, required=True, help="the library that an installation gets")
    parser.add_argument("checks", nargs="*", metavar="CHECK")
    args = parser.parse_args()
    args.output.mkdir(parents=True, exist_ok=True)
    suite = Suite(args, attempt_folder("projects-", args.output).resolve())
    sources, options, results = suite.programs()
    products = build_products(suite.binary, sources, suite.folder, suite.library, options)
    checks = [(f"{name} on {backend}", partial(suite.check_result, products[name][backend], results[name]))
              for name in sources for backend in BACKENDS]
    checks += [(f"package-{name}: check", partial(suite.check_package, name, result))
               for name, _, _, result in PACKAGES]
    checks += [(f"format: {name}", partial(suite.check_format, name)) for name in (*FORMATTED, *UNFORMATTED)]
    checks += [(f"test: overflow checks {mode}", partial(suite.check_test_overflow, mode, reported, passes))
               for mode, reported, passes in (("off", False, True), ("report", True, True), ("panic", True, False))]
    checks += [(name.removeprefix("check_").replace("_", "-"), getattr(suite, name)) for name in (
        "check_c_functions", "check_edits", "check_library_discovery", "check_runtime_discovery",
        "check_mark_at_the_start", "check_help", "check_verbose", "check_refused_builds", "check_toolchain")]
    return run_checks(checks, args.checks)


if __name__ == "__main__":
    raise SystemExit(run_attempt(main))
