"""Regression tests for a smoke gate that must never hide a product failure."""
import hashlib
import json
import os
import sys
import tempfile
import time
import unittest
import xml.etree.ElementTree as ET
from pathlib import Path
from unittest.mock import patch

import run_smoke as smoke
import report_lir_refusals as audit
import server_session
import suite_catalog
from test_crypto_catalog import CryptoCatalogTests
from xray_crypto_suite import SOURCE as CRYPTO_SOURCE
from test_trace_oracle import ChannelOracleTests, TraceOracleTests
from copy import deepcopy


def result(code=0, stdout=b"1\n", stderr=b"", timed_out=False):
    return smoke.proc.ProcResult(("xray",), code, stdout, stderr, timed_out)


class VerdictTests(unittest.TestCase):
    def setUp(self):
        self.case = {"id": "example", "path": "example.xr", "mode": "run",
                     "expect": "pass", "exit_code": 0, "stdout": "one.txt"}

    def verdict(self, actual, diagnostic="", stage="run"):
        return smoke.classify(self.case, actual, diagnostic, b"1\n", stage)[0]

    def gap(self):
        self.case.update(expect="gap", exit_code=1,
                         gap={"feature": "F04", "first_diagnostic": "unsupported"})

    def test_summary_uses_the_fixed_metrics_denominators(self):
        metrics = dict(original_total=59, original_pass=58, original_paired_pass=57,
                       original_bytes_equal=56, original_failed_demo_repaired=19,
                       original_failed_demo_total=20)
        self.assertTrue(smoke.summary([], metrics).endswith(
            " original 58/59 paired 57/59 run-bytes-equal 56/59 original-failed-demos-repaired 19/20"))

    def test_pass_requires_exact_output_and_empty_stderr(self):
        self.assertEqual(self.verdict(result()), "pass")
        self.assertEqual(self.verdict(result(stdout=b"2\n")), "fail")
        self.assertEqual(self.verdict(result(stderr=b"warning\n")), "fail")

    def test_subset_execution_reports_its_actual_log_directory(self):
        with tempfile.TemporaryDirectory() as directory:
            root = Path(directory)
            (root / "one.txt").write_bytes(b"1\n")
            (root / "example.xr").write_text("print(1)\n", encoding="utf-8")
            source = smoke.Source("example.xr", "demos", "run")
            for mode in ("run", "build-run"):
                with self.subTest(mode=mode):
                    logs = root / mode
                    logs.mkdir()
                    work = logs / "work"
                    work.mkdir()
                    with patch.object(smoke.proc, "run", return_value=result()):
                        row = smoke.execute(dict(self.case, mode=mode), source,
                                            Path("xray"), root, work, logs, 30)
                    self.assertEqual(row["log_directory"], str(logs))
                    self.assertEqual(row["source_sha256"], hashlib.sha256((root / source.path).read_bytes()).hexdigest())
                    self.assertTrue((logs / ("run.stdout" if mode == "run" else "build.stdout")).is_file())

    def test_single_worker_byte_check_keeps_the_default_run(self):
        with tempfile.TemporaryDirectory() as directory:
            root = Path(directory)
            (root / "one.txt").write_bytes(b"1\n")
            source = smoke.Source("demos/05-concurrency/channels.xr", "demos", "run")
            (root / source.path).parent.mkdir(parents=True)
            (root / source.path).write_bytes(b"print(1)\n")
            with patch.dict(smoke.os.environ, {"XRAY_WORKERS": "8"}):
                with patch.object(smoke.proc, "run", side_effect=[result(), result(stdout=b"2\n")]) as run:
                    row = smoke.execute(self.case, source, root / "xray", root, root, root, 30)
            self.assertEqual([call.kwargs["env"]["XRAY_WORKERS"] for call in run.call_args_list], ["8", "1"])
            self.assertEqual(row["status"], "pass")
            self.assertEqual(row["byte_receipt"]["status"], "fail")
            self.assertEqual((root / "run.stdout").read_bytes(), b"1\n")
            self.assertEqual((root / "single-worker.stdout").read_bytes(), b"2\n")

    def test_gap_success_requires_promotion_even_without_an_oracle(self):
        self.gap()
        self.assertEqual(self.verdict(result(stdout=b"new output\n")), "fail")

    def test_gap_requires_the_same_rejection(self):
        self.gap()
        self.assertEqual(self.verdict(result(1, b"", b"unsupported\n"), "unsupported"), "gap")
        self.assertEqual(self.verdict(result(1, b"", b"different\n"), "different"), "fail")
        self.assertEqual(self.verdict(result(1, b"leaked\n"), "unsupported"), "fail")

    def test_timeout_crash_and_missing_binary_are_not_feature_gaps(self):
        self.gap()
        for actual in (result(1, b"", timed_out=True), result(-11, b""),
                       result(3221225477, b""), result(127, b"")):
            with self.subTest(actual=actual):
                self.assertEqual(self.verdict(actual, "unsupported"), "fail")

    def test_native_gap_cannot_hide_a_runtime_failure(self):
        self.gap()
        self.case["mode"] = "build-run"
        actual = result(1, b"", b"unsupported\n")
        self.assertEqual(self.verdict(actual, "unsupported", "build"), "gap")
        self.assertEqual(self.verdict(actual, "unsupported", "run"), "fail")

    def test_ordinary_outputs_and_known_refusals_require_both_real_engines(self):
        native = dict(self.case,id="native:example",mode="build-run")
        with tempfile.TemporaryDirectory() as directory:
            rows = []
            for i,case in enumerate((self.case,native)):
                logs = Path(directory)/str(i)
                logs.mkdir()
                (logs/"run.stdout").write_bytes(f"{i}\n".encode())
                rows.append({"id":case["id"],"status":"pass","executed":True,"log_directory":str(logs)})
            self.assertEqual(len(smoke.verify_pairs([self.case,native],rows)),2)
        for row,diagnostic in zip(rows,("unsupported","different")):
            row.update(status="gap",exit_code=1,first_diagnostic=diagnostic)
        self.assertEqual(len(smoke.verify_pairs([self.case,native],rows)),2)
        for row in rows:
            row.update(status="gap",first_diagnostic="unsupported")
        self.assertEqual(smoke.verify_pairs([self.case,native],rows),[])
        rows[1]["executed"] = False
        self.assertEqual(len(smoke.verify_pairs([self.case,native],rows)),2)


