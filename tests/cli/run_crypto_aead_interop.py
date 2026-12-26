"""Check crypto.encrypt on both backends against an independent AES-256-CBC.

crypto.encrypt draws a fresh IV, so its output cannot be pinned, and
crypto.decrypt does not lower yet. This driver encrypts on the register VM
and in a generated native executable. A separate Python implementation then
derives the module's cipher and MAC keys, checks the tag and decrypts every
result. That AES computes its S-box from the field inverse rather than
copying a table, and is itself checked against FIPS-197 appendix C.3 first.
"""

from __future__ import annotations

import argparse
import hashlib
import hmac
import json
import os
from pathlib import Path
import sys

sys.path.insert(0, str(Path(__file__).resolve().parents[1] / "lib"))
from xraytest.artifacts import attempt_folder, run_attempt
from xraytest import proc

KEYS = ["my-secret-key", "key", "secret-key-123", "密钥", "", "k" * 100]
PLAINTEXTS = [
    "Hello World",
    "",
    "The quick brown fox jumps over the lazy dog. This is a longer text to test multi-block encryption.",
    "中文明文",
    "0123456789abcdef",
    "x" * 1000,
]


def xray_literal(text: str) -> str:
    out = []
    for ch in text:
        if ch in '"\\$' or ord(ch) < 0x20 or ord(ch) > 0x7E:
            out.append("\\u{%X}" % ord(ch))
        else:
            out.append(ch)
    return '"' + "".join(out) + '"'


PROGRAM = (
    "import crypto\n"
    "const keys = [" + ", ".join(xray_literal(k) for k in KEYS) + "]\n"
    "const plains = [" + ", ".join(xray_literal(p) for p in PLAINTEXTS) + "]\n"
    "for (var i = 0; i < len(keys); i++) {\n"
    "    print(crypto.encrypt(keys[i], plains[i]))\n"
    "}\n"
)


def gf_mul(a: int, b: int) -> int:
    product = 0
    while b:
        if b & 1:
            product ^= a
        a = ((a << 1) ^ (0x1B if a & 0x80 else 0)) & 0xFF
        b >>= 1
    return product


def build_sbox() -> tuple[list[int], list[int]]:
    sbox = []
    for x in range(256):
        inverse = 0 if x == 0 else next(y for y in range(1, 256) if gf_mul(x, y) == 1)
        s = inverse
        for shift in range(1, 5):
            s ^= ((inverse << shift) | (inverse >> (8 - shift))) & 0xFF
        sbox.append(s ^ 0x63)
    inverse_sbox = [0] * 256
    for x, s in enumerate(sbox):
        inverse_sbox[s] = x
    return sbox, inverse_sbox


SBOX, INV_SBOX = build_sbox()


def expand_key(key: bytes) -> list[list[int]]:
    words = [list(key[i:i + 4]) for i in range(0, 32, 4)]
    rcon = 1
    for i in range(8, 60):
        word = list(words[i - 1])
        if i % 8 == 0:
            word = [SBOX[b] for b in word[1:] + word[:1]]
            word[0] ^= rcon
            rcon = gf_mul(rcon, 2)
        elif i % 8 == 4:
            word = [SBOX[b] for b in word]
        words.append([a ^ b for a, b in zip(words[i - 8], word)])
    return [sum(words[r * 4:r * 4 + 4], []) for r in range(15)]


def decrypt_block(round_keys: list[list[int]], block: bytes) -> bytes:
    state = [b ^ k for b, k in zip(block, round_keys[14])]
    for round_index in range(13, -1, -1):
        state = [state[((column - row) % 4) * 4 + row] for column in range(4) for row in range(4)]
        state = [INV_SBOX[b] for b in state]
        state = [b ^ k for b, k in zip(state, round_keys[round_index])]
        if round_index:
            mixed = []
            for column in range(4):
                a = state[column * 4:column * 4 + 4]
                for row in range(4):
                    coefficients = [14, 11, 13, 9][-row:] + [14, 11, 13, 9][:-row] if row else [14, 11, 13, 9]
                    value = 0
                    for c, x in zip(coefficients, a):
                        value ^= gf_mul(x, c)
                    mixed.append(value)
            state = mixed
    return bytes(state)


def encrypt_block(round_keys: list[list[int]], block: bytes) -> bytes:
    state = [b ^ k for b, k in zip(block, round_keys[0])]
    for round_index in range(1, 15):
        state = [SBOX[b] for b in state]
        state = [state[((column + row) % 4) * 4 + row] for column in range(4) for row in range(4)]
        if round_index < 14:
            mixed = []
            for column in range(4):
                a = state[column * 4:column * 4 + 4]
                for row in range(4):
                    coefficients = [2, 3, 1, 1][-row:] + [2, 3, 1, 1][:-row] if row else [2, 3, 1, 1]
                    value = 0
                    for c, x in zip(coefficients, a):
                        value ^= gf_mul(x, c)
                    mixed.append(value)
            state = mixed
        state = [b ^ k for b, k in zip(state, round_keys[round_index])]
    return bytes(state)


