"""Deterministic checks for the manual Task362 measurement driver."""
from pathlib import Path
import tempfile
import unittest
from unittest.mock import patch

import task362_compare as compare
import task362_propagation as propagation
import task362_workloads as workloads


class EvidenceTests(unittest.TestCase):
    def test_instruction_section(self):
        examples = [
            ("Windows", "  .text name\r\n  041e0 virtual size\r\n  4200 size of raw data\n", 0x41e0),
            ("Darwin", "Segment __TEXT: 6000\n\tSection __text: 2023 (addr 0x12)\n", 2023),
            ("Linux", ".text  2345  15\n.text.hot 3 0\n", 2345),
        ]
        for system, text, expected in examples:
            self.assertEqual(compare.text_bytes(text, system), expected)
            with self.assertRaises(ValueError):
                compare.text_bytes(text + text, system)
            with self.assertRaises(ValueError):
                compare.text_bytes("missing", system)

    def test_linker_maps(self):
        with tempfile.TemporaryDirectory() as tmp:
            path = Path(tmp) / "program.map"
            for system, text in [
                ("Windows", " 0001:00000000 task362_pad 00001010 f\n 0001:00000010 main 00001020 f\n"),
                ("Linux", "     0x00001010 task362_pad\n     0x00001020 main\n"),
                ("Darwin", "0x1010 0x08 [  1] _task362_pad\n0x1020 0x10 [  2] _main\n"),
            ]:
                path.write_text(text, encoding="utf-8")
                self.assertEqual(compare.layout_address(path, system), {"task362_pad": 4112, "main": 4128})
                path.write_text(text.splitlines()[0], encoding="utf-8")
                with self.assertRaises(ValueError):
                    compare.layout_address(path, system)

    def test_alternation(self):
        self.assertEqual(len(compare.OFFSETS), 4)
        self.assertGreaterEqual(compare.ROUNDS, 11)
        for offset in compare.OFFSETS:
            for i in range(1, compare.ROUNDS):
                self.assertEqual(compare.side_order(compare.SIDES, i, offset),
                                 compare.side_order(compare.SIDES, i-1, offset)[::-1])

    def test_size_limit_uses_verified_commit(self):
        original = "e86d3d1646b7aaf283d97953665a1b63f3c74fbc"
        fast = "d2694072b2f976d27c5b8cdf08a0b708d1911dc7"
        adjusted = "d2ae640d0ae1d7c140b1f6cf0414ec3344e2884a"
        for commit, bound in ((original, 110), (fast, 100), (adjusted, 100)):
            for candidate in (bound - 1, bound, bound + 1):
                with self.subTest(commit=commit, candidate=candidate):
                    stop = []
                    limit = compare.check_text_size(commit, 100, candidate, stop)
                    self.assertEqual(limit, bound)
                    self.assertEqual(bool(stop), candidate > bound)
        with self.assertRaises(ValueError):
            compare.check_text_size(original, 0, 1, [])

    def test_explicit_propagation_preserves_original_inputs(self):
        with tempfile.TemporaryDirectory() as tmp:
            for depth, points in [(0, 0), (1, 1), (8, 16), (56, 1)]:
                source = workloads.grid(depth, points, True) if depth else workloads.throwing_fib(36).source
                path = workloads.write(Path(tmp) / "input.xr", source)
                record = {}
                other = compare.baseline_input(path, record, depth, points)
                self.assertEqual(record["explicit"]["sha256"], compare.bench.digest(other))
                self.assertEqual(path.read_bytes(), source.encode())
                name = "divisor" if depth else "fib"
                for i in range(1, (depth * points if depth else 2) + 1):
                    call = f"{name}(n - {i})"
                    source = source.replace(call, f"(try {call})")
                self.assertEqual(other.read_bytes(), source.encode())
                path.write_bytes(source.replace("n - 1)", "n - 5)", 1).encode())
                with self.assertRaises(ValueError):
                    compare.baseline_input(path, {}, depth, points)

    def test_grid_execution_preserves_build_streams(self):
        with tempfile.TemporaryDirectory() as tmp:
            root = Path(tmp)
            compilation = root / "grid.native.stdout"
            compilation.write_bytes(b"build")
            keys = []

            class Product:
                cli, work, side = root / "compiler", root, "baseline"

                def run(self, key, argv):
                    keys.append(key)
                    streams = {}
                    for channel, data in (("stdout", b"13\r\n"), ("stderr", b"")):
                        path = root / f"{key}.{channel}"
                        with path.open("xb") as stream:
                            stream.write(data)
                        streams[channel] = {"path": path}
                    return {"streams": streams}

            self.assertEqual(compare.check_grid_output(Product(), "grid", root / "grid.xr", 1, 1), 13)
            self.assertEqual(keys, ["grid.vm.run", "grid.native.run"])
            self.assertEqual(compilation.read_bytes(), b"build")

    def test_failure_path_rejects_changed_work_or_lost_errors(self):
        source = """volatile uint8_t xrl_status = xrl_f3(v0, &v1, &v2);
static uint8_t xrl_f3(int64_t p0, int64_t *xrl_success, XrlValue_5 *xrl_error) {
v1 = (int64_t)UINT64_C(1);
v2 = ((uint64_t)p0 - (uint64_t)v1) & UINT64_C(18446744073709551615);
memcpy(&v3, &v2, sizeof(v3));
volatile uint8_t xrl_status = xrl_f2(v3, &v4, &v5);
if (xrl_status == UINT8_C(0)) goto bb1;
goto bb2;
bb1: ;
return UINT8_C(0);
bb2: ;
xrl_raised = v5;
goto xrl_rung1;
xrl_rung1: ;
xrt_managed_home_clear(owner);
*xrl_error = xrl_raised;
return UINT8_C(1);
}
static uint8_t xrl_f2(int64_t p0, int64_t *xrl_success, XrlValue_5 *xrl_error) {
return UINT8_C(0);
}
"""
        record, = propagation.check_calls(source, 1, 1)
        self.assertEqual(record["failure"], ["bb2", "xrl_rung1"])
        for before, after in [
            ("xrl_f2(v3", "xrl_f3(v3"), ("UINT64_C(1)", "UINT64_C(2)"),
            ("goto bb2", "goto bb1"), ("goto xrl_rung1", "goto bb2"),
            ("xrl_raised = v5", "xrl_raised = v4"), ("*xrl_error = xrl_raised", "*xrl_error = v4"),
            ("xrt_managed_home_clear(owner);", ""), ("return UINT8_C(1)", "return UINT8_C(0)"),
        ]:
            with self.subTest(before=before), self.assertRaises(ValueError):
                propagation.check_calls(source.replace(before, after), 1, 1)

    def test_samples_require_complete_pairs(self):
        rows = [dict(round=i, offset=o, baseline=4, candidate=i + 1)
                for i in range(compare.ROUNDS) for o in compare.OFFSETS]
        result = compare.compare_case("touch", rows, compare.SIDES, [])
        self.assertEqual(result["spreadNs"]["baseline"], dict(mad=0, p95=4, peak=4))
        self.assertEqual(result["spreadNs"]["candidate"], dict(mad=3, p95=11, peak=11))
        for bad in [rows[:-1], rows + rows[:1], rows[:-1] + rows[:1],
                    rows[:-1] + [dict(rows[-1], round=-1)],
                    [dict(rows[0], round=False)] + rows[1:],
                    rows[:-1] + [dict(rows[-1], offset=-1)],
                    rows[:-1] + [dict(rows[-1], candidate=float("inf"))],
                    rows[:-1] + [dict(rows[-1], baseline=float("nan"))],
                    rows[:-1] + [dict(round=10, offset=compare.OFFSETS[-1], candidate=4)]]:
            with self.assertRaises(ValueError):
                compare.compare_case("touch", bad, compare.SIDES, [])
        with self.assertRaises(ValueError):
            compare.compare_case("touch", rows, ["baseline"], [])

    def test_clock_rejects_invalid_process_time(self):
        class Probe:
            side = "baseline"

            def run(self, *args, **kwargs):
                return {"processWallSeconds": self.seconds}

        probe = Probe()
        scale = workloads.Scale("source", 1, b"")
        with patch.object(compare, "stream", return_value=b""):
            for probe.seconds in (0, -1, float("nan"), float("inf")):
                with self.assertRaisesRegex(ValueError, "invalid elapsed time"):
                    compare.sample(probe, Path("program"), scale, "call")
            probe.seconds = 0.25
            self.assertEqual(compare.sample(probe, Path("program"), scale, "call"), 250_000_000)

    def test_stop_conditions(self):
        def issues(name, deltas):
            stop = []
            rows = [dict(round=i, offset=offset, baseline=4, candidate=4 + change)
                    for i, change in enumerate(deltas) for offset in compare.OFFSETS]
            compare.compare_case(name, rows, compare.SIDES, stop)
            return bool(stop)
        self.assertTrue(issues("fib", [0.01] * 11))
        self.assertFalse(issues("fib", [-0.1, 0.1] * 5 + [0.01]))
        self.assertFalse(issues("fib", [0.1] * 8 + [-0.1] * 3))
        self.assertTrue(issues("fib", [0.1] * 9 + [-0.1] * 2))
        self.assertTrue(issues("fibd", [1] * 11))
        self.assertTrue(issues("fibd", [0.01] * 11))
        self.assertFalse(issues("fibd", [-0.1, 0.1] * 5 + [0.01]))
        self.assertTrue(issues("throws", [1] * 11))
        self.assertFalse(issues("throws", [0.99] * 11))
        self.assertFalse(issues("touch", [2] * 11))

    def test_grid_regression(self):
        # Recovered String scopes before and after the December §9 stop.
        for counts, stopped in [([10, 17, 34, 80, 220, 692, 1024, 1420, 1880], True),
                                ([10, 17, 32, 60, 116, 228, 284, 340, 396], False)]:
            rows = [dict(depth=d, points=p, throwing=True, candidate={"clears": c})
                    for d, c in zip(workloads.DEPTHS, counts) for p in workloads.POINTS]
            stop = []
            compare.audit_grid(rows, stop)
            self.assertEqual(bool(stop), stopped)
            rows[-1]["candidate"]["clears"] += 1
            compare.audit_grid(rows, stop)
            self.assertTrue(stop)

    def test_grid_bytes(self):
        for quadratic in (True, False):
            rows = []
            for d in workloads.DEPTHS:
                for p in workloads.POINTS:
                    for throwing in (True, False):
                        count = 100000 + 500*d + 40*p*d
                        if throwing:
                            count += 4000 + 180*d + (d*d if quadratic else 0)
                        rows.append(dict(depth=d, points=p, throwing=throwing,
                                         candidate=dict(normalizedC=count, text=count//2)))
            issues = []
            detail = compare.growth(rows, issues)
            self.assertEqual(bool(issues), quadratic)
            self.assertEqual(detail["text"]["bytesPerExtraSite"][8][16], 20)

    def test_review_blocks_automatic_pass(self):
        report = dict(stop=[], review=[], failures=[], prepareOnly=True)
        self.assertEqual(compare.verdict(report), "PREPARED_NOT_MEASURED")
        report["prepareOnly"] = False
        self.assertEqual(compare.verdict(report), "PASS")
        report["review"].append("strictly increasing slopes")
        self.assertEqual(compare.verdict(report), "REVIEW")
        report["failures"].append("compiler timeout")
        self.assertEqual(compare.verdict(report), "FAILED")
        report["stop"].append("repeated owner cleanup")
        self.assertEqual(compare.verdict(report), "STOP")

    def test_review_blocking_trends(self):
        # The same first-difference alarm fires for quadratic cleanup
        # and for bounded per-layer costs approaching a constant.
        for counts, increasing in [
            ([224, 256, 464, 1104, 3520, 12736, 19536, 27760, 37664], True),
            ([224, 256, 432, 832, 1648, 3296, 4120, 4944, 5768], False),
        ]:
            rows = [dict(depth=d, points=p, throwing=throwing,
                         candidate=dict(text=100000 + (extra if throwing else 0)))
                    for d, extra in zip(workloads.DEPTHS, counts)
                    for p in workloads.POINTS for throwing in (False, True)]
            review = []
            series = compare.growth(rows, review)["text"]
            self.assertTrue(series["risingSlopes"])
            self.assertTrue(review)
            self.assertEqual(series["doublingRatio"][32] > 2, increasing)
            self.assertEqual(series["perLayer"][32], counts[5]/32)
            self.assertEqual(series["slopes"][32], (counts[5]-counts[4])/16)
            self.assertNotIn(40, series["doublingRatio"])

    def test_coverage_and_oracles(self):
        root = Path(__file__).resolve().parents[1]
        with tempfile.TemporaryDirectory() as tmp:
            rows = list(workloads.corpus(root, Path(tmp)))
            keys = {k for group, k, _ in rows if group in ("demos", "bench", "families")}
            self.assertEqual(keys, {p.relative_to(root).as_posix() for d in ["demos", "bench"]
                                    for p in (root / d).rglob("*.xr")})
            self.assertTrue(all(p.is_file() for _, _, p in rows))
        self.assertEqual(workloads.throwing_fib(36).output, workloads.fib(36, False).output)
        self.assertEqual(workloads.throwing_fib(36).units, workloads.fib(36, False).units)
        self.assertEqual(workloads.fib(36, False).units, 48315633)
        self.assertEqual(workloads.fib(36, True).output, b"843474801\n")
        for d in workloads.DEPTHS:
            for p in workloads.POINTS:
                program = workloads.grid(d, p, True)
                self.assertEqual(program.count("1000 / "), d*p)
                self.assertEqual(program.count("len(owner"), d)


if __name__ == "__main__":
    unittest.main()
