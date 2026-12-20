"""Complete observable traces of the reviewed two-lane programs."""

from itertools import permutations, product


_EACH = "tests/aot/filetests/cgen/parallel_plan_for_each_state_intrinsic.xr"
_MAP = "tests/aot/filetests/cgen/parallel_plan_map_state_intrinsic.xr"
_REDUCE = "tests/aot/filetests/cgen/parallel_plan_reduce_state_intrinsic.xr"
_CALLBACK = "tests/compile_errors/stdlib/parallel_callback_dynamic_function_value_rejected.xr"
_REFERENCE = "tests/compile_errors/stdlib/parallel_reference_body_hard_fail.xr"

PROGRAMS = {
    _EACH: "5d79e76af081e6843a7a9de95c7bb404b41c835532e10eb8274beef12c4cadca",
    _MAP: "c4475042a017e71a11b71ac257acd75bb733bdbaead70cb1ac11f408061a8dc2",
    _REDUCE: "b7a790a6076337854add9f7a15625c0c416650fe9e4d89ffed208145df9ca1e0",
    _CALLBACK: "8cd9d8c8ba7c89b621dab26558dcf871c6757caef81665440384fb59325b0a60",
    _REFERENCE: "43c8319a8a02f88d4e4b90de057a63c50c9636ebdba50b5e52f844e40bec7b76",
}


def _prints(offset: int) -> frozenset[bytes]:
    # Both engines currently claim consecutive single-item blocks. Each lane
    # must finish its indivisible print before it can claim another block.
    # After n prints at most n + 2 blocks can have been claimed. Every such
    # permutation is reachable by immediately refilling the lane that printed.
    return frozenset(
        b"".join(f"{index + offset}\n".encode("ascii") for index in order)
        for order in permutations(range(4))
        if all(index < printed + 2 for printed, index in enumerate(order))
    )


# The atomic sum and the ordered reduction both start at zero. Each item adds
# its index plus its lane's state. Either lane can claim all four items.
_TOTALS = frozenset(
    f"{sum(index + state for index, state in enumerate(states))}\n".encode("ascii")
    for states in product((10, 11), repeat=4)
)
# The plan retains each lane's state, but map and mapInto claim blocks
# independently. The program prints mapped[0] first and then out[3].
_MAPPED = frozenset(
    f"{first}\n{last * 10 + 3}\n".encode("ascii")
    for first, last in product((10, 11), repeat=2)
)
_OUTPUTS = {_EACH: _TOTALS, _MAP: _MAPPED, _REDUCE: _TOTALS,
            _CALLBACK: _prints(1), _REFERENCE: _prints(0)}


def matches(key: str, stdout: bytes, evidence: dict) -> bool:
    """Check the entire stream after the caller verifies the invocation."""
    return (isinstance(key, str) and isinstance(stdout, bytes) and isinstance(evidence, dict)
            and stdout in _OUTPUTS.get(key, ()))
