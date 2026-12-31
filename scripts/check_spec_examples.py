#!/usr/bin/env python3
"""Check every example of the language specification against the compiler.

An example is a fence that opens with ```xray and names exactly one mode:

  @check        `xray check` accepts it
  @run          it prints exactly the output fence that follows, on the VM and as a native program
  @fragment     it parses (`xray check -S`)
  @error=E0352  `xray check` refuses it with this error only, on the line with an `// error` comment
  @pending      the compiler does not support it yet: `xray check` or `xray build -c` refuses it

The Chinese and the English part of a section hold the same examples. Their comments may differ.
"""

from __future__ import annotations

import argparse
import re
import sys
import tempfile
from collections import Counter
from concurrent.futures import ThreadPoolExecutor
from dataclasses import dataclass
from pathlib import Path

ROOT = Path(__file__).resolve().parents[1]
sys.path[:0] = [str(ROOT / "scripts"), str(ROOT / "tests/lib")]
from spec_sources import Sources, comments, lexical_parts  # noqa: E402
from xraytest import platform, proc  # noqa: E402
from xraytest.images import build_images  # noqa: E402
from xraytest.lir_refusal import ABORT, paranoid_build  # noqa: E402

FENCE = re.compile(r"(?:^<!-- xr-source:example (?P<name>\S+) -->\n)?"
                   r"^```xray(?P<markers>[^\n]*)\n(?P<code>.*?)^```[ \t]*$"
                   r"(?:\s*^```output\n(?P<output>.*?)^```[ \t]*$)?", re.M | re.S)
MODE = re.compile(r"@(?:check|run|fragment|pending|error=E\d{4})")
ERROR = re.compile(r"^.+:(\d+):\d+: error: (?:(E\d{4}): )?", re.M)


@dataclass(frozen=True)
class Example:
    source: str
    line: int
    language: str
    name: str
    mode: str
    code: str
    output: str | None

    def error_lines(self) -> list[int]:
        return [line for line, text in comments(self.code) if re.match(r"//\s*error\b", text)]

    def defect(self) -> str:
        """What is wrong with the markers, without asking the compiler."""
        if not MODE.fullmatch(self.mode):
            return f"needs exactly one mode, and has `{self.mode}`"
        if (self.mode == "@run") != (self.output is not None):
            return "an output fence belongs to @run, and @run needs one"
        if self.mode.startswith("@error") and len(self.error_lines()) != 1:
            return "@error needs exactly one line with an `// error` comment"
        return ""


def parse_document(text: str, source: str = "<memory>") -> list[Example]:
    result = []
    for match in FENCE.finditer(text):
        languages = re.findall(r"^<!-- xr-spec:(cn|en) -->$", text[:match.start()], re.M)
        markers = [marker for marker in match["markers"].split() if not marker.startswith("@id=")]
        result.append(Example(source, text.count("\n", 0, match.start("code")) + 1, languages[-1] if languages else "",
                              match["name"] or "", " ".join(markers), match["code"], match["output"]))
    return result


def load(root: Path) -> list[Example]:
    """The examples of the sections, then those that only a knowledge card shows."""
    result = []
    for path in sorted((root / "spec/source/sections").glob("*.md")):
        result += parse_document(path.read_text(encoding="utf-8"), path.relative_to(root).as_posix())
    sources, shown = Sources(root), {example.name for example in result}
    for name in sources.examples.keys() - shown:
        for language in ("cn", "en"):
            result += parse_document(f"<!-- xr-spec:{language} -->\n<!-- xr-source:example {name} -->\n"
                                     + sources.render("example", name, language), "spec/source/examples")
    return result


def differences(chinese: list[Example], english: list[Example]) -> list[tuple[Example, str]]:
    def facts(example: Example):
        return lexical_parts(example.code)[0], example.mode, example.output, example.error_lines()

    result = [(right, f"differs from the Chinese example at {left.source}:{left.line}")
              for left, right in zip(chinese, english) if facts(left) != facts(right)]
    if len(chinese) != len(english):
        longer = max(chinese, english, key=len)
        result.append((longer[min(len(chinese), len(english))], "the other language has fewer examples"))
    return result


