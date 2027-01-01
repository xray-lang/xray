"""The vendored Unicode Character Database: its checked files and its ranges."""

from __future__ import annotations

import hashlib
from pathlib import Path


UNICODE_VERSION = "17.0.0"
CODE_POINT_COUNT = 0x110000
PAGE_SIZE = 256
PAGE_COUNT = CODE_POINT_COUNT // PAGE_SIZE

REQUIRED_INPUTS = (
    "DerivedCoreProperties.txt",
    "LICENSE.txt",
    "PropList.txt",
    "SpecialCasing.txt",
    "UnicodeData.txt",
)


class GenerationError(RuntimeError):
    pass


def sha256(path: Path) -> str:
    content = path.read_bytes().replace(b"\r\n", b"\n")
    return hashlib.sha256(content).hexdigest()


def read_manifest(unicode_dir: Path) -> dict[str, str]:
    manifest_path = unicode_dir / "SHA256SUMS"
    if not manifest_path.is_file():
        raise GenerationError(f"missing checksum manifest: {manifest_path}")
    entries: dict[str, str] = {}
    for line_no, raw in enumerate(manifest_path.read_text(encoding="utf-8").splitlines(), 1):
        line = raw.strip()
        if not line:
            continue
        parts = line.split()
        if len(parts) != 2 or len(parts[0]) != 64:
            raise GenerationError(f"{manifest_path}:{line_no}: malformed SHA256 entry")
        digest, name = parts
        if name.startswith("*"):
            name = name[1:]
        if name in entries:
            raise GenerationError(f"{manifest_path}:{line_no}: duplicate entry for {name}")
        entries[name] = digest.lower()
    return entries


def verify_inputs(unicode_dir: Path) -> dict[str, str]:
    manifest = read_manifest(unicode_dir)
    expected = set(REQUIRED_INPUTS)
    missing = expected - manifest.keys()
    extra = manifest.keys() - expected
    if missing or extra:
        raise GenerationError(
            f"SHA256SUMS input set mismatch: missing={sorted(missing)}, extra={sorted(extra)}"
        )
    actual: dict[str, str] = {}
    for name in REQUIRED_INPUTS:
        path = unicode_dir / name
        if not path.is_file():
            raise GenerationError(f"missing Unicode input: {path}")
        digest = sha256(path)
        if digest != manifest[name]:
            raise GenerationError(
                f"checksum mismatch for {name}: expected {manifest[name]}, got {digest}"
            )
        actual[name] = digest

    version_markers = {
        "DerivedCoreProperties.txt": f"DerivedCoreProperties-{UNICODE_VERSION}.txt",
        "PropList.txt": f"PropList-{UNICODE_VERSION}.txt",
        "SpecialCasing.txt": f"SpecialCasing-{UNICODE_VERSION}.txt",
    }
    for name, marker in version_markers.items():
        prefix = (unicode_dir / name).read_text(encoding="utf-8")[:4096]
        if marker not in prefix:
            raise GenerationError(f"{name}: expected version marker {marker!r}")
    return actual


def parse_code_point_range(text: str, path: Path, line_no: int) -> tuple[int, int]:
    fields = text.split("..", 1)
    try:
        start = int(fields[0], 16)
        end = int(fields[1], 16) if len(fields) == 2 else start
    except ValueError as error:
        raise GenerationError(f"{path}:{line_no}: invalid code point range {text!r}") from error
    if start > end or end >= CODE_POINT_COUNT:
        raise GenerationError(f"{path}:{line_no}: out-of-range code point range {text!r}")
    return start, end


def deduplicate_pages(properties: bytes) -> tuple[list[int], list[bytes]]:
    page_to_block: list[int] = []
    blocks: list[bytes] = []
    block_ids: dict[bytes, int] = {}
    for page_index in range(PAGE_COUNT):
        start = page_index * PAGE_SIZE
        page = properties[start : start + PAGE_SIZE]
        block_id = block_ids.get(page)
        if block_id is None:
            block_id = len(blocks)
            if block_id > 0xFFFF:
                raise GenerationError("deduplicated block count exceeds uint16_t")
            block_ids[page] = block_id
            blocks.append(page)
        page_to_block.append(block_id)
    if page_to_block[0] != 0:
        raise GenerationError("ASCII page must be emitted as property block zero")
    return page_to_block, blocks


def format_values(values: list[int] | bytes, columns: int, formatter) -> list[str]:
    lines: list[str] = []
    for start in range(0, len(values), columns):
        chunk = values[start : start + columns]
        lines.append("    " + ", ".join(formatter(value) for value in chunk) + ",")
    return lines