class LoweringGapTests(unittest.TestCase):
    def setUp(self):
        tmp = tempfile.TemporaryDirectory()
        self.addCleanup(tmp.cleanup)
        self.work = Path(tmp.name)
        self.root = Path(__file__).resolve().parents[2]
        self.binary = self.work / "xray"
        self.path = "demos/06-networking/http_server.xr"
        self.source = self.root / self.path
        self.spec = smoke.discover(self.root)[self.path]
        # No example is refused now, so the runner is tested with a refusal of its own.
        fixture = {"diagnostic": ":994:21: go worker argument type is not supported by LIR lowering yet",
                   "entry": self.path, "origin": "http/http.xr"}
        gap = {"feature": "F02", "first_diagnostic": "stdlib/http/http.xr" + fixture["diagnostic"]}
        common = {"path": self.path, "expect": "gap", "exit_code": 1,
                  "stdout": "tests/smoke/expected/empty.txt", "gap": gap}
        self.cases = [dict(common, id=self.path, mode="check"),
                      dict(common, id="native:" + self.path, mode="build-run")]
        for module in (smoke.lir_refusal, audit):
            replaced = patch.object(module, "additional_refusals", return_value={"smoke/" + self.path: fixture})
            replaced.start()
            self.addCleanup(replaced.stop)
        origin, _, detail = self.cases[0]["gap"]["first_diagnostic"].partition(":")
        self.ordinary = f"{self.root / origin}:{detail}\n".encode()
        self.configure("ON")
        self.abort = smoke.lir_refusal.lowering_exit(self.binary)

        def line(file, text):
            lines = (self.root / "src/lir" / file).read_text(encoding="utf-8").splitlines()
            return next(i for i, value in enumerate(lines, 1) if text in value)

        site = line("xlir_lower.c", 'lower_unsupported(c, "go worker argument type")')
        fatal = line("xlir_source.c", 'XR_CHECK(false, "lowering must implement every accepted program")')
        self.error = (b"compiler defect: Checked program rejected by LIR\nprogram: " +
                      str(self.source).encode() + b"\n" + self.ordinary +
                      b"function: main (2), block: 1, instruction: 0\n" +
                      f"site: xlir_lower.c:{site}\n[FATAL] xlir_source.c:{fatal}: ".encode() +
                      b"Check failed: lowering must implement every accepted program\n")

    def configure(self, value):
        (self.work / "CMakeCache.txt").write_text(
            "CMAKE_PROJECT_NAME:STATIC=Xray\nCMAKE_GENERATOR:INTERNAL=Ninja\n"
            f"XR_XIR_PARANOID:BOOL={value}\n", encoding="utf-8")

    def execute(self, case, actual, *, product=False):
        logs = Path(tempfile.mkdtemp(dir=self.work))
        work = logs / "work"
        work.mkdir()
        if product:
            (work / ("program.exe" if smoke.os.name == "nt" else "program")).touch()
        with patch.object(smoke.proc, "run", return_value=actual) as run:
            row = smoke.execute(case, self.spec, self.binary, self.root, work, logs, 30)
        run.assert_called_once()
        stage = "build" if case["mode"] == "build-run" else "run"
        self.assertEqual(run.call_args.args[0][:3], [self.binary, stage, self.source])
        self.assertTrue(row["executed"])
        self.assertEqual(row["exit_code"], actual.returncode)
        self.assertEqual((logs / (stage + ".stderr")).read_bytes(), actual.stderr)
        self.assertEqual(row["commands"][0]["stderr_sha256"], hashlib.sha256(actual.stderr).hexdigest())
        return row

    def test_gap_keeps_both_raw_results_and_one_auditable_report(self):
        for mode, actual in (("ON", result(self.abort, b"", self.error)), ("OFF", result(1, b"", self.ordinary))):
            with self.subTest(paranoid=mode):
                self.configure(mode)
                rows = [self.execute(case, actual) for case in self.cases]
                self.assertEqual([row["status"] for row in rows], ["gap", "gap"])
                self.assertFalse(smoke.verify_pairs(self.cases, rows))
                reports = []
                self.assertFalse(smoke.report_refusals(self.cases, rows, reports.append))
                if mode == "OFF":
                    self.assertFalse(reports)
                    continue
                self.assertEqual(len(reports), 1)
                case = ET.Element("testcase", name="smoke")
                ET.SubElement(case, "system-out").text = "before\n" + reports[0] + "\nafter\n"
                registry = {"tests": [{"name": "smoke", "command": ["--root", str(self.root)]}]}
                expected = audit.expected_reports(registry, {"smoke"})
                audit.validate(list(audit.read_reports([case, ET.Element("testcase", name="silent")])), expected)

    def test_refusal_cannot_hide_other_exits_output_or_a_published_executable(self):
        actual = result(self.abort, b"", self.error)
        for bad in (result(1, b"", self.ordinary), result(-11, b"", self.error),
                    result(self.abort, b"", self.error, timed_out=True), result(self.abort, b"x", self.error),
                    result(self.abort, b"", self.error + b"extra\n"),
                    result(self.abort, b"", self.error.replace(b"program: ", b"program: other")),
                    result(self.abort, b"", self.error.replace(b":994:21:", b":994:22:")),
                    result(self.abort, b"", self.error.replace(b"site: xlir_lower", b"site: xlir_missing")),
                    result(self.abort, b"", self.error.replace(b"Check failed", b"other"))):
            self.assertEqual(self.execute(self.cases[0], bad)["status"], "fail")
        self.assertEqual(self.execute(self.cases[1], actual, product=True)["status"], "fail")
        self.configure("OFF")
        self.assertEqual(self.execute(self.cases[0], actual)["status"], "fail")
        self.assertEqual(self.execute(self.cases[0], result(1, b"", self.ordinary + b"extra\n"))["status"], "fail")

    def test_valid_but_different_sites_or_contexts_cannot_form_a_pair(self):
        rows = [self.execute(self.cases[0], result(self.abort, b"", self.error)),
                self.execute(self.cases[1], result(self.abort, b"", self.error.replace(b"main (2)", b"main (3)")))]
        self.assertFalse(smoke.verify_pairs(self.cases, rows))
        reports = []
        self.assertEqual(len(smoke.report_refusals(self.cases, rows, reports.append)), 2)
        self.assertEqual([row["status"] for row in rows], ["fail", "fail"])
        self.assertFalse(reports)


