"""Time limits for compiling a test program with the configured Xray binary."""
from pathlib import Path
import re

PRODUCT_SECONDS = 30
SANITIZER_BUILD_SECONDS = 120

_SANITIZER = re.compile(r"^ENABLE_(?:ASAN|MSAN|SANITIZERS|TSAN|UBSAN):[A-Z]+=(?:ON|TRUE|YES|Y|1)$",
                        re.IGNORECASE | re.MULTILINE)


def native_build_seconds(binary: Path, ordinary: float = PRODUCT_SECONDS) -> float:
    """Seconds allowed for emitting or compiling the C of one program.

    Every product command gets the ordinary limit. Only a sanitizer tree gets
    longer, and only to build: its compiler is instrumented and the host
    compiler instruments the generated C, so a fixture that brings in a large
    standard module takes over 30 seconds on a slow shared runner. Checking a
    program and running it keep the ordinary limit there too.
    """
    cache = Path(binary).resolve().parent / "CMakeCache.txt"
    if cache.is_file() and _SANITIZER.search(cache.read_text(encoding="utf-8")):
        return SANITIZER_BUILD_SECONDS
    return ordinary
