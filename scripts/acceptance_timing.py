"""Validate exact benchmark output within the observed command interval."""

from io import BytesIO
import re


_FIB = "bench/native/coro/call_abi/product_fib.xr"
_RARE = "bench/native/coro/call_abi/product_rare.xr"
_STORED = "bench/native/coro/call_abi/product_stored.xr"
_ALLOC = "bench/native/coro/scheduler_baseline/product_alloc.xr"
_COMPUTE = "bench/native/coro/scheduler_baseline/product_compute.xr"
_SLEEP = "bench/native/coro/scheduler_baseline/product_sleep.xr"
_RUNES = "tests/unicode/17.0.0/rune_iterator_baseline.xr"
_REGEX = "tests/benchmarks/stdlib/regex/engine_workload.xr"
_CHAIN = "tests/benchmarks/coro/chain_spawn/chain_spawn.xr"
_SPAWN = "tests/benchmarks/coro/spawn/spawn.xr"

PROGRAMS: dict[str, str] = {
    _FIB: "9e5b8c2e8effc9c03f7da9041fec58bffb3b5b9fe846ba2f49a889faa2b1fa78",
    _RARE: "db16f86b9a1f807f8f01e2689cb5ec1dd2d05fbaba176cf532c8b25a797a3eb7",
    _STORED: "c7c1c3770818a5ecd718264eb7795dea0074a0b3ad971357415e5bd5dde8ce6f",
    _ALLOC: "047186311edfab35de9209157ef99d03e91c3f1e5aa99a2de03c4906e28bf6b2",
    _COMPUTE: "d43eb2daf2b7a475e2e4a9d749f443c622b9497949c31fec95dc48b7a876797e",
    _SLEEP: "4e525cd8a260b2993788d314cb129a66cecc8d47edea4bfd7eed03d316511f90",
    _RUNES: "38cf48e7640f92eb1de3f72b7d7d37760e817e02dcc300518ea824e3dd3d45c5",
    _REGEX: "a4570cd9c99ae3d14aa40d7d1a085644eaeda91b90c370c08f098a3a4a01ca2d",
    _CHAIN: "f71002ce73b7d128efb0869eb7cff151562b3fe055939e4ad6228b5cb5934664",
    _SPAWN: "7dc4d8e4c701f3d74b33073b5a2cb5ae0f965a6dd60c19f04ff903c432c621e4",
}

# Seconds for a VM run that needs more than every other program. 200 million
# calls take 25 s on a fast CI machine, and other work there varies by a factor of two.
VM_SECONDS = {_STORED: 90}

# The input has 400 addresses. Each replacement drops nine bytes and
# splitting on every comma leaves a final empty part.
_REGEX_OUTPUT = re.compile(
    rb"haystack bytes=14070\n"
    rb"compile_200_ns=([0-9]{1,19})\n"
    rb"test_50_ns=([0-9]{1,19}) acc=50\n"
    rb"count_20_ns=([0-9]{1,19}) total=8000\n"
    rb"findAll_20_ns=([0-9]{1,19}) nfound=400\n"
    rb"replaceAll_20_ns=([0-9]{1,19}) rlen=10470\n"
    rb"split_20_ns=([0-9]{1,19}) nparts=401\n"
    rb"escape_200_ns=([0-9]{1,19}) elen=40\n"
)

# Prefix, suffix, minimum elapsed ns, and time spent asleep before timing.
# The cold calls sleep for one millisecond at each zero leaf of fib(6),
# at one rare input, or at index 1 of the stored callback. The timer rounds
# deadlines up. The concurrent sleepers assert their own minimum inside T.
_SINGLE = {
    _FIB: (b"8\n39088169\n", b"\n", 1, 5_000_000),
    _RARE: (b"3903355233975312446\n12539039669456795648\n", b"\n", 1, 1_000_000),
    _STORED: (b"37038\n20002468900000000\n", b"\n", 1, 1_000_000),
    _COMPUTE: (b"64\n-1094694422309902304\n", b"\n", 1, 0),
    _SLEEP: (b"100000\n", b"\n", 100_000_000, 0),
    _RUNES: (b"bytes=12800000 elapsed_ns=", b" checksum=1095000000\n", 0, 0),
}

# The text before the elapsed milliseconds, the tasks started, and the unit of
# the rate, which follows from the other two.
_RATE = {
    _CHAIN: ("=== Chain Spawn 测试 ===\n链深度: 100000\n结果: 100000\n正确: true\n时间: ", 100_000, "spawns/sec"),
    _SPAWN: ("=== 协程创建测试 ===\n协程数量: 1000000\n总时间: ", 1_000_000, "协程/秒"),
}


def _elapsed(field: bytes) -> int:
    """Return -1 for any spelling outside canonical nonnegative i64."""
    if not 1 <= len(field) <= 19 or not field.isdigit() or (len(field) > 1 and field.startswith(b"0")):
        return -1
    value = int(field)
    return value if value < 1 << 63 else -1


def _allocations(stdout: bytes, window: int) -> bool:
    stream = BytesIO(stdout)
    for worker in range(32):
        # Samples from the same worker cannot overlap. Different workers
        # can run concurrently and each has the entire command interval.
        remaining = window
        for _ in range(4096):
            line = stream.readline(20)
            if not line.endswith(b"\n"):
                return False
            sample = _elapsed(line[:-1])
            if not 0 <= sample <= remaining:
                return False
            remaining -= sample
        # The low byte of worker + 32*j repeats every eight allocations.
        checksum = 512 * (8 * worker + 32 * sum(range(8)))
        expected = f"{checksum}\n".encode("ascii")
        if stream.readline(len(expected)) != expected:
            return False
    return not stream.read(1)


def _rate(key: str, stdout: bytes, window: int) -> bool:
    head, tasks, unit = _RATE[key]
    elapsed = _elapsed(stdout[len(head.encode()):].partition(b" ")[0])
    # Both readings drop their part of a millisecond, so the difference can be
    # up to one more than the time between them.
    if elapsed < 0 or (elapsed - 1) * 1_000_000 >= window:
        return False
    rate = f"{tasks * 1000 // elapsed} {unit}" if elapsed else "太快无法测量"
    return stdout == f"{head}{elapsed} ms\n速度: {rate}\n".encode()


def matches(key: str, stdout: bytes, evidence: dict) -> bool:
    """Check the complete stream against this invocation's monotonic clock."""
    if (type(key) is not str or key not in PROGRAMS or type(stdout) is not bytes
            or type(evidence) is not dict):
        return False
    start, end = evidence.get("start_ns"), evidence.get("end_ns")
    if type(start) is not int or type(end) is not int or not 0 <= start < end < 1 << 63:
        return False
    # Wall time may jump. Only the monotonic clock bounds time.nanos().
    window = end - start
    if key == _ALLOC:
        return _allocations(stdout, window)
    if key == _REGEX:
        result = _REGEX_OUTPUT.fullmatch(stdout)
        if not result:
            return False
        # All seven timed loops run sequentially on the same thread.
        durations = [_elapsed(field) for field in result.groups()]
        return min(durations) > 0 and sum(durations) <= window
    if key in _RATE:
        return _rate(key, stdout, window)
    prefix, suffix, minimum, before = _SINGLE[key]
    size = len(stdout) - len(prefix) - len(suffix)
    if not 1 <= size <= 19 or not stdout.startswith(prefix) or not stdout.endswith(suffix):
        return False
    return minimum <= _elapsed(stdout[len(prefix):-len(suffix)]) <= window - before
