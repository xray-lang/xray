"""Read small source files concurrently and report findings in input order."""

from __future__ import annotations

from collections.abc import Callable, Iterable, Iterator
from concurrent.futures import ThreadPoolExecutor
from itertools import islice
from pathlib import Path
from typing import TypeVar

Finding = TypeVar("Finding")


def scan_sources(paths: Iterable[Path], inspect: Callable[[Path], Iterable[Finding]]) -> Iterator[Finding]:
    """Overlap file opens without creating a separate future for each fixture."""
    def scan_batch(batch: tuple[Path, ...]) -> list[Finding]:
        return [item for path in batch for item in inspect(path)]

    # Iterating ahead can fail before a partially filled batch is submitted.
    # Deliver its results or earlier read error before the directory error.
    listing_error: OSError | None = None

    def listed_paths() -> Iterator[Path]:
        nonlocal listing_error
        try:
            yield from paths
        except OSError as error:
            listing_error = error

    source = listed_paths()
    batches = iter(lambda: tuple(islice(source, 64)), ())
    with ThreadPoolExecutor(max_workers=24) as pool:
        for findings in pool.map(scan_batch, batches):
            yield from findings
    if listing_error is not None:
        raise listing_error
