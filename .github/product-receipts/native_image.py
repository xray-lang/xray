"""Identify and hash the actual executable file retained by a receipt."""
import hashlib
import json
from pathlib import Path
import struct

PE_AMD64 = 0x8664
MACHO_MACOS = 1
MACHO_BUILD_VERSION = 0x32
MACHO_MIN_MACOS = 0x24
MACHO_MIN_OTHER = {0x25, 0x2F, 0x30}


def mach_header(prefix):
    if len(prefix) < 32 or prefix[:4] != b"\xcf\xfa\xed\xfe":
        return None
    cpu, _, filetype, count, size = struct.unpack_from("<5I", prefix, 4)
    if filetype != 2 or size > len(prefix) - 32 or count > size // 8:
        return None
    macos = False
    at = 32
    for _ in range(count):
        if at + 8 > 32 + size:
            return None
        command, length = struct.unpack_from("<II", prefix, at)
        if length < 8 or length % 8 or at + length > 32 + size:
            return None
        if command == MACHO_BUILD_VERSION:
            if length < 24 or struct.unpack_from("<I", prefix, at + 8)[0] != MACHO_MACOS:
                return None
            macos = True
        elif command == MACHO_MIN_MACOS:
            if length != 16:
                return None
            macos = True
        elif command in MACHO_MIN_OTHER:
            return None
        at += length
    if not macos or at != 32 + size:
        return None
    return {0x01000007: "macos-x86_64", 0x0100000C: "macos-arm64"}.get(cpu)


def image_header(prefix):
    if prefix[:2] == b"MZ" and len(prefix) >= 64:
        offset = struct.unpack_from("<I", prefix, 60)[0]
        if 64 <= offset and len(prefix) >= offset + 26 and prefix[offset:offset + 4] == b"PE\0\0":
            machine, sections = struct.unpack_from("<HH", prefix, offset + 4)
            optional_size, flags, optional_magic = struct.unpack_from("<HHH", prefix, offset + 20)
            if (machine == PE_AMD64 and sections and optional_size >= 112 and flags & 0x0002
                    and not flags & 0x2000 and optional_magic == 0x20B):
                return "windows-x86_64"
    return mach_header(prefix)


def native_image(path):
    with Path(path).open("rb") as image:
        prefix = image.read(4096)
        if len(prefix) >= 32 and prefix[:4] == b"\xcf\xfa\xed\xfe":
            size = 32 + struct.unpack_from("<I", prefix, 20)[0]
            if len(prefix) < size <= 1024 * 1024:
                image.seek(0)
                prefix = image.read(size)
        target = image_header(prefix)
        if target is None:
            raise RuntimeError(f"Unexpected native executable header: {path}")
        length = image.seek(0, 2)
        image.seek(0)
        digest = hashlib.file_digest(image, "sha256").hexdigest()
    return {"target": target, "header_hex": prefix.hex(), "sha256": digest, "bytes": length}


if __name__ == "__main__":
    import sys

    print(json.dumps(native_image(sys.argv[1])))
