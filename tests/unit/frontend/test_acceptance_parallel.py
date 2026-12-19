"""Check each reviewed program against independent expected byte streams."""

import hashlib
from itertools import product
from pathlib import Path
import sys
import unittest

ROOT = Path(__file__).resolve().parents[3]
sys.path.insert(0, str(ROOT / "scripts"))
import acceptance_parallel as parallel


PLANS = (
    "tests/aot/filetests/cgen/parallel_plan_for_each_state_intrinsic.xr",
    "tests/aot/filetests/cgen/parallel_plan_reduce_state_intrinsic.xr",
)
MAP = "tests/aot/filetests/cgen/parallel_plan_map_state_intrinsic.xr"
CALLBACK = "tests/compile_errors/stdlib/parallel_callback_dynamic_function_value_rejected.xr"
REFERENCE = "tests/compile_errors/stdlib/parallel_reference_body_hard_fail.xr"


class ParallelOutput(unittest.TestCase):
    def test_reviewed_sources(self):
        expected = {key: hashlib.sha256((ROOT / key).read_bytes()).hexdigest()
                    for key in (*PLANS, MAP, CALLBACK, REFERENCE)}
        self.assertEqual(parallel.PROGRAMS, expected)

    def test_both_plan_totals_include_single_lane_schedules(self):
        for key in PLANS:
            for value in range(100):
                raw = f"{value}\n".encode("ascii")
                self.assertEqual(parallel.matches(key, raw, {}), value in (46, 47, 48, 49, 50), (key, raw))
            for raw in (b"046\n", b"+47\n", b"48.0\n", b"49\n50\n", b"0\n1\n2\n3\n"):
                self.assertFalse(parallel.matches(key, raw, {}), (key, raw))

    def test_map_and_map_into_use_independent_lane_claims_and_exact_indices(self):
        valid = {b"10\n103\n", b"10\n113\n", b"11\n103\n", b"11\n113\n"}
        for first, last in product(range(9, 16), range(99, 115)):
            raw = f"{first}\n{last}\n".encode("ascii")
            self.assertEqual(parallel.matches(MAP, raw, {}), raw in valid, raw)
        for raw in (b"103\n10\n", b"10\n", b"11\n+113\n", b"010\n103\n", b"10\n103\n113\n"):
            self.assertFalse(parallel.matches(MAP, raw, {}), raw)

    def test_all_four_line_traces_including_repeated_values(self):
        # A delayed lane may print last while the other prints three times.
        # Printing the third item first or the fourth item second is impossible.
        for key, digits, legal in (
            (CALLBACK, "1234", {"1234", "1243", "1324", "1342", "2134", "2143", "2314", "2341"}),
            (REFERENCE, "0123", {"0123", "0132", "0213", "0231", "1023", "1032", "1203", "1230"}),
        ):
            for order in product(digits, repeat=4):
                raw = ("\n".join(order) + "\n").encode("ascii")
                self.assertEqual(parallel.matches(key, raw, {}), "".join(order) in legal, (key, raw))
        self.assertFalse(parallel.matches(CALLBACK, b"0\n1\n2\n3\n", {}))
        self.assertFalse(parallel.matches(REFERENCE, b"1\n2\n3\n4\n", {}))
        self.assertFalse(parallel.matches(CALLBACK, b"23\n\n4\n1\n", {}))
        self.assertFalse(parallel.matches(REFERENCE, b"01\n\n2\n3\n", {}))

    def test_reject_partial_lines_and_extra_bytes(self):
        examples = {PLANS[0]: b"46\n", PLANS[1]: b"50\n", MAP: b"10\n113\n",
                    CALLBACK: b"2\n3\n4\n1\n", REFERENCE: b"0\n1\n3\n2\n"}
        for key, raw in examples.items():
            self.assertTrue(parallel.matches(key, raw, {"workers": 2}))
            for broken in (b"", raw[:-1], raw[:-2], b" " + raw, raw + b"\n", raw + b"\0", raw + raw,
                           raw.replace(b"\n", b"\r\n"), raw.replace(b"\n", b" "), b"\xff" + raw):
                self.assertFalse(parallel.matches(key, broken, {}), (key, broken))

    def test_invalid_arguments_and_unreviewed_paths(self):
        for key in ("", PLANS[0] + ".other", "./" + PLANS[0], None, []):
            self.assertFalse(parallel.matches(key, b"46\n", {}))
        for stdout in ("46\n", bytearray(b"46\n"), None, []):
            self.assertFalse(parallel.matches(PLANS[0], stdout, {}))
        for evidence in (None, [], True, b""):
            self.assertFalse(parallel.matches(PLANS[0], b"46\n", evidence))


if __name__ == "__main__":
    unittest.main()
