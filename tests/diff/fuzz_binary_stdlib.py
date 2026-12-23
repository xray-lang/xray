#!/usr/bin/env python3
"""Seeded cross-oracle fuzzing for task-200 pure binary codecs.

The harness generates one type-correct Xray program from random byte strings,
then checks both VM and AOT output against Python's independent RFC 4648, hex,
strict UTF-8 and UTF-16 implementations. Base64 runs under every preset. Further
programs decode damaged Base64 texts and UTF-16 data in both byte orders, with
and without BOM detection, and compare each error with its position. A mismatch
keeps the generated source when --keep-dir is supplied so the seed is directly
reproducible.
"""

from __future__ import annotations

import argparse
import base64
import difflib
import os
import random
import shutil
import string
import subprocess
import sys
import tempfile
from pathlib import Path


BOUNDARY_LENGTHS = (0, 1, 2, 3, 31, 32, 64, 255)


def xray_bool(value: bool) -> str:
    return "true" if value else "false"


def strict_utf8(data: bytes) -> bool:
    try:
        data.decode("utf-8", "strict")
        return True
    except UnicodeDecodeError:
        return False


def random_cases(seed: int, count: int) -> list[bytes]:
    rng = random.Random(seed)
    cases: list[bytes] = []
    for index in range(count):
        length = BOUNDARY_LENGTHS[index] if index < len(BOUNDARY_LENGTHS) else rng.randrange(513)
        cases.append(bytes(rng.randrange(256) for _ in range(length)))
    return cases


PRESETS = ("STANDARD", "STANDARD_NO_PAD", "URL_SAFE", "URL_SAFE_NO_PAD")
STANDARD_SYMBOLS = string.ascii_uppercase + string.ascii_lowercase + string.digits + "+/"
URL_SAFE_SYMBOLS = STANDARD_SYMBOLS[:-2] + "-_"


def preset_texts(data: bytes) -> list[str]:
    """Python's encoding of the data under each preset, in the order of PRESETS."""
    standard = base64.b64encode(data).decode("ascii")
    url = base64.urlsafe_b64encode(data).decode("ascii")
    return [standard, standard.rstrip("="), url, url.rstrip("=")]


def generate_program(cases: list[bytes]) -> tuple[str, bytes]:
    lines = ["import base64", "import encoding", ""]
    expected: list[str] = []

    for index, data in enumerate(cases):
        hexed = data.hex()
        if data:
            values = ", ".join(str(value) for value in data)
            lines.append(f"var data{index}: Array<u8> = [{values}]")
        else:
            lines.append(f"var data{index} = Array<u8>(0)")
        for number, (preset, text) in enumerate(zip(PRESETS, preset_texts(data))):
            lines.extend(
                [
                    f"print(base64.encode(data{index}[:], base64.{preset}))",
                    f'var decoded{index}_{number} = base64.decode("{text}", base64.{preset})',
                    f"print(encoding.hexEncode(decoded{index}_{number}[:]))",
                ]
            )
            expected.extend((text, hexed))
        lines.extend(
            [
                f"print(encoding.hexEncode(data{index}[:]))",
                f"print(encoding.utf8Valid(data{index}[:]))",
                "",
            ]
        )
        expected.extend((hexed, xray_bool(strict_utf8(data))))

    return "\n".join(lines) + "\n", ("\n".join(expected) + "\n").encode()


def base64_outcome(text: str, url_safe: bool, padding: str) -> str:
    """The decoded bytes, or the first violated rule with its position."""
    symbols = URL_SAFE_SYMBOLS if url_safe else STANDARD_SYMBOLS
    body = text.rstrip("=")
    for offset, symbol in enumerate(body):
        if symbol not in symbols:
            return f"padding {offset}" if symbol == "=" else f"byte {offset} {ord(symbol)}"
    if len(body) % 4 == 1:
        return f"length {len(text)}"
    canonical = -len(body) % 4
    accepted = {"Required": {canonical}, "Optional": {0, canonical}, "Forbidden": {0}}[padding]
    if len(text) - len(body) not in accepted:
        return f"padding {len(body)}"
    data = base64.b64decode(body + "=" * canonical, altchars=b"-_" if url_safe else None)
    if preset_texts(data)[3 if url_safe else 1] != body:
        return f"trailing {len(body) - 1}"
    return f"ok {data.hex()}"


def malformed_text(rng: random.Random) -> str:
    """A valid encoding with up to three edits, so that most texts break one rule."""
    text = list(rng.choice(preset_texts(rng.randbytes(rng.randrange(12)))))
    for _ in range(rng.randrange(4)):
        at = rng.randrange(len(text) + 1)
        edit = rng.randrange(3)
        if edit == 0:
            text.insert(at, rng.choice("=!-_+/A"))
        elif edit == 1 and text:
            del text[at % len(text)]
        elif text:
            text[at % len(text)] = rng.choice("=~BQw")
    return "".join(text)


