"""The command clock bounds measurements, and every result byte is checked."""

import hashlib
from pathlib import Path
import re
import sys
import unittest

ROOT = Path(__file__).resolve().parents[3]
sys.path.insert(0, str(ROOT / "scripts"))
from acceptance_timing import PROGRAMS, VM_SECONDS, matches


CALL = "bench/native/coro/call_abi/product_"
SCHED = "bench/native/coro/scheduler_baseline/product_"
FIB, RARE, STORED = (CALL + case + ".xr" for case in ("fib", "rare", "stored"))
ALLOC, COMPUTE, SLEEP = (SCHED + case + ".xr" for case in ("alloc", "compute", "sleep"))
RUNES = "tests/unicode/17.0.0/rune_iterator_baseline.xr"
REGEX = "tests/benchmarks/stdlib/regex/engine_workload.xr"
CHAIN, SPAWN = (f"tests/benchmarks/coro/{case}/{case}.xr" for case in ("chain_spawn", "spawn"))
MASK = (1 << 64) - 1


def window(duration=1_000_000_000):
    return dict(start_ns=123_000_000_000, end_ns=123_000_000_000 + duration,
                wall_start_ns=1_700_000_000_000_000_000, wall_end_ns=1_700_000_000_000_000_000 + duration,
                platform="linux")


def rare_sum():
    state = 88172645463325252
    total = hits = 0
    for _ in range(65536):
        state ^= (state << 13) & MASK
        state ^= state >> 7
        state ^= (state << 17) & MASK
        x = state >> 8
        total += x * 31 + (x >> 7)
        if x % 4096 == 0:
            total += x + 12345
            hits += x == 55322392888160256
    return total & MASK, hits


def signed_checksum():
    # Apply powers of the affine transform to the sum of all 64 seeds.
    total = sum(range(1, 65))
    scale, add = 6364136223846793005, 64 * 1442695040888963407
    rounds = 2_000_000
    while rounds:
        if rounds & 1:
            total = (scale * total + add) & MASK
        scale, add = (scale * scale) & MASK, (scale * add + add) & MASK
        rounds >>= 1
    return total - (1 << 64) if total >= 1 << 63 else total


def checksum(worker):
    return f"{sum(i & 255 for i in range(worker, 131072, 32))}\n".encode()


def regex_output(durations):
    # Recompute the fixed results with an independent engine.
    hay = "".join(f"user{i}@example.com id={i} tag-{i}, " for i in range(400))
    pattern = re.compile(r"([a-z]+)([0-9]+)@([a-z.]+)")
    replaced = pattern.sub(r"<\1|\2>", hay)
    parts = re.split(r",\s*", hay)
    escaped = re.escape("a.b*c+d?e[f]g(h)i{j}k|l^m$n")
    return (f"haystack bytes={len(hay.encode())}\n"
            f"compile_200_ns={durations[0]}\n"
            f"test_50_ns={durations[1]} acc={50 * bool(pattern.search(hay))}\n"
            f"count_20_ns={durations[2]} total={20 * len(pattern.findall(hay))}\n"
            f"findAll_20_ns={durations[3]} nfound={len(pattern.findall(hay))}\n"
            f"replaceAll_20_ns={durations[4]} rlen={len(replaced)}\n"
            f"split_20_ns={durations[5]} nparts={len(parts)}\n"
            f"escape_200_ns={durations[6]} elen={len(escaped)}\n").encode()


