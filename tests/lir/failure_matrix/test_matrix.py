"""Fast invariants for the driver. The actual runtime matrix is a separate gate."""
import contextlib
import io
import json
from pathlib import Path
from tempfile import TemporaryDirectory
from types import SimpleNamespace
import unittest

import programs
import run


class MatrixTests(unittest.TestCase):
    def test_dimensions_and_oracles(self):
        self.assertEqual(len(programs.FAULTS), 9)
        self.assertEqual(len(programs.SITES), 7)
        self.assertEqual(len(programs.OWNERS), 7)
        selected = []
        with TemporaryDirectory() as directory:
            path = Path(directory) / "case.xr"
            for site in programs.SITES:
                for owner in programs.OWNERS:
                    for family, faults in programs.FAMILIES.items():
                        code = programs.program(site, owner, family)
                        path.write_bytes(code.encode())
                        self.assertIn(programs.RESOURCE[owner].create, code)
                        self.assertIn(programs.RESOURCE[owner].read, code)
                        self.assertEqual(site == "native_vm", "parallel.map(" in code)
                        self.assertEqual(site == "task", "Task.yieldNow()" in code)
                        self.assertEqual(programs.native_source(site, family), "os.uptime()" in code)
                        for fault in faults:
                            cell = programs.Cell(fault, site, owner)
                            selected.append(cell)
                            successful = run.oracle(cell, "control", path)
                            self.assertEqual(successful[0], 0)
                            self.assertIn(b"alive 3\n", successful[1])
                            primary = run.oracle(cell, "primary", path)
                            if fault in programs.PHYSICAL:
                                self.assertNotIn(b"inner", primary[1])
                                self.assertNotIn(b"outer", primary[1])
                                self.assertEqual(primary, run.oracle(cell, "embedded", path))
                            else:
                                self.assertIn(b"inner\nouter\n", primary[1])
                            double = run.oracle(cell, "companion" if fault in programs.PHYSICAL else "double", path)
                            self.assertEqual(double[0], 70)
                            self.assertTrue(double[1].endswith(b"inner\n"))
                            self.assertNotIn(b"caught", double[1])
                            self.assertNotIn(b"outer", double[1])
        self.assertCountEqual(selected, programs.cells())
        self.assertEqual(len({cell.key for cell in selected}), 441)

    def test_missing_evidence_is_never_green(self):
        first, second, third, *_ = programs.cells()
        products = {
            first.key: dict(products="MATCH", billingObserved=True, checks=run.CHECKS),
            second.key: dict(products="FAILED", billingObserved=True, checks=run.CHECKS),
            third.key: dict(products="MATCH", billingObserved=False, checks=run.CHECKS),
        }
        with TemporaryDirectory() as directory, contextlib.redirect_stdout(io.StringIO()):
            args = SimpleNamespace(work=Path(directory), evidence=dict(enabled=[]))
            rows = run.report(args, products)
            self.assertEqual(len(rows), 441)
            self.assertNotIn("PASS", {r["state"] for r in rows})
            args.evidence["enabled"] = run.CHECKS
            rows = run.report(args, products)
            self.assertEqual(rows[0]["state"], "PASS")
            self.assertEqual(rows[1]["state"], "FAILED")
            self.assertEqual(rows[2]["state"], "INCOMPLETE")
            self.assertEqual(rows[3]["products"], "UNRUN")
            report = json.loads((args.work / "matrix.json").read_text(encoding="ascii"))
            self.assertEqual(report["products"]["UNRUN"], 438)
            self.assertEqual(report["states"]["PASS"], 1)

    def test_build_evidence_requires_matching_guest(self):
        with TemporaryDirectory() as directory:
            build = Path(directory).resolve()
            private = build / "tests/lir/failure_matrix/private"
            private.mkdir(parents=True)
            cli = private.parent / "xray_task362"
            compiler = build / "cc"
            (build / "CMakeCache.txt").write_text(
                f"CMAKE_HOME_DIRECTORY:INTERNAL={build}\nCMAKE_C_COMPILER:FILEPATH={compiler}\n"
                "ENABLE_ASAN:BOOL=ON\nENABLE_UBSAN:BOOL=ON\nXR_XIR_PARANOID:BOOL=ON\n", encoding="utf-8")
            names = (f"#define XRT_NATIVE_BUILD_EXECUTABLE {json.dumps(str(cli))}\n"
                     f"#define XRT_NATIVE_BUILD_COMPILER {json.dumps(str(compiler))}\n"
                     "#define XRT_NATIVE_LIBRARY_COUNT 2\ntask362_observer\n"
                     "#define XRT_NATIVE_ASAN 1\n#define XRT_NATIVE_UBSAN 1\n")
            header = private / "xray_native_link_paths.h"
            header.write_text(names, encoding="utf-8")
            evidence = run.build_evidence(build, cli, build)
            self.assertTrue({"ASan", "UBSan", "paranoid"}.issubset(evidence["enabled"]))
            with self.assertRaises(ValueError):
                run.build_evidence(build, build / "xray", build)
            header.write_text(names.replace("XRT_NATIVE_UBSAN 1", "XRT_NATIVE_UBSAN 0"), encoding="utf-8")
            with self.assertRaises(ValueError):
                run.build_evidence(build, cli, build)
            self.assertFalse(run.build_evidence(None, cli, build)["enabled"])

    def test_refund_and_sanitizer_witnesses(self):
        self.assertTrue(run.refunded("3 3 0 0"))
        for invalid in ("", "0 0 0 0", "3 2 0 0", "1 0 8 2856", "2 2 1 0", "1 1 0 1", "malformed"):
            self.assertFalse(run.refunded(invalid))
        clean = ["ASan", "UBSan", "paranoid", "LSan=0"]
        self.assertCountEqual(run.observed_checks([clean] * 4), run.CHECKS)
        self.assertFalse(run.observed_checks([clean] * 3))
        self.assertNotIn("LSan", run.observed_checks([clean] * 3 + [["ASan", "UBSan", "paranoid", "LSan=1"]]))


if __name__ == "__main__":
    unittest.main()
