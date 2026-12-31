"""Fast invariants for the driver. The actual runtime matrix is a separate gate."""
import contextlib
import io
import json
from pathlib import Path
from tempfile import TemporaryDirectory
from types import SimpleNamespace
import unittest
from unittest.mock import patch

import check_ci
import programs
import run


class MatrixTests(unittest.TestCase):
    def test_dimensions_and_oracles(self):
        self.assertEqual(len(programs.FAULTS), 10)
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
                        self.assertIn(programs.resource_for(site, owner).create, code)
                        self.assertIn(programs.resource_for(site, owner).read, code)
                        if site == "host_callback":
                            self.assertNotIn("await ", code)
                            if owner == "task":
                                self.assertIn("handle.poll()", code)
                                self.assertIn("inspect(resource)", code)
                            if owner == "channel":
                                self.assertIn("tx.trySend(", code)
                                self.assertIn("resource.tryRecv()", code)
                        self.assertEqual(site == "native_vm", "parallel.map(" in code)
                        self.assertEqual(site == "task", "Task.yieldNow()" in code)
                        if family == "cancel":
                            self.assertEqual(programs.native_source(site, family), "time.sleep(1)" in code)
                            self.assertEqual(not programs.native_source(site, family), "job.cancel()" in code)
                        else:
                            self.assertEqual(programs.native_source(site, family), "os.uptime()" in code)
                        self.assertNotIn("catch panic", code)
                        self.assertEqual(family == "error", 'print("caught")' in code)
                        for fault in faults:
                            cell = programs.Cell(fault, site, owner)
                            selected.append(cell)
                            successful = run.oracle(cell, "control", path)
                            self.assertEqual(successful[0], 0)
                            self.assertIn(b"alive 3\n", successful[1])
                            primary = run.oracle(cell, "primary", path)
                            self.assertEqual(primary, run.oracle(cell, "embedded", path))
                            self.assertTrue(primary[1].startswith(b"entered\n"))
                            double = run.oracle(cell, "double", path)
                            if fault in run.RETURNING:
                                self.assertIn(b"inner\nouter\n", primary[1])
                                if fault == "error":
                                    self.assertEqual(primary[0], 0)
                                    self.assertIn(b"caught\n", primary[1])
                                    self.assertEqual(double[0], 1)
                                    self.assertTrue(double[1].endswith(b"retire\n"))
                                    self.assertTrue(double[2].endswith(b"[Replaced Error] Failure.Bad\n"))
                                else:
                                    self.assertEqual(primary[0], 1)
                                    self.assertEqual(double[0], 70)
                                    self.assertTrue(double[1].endswith(b"inner\n"))
                                    self.assertTrue(double[2].endswith(b"[Prior Cancellation]\n"))
                            else:
                                self.assertEqual(primary[0], 74 if fault == "host_output" else 1)
                                if fault == "bounds":
                                    self.assertEqual(primary[2],
                                                     b"[Uncaught Panic] E0430: array index out of range: 2 (length 2)\n")
                                self.assertNotIn(b"inner", primary[1])
                                self.assertEqual(double, primary)
                            self.assertNotIn(b"caught", double[1])
                            self.assertNotIn(b"outer", double[1])
        self.assertCountEqual(selected, programs.cells())
        self.assertEqual(len({cell.key for cell in selected}), 490)

    def test_compile_and_execute_the_same_boundary(self):
        with TemporaryDirectory() as directory:
            root = Path(directory)
            args = SimpleNamespace(work=root, root=root, cli=root / "xray", policy={})
            for site in programs.SITES:
                with self.subTest(site=site), patch.object(run, "execute") as build, patch.object(run, "compare") as probe:
                    build.return_value.ok = True
                    probe.return_value = dict(issues=[], billing={}, checks={})
                    run.group(args, (site, "task", "physical"))
                    images = {}
                    for call in build.call_args_list:
                        _, _, command, env = call.args
                        output = command[-1]
                        self.assertNotIn(output, images)
                        images[output] = ("XR_MATRIX_CALLBACK" in env, "XR_MATRIX_EMBED" in env)
                    self.assertEqual(len(images), 1 if site == "host_callback" else 2)
                    self.assertEqual(probe.call_count, 10)
                    for call in probe.call_args_list:
                        _, image, _, _, _, mode = call.args
                        self.assertEqual(images[image], (site == "host_callback",
                                                         site != "host_callback" and mode == "embedded"))

    def test_host_fatal_must_suppress_return_and_teardown(self):
        with TemporaryDirectory() as directory:
            root = Path(directory)
            source = root / "callback.xr"
            source.write_bytes(programs.program("host_callback", "string", "panic").encode())
            cell = programs.Cell("division", "host_callback", "string")
            status, stdout, stderr = run.oracle(cell, "embedded", source)

            def child(where, key, command, selectors):
                self.assertEqual(selectors["XR_MATRIX_EMBED"], "1")
                self.assertEqual(selectors["XR_MATRIX_CALLBACK"], "1")
                path = where / key
                path.mkdir()
                (path / "matrix.callback").write_text("entered", encoding="ascii")
                # Even an empty teardown stamp is evidence that atexit ran.
                (path / "matrix.checks").touch()
                (path / "matrix.return").write_text("2", encoding="ascii")
                (path / "matrix.status").write_text("2", encoding="ascii")
                return SimpleNamespace(returncode=status, stdout=stdout, stderr=stderr, timed_out=False)

            with patch.object(run, "execute", side_effect=child):
                probe = run.compare("cli", "guest", source, {"XRAY_STDLIB_PATH": str(run.ROOT / "stdlib")},
                                    cell, "embedded")
            self.assertCountEqual(probe["issues"], [backend + violation for backend in ("vm", "native")
                                                    for violation in (" callback returned unexpected status",
                                                                      " embedded status mismatch",
                                                                      " fatal execution returned to host teardown")])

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
            self.assertEqual(len(rows), 490)
            self.assertNotIn("PASS", {r["state"] for r in rows})
            args.evidence["enabled"] = run.CHECKS
            rows = run.report(args, products)
            self.assertEqual(rows[0]["state"], "PASS")
            self.assertEqual(rows[1]["state"], "FAILED")
            self.assertEqual(rows[2]["state"], "INCOMPLETE")
            self.assertEqual(rows[3]["products"], "UNRUN")
            report = json.loads((args.work / "matrix.json").read_text(encoding="ascii"))
            self.assertEqual(report["products"]["UNRUN"], 487)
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
            names = (f"#define XRT_NATIVE_BUILD_DIRECTORY {json.dumps(str(cli.parent))}\n"
                     f"#define XRT_NATIVE_BUILD_COMPILER {json.dumps(str(compiler))}\n"
                     "#define XRT_NATIVE_LIBRARY_COUNT 2\ntask362_observer\n"
                     "#define XRT_NATIVE_ASAN 1\n#define XRT_NATIVE_UBSAN 1\n")
            header = private / "xray_native_link_paths.h"
            header.write_text(names, encoding="utf-8")
            evidence = run.build_evidence(build, cli, build)
            self.assertTrue({"ASan", "UBSan", "paranoid"}.issubset(evidence["enabled"]))
            for host in ("linux", "darwin", "win32"):
                with patch.object(run.sys, "platform", host):
                    evidence = run.build_evidence(build, cli, build)
                    self.assertEqual("LSan" in evidence["enabled"], host != "win32")
            with self.assertRaises(ValueError):
                run.build_evidence(build, build / "xray", build)
            header.write_text(names.replace("XRT_NATIVE_UBSAN 1", "XRT_NATIVE_UBSAN 0"), encoding="utf-8")
            with self.assertRaises(ValueError):
                run.build_evidence(build, cli, build)
            self.assertFalse(run.build_evidence(None, cli, build)["enabled"])

    def test_host_verdict_requires_every_witness(self):
        rows = [dict(key=c.key, products="MATCH", state="PASS", checks=list(run.CHECKS),
                     billingObserved=True, missing=[]) for c in programs.cells()]
        for host in ("linux", "darwin"):
            check_ci.verify(rows, host)
        with self.assertRaises(ValueError):
            check_ci.verify(rows, "win32")
        for row in rows:
            row["state"] = "INCOMPLETE"
            row["missing"] = ["LSan"]
            row["checks"].remove("LSan")
        check_ci.verify(rows, "win32")
        for host in ("linux", "darwin"):
            with self.assertRaises(ValueError):
                check_ci.verify(rows, host)
        for invalid in (rows[:-1], rows[1:] + [rows[1]]):
            with self.assertRaises(ValueError):
                check_ci.verify(invalid, "win32")
        for change in (dict(products="FAILED"), dict(billingObserved=False), dict(checks=["ASan"]),
                       dict(missing=["LSan", "UBSan"]), dict(state="FAILED")):
            with self.assertRaises(ValueError):
                check_ci.verify([*rows[:-1], {**rows[-1], **change}], "win32")

    def test_sanitizer_environment(self):
        self.assertEqual(run.sanitizer_policy([]), {})
        self.assertEqual(run.sanitizer_policy(run.CHECKS), run.POLICY)
        options = run.sanitizer_policy(["ASan", "UBSan", "paranoid"])
        self.assertEqual(options, dict(ASAN_OPTIONS="abort_on_error=1",
                                       UBSAN_OPTIONS="halt_on_error=1:print_stacktrace=1"))

    def test_refund_and_sanitizer_witnesses(self):
        self.assertTrue(run.refunded("3 3 0 0"))
        for invalid in ("", "0 0 0 0", "3 2 0 0", "1 0 8 2856", "2 2 1 0", "1 1 0 1", "malformed"):
            self.assertFalse(run.refunded(invalid))
        clean = ["ASan", "UBSan", "paranoid", "LSan=0"]
        self.assertCountEqual(run.observed_checks([clean] * 4), run.CHECKS)
        self.assertFalse(run.observed_checks([clean] * 3))
        self.assertCountEqual(run.observed_checks([clean] * 2, returning=False), run.CHECKS)
        self.assertFalse(run.observed_checks([clean], returning=False))
        self.assertNotIn("LSan", run.observed_checks([clean] * 3 + [["ASan", "UBSan", "paranoid", "LSan=1"]]))


if __name__ == "__main__":
    unittest.main()