# TCPServer, since HTTPServer looks up the name of its address when it binds, and
# that can take seconds on a machine without a resolver for it.
SERVER = """
import http.server, socketserver, sys
class Handler(http.server.BaseHTTPRequestHandler):
    def do_GET(self):
        body = b"moved" if self.path == "/old" else b"hello"
        self.send_response(302 if self.path == "/old" else 200)
        self.send_header("Location", "/new")
        self.send_header("Content-Length", str(len(body)))
        self.end_headers()
        self.wfile.write(body)
    def log_message(self, *args): pass
print("listening on 3000".replace("3000", sys.argv[1]), flush=True)
server = socketserver.TCPServer(("127.0.0.1", int(sys.argv[1])), Handler)
for _ in range(int(sys.argv[2])): server.handle_request()
"""


class ServerSessionTests(unittest.TestCase):
    def setUp(self):
        self.root = Path(__file__).resolve().parents[2]
        self.requests = [{"method": "GET", "path": "/", "status": 200, "reply": "hello"},
                         {"method": "GET", "path": "/old", "status": 302, "reply": "moved",
                          "headers": {"Location": "/new"}}]

    def run_session(self, requests, connections=1000, script=SERVER, timeout=20):
        port = server_session.free_port()
        argv = [sys.executable, "-c", script, port, connections]
        return server_session.run({"port": 3000, "requests": requests}, port, argv,
                                  cwd=self.root, env=dict(smoke.os.environ), timeout=timeout)

    def test_every_reply_matches_and_the_port_is_the_written_one(self):
        actual = self.run_session(self.requests)
        self.assertEqual((actual.returncode, actual.stdout), (0, b"listening on 3000\n"))

    def test_a_different_reply_fails_and_names_the_request(self):
        for field, value in (("status", 201), ("reply", "other"), ("headers", {"Location": "/"})):
            with self.subTest(field=field):
                actual = self.run_session([self.requests[0], dict(self.requests[1], **{field: value})])
                self.assertEqual(actual.returncode, 1)
                self.assertTrue(actual.stderr.startswith(b"GET /old: expected "), actual.stderr)

    def test_a_server_that_ends_fails(self):
        for connections in (0, 2):
            with self.subTest(connections=connections):
                self.assertNotEqual(self.run_session(self.requests, connections).returncode, 0)

    @unittest.skipUnless(sys.platform == "darwin", "only macOS refuses to signal an ended process")
    def test_a_server_may_end_right_before_it_is_stopped(self):
        def look(server):
            """Say that the server runs, but return only once it has ended and nobody has reaped it."""
            limit = time.monotonic() + 10
            while time.monotonic() < limit:
                try:
                    os.killpg(server.pid, 0)
                except PermissionError:
                    return None
                time.sleep(0.01)
            self.fail("the server did not end")

        with patch.object(server_session, "_talk", return_value="no reply"), \
                patch.object(server_session.subprocess.Popen, "poll", look):
            actual = self.run_session(self.requests, script="print('bye')")
        self.assertEqual((actual.returncode, actual.stdout, actual.stderr), (1, b"bye\n", b"no reply\n"))

    def test_an_instrumented_build_stretches_the_limit(self):
        slow = "import time; time.sleep(1)\n" + SERVER
        for scale, code in (("1", 1), ("100", 0)):
            with self.subTest(scale=scale), patch.dict(smoke.os.environ, XRAY_TEST_TIMEOUT_SCALE=scale):
                actual = self.run_session(self.requests, script=slow, timeout=0.5)
                self.assertEqual(actual.returncode, code, actual.stderr)

    def test_a_session_requires_its_whole_shape(self):
        example = {"id": "server", "session": "session.json"}
        with tempfile.TemporaryDirectory() as directory:
            path = Path(directory) / "session.json"
            for bad in ({"port": 3000, "requests": []}, {"port": "3000", "requests": self.requests},
                        {"port": 3000, "requests": [{"method": "GET", "path": "/", "status": 200}]},
                        {"port": 3000, "requests": [dict(self.requests[0], retries=2)]}):
                path.write_text(json.dumps(bad), encoding="utf-8")
                with self.subTest(bad=bad), self.assertRaises(ValueError):
                    server_session.load(example, Path(directory))
        with self.assertRaises(ValueError):
            server_session.on_port({"port": 3000}, "server.listen(80)", 4000)