def self_test() -> None:
    round_keys = expand_key(bytes(range(32)))
    plain = bytes.fromhex("00112233445566778899aabbccddeeff")
    cipher = bytes.fromhex("8ea2b7ca516745bfeafc49904b496089")
    if encrypt_block(round_keys, plain) != cipher or decrypt_block(round_keys, cipher) != plain:
        raise SystemExit("the reference AES does not reproduce FIPS-197 appendix C.3")


def open_message(key: str, text: str) -> bytes:
    raw = bytes.fromhex(text)
    if len(raw) < 64 or (len(raw) - 48) % 16:
        raise ValueError(f"unexpected length {len(raw)}")
    iv, body, tag = raw[:16], raw[16:-32], raw[-32:]
    secret = key.encode("utf-8")
    cipher_key = hmac.new(secret, b"xray-aead-enc-v1", hashlib.sha256).digest()
    mac_key = hmac.new(secret, b"xray-aead-mac-v1", hashlib.sha256).digest()
    if not hmac.compare_digest(hmac.new(mac_key, iv + body, hashlib.sha256).digest(), tag):
        raise ValueError("tag does not authenticate")
    round_keys = expand_key(cipher_key)
    previous, plain = iv, bytearray()
    for offset in range(0, len(body), 16):
        block = body[offset:offset + 16]
        plain += bytes(a ^ b for a, b in zip(decrypt_block(round_keys, block), previous))
        previous = block
    pad = plain[-1]
    if not 1 <= pad <= 16 or plain[-pad:] != bytes([pad]) * pad:
        raise ValueError("padding is not PKCS#7")
    return bytes(plain[:-pad])


def main() -> int:
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--binary", type=Path, required=True)
    parser.add_argument("--root", type=Path, required=True)
    parser.add_argument("--output", type=Path, required=True)
    parser.add_argument("--compiler", help="Use this native C provider")
    args = parser.parse_args()
    self_test()

    root, binary = args.root.resolve(), args.binary.resolve()
    args.output.mkdir(parents=True, exist_ok=True)
    work = attempt_folder("crypto-aead-", args.output.resolve())
    source = work / "encrypt.xr"
    source.write_text(PROGRAM, encoding="utf-8")
    environment = dict(os.environ, XRAY_STDLIB_PATH=str(root / "stdlib"), NO_COLOR="1", XRAY_BACKTRACE="0")
    if os.name == "nt":
        environment["PATH"] = str(binary.parent) + os.pathsep + environment.get("PATH", "")

    def run(label: str, command: list) -> bytes:
        result = proc.run(command, cwd=work, env=environment, timeout=120)
        (work / f"{label}.stdout").write_bytes(result.stdout)
        (work / f"{label}.stderr").write_bytes(result.stderr)
        row = {"argv": result.argv, "exit": result.returncode, "timed_out": result.timed_out}
        (work / f"{label}.json").write_text(json.dumps(row, indent=2) + "\n", encoding="utf-8")
        if result.timed_out or result.returncode != 0:
            raise SystemExit(f"{label} failed with exit {result.returncode}; see {work}")
        return result.stdout

    executable = work / ("encrypt.exe" if os.name == "nt" else "encrypt")
    build = [binary, "build", source, "-o", executable]
    if args.compiler:
        build += ["--cc", args.compiler]
    outputs = {"VM": run("vm", [binary, "run", source])}
    run("native-build", build)
    outputs["native"] = run("native", [executable])

    failures = []
    for backend, stdout in outputs.items():
        lines = stdout.decode("utf-8").split()
        if len(lines) != len(KEYS):
            failures.append(f"{backend}: expected {len(KEYS)} lines, got {len(lines)}")
            continue
        for index, (key, plain, line) in enumerate(zip(KEYS, PLAINTEXTS, lines)):
            try:
                opened = open_message(key, line)
            except ValueError as error:
                failures.append(f"{backend} case {index}: {error}")
                continue
            if opened != plain.encode("utf-8"):
                failures.append(f"{backend} case {index}: decrypted text differs")
    if failures:
        print("\n".join(failures))
        return 1
    print(f"crypto.encrypt: {len(KEYS)} messages per backend open under the reference AES-256-CBC")
    return 0


if __name__ == "__main__":
    raise SystemExit(run_attempt(main))
