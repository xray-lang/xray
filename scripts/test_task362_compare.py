"""Deterministic checks for the manual Task362 measurement driver."""
from pathlib import Path
import tempfile
import unittest

import task362_compare as compare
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

    def test_stop_conditions(self):
        def issues(name, deltas):
            stop = []
            rows = [dict(round=i, offset=offset, baseline=4, candidate=4 + change)
                    for i, change in enumerate(deltas) for offset in compare.OFFSETS]
            compare.compare_case(name, rows, compare.SIDES, stop)
            return bool(stop)
        self.assertTrue(issues("fib", [0.01] * 11))
        self.assertFalse(issues("fib", [-0.1, 0.1] * 5 + [0.01]))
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