class TimingTests(unittest.TestCase):
    def test_reviewed_raw_files(self):
        self.assertEqual(set(PROGRAMS), {FIB, RARE, STORED, ALLOC, COMPUTE, SLEEP, RUNES, REGEX,
                                         CHAIN, SPAWN})
        for path, digest in PROGRAMS.items():
            self.assertEqual(hashlib.sha256((ROOT / path).read_bytes()).hexdigest(), digest, path)
        self.assertEqual(set(VM_SECONDS), {STORED})

    def test_full_results_and_boundaries(self):
        fib = [0, 1]
        for _ in range(2, 39):
            fib.append(sum(fib[-2:]))
        cold, hits = rare_sum()
        self.assertEqual(hits, 1)

        def stored(n):
            return n * (n - 1) // 2 + 12345 * n

        for key, first, second, wait in (
            (FIB, fib[6], fib[38], 5_000_000),
            (RARE, cold, (cold * 1024) & MASK, 1_000_000),
            (STORED, stored(3), stored(200_000_000), 1_000_000),
            (COMPUTE, 64, signed_checksum(), 0),
        ):
            with self.subTest(key):
                fixed = f"{first}\n{second}\n".encode()
                self.assertTrue(matches(key, fixed + b"71\n", window(wait + 71)))
                self.assertFalse(matches(key, fixed + b"71\n", window(wait + 70)))
                self.assertFalse(matches(key, fixed + b"0\n", window()))
                self.assertFalse(matches(key, f"{first+1}\n{second}\n71\n".encode(), window()))
                self.assertFalse(matches(key, f"{first}\n{second+1}\n71\n".encode(), window()))
                self.assertFalse(matches(key, f"{first}\n".encode(), window()))
        self.assertFalse(matches(RARE, f"{cold}\n{(cold * 1024 & MASK) - (1 << 64)}\n7\n".encode(), window()))
        self.assertFalse(matches(COMPUTE, f"64\n{signed_checksum() & MASK}\n7\n".encode(), window()))

    def test_exact_bytes(self):
        prefix = b"8\n39088169\n"
        for field in (b"", b"+1", b"-0", b" 1", b"01", b"1 ", b"1.0", b"1e3", b"1_2", b"1\t",
                      b"0x10", b"1\n1", b"1\0", b"1" * 5000, str(1 << 63).encode(), "١".encode()):
            self.assertFalse(matches(FIB, prefix + field + b"\n", window()))
        for platform in ("linux", "win32", "darwin"):
            evidence = dict(window(), platform=platform)
            valid = prefix + b"89\n"
            self.assertTrue(matches(FIB, valid, evidence))
            for bad in (valid[:-1], valid + b"\n", valid + b"0\n", valid.replace(b"\n", b"\r\n"),
                        valid[:-1] + b"\r\n", b"\n" + valid, b"0" + valid, valid + b"\0"):
                self.assertFalse(matches(FIB, bad, evidence))

    def test_sleep_completes_all_tasks(self):
        exact = window(100_000_000)
        self.assertTrue(matches(SLEEP, b"100000\n100000000\n", exact))
        for bad in (b"99999\n100000000\n", b"100000\n99999999\n", b"100000\n100000001\n"):
            self.assertFalse(matches(SLEEP, bad, exact))

    def test_runes(self):
        text = b"abcdefghijklmnopqrstuvwxyzABCDEFGHIJKLMNOPQRSTUVWXYZ0123456789+-"
        prefix = f"bytes={len(text) * 200000} elapsed_ns=".encode()
        suffix = f" checksum={sum(text) * 200000}\n".encode()
        raw = prefix + b"19" + suffix
        self.assertTrue(matches(RUNES, raw, window(19)))
        self.assertTrue(matches(RUNES, prefix + b"0" + suffix, window(19)))
        self.assertFalse(matches(RUNES, raw, window(18)))
        for bad in (raw.replace(b"12800000", b"12799999"), raw.replace(b"1095000000", b"1095000001"),
                    raw.replace(b" ", b"  "), raw.replace(b"19", b"019"), raw[:-1], raw * 2):
            self.assertFalse(matches(RUNES, bad, window()))

    def test_regex_requires_all_results_in_order_within_one_interval(self):
        times = [17, 19, 23, 29, 31, 37, 41]
        raw = regex_output(times)
        self.assertTrue(matches(REGEX, raw, window(sum(times))))
        self.assertFalse(matches(REGEX, raw, window(sum(times) - 1)))
        for field in (b"bytes=", b"acc=", b"total=", b"nfound=", b"rlen=", b"nparts=", b"elen="):
            self.assertIn(field, raw)
            self.assertFalse(matches(REGEX, raw.replace(field, field + b"1"), window()), field)
        for index, value in enumerate(times):
            needle = f"_ns={value}".encode()
            self.assertIn(needle, raw)
            for invalid in (b"", b"0", b"01", b"+1", b"-1", b"1.0", b" 1", b"9" * 20,
                            str(1 << 63).encode(), b"1\0", b"1\n"):
                self.assertFalse(matches(REGEX, raw.replace(needle, b"_ns=" + invalid), window()),
                                 (index, invalid))
        lines = raw.splitlines(keepends=True)
        for bad in (raw[:-1], raw + b"\n", raw.replace(b"\n", b"\r\n"), raw.replace(b"_20_", b"_21_"),
                    raw.replace(b" ", b"  "), raw + lines[-1], b"".join(lines[:-1]),
                    b"".join(lines[:2] + [lines[3], lines[2]] + lines[4:])):
            self.assertFalse(matches(REGEX, bad, window()))

    def test_allocation_intervals_and_ordered_checksums(self):
        # Independent workers may overlap. Sequential samples may not.
        samples = b"0\n2\n" * 2048
        blocks = [samples + checksum(k) for k in range(32)]
        raw = b"".join(blocks)
        exact = window(4096)
        self.assertTrue(matches(ALLOC, raw, exact))
        self.assertFalse(matches(ALLOC, raw, window(4095)))
        for sample in (b"4097", b"-1", b"01", b"", b"2 3", b"9" * 20):
            self.assertFalse(matches(ALLOC, sample + raw[1:], exact))
        for bad in (blocks[1] + blocks[0] + b"".join(blocks[2:]), raw[:-7], raw[2:], raw + b"0\n",
                    raw[:-1], raw[:-9] + b"3\n" + raw[-7:], raw + b"\n", raw.replace(b"\n", b"\r\n")):
            self.assertFalse(matches(ALLOC, bad, exact))

    def test_spawn_rate_follows_from_the_elapsed_time(self):
        chain = ("=== Chain Spawn 测试 ===\n链深度: 100000\n结果: 100000\n正确: true\n"
                 "时间: 370 ms\n速度: 270270 spawns/sec\n").encode()
        spawn = ("=== 协程创建测试 ===\n协程数量: 1000000\n"
                 "总时间: 1620 ms\n速度: 617283 协程/秒\n").encode()
        for key, raw, elapsed, rate in ((CHAIN, chain, 370, 270270), (SPAWN, spawn, 1620, 617283)):
            with self.subTest(key):
                self.assertTrue(matches(key, raw, window(elapsed * 1_000_000)))
                # Two floored readings can differ by up to a millisecond more than the interval.
                self.assertTrue(matches(key, raw, window((elapsed - 1) * 1_000_000 + 1)))
                self.assertFalse(matches(key, raw, window((elapsed - 1) * 1_000_000)))
                field, value = f"{elapsed} ms".encode(), f"速度: {rate} ".encode()
                self.assertIn(field, raw)
                self.assertIn(value, raw)
                zero = raw[:raw.index("速度".encode())].replace(field, b"0 ms") + "速度: 太快无法测量\n".encode()
                self.assertTrue(matches(key, zero, window(1)))
                for bad in (b"0 ms", f"{elapsed - 1} ms".encode(), f"0{elapsed} ms".encode(), f"-{elapsed} ms".encode(),
                            f"{elapsed}.0 ms".encode(), f"{elapsed}  ms".encode(), b" ms", f"{elapsed} us".encode()):
                    self.assertFalse(matches(key, raw.replace(field, bad), window(10**10)), bad)
                for bad in (raw.replace(value, f"速度: {rate + 1} ".encode()), raw.replace(b"100000", b"100001", 1),
                            zero.replace(b"0 ms", b"1 ms"), raw[:-1], raw + b"\n", raw * 2, b"", b"\n" + raw,
                            raw.replace(b"\n", b"\r\n"), b"".join(raw.splitlines(keepends=True)[:-1])):
                    self.assertFalse(matches(key, bad, window(10**10)), bad)
        self.assertFalse(matches(CHAIN, chain.replace(b"true", b"false"), window(10**10)))
        self.assertFalse(matches(CHAIN, chain.replace("结果: 100000".encode(), "结果: 99999".encode()), window(10**10)))
        self.assertFalse(matches(CHAIN, spawn, window(10**10)))
        self.assertFalse(matches(SPAWN, chain, window(10**10)))

    def test_requires_this_commands_monotonic_window(self):
        raw = b"8\n39088169\n1\n"
        valid = window()
        self.assertFalse(matches(FIB, raw, dict(valid, end_ns=valid["start_ns"] + 5_000_000)))
        for evidence in (None, [], {}, {"wall_start_ns": 1, "wall_end_ns": 10**9},
                         dict(valid, start_ns=True), dict(valid, end_ns=1.0e12),
                         dict(valid, start_ns=-1), dict(valid, end_ns=1 << 63),
                         dict(valid, end_ns=valid["start_ns"]), dict(valid, end_ns=1)):
            self.assertFalse(matches(FIB, raw, evidence))
        self.assertFalse(matches("product_fib.xr", raw, valid))
        self.assertFalse(matches([], raw, valid))
        self.assertFalse(matches(FIB, raw.decode(), valid))


if __name__ == "__main__":
    unittest.main()
