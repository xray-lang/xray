"""Programs that a test runs against surroundings of its own: a peer, a host condition, a terminal.

A program whose result can be stated belongs into a catalogue of `run_programs.py`.
The tests here need more than that. They build all their programs at once, into as
few images as possible, and then run their checks beside each other.
"""

from __future__ import annotations

import os
import sys
import time
import traceback
from concurrent.futures import ThreadPoolExecutor
from dataclasses import dataclass, field
from pathlib import Path
from typing import Callable, Iterable, Mapping, Sequence

from . import proc
from .images import Native, build_images
from .overflow import overflow_checks

BACKENDS = ("vm", "native")


def build_products(binary: Path, programs: Mapping[str, Path], folder: Path, environment: Mapping[str, str],
                   options: Mapping[str, Sequence[str]] | None = None) -> dict[str, dict[str, Native]]:
    """How to start each program in each backend. A program that does not compile fails here.

    OPTIONS replaces the options of a program, by default the overflow checks of the
    catalogues. The C of a program stays in FOLDER under its name.
    """
    generated = {name: folder / f"{name}.c" for name in programs}
    given = {name: tuple((options or {}).get(name, (overflow_checks(source),))) for name, source in programs.items()}
    jobs = os.cpu_count() or 1

    def emit(name: str) -> str:
        result = proc.run([binary, "build", "-c", *given[name], programs[name], "-o", generated[name]],
                          cwd=folder, env=environment, timeout=proc.BUILD_SECONDS)
        return "" if result.ok and not result.stderr else f"{programs[name]}: {result.combined_text()}"

    with ThreadPoolExecutor(jobs) as pool:
        problems = [text for text in pool.map(emit, programs) if text]
    if problems:
        raise RuntimeError("\n".join(problems))
    images = dict(zip(programs, build_images(binary, list(generated.values()), folder / "images", jobs=jobs,
                                             environment=environment)))
    problems = [f"{programs[name]}: {native.failure}" for name, native in images.items() if native.failure]
    if problems:
        raise RuntimeError("\n".join(problems))
    return {name: {"vm": Native((str(binary), "run", *given[name], str(programs[name])), dict(environment)),
                   "native": Native(native.command, dict(environment, **native.environment))}
            for name, native in images.items()}


def same(got, expected) -> None:
    assert got == expected, f"got:      {got!r}\nexpected: {expected!r}"


@dataclass(frozen=True)
class Check:
    """BODY starts PROGRAM through the runner of one backend, which it is given."""

    name: str
    program: str
    body: Callable
    settings: Mapping = field(default_factory=dict)

    def __call__(self, run) -> None:
        self.body(run, **self.settings)


class Checks(list):
    """The checks of one module. A setting with several values makes one check of each."""

    def of(self, program: str, **settings):
        def add(body):
            variants = [{}]
            for key, values in settings.items():
                variants = [dict(known, **{key: value}) for known in variants for value in values]
            for variant in variants:
                name = " ".join([body.__name__.replace("_", "-"),
                                 *(f"{key}={value}" for key, value in variant.items())])
                self.append(Check(f"{program}: {name}", program, body, variant))
            return body
        return add


def run_checks(checks: Iterable[tuple[str, Callable[[], None]]], only: Iterable[str] = (), *,
               jobs: int | None = None) -> int:
    """Run the named checks, print each failure, and give the exit status of the test."""
    checks = list(checks)
    chosen = [check for check in checks if not only or any(text in check[0] for text in only)]
    if not chosen:
        print(f"no check has a name with {', '.join(only)}", file=sys.stderr)
        return 2

    def attempt(check: tuple[str, Callable[[], None]]) -> tuple[str, float, str]:
        name, body = check
        start = time.monotonic()
        try:
            body()
            return name, time.monotonic() - start, ""
        except Exception as error:  # A check reports; the others still run.
            text = str(error) if isinstance(error, AssertionError) and str(error) else traceback.format_exc()
            return name, time.monotonic() - start, text

    with ThreadPoolExecutor(jobs or max(4, os.cpu_count() or 1)) as pool:
        results = list(pool.map(attempt, chosen))
    failed = [(name, text) for name, _, text in results if text]
    for name, text in failed:
        print(f"FAIL {name}\n{text}\n", file=sys.stderr)
    slowest = ", ".join(f"{name} {seconds:.1f} s" for name, seconds, _ in sorted(results, key=lambda one: -one[1])[:3])
    print(f"{len(chosen)} checks, {len(failed)} failed; the longest: {slowest}")
    return 1 if failed else 0