class Compiler:
    def __init__(self, xray: Path, folder: Path):
        self.xray, self.folder = xray.resolve(), folder

    def run(self, *arguments, seconds: float = proc.RUN_SECONDS) -> proc.ProcResult:
        return proc.run([self.xray, *arguments], cwd=self.folder, timeout=seconds)

    def emit(self, source: Path) -> proc.ProcResult:
        return self.run("build", "-c", source, "-o", source.with_suffix(".c"), seconds=proc.BUILD_SECONDS)

    def judge(self, example: Example, source: Path) -> str:
        """Why the example does not do what its mode says. The native program comes later."""
        source.write_text(example.code, encoding="utf-8")
        if example.mode == "@run":
            return wrong_output(example, self.run("run", source))
        result = self.run("check", *(["-S"] if example.mode == "@fragment" else []), source)
        if example.mode == "@pending" and result.ok:
            result = self.emit(source)
            if result.ok:
                return "the compiler accepts it now; mark it @check"
            if result.returncode == ABORT and paranoid_build(self.xray):
                return ""
        text = result.combined_text()
        if example.mode in ("@check", "@fragment"):
            return "" if result.ok else text
        if result.returncode != 1:
            return f"exit code {result.returncode}\n{text}"
        found = [(int(line), code) for line, code in ERROR.findall(text)]
        if example.mode == "@pending" or found == [(example.error_lines()[0], example.mode.partition("=")[2])]:
            return ""
        return f"wants only that error on line {example.error_lines()[0]}\n{text}"


def wrong_output(example: Example, result: proc.ProcResult) -> str:
    printed = result.stdout_text("replace").replace("\r\n", "\n")
    if result.ok and not result.stderr and printed == example.output:
        return ""
    return f"exit code {result.returncode}, printed\n{printed}{result.stderr_text('replace')}"


def native_failures(compiler: Compiler, examples: list[tuple[Example, Path]], jobs: int) -> list[tuple[Example, str]]:
    with ThreadPoolExecutor(jobs) as pool:
        emitted = list(pool.map(lambda item: compiler.emit(item[1]), examples))
        failures = [(example, f"native: {result.combined_text()}")
                    for (example, _), result in zip(examples, emitted) if not result.ok]
        built = [(example, source.with_suffix(".c")) for (example, source), result in zip(examples, emitted) if result.ok]
        natives = build_images(compiler.xray, [path for _, path in built], compiler.folder / "images", jobs=jobs)

        def run(item) -> str:
            (example, _), native = item
            if native.failure:
                return native.failure
            environment = {**platform.os.environ, **native.environment}
            return wrong_output(example, proc.run(native.command, env=environment, timeout=proc.RUN_SECONDS))

        verdicts = pool.map(run, zip(built, natives))
        return failures + [(example, f"native: {why}") for (example, _), why in zip(built, verdicts) if why]


def main(argv=None) -> int:
    parser = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    parser.add_argument("--xray", type=Path, required=True)
    parser.add_argument("--root", type=Path, default=ROOT)
    parser.add_argument("--id", action="append", help="name of one example; can be repeated")
    parser.add_argument("--jobs", type=int, default=platform.cpu_count())
    parser.add_argument("--vm-only", action="store_true", help="do not build the @run examples as native programs")
    args = parser.parse_args(argv)

    chinese, english = ([example for example in load(args.root) if example.language == language
                         and (not args.id or example.name in args.id)] for language in ("cn", "en"))
    if missing := set(args.id or []) - {example.name for example in english}:
        parser.error(f"no such example: {', '.join(sorted(missing))}")
    failures = differences(chinese, english)
    failures += [(example, why) for example in english if (why := example.defect())]
    with tempfile.TemporaryDirectory(prefix="spec_examples.") as folder:
        compiler = Compiler(args.xray, Path(folder))
        sound = [(example, Path(folder, f"example{number}.xr")) for number, example in enumerate(english)
                 if not example.defect()]
        with ThreadPoolExecutor(args.jobs) as pool:
            verdicts = list(pool.map(lambda item: compiler.judge(*item), sound))
        failures += [(example, why) for (example, _), why in zip(sound, verdicts) if why]
        runs = [item for item, why in zip(sound, verdicts) if item[0].mode == "@run" and not why]
        if runs and not args.vm_only:
            failures += native_failures(compiler, runs, args.jobs)
    for example, why in failures:
        print(f"{example.source}:{example.line}: {example.name} {example.mode}: {why.rstrip()}\n"
              + "".join(f"    {line}\n" for line in example.code.splitlines()))
    counts = Counter(example.mode.partition("=")[0] for example in english)
    print(f"{len(english)} examples in each language: "
          + ", ".join(f"{count} {mode}" for mode, count in counts.most_common()) + f"; {len(failures)} failures")
    return 1 if failures else 0


if __name__ == "__main__":
    platform.configure_utf8_stdio()
    sys.exit(main())
