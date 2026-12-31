"""Native builds of many test programs with few runs of the C compiler.

Each program gets its C from `xray build -c`. `program_image` joins the C of up to
PROGRAMS of them, compiles and links it once through the driver of `xray build`,
and the image starts the program that the environment variable names. A program
costs a fraction of a compiler run this way, and one start of a new executable.

`xray build` always optimizes. The C of a program that uses JSON is a hundred times
longer than its source, and optimizing the same library again for each of hundreds
of programs would take most of the time of a test run. So only every eighth program
of more than LARGE_BYTES is optimized.
"""

from __future__ import annotations

import os
from concurrent.futures import ThreadPoolExecutor
from dataclasses import dataclass, field
from pathlib import Path
from typing import Mapping, Sequence

from . import proc

SELECTOR = "XRAY_TEST_PROGRAM"
PROGRAMS = 32
# A library module can make the C of one program a hundred times larger than usual.
SOURCE_BYTES = 3_000_000
LARGE_BYTES = 200_000
OPTIMIZED_SHARE = 8
EXECUTABLE = ".exe" if os.name == "nt" else ""


@dataclass(frozen=True)
class Native:
    """How to start one program, or the compiler output that says why it is missing."""

    command: tuple = ()
    environment: Mapping[str, str] = field(default_factory=dict)
    failure: str = ""


def _groups(lengths: Mapping[int, int]) -> list[list[int]]:
    groups, size = [], 0
    for index, length in lengths.items():
        if not groups or len(groups[-1]) == PROGRAMS or size + length > SOURCE_BYTES:
            groups.append([])
            size = 0
        groups[-1].append(index)
        size += length
    return groups


def build_images(binary: Path, sources: Sequence[Path], folder: Path, *, jobs: int,
                 compiler: str | None = None, environment: Mapping[str, str] | None = None) -> list[Native]:
    """Compile the generated C files. The results have the order of SOURCES."""
    tool = Path(binary).with_name("program_image" + EXECUTABLE)
    if not tool.is_file():
        raise FileNotFoundError(f"{tool} is missing; build the target program_image")
    folder.mkdir(parents=True, exist_ok=True)
    result: list = [None] * len(sources)

    def build(name: str, members: list[int], flags: list[str]) -> None:
        image, listing = folder / (name + EXECUTABLE), folder / (name + ".txt")
        listing.write_text("".join(f"{sources[index]}\n" for index in members), encoding="utf-8")
        provider = ["--cc", compiler] if compiler else []
        built = proc.run([tool, *provider, *flags, "-o", image, listing], cwd=folder, env=environment,
                         timeout=proc.BUILD_SECONDS)
        if built.ok and image.is_file():
            for position, index in enumerate(members):
                result[index] = Native((str(image),), {SELECTOR: str(position)})
        elif len(members) == 1:
            result[members[0]] = Native(failure=f"exit {built.returncode}\n{built.combined_text()}")
        else:
            # One program must not hide the others: narrow the failure down to it.
            middle = len(members) // 2
            build(name + "a", members[:middle], flags)
            build(name + "b", members[middle:], flags)

    lengths = {index: source.stat().st_size for index, source in enumerate(sources)}
    large = [index for index, length in lengths.items() if length > LARGE_BYTES]
    plain = {index for position, index in enumerate(large) if position % OPTIMIZED_SHARE}
    work = [(f"image{number}", group, []) for number, group in enumerate(
        _groups({index: length for index, length in lengths.items() if index not in plain}))]
    work += [(f"plain{number}", group, ["--unoptimized"]) for number, group in enumerate(
        _groups({index: lengths[index] for index in sorted(plain)}))]
    with ThreadPoolExecutor(jobs) as pool:
        list(pool.map(lambda item: build(*item), work))
    return result