class CryptoAcceptanceTests(unittest.TestCase):
    def setUp(self):
        self.root = Path(__file__).resolve().parents[2]
        self.manifest = self.root / "tests/smoke/cases.json"
        self.sources = smoke.discover(self.root)
        self.cases = [case for case in smoke.load_cases(self.manifest, self.root, self.sources)
                      if case["path"] == CRYPTO_SOURCE]
        self.assertEqual(len(self.cases), 2)
        self.assertTrue(all(case["expect"] == "pass" for case in self.cases))
        self.temp = tempfile.TemporaryDirectory()
        self.addCleanup(self.temp.cleanup)
        self.directory = Path(self.temp.name)

    def test_crypto_catalog_runs_only_after_original_demo(self):
        binary = self.directory / "xray"
        for case in self.cases:
            expected = (self.root / case["stdout"]).read_bytes()
            for demo_ok, suite_ok in ((False, True), (True, False), (True, True)):
                with self.subTest(mode=case["mode"], demo_ok=demo_ok, suite_ok=suite_ok):
                    work = Path(tempfile.mkdtemp(dir=self.directory))
                    logs = work / "logs"
                    logs.mkdir()

                    def invoke(argv, **kwargs):
                        if argv[:2] == [binary, "build"]:
                            self.assertEqual(argv[2], self.root / CRYPTO_SOURCE)
                            Path(argv[-1]).touch()
                            return result(stdout=b"")
                        return result(stdout=expected if demo_ok else b"unexpected")

                    commands = smoke.CryptoCommands()
                    suite_result = {"status": "pass"}
                    error = None if suite_ok else ValueError("missing Crypto catalog")
                    with (patch.object(smoke.proc, "run", side_effect=invoke),
                          patch.object(commands, "execute", return_value=suite_result, side_effect=error) as suite):
                        row = smoke.execute(case, self.sources[CRYPTO_SOURCE], binary, self.root,
                                            work, logs, 30, crypto_suites=commands)
                    self.assertEqual(suite.call_count, int(demo_ok))
                    self.assertEqual(row["status"], "pass" if demo_ok and suite_ok else "fail")
                    if demo_ok and not suite_ok:
                        self.assertIn("missing Crypto catalog", row["reason"])

    def test_manifest_requires_sealed_crypto_catalog(self):
        manifest = json.loads(self.manifest.read_text(encoding="utf-8"))
        for case in manifest["cases"]:
            if case["path"] == CRYPTO_SOURCE:
                del case["crypto_suite"]
        path = self.directory / "cases.json"
        path.write_text(json.dumps(manifest), encoding="utf-8")
        with self.assertRaisesRegex(ValueError, "crypto demo also requires"):
            smoke.load_cases(path, self.root, self.sources)