def generate_malformed_program(seed: int, count: int) -> tuple[str, bytes]:
    rng = random.Random(seed)
    lines = [
        "import base64",
        "import encoding",
        "import { Base64Alphabet, Base64Error, Base64Options, Base64Padding } from base64",
        "",
        "fn outcome(text: string, options: Base64Options) -> string {",
        "    try {",
        "        var decoded = base64.decode(text, options)",
        '        return "ok ${encoding.hexEncode(decoded[:])}"',
        "    } catch (e: Base64Error) {",
        "        return match (e) {",
        '            Base64Error.InvalidLength { length } => "length ${length}",',
        '            Base64Error.InvalidByte { byteOffset: offset, value } => "byte ${offset} ${value}",',
        '            Base64Error.InvalidPadding { byteOffset: offset } => "padding ${offset}",',
        '            Base64Error.NonCanonicalTrailingBits { byteOffset: offset } => "trailing ${offset}"',
        "        }",
        "    }",
        "}",
        "",
        "fn check(text: string, options: Base64Options) {",
        "    const result = outcome(text, options)",
        "    print(result)",
        '    assert(base64.isValid(text, options) == result.startsWith("ok "))',
        "}",
        "",
    ]
    expected = []
    for _ in range(count):
        text = malformed_text(rng)
        url_safe = rng.random() < 0.5
        padding = rng.choice(("Required", "Optional", "Forbidden"))
        alphabet = "UrlSafe" if url_safe else "Standard"
        lines.append(f'check("{text}", Base64Options{{ alphabet: Base64Alphabet.{alphabet}, '
                     f"padding: Base64Padding.{padding} }})")
        expected.append(base64_outcome(text, url_safe, padding))
    return "\n".join(lines) + "\n", ("\n".join(expected) + "\n").encode()


BYTE_ORDERS = {"BigEndian": "utf-16-be", "LittleEndian": "utf-16-le"}


def utf16_outcome(data: bytes, order: str, detect: bool) -> str:
    """The decoded UTF-8 bytes, or the first ill-formed code unit with its position."""
    start = 0
    if detect and data[:2] in (b"\xfe\xff", b"\xff\xfe"):
        order = "BigEndian" if data[0] == 0xFE else "LittleEndian"
        start = 2
    if len(data) % 2:
        return f"odd {len(data)}"
    try:
        return data[start:].decode(BYTE_ORDERS[order], "strict").encode().hex()
    except UnicodeDecodeError as error:
        at = start + error.start
        unit, following = (int.from_bytes(data[i:i + 2], "big" if order == "BigEndian" else "little")
                           for i in (at, at + 2))
        if unit >= 0xDC00:
            return f"unexpected {at} {unit}"
        return f"missing {at} {unit}" if at + 2 == len(data) else f"invalid {at + 2} {following}"


def utf16_data(rng: random.Random) -> bytes:
    """Well-formed text of all UTF-8 widths, sometimes with a lone surrogate or an odd byte."""
    order = rng.choice(("big", "little"))
    points = [0xFEFF] if rng.random() < 0.4 else []
    for _ in range(rng.randrange(12)):
        point = rng.randrange(rng.choice((0x80, 0x800, 0x10000, 0x110000)))
        points.append(point - 0x1000 if 0xD800 <= point < 0xE000 else point)
    if rng.random() < 0.3:
        points.insert(rng.randrange(len(points) + 1), rng.randrange(0xD800, 0xE000))
    data = "".join(map(chr, points)).encode(f"utf-16-{order[0]}e", "surrogatepass")
    return data + b"\0" if rng.random() < 0.05 else data


def generate_utf16_program(seed: int, count: int) -> tuple[str, bytes]:
    rng = random.Random(seed)
    lines = [
        "import encoding",
        "import { ByteOrder, Utf16Bom, Utf16Error } from encoding",
        "",
        "fn check(input: string, order: ByteOrder, bom: Utf16Bom) {",
        "    var data = try! encoding.hexDecode(input)",
        "    try {",
        "        const text = encoding.utf16Decode(data[:], order: order, bom: bom)",
        "        print(encoding.hexEncode(text.bytes()))",
        "        var plain = encoding.utf16Encode(text, order: order)",
        "        print(encoding.hexEncode(plain[:]))",
        "        var marked = encoding.utf16Encode(text, order: order, writeBom: true)",
        "        print(encoding.hexEncode(marked[:]))",
        "    } catch (e: Utf16Error) {",
        "        print(match (e) {",
        '            Utf16Error.OddByteLength { length } => "odd ${length}",',
        '            Utf16Error.UnexpectedLowSurrogate { byteOffset: offset, value } => "unexpected ${offset} ${value}",',
        '            Utf16Error.MissingLowSurrogate { byteOffset: offset, value } => "missing ${offset} ${value}",',
        '            Utf16Error.InvalidLowSurrogate { byteOffset: offset, value } => "invalid ${offset} ${value}"',
        "        })",
        "    }",
        "}",
        "",
    ]
    expected = []
    for _ in range(count):
        data = utf16_data(rng)
        order = rng.choice(tuple(BYTE_ORDERS))
        detect = rng.random() < 0.5
        lines.append(f'check("{data.hex()}", ByteOrder.{order}, Utf16Bom.{"Detect" if detect else "Ignore"})')
        result = utf16_outcome(data, order, detect)
        expected.append(result)
        if " " not in result:
            text = bytes.fromhex(result).decode()
            expected.extend(prefix.encode(BYTE_ORDERS[order]).hex() for prefix in (text, "\ufeff" + text))
    return "\n".join(lines) + "\n", ("\n".join(expected) + "\n").encode()


