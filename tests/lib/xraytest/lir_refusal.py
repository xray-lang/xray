"""What a command prints when LIR lowering refuses a program that the checker accepts.

An ordinary build reports the diagnostic and exits with 1. A build with
XR_XIR_PARANOID treats every refusal as a compiler defect: it names the
program, the diagnostic and the refusing call, and aborts.
"""
import json
import os
from pathlib import Path
import re
import signal


def paranoid_build(binary: Path, *peers: Path) -> bool:
    """Read the configured build before any child runs. Reject missing or ambiguous metadata."""
    folder = Path(binary).resolve().parent
    if folder.parts[-2:] in (("tests", "lir"), ("tests", "vm")):
        folder = folder.parent.parent
    cache = folder / "CMakeCache.txt"
    rows = cache.read_text(encoding="utf-8").splitlines()
    values = [row for row in rows if row.startswith("XR_XIR_PARANOID:")]
    if ("CMAKE_PROJECT_NAME:STATIC=Xray" not in rows or
            "CMAKE_GENERATOR:INTERNAL=Ninja" not in rows or len(values) != 1):
        raise ValueError(f"Expected a unique Xray paranoid setting in {cache}")
    key, _, value = values[0].partition("=")
    states = {"ON": True, "OFF": False, "TRUE": True, "FALSE": False, "1": True, "0": False}
    if key != "XR_XIR_PARANOID:BOOL" or value.upper() not in states:
        raise ValueError(f"Invalid Xray paranoid setting in {cache}: {values[0]}")
    enabled = states[value.upper()]
    if any(paranoid_build(peer) != enabled for peer in peers):
        raise ValueError(f"Drivers disagree on the paranoid setting for {binary}")
    return enabled


ABORT = 0xC0000409 if os.name == "nt" else -signal.SIGABRT
_LIBRARY = re.compile(rb"(?m)^[^\n]*[/\\]stdlib[/\\](\w+)[/\\]([\w-]+\.xr):\d+:\d+: ")
_SITE = re.compile(
    rb"function: [^\r\n\x00]+ \([1-9][0-9]*\), block: [1-9][0-9]*, instruction: [0-9]+\n"
    rb"site: xlir_[a-z0-9_]+(?:\.inc)?\.c:[1-9][0-9]*\n"
    rb"\[FATAL\] (?:[^\r\n\x00]*[\\/])?xlir_source\.c:[1-9][0-9]*: "
    rb"Check failed: lowering must implement every accepted program\n"
)


def valid_lowering_refusal(source: Path, diagnostic: str, actual, *, paranoid: bool, text_mode=False) -> bool:
    """Whether (exit, stdout, stderr) is exactly this refusal of the program. A place in
    the standard library is stated as {stdlib}/MODULE/FILE, since its lines move."""
    stated = f"{source if diagnostic.startswith(':') else ''}{diagnostic}\n".encode("utf-8")
    actual = *actual[:2], _LIBRARY.sub(rb"{stdlib}/\1/\2: ", actual[2])
    if not paranoid:
        return actual == (1, b"", stated)
    status, output, error = actual
    if text_mode and os.name == "nt":
        error = error.replace(b"\r\n", b"\n")
    heading = b"compiler defect: Checked program rejected by LIR\nprogram: " + str(source).encode() + b"\n" + stated
    return ((status, output) == (ABORT, b"") and error.startswith(heading)
            and _SITE.fullmatch(error, len(heading)) is not None)


def read_catalogue(path):
    def unique(entries):
        result = {}
        for key, value in entries:
            if key in result:
                raise ValueError(f"Duplicate catalogue entry {key} in {path}")
            result[key] = value
        return result

    return json.loads(path.read_text(encoding="utf-8"), object_pairs_hook=unique)


def require_refusal(binary, source, diagnostic, results, products, *, text_mode=False):
    """Every command refuses the program with the same words, and none leaves a product."""
    paranoid = paranoid_build(binary)
    actual = [result if isinstance(result, tuple) else (result.returncode, result.stdout, result.stderr)
              for result in results]
    for result in actual:
        if not valid_lowering_refusal(source, diagnostic, result, paranoid=paranoid, text_mode=text_mode):
            raise AssertionError(("not the stated refusal", str(source), diagnostic, result))
    if not actual or len({error for _, _, error in actual}) != 1:
        raise AssertionError(("the commands differ", str(source), actual))
    written = [str(path) for path in products if os.path.lexists(path)]
    if written:
        raise AssertionError(("a refused program was written", str(source), written))