class InventoryTests(unittest.TestCase):
    def setUp(self):
        self.temp = tempfile.TemporaryDirectory()
        self.addCleanup(self.temp.cleanup)
        self.root = Path(self.temp.name)
        (self.root / "one.txt").write_bytes(b"1\n")
        self.source = smoke.Source("demos/hello.xr", "demos", "run")
        self.sources = {self.source.path: self.source}
        self.case = {"id": "hello", "path": self.source.path, "mode": "run",
                     "expect": "pass", "exit_code": 0, "stdout": "one.txt"}
        self.native = dict(self.case, id="native-hello", mode="build-run")

    def load(self, cases, sources=None):
        path = self.root / "cases.json"
        path.write_text(json.dumps({"schema": 1, "cases": cases}), encoding="utf-8")
        return smoke.load_cases(path, self.root, self.sources if sources is None else sources)

    def test_every_vm_pass_requires_native_companion(self):
        self.assertEqual(len(self.load([self.case, self.native])), 2)
        with self.assertRaisesRegex(ValueError, "native companions differ"):
            self.load([self.case])

    def test_every_gap_requires_the_same_native_refusal(self):
        for case in (self.case,self.native):
            case.update(expect="gap",exit_code=1,
                        gap={"feature":"Task339 M2","first_diagnostic":"unsupported"})
        self.assertEqual(len(self.load([self.case,self.native])),2)
        with self.assertRaisesRegex(ValueError,"native companions differ"):
            self.load([self.case])
        self.native["gap"]["first_diagnostic"] = "different"
        with self.assertRaisesRegex(ValueError,"same verdict and first diagnostic"):
            self.load([self.case,self.native])

    def test_removing_cases_or_duplicating_ids_is_rejected(self):
        with self.assertRaisesRegex(ValueError, "unregistered sources"):
            self.load([])
        with self.assertRaisesRegex(ValueError, "duplicate case id"):
            self.load([self.case, self.case, self.native])

    def test_native_output_cannot_drift_from_vm(self):
        (self.root / "different.txt").write_bytes(b"2\n")
        self.native["stdout"] = "different.txt"
        with self.assertRaisesRegex(ValueError, "same stdout oracle"):
            self.load([self.case, self.native])

    def test_historical_check_identity_executes_the_real_run_command(self):
        network = smoke.Source(self.source.path, "demos", "check")
        (self.root / network.path).parent.mkdir()
        (self.root / network.path).write_bytes(b"print(1)\n")
        self.case["mode"] = "check"
        self.assertEqual(len(self.load([self.case,self.native],{network.path:network})),2)
        with patch.object(smoke.proc,"run",return_value=result()) as run:
            row = smoke.execute(self.case,network,self.root/"xray",self.root,self.root,self.root,1)
        self.assertEqual(row["status"],"pass")
        self.assertEqual(run.call_args.args[0][1],"run")

    def test_deferred_engines_are_rejected(self):
        self.native.update(expect="gap", exit_code=None, gap={"feature": "Task339 M2",
                           "first_diagnostic": None, "deferred": "pending native path"})
        with self.assertRaisesRegex(ValueError,"deferred gaps are forbidden"):
            self.load([self.case,self.native])
        self.case.update(expect="gap", exit_code=None, gap=dict(self.native["gap"]))
        with self.assertRaisesRegex(ValueError, "deferred gaps are forbidden"):
            self.load([self.case, self.native])

    def test_discovery_keeps_both_readmes_and_multifile_modules(self):
        (self.root / "demos").mkdir()
        for name in ("README.md", "README_CN.md"):
            (self.root / name).write_text("```xray\nprint(1)\n```\n```xr\nprint(2)\n```\n", encoding="utf-8")
        for name in ("io", "_probe", "json"):
            directory = self.root / "stdlib" / name
            directory.mkdir(parents=True)
            (directory / "other.xr").write_text("", encoding="utf-8")
            if name != "json":
                (directory / f"{name}.xr").write_text("", encoding="utf-8")
        discovered = smoke.discover(self.root)
        self.assertEqual(len(discovered), 5)
        self.assertEqual(discovered["stdlib/io/io.xr"].text, "import io\nprint(1)\n")
        self.assertIn("README_CN.md#xray-2", discovered)
        with self.assertRaisesRegex(ValueError, "unterminated"):
            smoke.readme_blocks("```xray\nprint(1)\n")

    def test_readme_fence_variants_cannot_escape_inventory(self):
        text = "   ~~~~xray\n   print(1)\n   ~~~~~\n````xr\nprint(2)\n````\n"
        self.assertEqual(smoke.readme_blocks(text), ["print(1)\n", "print(2)\n"])
        self.assertEqual(smoke.readme_blocks("````text\n```xray\nprint(3)\n```\n````\n"), [])
        (self.root / "demos").mkdir()
        (self.root / "stdlib").mkdir()
        (self.root / "README.md").write_text(text, encoding="utf-8")
        (self.root / "README_CN.md").write_text("", encoding="utf-8")
        with self.assertRaisesRegex(ValueError, "unregistered sources"):
            self.load([], smoke.discover(self.root))