def generate_invalid_program() -> tuple[str, bytes]:
    lines = [
        "import encoding",
        'print(encoding.hexValid("0g"))',
        'print(encoding.hexValid("abc"))',
    ]
    return "\n".join(lines) + "\n", b"false\nfalse\n"


def run(command: list[str], cwd: Path) -> subprocess.CompletedProcess[bytes]:
    return subprocess.run(command, cwd=cwd, stdout=subprocess.PIPE, stderr=subprocess.PIPE)


def report_mismatch(label: str, expected: bytes, actual: bytes) -> None:
    print(f"{label} output differs from independent oracle", file=sys.stderr)
    expected_lines = expected.decode("utf-8", "replace").splitlines(keepends=True)
    actual_lines = actual.decode("utf-8", "replace").splitlines(keepends=True)
    diff = difflib.unified_diff(expected_lines, actual_lines, fromfile="oracle", tofile=label)
    sys.stderr.writelines(list(diff)[:80])


def verify_backend(label: str, proc: subprocess.CompletedProcess[bytes], expected: bytes) -> bool:
    if proc.returncode != 0:
        print(f"{label} failed with exit code {proc.returncode}", file=sys.stderr)
        sys.stderr.buffer.write(proc.stderr[-8000:])
        return False
    if proc.stdout != expected:
        report_mismatch(label, expected, proc.stdout)
        return False
    return True


def main() -> int:
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--xray", default=os.environ.get("XRAY_BIN", "build/xray"))
    parser.add_argument("--seed", type=int, default=200)
    parser.add_argument("--count", type=int, default=8)
    parser.add_argument("--chunk-size", type=int, default=8)
    parser.add_argument("--vm-only", action="store_true")
    parser.add_argument("--keep-dir")
    args = parser.parse_args()

    if args.count <= 0:
        parser.error("--count must be positive")
    if args.chunk_size <= 0 or args.chunk_size > 8:
        parser.error("--chunk-size must be between 1 and 8")
    root = Path(__file__).resolve().parents[2]
    xray = Path(args.xray)
    if not xray.is_absolute():
        xray = (root / xray).resolve()
    if not xray.is_file() or not os.access(xray, os.X_OK):
        print(f"xray executable not found: {xray}", file=sys.stderr)
        return 2

    cases = random_cases(args.seed, args.count)
    temporary: tempfile.TemporaryDirectory[str] | None = None
    if args.keep_dir:
        work = Path(args.keep_dir).resolve()
        work.mkdir(parents=True, exist_ok=True)
    else:
        temporary = tempfile.TemporaryDirectory(prefix="xray-binary-fuzz-")
        work = Path(temporary.name)

    programs: list[tuple[str, str, bytes]] = []
    for chunk_index, start in enumerate(range(0, len(cases), args.chunk_size)):
        source, expected = generate_program(cases[start : start + args.chunk_size])
        programs.append((f"chunk_{chunk_index}", source, expected))
    invalid_source, invalid_expected = generate_invalid_program()
    programs.append(("invalid", invalid_source, invalid_expected))
    programs.append(("malformed", *generate_malformed_program(args.seed, 25 * args.count)))
    programs.append(("utf16", *generate_utf16_program(args.seed, 25 * args.count)))

    ok = True
    for label, source, expected in programs:
        source_path = work / f"binary_fuzz_seed_{args.seed}_{label}.xr"
        source_path.write_text(source, encoding="utf-8")
        (work / f"expected_{label}.txt").write_bytes(expected)

        vm = run([str(xray), "run", str(source_path)], root)
        if not verify_backend(f"VM {label}", vm, expected):
            ok = False
            break
        if args.vm_only:
            continue

        binary = work / f"binary_fuzz_aot_{label}"
        build = run([str(xray), "build", "--native", str(source_path), "-o", str(binary)], root)
        if build.returncode != 0:
            print(
                f"AOT build for {label} failed with exit code {build.returncode}",
                file=sys.stderr,
            )
            sys.stderr.buffer.write(build.stderr[-8000:])
            ok = False
            break
        if not verify_backend(f"AOT {label}", run([str(binary)], root), expected):
            ok = False
            break

    if ok:
        modes = "VM" if args.vm_only else "VM/AOT"
        print(f"OK: {args.count} seeded binary codec cases match Python and {modes} (seed={args.seed})")
    elif not args.keep_dir:
        keep = root / "build" / "binary-fuzz-failure"
        if keep.exists():
            shutil.rmtree(keep)
        shutil.copytree(work, keep)
        print(f"failing corpus saved to {keep}", file=sys.stderr)

    if temporary is not None:
        temporary.cleanup()
    return 0 if ok else 1


if __name__ == "__main__":
    raise SystemExit(main())
