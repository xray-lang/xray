"""Time limits for compiling a test program with the configured Xray binary."""
from pathlib import Path
import re

PRODUCT_SECONDS = 30
SANITIZER_BUILD_SECONDS = 120
# For a test that is appended to a whole standard module, or that reaches nearly
# all of one. Every function of the module is compiled then: GCC needs up to 20
# seconds for that on a fast workstation and more than 30 on a shared four-core
# runner.
MODULE_BUILD_SECONDS = 120

_SANITIZER = re.compile(r"^ENABLE_(?:ASAN|MSAN|SANITIZERS|TSAN|UBSAN):[A-Z]+=(?:ON|TRUE|YES|Y|1)$",
                        re.IGNORECASE | re.MULTILINE)


def native_build_seconds(binary: Path, ordinary: float = PRODUCT_SECONDS) -> float:
    """Seconds allowed for emitting or compiling the C of one program.

    Every product command gets the ordinary limit, except that a caller passes
    MODULE_BUILD_SECONDS for a test that compiles a whole standard module. A
    sanitizer tree gets longer too, and only to build: its compiler is instrumented and the host
    compiler instruments the generated C, so a fixture that brings in a large
    standard module takes over 30 seconds on a slow shared runner. Checking a
    program and running it keep the ordinary limit there too.
    """
    cache = Path(binary).resolve().parent / "CMakeCache.txt"
    if cache.is_file() and _SANITIZER.search(cache.read_text(encoding="utf-8")):
        return SANITIZER_BUILD_SECONDS
    return ordinary