class NativeExecutionTests(unittest.TestCase):
    def test_build_log_is_separate_and_missing_artifact_fails(self):
        with tempfile.TemporaryDirectory() as directory:
            root = Path(directory)
            (root / "expected.txt").write_bytes(b"1\n")
            spec = smoke.Source("example.xr", "readme", "run", "print(1)\n")
            case = {"id": "native", "path": spec.path, "mode": "build-run", "expect": "pass",
                    "exit_code": 0, "stdout": "expected.txt"}
            def build(command, **kwargs):
                if "build" in command:
                    Path(command[-1]).write_bytes(b"fake executable")
                    return result(stdout=b"Generated: program\n")
                return result()
            with patch.object(smoke.proc, "run", side_effect=build):
                row = smoke.execute(case, spec, root / "xray", root, root, root, 1)
            self.assertEqual(row["status"], "pass")
            self.assertEqual((root / "build.stdout").read_bytes(), b"Generated: program\n")
            self.assertEqual(row["source_sha256"], hashlib.sha256(spec.text.encode()).hexdigest())
            self.assertEqual((root / "run.stdout").read_bytes(), b"1\n")
        with tempfile.TemporaryDirectory() as directory:
            root = Path(directory)
            (root / "expected.txt").write_bytes(b"1\n")
            with patch.object(smoke.proc, "run", return_value=result(stdout=b"Generated\n")):
                row = smoke.execute(case, spec, root / "xray", root, root, root, 1)
            self.assertEqual(row["status"], "fail")
            self.assertIn("no executable", row["reason"])


