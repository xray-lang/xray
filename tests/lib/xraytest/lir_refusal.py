"""Validate a refusal after Checked acceptance against the configured binary."""
from functools import lru_cache
import json
import os
from pathlib import Path
import re
import signal
import threading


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


_LIR = Path(__file__).resolve().parents[3] / "src/lir"
_ABORT = 0xC0000409 if os.name == "nt" else -signal.SIGABRT
_ASSERT = b"lowering must implement every accepted program"
_OUTPUT = threading.Lock()
CORE_ASSERTIONS = "memory-module-v1:id=23:xray-core-assertions-v1"
_SITE = re.compile(
    rb"function: [^\r\n\x00]+ \([1-9][0-9]*\), block: [1-9][0-9]*, instruction: [0-9]+\n"
    rb"site: (xlir_[a-z0-9_]+(?:\.inc)?\.c):([1-9][0-9]*)\n"
    rb"\[FATAL\] (?:[^\r\n\x00]*[\\/])?xlir_source\.c:([1-9][0-9]*): Check failed: " + _ASSERT + rb"\n"
)
_TOKEN = re.compile(
    rb"""//[^\n]*|/\*.*?\*/|"(?:\\.|[^"\\])*"|'(?:\\.|[^'\\])*'|\w+|[()]|\n""",
    re.DOTALL,
)


@lru_cache(maxsize=None)
def _calls(file: str) -> dict[int, set]:
    """The preprocessor may locate a multiline call at either end."""
    code = (_LIR / file).read_bytes()
    line, depth, active, previous = 1, 0, None, b""
    sites, stack = {}, []
    for match in _TOKEN.finditer(code):
        token = match[0]
        if token == b"\n" or token.startswith((b"/*", b"//")):
            line += token.count(b"\n")
            continue
        if (previous not in (b"bool", b"XrLirStatus", b"define") and
                token in (b"lower_error", b"lower_error_source", b"lower_unsupported", b"lower_build")):
            active = (line, match.start())
        elif token == b"(":
            depth += 1
            if active:
                stack.append((depth, *active))
                active = None
        elif token == b")":
            if stack and stack[-1][0] == depth:
                _, first, start = stack.pop()
                call = code[start:match.end()]
                literal = re.fullmatch(rb'lower_unsupported\s*\(\s*[^,()"]+,\s*"([^"\\]*)"\s*\)', call)
                message = literal[1] + b" is not supported by LIR lowering yet" if literal else None
                for num in (first, line):
                    sites.setdefault(num, set()).add(message)
            depth -= 1
        else:
            active = None
        line += token.count(b"\n")
        previous = token
    return sites


def valid_site(site: str, diagnostic: str) -> bool:
    """Match both a live lowering call and its literal diagnostic when available."""
    location = re.fullmatch(r"(xlir_[a-z0-9_]+(?:\.inc)?\.c):([1-9][0-9]*)", site)
    if not location or not (_LIR / location[1]).is_file():
        return False
    messages = _calls(location[1]).get(int(location[2]), set())
    return None in messages or diagnostic.partition(": ")[2].encode() in messages


def valid_lowering_refusal(source: Path, diagnostic: str, actual, *, paranoid: bool,
                           text_mode=False, diagnostic_path=None) -> bool:
    """Require the original exact diagnostic for both terminal states."""
    origin = source if diagnostic_path is None else diagnostic_path
    expected = f"{origin}{diagnostic}\n".encode("utf-8")
    if not paranoid:
        return actual == (1, b"", expected)
    if actual[:2] != (_ABORT, b"") or not re.fullmatch(r":[1-9][0-9]*:[1-9][0-9]*: [^\r\n]+", diagnostic):
        return False
    error = actual[2]
    if text_mode and os.name == "nt":
        if b"\n" in error.replace(b"\r\n", b""):
            return False
        error = error.replace(b"\r\n", b"\n")
    heading = b"compiler defect: Checked program rejected by LIR\nprogram: " + str(source).encode() + b"\n" + expected
    if not error.startswith(heading):
        return False
    site = _SITE.fullmatch(error[len(heading):])
    if not site or not valid_site((site[1] + b":" + site[2]).decode("ascii"), diagnostic):
        return False
    lines = (_LIR / "xlir_source.c").read_bytes().splitlines()
    fatal = int(site[3])
    return fatal <= len(lines) and lines[fatal - 1].strip() == b'XR_CHECK(false, "' + _ASSERT + b'");'


def lowering_exit(binary):
    return _ABORT if paranoid_build(binary) else 1


def read_catalogue(path):
    def unique(entries):
        result = {}
        for key, value in entries:
            if key in result:
                raise ValueError(f"Duplicate catalogue entry {key} in {path}")
            result[key] = value
        return result

    return json.loads(path.read_text(encoding="utf-8"), object_pairs_hook=unique)


@lru_cache(maxsize=1)
def additional_refusals():
    return read_catalogue(Path(__file__).resolve().parents[2] / "fixtures/lir_cli/lowering_refusals.json")


def publish_refusal(key, source, origin, diagnostic, stderr, report=print):
    lines = stderr.splitlines()
    program = lines[1].removeprefix(b"program: ").decode("utf-8")
    reported = lines[2].removesuffix(diagnostic.encode("utf-8")).decode("utf-8")
    if program != str(source) or reported != str(origin):
        raise AssertionError(("refusal paths differ", key, program, source, reported, origin))
    record = {"key": key, "program": program, "origin": reported, "diagnostic": diagnostic,
              "context": lines[3].decode("utf-8", "backslashreplace"), "site": lines[4][6:].decode("ascii")}
    with _OUTPUT:
        report("LIR refusal " + json.dumps(record, sort_keys=True))


def require_refusal(binary, key, source, original, results, products, *, stdlib=None, text_mode=False, report=print):
    """Check every observed command and publish a single verified site per program."""
    fixture = additional_refusals()[key]
    diagnostic = fixture["diagnostic"]
    origin = Path(source) if fixture["origin"] == "entry" else stdlib / fixture["origin"]
    if original.rstrip(b"\r\n") not in diagnostic.encode("utf-8"):
        raise AssertionError(("original diagnostic differs", key, original, diagnostic))
    paranoid = paranoid_build(binary)
    errors = []
    for result in results:
        if getattr(result, "timed_out", False):
            raise AssertionError(("timeout", key, result))
        actual = result if isinstance(result, tuple) else (result.returncode, result.stdout, result.stderr)
        if not valid_lowering_refusal(source, diagnostic, actual, paranoid=paranoid,
                                      text_mode=text_mode, diagnostic_path=origin):
            raise AssertionError(("unexpected lowering result", key, actual, origin, diagnostic, paranoid))
        errors.append(actual[2])
    if not errors or len(set(errors)) != 1 or any(os.path.lexists(path) for path in products):
        raise AssertionError(("inconsistent refusal or published product", key, errors, products))
    if paranoid:
        publish_refusal(key, source, origin, diagnostic, errors[0], report)