class SuiteTests(unittest.TestCase):
    def setUp(self):
        self.temp = tempfile.TemporaryDirectory()
        self.addCleanup(self.temp.cleanup)
        self.root = Path(self.temp.name)
        repository = Path(__file__).resolve().parents[2]
        path = self.root / suite_catalog.SOURCE
        path.parent.mkdir(parents=True)
        path.write_bytes((repository / suite_catalog.SOURCE).read_bytes())
        self.expected = json.loads((repository / "tests/smoke/expected/testing-catalog.json").read_text(encoding="utf-8"))
        (self.root / "catalog.json").write_text(json.dumps(self.expected), encoding="utf-8")
        self.report = deepcopy(self.expected)
        del self.report["sourceCanonicalSha256"]
        self.report["sourceSha256"] = suite_catalog.digest(path)
        for index, entry in enumerate(self.report["entries"]):
            entry["function"] = index + 100
        self.case = {"id": suite_catalog.SOURCE, "path": suite_catalog.SOURCE, "mode": "run", "expect": "pass",
                     "exit_code": 0, "stdout": "empty.txt", "suite": {"schema": 1, "catalog": "catalog.json"}}
        (self.root / "empty.txt").write_bytes(b"")
        self.vm, self.c = [self.root / name for name in ("vm.exe", "compiled.c")]
        self.vm.write_bytes(b"unit-test VM host")
        self.c.write_bytes(b"unit-test emitted C\n")
        self.commands = smoke.SuiteCommands(self.vm, lambda generated, binary: ["native-cc", generated, binary])
        self.calls, self.number = [], 0

    def invoke(self, stage, arguments, actual=None, output=None):
        self.calls.append((stage, arguments))
        if stage == "suite-vm":
            self.assertEqual(arguments[3], suite_catalog.SOURCE)
            arguments[-2].write_bytes(self.c.read_bytes())
        if stage == "suite-compile":
            self.assertEqual(arguments[1].read_bytes(), self.c.read_bytes())
            arguments[-1].write_bytes(b"unit-test native host")
            return result()
        arguments[-1].write_text(json.dumps(self.report if actual is None else actual), encoding="utf-8")
        lines = [f"TEST {row['name']} PASS" for row in self.expected["entries"] if row["role"] == 1]
        lines.append("original catalog: 6 PASS, 1 SKIP")
        return result(stdout=("\n".join(lines) + "\n").encode() if output is None else output)

    def execute(self, mode="run", invoke=None):
        self.number += 1
        logs = self.root / str(self.number)
        logs.mkdir()
        return self.commands.execute(dict(self.case, mode=mode), self.root, logs, invoke or self.invoke)

    def test_real_process_reports_and_identical_emitted_c_are_required_on_both_sides(self):
        vm = self.execute()
        native = self.execute("build-run")
        self.assertEqual([row[0] for row in self.calls], ["suite-vm", "suite-compile", "suite-native"])
        self.assertEqual(vm["catalog"], native["catalog"])
        self.assertTrue(native["matches_vm"])
        self.assertEqual(vm["generated_c_sha256"], native["generated_c_sha256"])

    def test_native_report_with_crlf_console_is_rejected(self):
        self.execute()

        def crlf(stage, arguments):
            finished = self.invoke(stage, arguments)
            if stage == "suite-native":
                return result(stdout=finished.stdout.replace(b"\n", b"\r\n"))
            return finished

        with self.assertRaisesRegex(ValueError, "each executed"):
            self.execute("build-run", crlf)

    def test_no_tests_all_skip_wrong_role_missing_extra_and_duplicate_ids_fail(self):
        invalid = []
        empty = deepcopy(self.report)
        empty.update(entries=[], passed=0, skipped=0)
        invalid.append(empty)
        skipped = deepcopy(self.report)
        skipped.update(passed=0, skipped=7)
        for row in skipped["entries"]:
            row["role"] = 2
        invalid.append(skipped)
        for key, value in (("role", 2), ("function", 101), ("function", True), ("function", 0x100000000), ("timeout", True)):
            row = deepcopy(self.report)
            row["entries"][0][key] = value
            invalid.append(row)
        for rows in (self.report["entries"][:-1], self.report["entries"] + [self.report["entries"][0]]):
            row = deepcopy(self.report)
            row["entries"] = rows
            invalid.append(row)
        for actual in invalid:
            with self.subTest(actual=actual), self.assertRaises(ValueError):
                self.execute(invoke=lambda stage, args: self.invoke(stage, args, actual))

    def test_wrong_name_timeout_source_or_native_catalog_cannot_pass(self):
        self.execute()
        for key, value in (("name", "another_test"), ("timeout", 1), ("function", 99)):
            actual = deepcopy(self.report)
            actual["entries"][0][key] = value
            with self.subTest(key=key), self.assertRaises(ValueError):
                self.execute("build-run", lambda stage, args: self.invoke(stage, args, actual))
        actual = deepcopy(self.report)
        actual["sourceSha256"] = "0" * 64
        with self.assertRaises(ValueError):
            self.execute("build-run", lambda stage, args: self.invoke(stage, args, actual))

    def test_missing_driver_report_timeout_empty_execution_log_or_stale_output_fail(self):
        with self.assertRaisesRegex(ValueError, "requires the verified VM"):
            self.execute("build-run")
        with self.assertRaisesRegex(ValueError, "timed out"):
            self.execute(invoke=lambda *_: result(timed_out=True))
        with self.assertRaisesRegex(ValueError, "publish"):
            self.execute(invoke=lambda *_: result())
        with self.assertRaisesRegex(ValueError, "each executed"):
            self.execute(invoke=lambda stage, args: self.invoke(stage, args, output=b""))
        logs = self.root / "stale"
        logs.mkdir()
        (logs / "suite-vm.json").write_text(json.dumps(self.report), encoding="utf-8")
        before = len(self.calls)
        with self.assertRaisesRegex(ValueError, "this invocation"):
            self.commands.execute(self.case, self.root, logs, self.invoke)
        self.assertEqual(len(self.calls), before)
        self.vm.unlink()
        with self.assertRaisesRegex(ValueError, "real catalog executable"):
            self.execute()

    def test_native_must_use_the_exact_current_source_product_c(self):
        original = self.execute()
        emitted = Path(original["report"]).parent / "suite.c"
        emitted.write_bytes(b"different code\n")
        with self.assertRaisesRegex(ValueError, "same emitted"):
            self.execute("build-run")

    def test_source_checkout_eol_changes_do_not_change_the_independent_source(self):
        source = self.root / suite_catalog.SOURCE
        raw = source.read_bytes()
        for data in (raw.replace(b"\r\n", b"\n"), raw.replace(b"\r\n", b"\n").replace(b"\n", b"\r\n")):
            source.write_bytes(data)
            expected = suite_catalog.expected_catalog(self.case, self.root)
            self.assertEqual(expected["sourceSha256"], suite_catalog.digest(source))
        source.write_bytes(raw + b"// changed original\n")
        with self.assertRaisesRegex(ValueError, "original source bytes differ"):
            suite_catalog.expected_catalog(self.case, self.root)

    def test_initializer_success_cannot_hide_missing_suite_execution(self):
        source = smoke.Source(suite_catalog.SOURCE, "demos", "run")
        logs = self.root / "initializer"
        logs.mkdir()
        with patch.object(smoke.proc, "run", return_value=result(stdout=b"")):
            row = smoke.execute(self.case, source, self.root / "xray", self.root, self.root, logs, 1)
        self.assertEqual(row["status"], "fail")
        self.assertEqual(row["suite"]["executed"], False)

    def test_known_suite_gap_runs_both_initializers_and_the_real_test_command(self):
        gap = {"feature":"Task339 M2","stage":"suite",
               "first_diagnostic":"xray test: temporarily unavailable"}
        source = smoke.Source(suite_catalog.SOURCE,"demos","run")
        for mode in ("run","build-run"):
            case = dict(self.case,mode=mode,expect="gap",exit_code=1,gap=gap)
            logs = self.root/mode
            logs.mkdir()
            def invoke(command,**kwargs):
                if "build" in command:
                    Path(command[-1]).write_bytes(b"test executable")
                    return result(stdout=b"Generated\n")
                if len(command)>1 and command[1]=="test":
                    return result(1,b"",b"xray test: temporarily unavailable\n")
                return result(stdout=b"")
            with patch.object(smoke.proc,"run",side_effect=invoke):
                row = smoke.execute(case,source,self.root/"xray",self.root,logs,logs,1)
            self.assertEqual(row["status"],"gap")
            self.assertTrue(row["executed"])
            self.assertEqual([c["stage"] for c in row["commands"]],
                             (["build","run"] if mode=="build-run" else ["run"])+["suite"])
        with patch.object(smoke.proc,"run",return_value=result(stdout=b"wrong initializer\n")) as run:
            row = smoke.execute(dict(self.case,expect="gap",exit_code=1,gap=gap),source,
                                self.root/"xray",self.root,self.root,self.root,1)
        self.assertEqual(row["status"],"fail")
        self.assertEqual(run.call_count,1)

    def test_loader_rejects_promoting_initializer_only_testing_demo(self):
        source = smoke.Source(suite_catalog.SOURCE, "demos", "run")
        native = dict(self.case, id="native:" + source.path, mode="build-run")
        path = self.root / "manifest.json"
        cases = [dict(self.case), native]
        del cases[0]["suite"]
        path.write_text(json.dumps({"schema": 1, "cases": cases}), encoding="utf-8")
        with self.assertRaisesRegex(ValueError, "initializer without a suite"):
            smoke.load_cases(path, self.root, {source.path: source})


if __name__ == "__main__":
    unittest.main()
