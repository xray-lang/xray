"""Exercise the admission report with simulated observations and smoke receipts only."""
from __future__ import annotations

import base64
from collections import Counter, defaultdict
from contextlib import redirect_stdout, redirect_stderr
from copy import deepcopy
from io import StringIO
import json
from pathlib import Path
import shutil
import sys
import tempfile
from types import SimpleNamespace
import unittest
from unittest.mock import patch
import zipfile

sys.path.insert(0, str(Path(__file__).resolve().parents[3] / "scripts"))
import acceptance_corpus as gate
from test_acceptance_smoke import _record

ROOT = gate.ROOT


def stage(data=b"", *, status="pass", message="", code=0):
    err = (message + "\n").encode() if message else b""
    return dict(status=status, first_diagnostic=message, exit_code=code, seconds=0.01,
                stdout_bytes=len(data), stdout_sha256=gate.inputs.digest(data),
                stderr_bytes=len(err), stderr_sha256=gate.inputs.digest(err))


def program(key, group="source", **fields):
    return dict(id=key, path=key, text=None, group=group, sha256=gate.inputs.digest(key.encode()),
                args=[], stdin=None, stdin_sha256=gate.EMPTY, test=False, smoke_ids=[],
                fixed_ids=[], exclusive=False) | fields


def observation(item):
    row = {k: v for k, v in item.items() if k not in {"text", "test"}}
    row.update(workers=2, has_tests=item["test"], check=stage(), vm=stage(b"1\n"),
               build=stage(), native=stage(b"1\n"))
    if item["id"] == "refusal.xr":
        reject(row, "refusal.xr:2:4: error: E0331: bad expression")
    return row


def reject(row, message):
    for name in ("check", "vm", "build"):
        row[name] = stage(status="rejected", message=message, code=1)
    row["native"] = {"status": "not_run", "reason": "build failed"}


def trace_stage(output, data, error=b""):
    output.update(stdout_bytes=len(data), stdout_sha256=gate.inputs.digest(data),
                  stdout_base64=base64.b64encode(data).decode("ascii"),
                  stderr_bytes=len(error), stderr_sha256=gate.inputs.digest(error),
                  stderr_base64=base64.b64encode(error).decode("ascii"))


class TestProcessEvidence(unittest.TestCase):
    def test_interrupted_file_keeps_unstarted_tests_distinct_from_skips(self):
        item = program("interrupted.xr", test=True)
        row = observation(item)
        row["test"] = stage(status="failure", code=1)
        report = dict(path=str(ROOT / item["path"]), tests=3, passed=0, failed=1,
                      skipped=1, timeouts=0, errors=0, notRun=1,
                      cases=[dict(name="active", status="failed"),
                             dict(name="excluded", status="skipped"),
                             dict(name="later", status="not_run")])
        row["test"]["file"] = report
        scope = {"programs": [item], "groups": {"source": 1}}
        total = gate.validate(scope, [row], ROOT)
        self.assertEqual(total["pending_tests"], 1)
        self.assertEqual(total["stages"]["test"], {"failure": 1})
        self.assertEqual(gate.runner.compare([row], [row]), [])
        prior = deepcopy(row)
        prior["test"]["file"]["cases"][2]["status"] = "passed"
        prior["test"]["file"].update(passed=1, notRun=0)
        self.assertIn("interrupted.xr::later: passed -> not_run", gate.runner.compare([prior], [row]))
        for field, value in (("notRun", 0), ("notRun", True), ("notRun", 2),
                             ("tests", 4), ("failed", 0), ("skipped", 2), ("errors", 1)):
            with self.subTest(field=field, value=value), self.assertRaises(ValueError):
                gate.validate_stage(dict(row, test=dict(row["test"], file=dict(report, **{field: value}))),
                                    "test", ROOT)
        del report["notRun"]
        with self.assertRaises(ValueError):
            gate.validate_stage(row, "test", ROOT)
        report.update(notRun=1, passed=1, failed=0)
        report["cases"][0]["status"] = "passed"
        with self.assertRaises(ValueError):
            gate.validate_stage(row, "test", ROOT)
        report.update(error="the test process ended", errors=1)
        gate.validate_stage(row, "test", ROOT)
        row["test"].update(status="pass", exit_code=0)
        with self.assertRaises(ValueError):
            gate.validate_stage(row, "test", ROOT)

    def test_lost_cases_are_checked_on_measurement_and_replay(self):
        directory = tempfile.TemporaryDirectory()
        self.addCleanup(directory.cleanup)
        root = Path(directory.name).resolve()
        corpus = root / "tests/regression"
        corpus.mkdir(parents=True)
        output = root / "evidence"
        output.mkdir()
        (corpus / "xir_passing.txt").write_text("case.xr::stable\n", encoding="utf-8")
        item = program("tests/regression/case.xr", "regression", test=True)
        cases = [dict(name="stable", status="passed"), dict(name="active", status="failed"),
                 dict(name="later", status="not_run")]
        row = observation(item)
        row["test"] = stage(status="failure", code=1)
        row["test"]["file"] = dict(path=str(root / item["path"]), tests=3, passed=1, failed=1,
                                   cases=cases, errors=0, skipped=0, timeouts=0, notRun=1)
        for name, expected in (("active", 0), ("later", 1), ("gone", 1)):
            key = "case.xr::" + name
            core = dict(programs=[item], regression_baseline=["case.xr::stable"], regression_lost={key: "old"})
            lost = corpus / "xir_lost.txt"
            lost.write_text(f"{key} | old\n", encoding="utf-8")
            with self.subTest(name=name), redirect_stdout(StringIO()):
                measured = gate.regression_evidence(output, root, core, [row], write=True)
                self.assertEqual(measured["gate"], expected)
                lost.unlink()
                self.assertEqual(gate.regression_evidence(output, root, core, [row]), measured)
                (output / "xir_lost.txt").write_text("", encoding="utf-8")
                with self.assertRaisesRegex(ValueError, "lost"):
                    gate.regression_evidence(output, root, core, [row])

    def test_terminated_probe_is_retained_but_cannot_replace_a_regression_report(self):
        item = program("waiting.xr", test=True)
        row = observation(item)
        for status, exit_code in (("timeout", None), ("crash", -6)):
            with self.subTest(status=status):
                row["test"] = stage(status=status, code=exit_code)
                totals = gate.validate({"programs": [item], "groups": {"source": 1}}, [row], ROOT)
                self.assertEqual(totals["stages"]["test"], {status: 1})
                with self.assertRaisesRegex(ValueError, "missing test report"):
                    gate.validate_stage(dict(row, group="regression"), "test", ROOT)
        row["test"] = stage()
        with self.assertRaisesRegex(ValueError, "missing test report"):
            gate.validate_stage(row, "test", ROOT)

    def test_pending_tests_only_follow_a_real_file_error(self):
        item = program("setup.xr", test=True)
        row = observation(item)
        row["test"] = stage(status="failure", code=1)
        report = dict(path=str(ROOT / item["path"]), tests=2, cases=[], errors=1,
                      error="module initialization failed: stopped")
        row["test"]["file"] = report
        for skipped in (0, 1):
            if skipped:
                report.update(skipped=1, cases=[{"name": "later", "status": "skipped"}],
                              error="setup.xr:1:1: deadline requires a guarded test-only root")
            totals = gate.validate({"programs": [item], "groups": {"source": 1}}, [row], ROOT)
            self.assertEqual(totals["pending_tests"], 2 - skipped)
            self.assertEqual(totals["stages"]["test"], {"failure": 1})
        report["cases"][0]["status"] = "passed"
        with self.assertRaisesRegex(ValueError, "invalid test cases"):
            gate.validate_stage(row, "test", ROOT)
        report.update(cases=[], skipped=0, errors=0)
        with self.assertRaisesRegex(ValueError, "invalid test cases"):
            gate.validate_stage(row, "test", ROOT)


def load_json(path):
    return json.loads(path.read_bytes())


def read_rows(path):
    return [json.loads(line) for line in path.read_bytes().splitlines()]


class GateTests(unittest.TestCase):
    @classmethod
    def setUpClass(cls):
        # This synthetic checkout contains only the smoke catalogue, regression
        # cases and two local programs. Its inventory has no dynamic fixtures.
        cls.enterClassContext(patch.dict(gate.runner.semantics._RULES, {}, clear=True))
        cls.enterClassContext(patch.dict(gate.runner.refusals.RULES, {}, clear=True))
        temp = tempfile.TemporaryDirectory()
        cls.addClassCleanup(temp.cleanup)
        cls.work = Path(temp.name).resolve()
        cls.binary = cls.work / "synthetic"
        cls.binary.write_bytes(b"NOT A PRODUCT")
        cls.smoke_path = cls.work / "results.json"
        cls.ports = cls.work / "ports"
        cls.ports.mkdir()
        # Use the checked-in smoke metadata and its existing synthetic fixture generator.
        smoke = gate.inputs.run_smoke
        src, paired, fixed, _ = gate.inputs._smoke(ROOT)
        directory = ROOT / "tests/smoke"
        cases = smoke.load_cases(directory / "cases.json", ROOT, src)
        original = load_json(directory / "original-baseline.json")
        dirs = {c["id"]: cls.work / "run-test" / f"{i:03d}" for i, c in enumerate(cases)}
        rows = [_record(smoke, case, src[case["path"]], cls.binary, cls.work, i, dirs)
                for i, case in enumerate(cases)]
        head = gate.inputs._git(ROOT, "rev-parse", "HEAD").strip()
        identity = dict(product="xray-lang", target="synthetic-target", buildProfile="synthetic",
                        commit=head, features=["vm", "aot"], dirty=False)
        cls.cli = dict(identity=identity, sha256=gate.sha256(cls.binary))
        programs = [program("ordinary.xr"), program("refusal.xr")]
        for name, spec in src.items():
            key = "import:" + Path(name).stem if spec.group == "stdlib" else name
            data = spec.text.encode() if spec.text is not None else (ROOT / name).read_bytes()
            programs.append(program(key, spec.group, path=None if spec.text is not None else name,
                                    text=spec.text, sha256=gate.inputs.digest(data),
                                    smoke_ids=paired[name], fixed_ids=fixed.get(name, [])))
        source_sha = {k: p["sha256"] for p in programs for k in p["smoke_ids"]}
        for row in rows:
            row["source_sha256"] = source_sha[row["id"]]
        counts = Counter(r["status"] for r in rows)
        cls.smoke = dict(schema=1, identity=identity, gate="pass", binary=str(cls.binary),
                         binary_sha256=cls.cli["sha256"], cases=rows, single_worker_byte_failures=0,
                         manifest_sha256=gate.sha256(directory / "cases.json"),
                         original_baseline_sha256=gate.sha256(directory / "original-baseline.json"),
                         counts={k: counts[k] for k in ("pass", "gap", "fail", "not_run")},
                         metrics=smoke.fixed_metrics(original, cases, rows))
        cls.smoke_path.write_bytes(gate.encoded(cls.smoke))
        # Only test identities are read. All statuses below are simulated.
        names = sorted(gate.regression.read_baseline(ROOT / "tests/regression/xir_passing.txt"))
        cls.test_cases = defaultdict(list)
        for key in names:
            path, name = key.split("::", 1)
            cls.test_cases["tests/regression/" + path].append({"name": name, "status": "passed"})
        programs += [program(p, "regression", test=True) for p in cls.test_cases]
        programs.sort(key=lambda p: p["id"])
        core = dict(programs=programs, regression_baseline=names, regression_lost={}, head=head,
                    groups=dict(Counter(p["group"] for p in programs)), support=[])
        ports = dict(head="e" * 40, programs=[program("port.xr", "ports")], groups={"ports": 1})
        cls.inventory = {"schema": 1, "core": core, "ports": ports}
        cls.baseline = cls.work / "baseline"
        status = cls.measure(cls.baseline)
        if status:
            raise AssertionError(f"synthetic gate is unexpectedly stale: {status}")

    @classmethod
    def measure(cls, output):
        def simulate(root, programs, binary, *, on_done, **kwargs):
            result = []
            for item in programs:
                row = observation(item)
                rule = gate.runner.trace_rule(row)
                if rule is not None:
                    source = str(root / item["path"])
                    product = str(cls.work / "program")
                    row["check"]["argv"] = [str(binary), "check", source]
                    row["build"]["argv"] = [str(binary), "build", source, "-o", product]
                    row["vm"]["argv"] = [str(binary), "run", source]
                    row["native"]["argv"] = [product]
                    case = next(c for c in json.loads((ROOT / "tests/smoke/cases.json").read_bytes())["cases"]
                                if c["id"] == row["id"])
                    for stage_name in ("vm", "native"):
                        row[stage_name]["trace_catalog_sha256"] = rule[0]
                        trace_stage(row[stage_name], (ROOT / case["stdout"]).read_bytes())
                if row["group"] == "regression":
                    cases = cls.test_cases[row["path"]]
                    row["test"] = stage() | {"file": dict(path=str(root / row["path"]),
                                                         cases=cases, tests=len(cases))}
                result.append(row)
            for row in reversed(result):
                on_done(row["id"], row)
            return result

        def head(root):
            return cls.inventory["core" if root == ROOT else "ports"]["head"]

        with (patch.object(gate, "product", return_value=cls.cli),
              patch.object(gate, "clean_head", head),
              patch.object(gate.inputs, "discover", return_value=cls.inventory),
              patch.object(gate.runner, "run_programs", simulate), redirect_stdout(StringIO())):
            return gate.measure(ROOT, cls.binary, output, 2, cls.ports, None, cls.smoke_path)

    def setUp(self):
        temp = tempfile.TemporaryDirectory(dir=self.work)
        self.addCleanup(temp.cleanup)
        self.folder = Path(temp.name)
        self.candidate = self.folder / "candidate"
        shutil.copytree(self.baseline, self.candidate)
        self.path = self.candidate / "report.json"
        self.report = load_json(self.path)

    def write_rows(self, rows, scope="core"):
        path = self.candidate / f"{scope}.jsonl"
        path.write_bytes(b"".join(gate.encoded(r) for r in rows))
        self.report["scopes"][scope].update(summary=gate.runner.summarize(rows), sha256=gate.sha256(path))
        self.path.write_bytes(gate.encoded(self.report))

    def compare(self):
        with redirect_stdout(StringIO()):
            return gate.check(self.baseline, self.candidate)

    def test_replay_uses_original_reports_and_separate_ports(self):
        with patch.object(gate.runner, "run_programs", side_effect=AssertionError("unexpected execution")):
            self.assertEqual(self.compare(), [])
        self.assertEqual(self.report["smoke"]["metrics"]["original_total"], 57)
        self.assertTrue(self.report["smoke"]["source_hashes_recorded"])
        self.assertEqual(self.report["scopes"]["ports"]["summary"]["equal"], 1)
        self.assertEqual(self.report["regression"]["gate"], 0)

    def pin(self, key, digest):
        """The rules of this checkout expect a program that both measurements do not have."""
        rule = SimpleNamespace(PROGRAMS={key: digest})
        return patch.dict(gate.runner.semantics._RULES, {key: rule})

    def test_only_the_baseline_may_hold_another_version_of_a_program_with_a_rule(self):
        for key, message in (("ordinary.xr", "ordinary.xr: input differs from the reviewed program"),
                             ("absent.xr", "missing reviewed programs: ['absent.xr']")):
            with self.subTest(key=key), self.pin(key, "f" * 64):
                gate.load(self.baseline, earlier=True)
                for judge in (lambda: gate.load(self.candidate), self.compare):
                    with self.assertRaises(ValueError) as error:
                        judge()
                    self.assertEqual(str(error.exception), message)

    def test_a_new_version_of_a_program_with_a_rule_needs_nothing_but_its_review(self):
        key, version = "ordinary.xr", "a" * 64
        inventory = load_json(self.candidate / "inputs.json")
        rows = read_rows(self.candidate / "core.jsonl")
        for item in (*inventory["core"]["programs"], *rows):
            if item["id"] == key:
                item["sha256"] = version
        row = next(row for row in rows if row["id"] == key)
        source, output = str(ROOT / key), str(self.work / "program")
        for name, argv in (("check", [str(self.binary), "check", source]), ("vm", [str(self.binary), "run", source]),
                           ("build", [str(self.binary), "build", source, "-o", output]), ("native", [output])):
            row[name]["argv"] = argv
        for name in ("vm", "native"):
            trace_stage(row[name], b"2\n")
        manifest = self.candidate / "inputs.json"
        manifest.write_bytes(gate.encoded(inventory))
        self.report["inputs_sha256"] = gate.sha256(manifest)
        semantics = gate.runner.semantics
        with (self.pin(key, version), patch.object(semantics, "validate_pair"),
              patch.object(semantics, "matches", return_value=True)):
            self.write_rows(rows)
            self.assertTrue(any(f"{key}: changed input sha256" in error for error in self.compare()))
            before, after = (read_rows(folder / "core.jsonl") for folder in (self.baseline, self.candidate))
            change, = gate.runner.input_changes(before, after)
            with redirect_stdout(StringIO()):
                self.assertEqual(gate.check(self.baseline, self.candidate, {key: gate.reviews.record(change)}), [])
                # Exchanged, the earlier version is the one under review and its rule does not fit.
                with self.assertRaisesRegex(ValueError, f"{key}: input differs from the reviewed program"):
                    gate.check(self.candidate, self.baseline, {key: {"input": "b" * 64}})

    def test_only_the_revision_of_the_tools_is_bound_to_its_rules_when_measured(self):
        with self.pin("ordinary.xr", "f" * 64):
            stale = self.folder / "stale"
            with self.assertRaisesRegex(ValueError, "ordinary.xr: input differs from the reviewed program"):
                self.measure(stale)
            self.assertFalse(stale.exists())
            with patch.object(gate.inputs, "_git", return_value="f" * 40 + "\n"):
                self.assertEqual(self.measure(self.folder / "earlier"), 0)

    def test_missing_original_never_passes_even_with_a_progress_file(self):
        for name in ("inputs.json", "core.jsonl", "ports.jsonl", "xir_passing.txt",
                     "regression.json", "smoke.zip", "report.json"):
            with self.subTest(name=name):
                path = self.candidate / name
                old = path.read_bytes()
                path.unlink()
                try:
                    with redirect_stderr(StringIO()), redirect_stdout(StringIO()):
                        self.assertEqual(gate.main(["check", "--baseline", str(self.baseline),
                                                    "--candidate", str(self.candidate)]), 2)
                finally:
                    path.write_bytes(old)

    def test_missing_input_stream_prevents_publication(self):
        source = self.work / "run-test/000/run.stdout"
        raw = source.read_bytes()
        self.addCleanup(source.write_bytes, raw)
        source.unlink()
        destination = self.folder / "missing-log"
        with self.assertRaises(OSError):
            self.measure(destination)
        self.assertFalse((destination / "report.json").exists())

    def test_missing_archived_output_even_with_updated_archive_hash(self):
        path = self.candidate / "smoke.zip"
        originals = self.report["smoke"]["catalog_artifacts"]
        for missing in ("000/run.stdout", next(n for n in originals if n.endswith("/suite.c")),
                        next(n for n in originals if n.endswith("/crypto_suite_0-native.json"))):
            with self.subTest(missing=missing):
                with zipfile.ZipFile(self.baseline / "smoke.zip") as src, zipfile.ZipFile(path, "w") as dest:
                    for item in src.namelist():
                        if item != missing:
                            dest.writestr(item, src.read(item))
                self.report["smoke"]["sha256"] = gate.sha256(path)
                self.path.write_bytes(gate.encoded(self.report))
                with self.assertRaises(KeyError):
                    gate.load(self.candidate)

    def test_fixed_diagnostic_drift_is_detected_at_an_unchanged_score(self):
        before, _ = gate.load(self.baseline)
        # The checkout may list no refused program, so one row is read as refused.
        name = min(before["smoke_evidence"]["rows"])
        before["smoke_evidence"]["rows"][name].update(status="gap", exit_code=1, first_diagnostic="refused")
        after = deepcopy(before)
        with redirect_stdout(StringIO()):
            self.assertFalse(any("first diagnostic" in reason for reason in gate.compare_smoke(before, after)))
        after["smoke_evidence"]["rows"][name]["first_diagnostic"] += " changed"
        with redirect_stdout(StringIO()):
            errors = gate.compare_smoke(before, after)
        self.assertTrue(any("first diagnostic" in reason for reason in errors))

    def test_measure_returns_gate_failure_for_new_unrecorded_pass(self):
        cases = next(iter(self.test_cases.values()))
        cases.append({"name": "new_record", "status": "passed"})
        self.addCleanup(cases.pop)
        changed = self.folder / "unrecorded"
        self.assertEqual(self.measure(changed), 1)
        report, _ = gate.load(changed)
        self.assertEqual(len(report["regression"]["unrecorded"]), 1)
        self.assertTrue(report["regression"]["unrecorded"][0].endswith("::new_record"))

    def test_archived_trace_requires_the_original_build_and_all_runs(self):
        case = next(c for c in load_json(ROOT / "tests/smoke/cases.json")["cases"]
                    if c["id"] == "native:demos/05-concurrency/channels.xr")
        row = next(r for r in self.smoke["cases"] if r["id"] == case["id"])
        gate.validate_smoke_trace(row, case, str(self.binary), ROOT)
        for i, field in ((0, "argv"), (1, "argv"), (2, "argv"), (2, "exit_code")):
            altered = deepcopy(row)
            altered["commands"][i][field] = ["substitute"] if field == "argv" else 1
            with self.subTest(stage=i, field=field), self.assertRaises(ValueError):
                gate.validate_smoke_trace(altered, case, str(self.binary), ROOT)
        with self.assertRaises(ValueError):
            gate.validate_smoke_trace(dict(row, commands=row["commands"][:-1]), case, str(self.binary), ROOT)

    def test_reviewed_schedule_does_not_claim_byte_equality(self):
        rows = read_rows(self.candidate / "core.jsonl")
        item = next(r for r in rows if r["id"] == "demos/05-concurrency/shared_data.xr")
        _, accepted = gate.runner.trace_rule(item)
        different = next(s for s in accepted if gate.inputs.digest(s) != item["native"]["stdout_sha256"])
        original = self.report["scopes"]["core"]["summary"]["equal"]
        trace_stage(item["native"], different)
        self.write_rows(rows)
        self.assertEqual(self.compare(), [])
        self.assertEqual(self.report["scopes"]["core"]["summary"]["equal"], original - 1)
        self.assertEqual(self.report["scopes"]["core"]["summary"]["reviewed_trace"], 1)
        trace_stage(item["vm"], different)
        self.write_rows(rows)
        self.assertEqual(self.compare(), [])
        self.assertEqual(self.report["scopes"]["core"]["summary"]["equal"], original)

    def test_reviewed_schedules_require_both_complete_streams_and_original_commands(self):
        rows = read_rows(self.candidate / "core.jsonl")
        item = next(r for r in rows if r["id"] == "demos/05-concurrency/channels.xr")
        raw = base64.b64decode(item["vm"]["stdout_base64"])
        bad = raw.replace(b"processed job 1", b"processed job 0")
        self.assertNotEqual(raw, bad)
        for stage_name in ("vm", "native"):
            for output, error in ((bad, b""), (raw + b"extra", b""), (raw, b"unexpected")):
                with self.subTest(stage=stage_name, error=error):
                    altered = deepcopy(item)
                    trace_stage(altered[stage_name], output, error)
                    with self.assertRaises(ValueError):
                        gate.validate({"programs": [next(p for p in self.inventory["core"]["programs"]
                                                        if p["id"] == item["id"])], "groups": {"demos": 1}},
                                      [altered], ROOT, self.binary)
        for field, value in (("argv", ["different"]), ("exit_code", 1), ("trace_catalog_sha256", "0" * 64),
                             ("stdout_base64", "")):
            altered = deepcopy(item)
            altered["native"][field] = value
            with self.subTest(field=field), self.assertRaises(ValueError):
                gate.validate_trace_calls(altered, ROOT, self.binary, gate.runner.trace_rule(altered))
                gate.validate_stage(altered, "native", ROOT, gate.runner.trace_rule(altered))

    def test_case_loss_cannot_be_offset_by_a_repair(self):
        rows = read_rows(self.candidate / "core.jsonl")
        by_id = {r["id"]: r for r in rows}
        reject(by_id["ordinary.xr"], "ordinary.xr:2:4: error: E0331: bad expression")
        by_id["refusal.xr"].update(check=stage(), vm=stage(b"ok"), build=stage(), native=stage(b"ok"))
        total = self.report["scopes"]["core"]["summary"]["equal"]
        self.write_rows(rows)
        self.assertEqual(total, self.report["scopes"]["core"]["summary"]["equal"])
        self.assertTrue(any("ordinary.xr" in reason for reason in self.compare()))

    def test_complete_first_diagnostic_matters_even_if_code_is_unchanged(self):
        rows = read_rows(self.candidate / "core.jsonl")
        reject(next(r for r in rows if r["id"] == "refusal.xr"),
               "refusal.xr:2:4: error: E0331: different expression")
        self.write_rows(rows)
        self.assertTrue(any("diagnostic" in reason for reason in self.compare()))

    def test_accepted_output_drift_on_both_backends_is_not_a_gain(self):
        rows = read_rows(self.candidate / "ports.jsonl")
        rows[0].update(vm=stage(b"2\n"), native=stage(b"2\n"))
        self.write_rows(rows, "ports")
        self.assertTrue(any("ports: port.xr: native accepted output" in reason for reason in self.compare()))

    def edit_inputs(self, edit):
        """Change programs and their observations together, and seal both again."""
        path = self.candidate / "inputs.json"
        inventory = load_json(path)
        core = inventory["core"]
        rows = read_rows(self.candidate / "core.jsonl")
        programs, rows = edit(core["programs"], rows)
        core.update(programs=programs, groups=dict(Counter(p["group"] for p in programs)))
        path.write_bytes(gate.encoded(inventory))
        self.report["inputs_sha256"] = gate.sha256(path)
        self.write_rows(rows)

    def reviewed(self):
        before, after = (read_rows(folder / "core.jsonl") for folder in (self.baseline, self.candidate))
        return {c["id"]: gate.reviews.record(c) for c in gate.runner.input_changes(before, after)}

    def check_reviewed(self, records):
        with redirect_stdout(StringIO()) as log:
            return gate.check(self.baseline, self.candidate, records), log.getvalue()

    def test_reviewed_removal_explains_its_own_share_of_the_totals(self):
        def remove(programs, rows):
            return [[r for r in group if r["id"] != "ordinary.xr"] for group in (programs, rows)]

        self.edit_inputs(remove)
        errors, log = self.check_reviewed({})
        self.assertIn("core: vm fell from", " ".join(errors))
        self.assertTrue(any("ordinary.xr: missing program" in e for e in errors))
        self.assertIn("1 input changes have no review", log)
        records = self.reviewed()
        errors, log = self.check_reviewed(records)
        self.assertEqual(errors, [])
        self.assertIn("core reviewed inputs: ['ordinary.xr']", log)
        self.assertNotIn("have no review", log)

    def test_reviewed_addition_does_not_pay_for_a_loss_elsewhere(self):
        def grow(programs, rows):
            added = [program(f"extra{i}.xr") for i in range(3)]
            merged = sorted(programs + added, key=lambda p: p["id"])
            return merged, sorted(rows + [observation(p) for p in added], key=lambda r: r["id"])

        self.edit_inputs(grow)
        records = self.reviewed()
        self.assertEqual(self.check_reviewed(records)[0], [])
        rows = read_rows(self.candidate / "core.jsonl")
        reject(next(r for r in rows if r["id"] == "ordinary.xr"), "ordinary.xr:2:4: error: E0331: bad expression")
        self.write_rows(rows)
        errors, _ = self.check_reviewed(records)
        for field in ("check", "vm", "native", "equal"):
            self.assertTrue(any(f"core: {field} fell from" in e for e in errors), field)

    def test_reviewed_refusal_is_accepted_by_the_whole_gate(self):
        line = "refusal.xr:2:4: error: E0331: different expression"
        rows = read_rows(self.candidate / "core.jsonl")
        reject(next(r for r in rows if r["id"] == "refusal.xr"), line)
        self.write_rows(rows)
        errors, log = self.check_reviewed({})
        self.assertTrue(errors and all("refusal.xr" in e for e in errors))
        self.assertIn("1 unchanged programs are refused with another diagnostic", log)
        # The log holds the review, ready to be added.
        records = gate.reviews.parse(log[log.index("{\n"):].encode())
        self.assertEqual(records["refusal.xr"]["refusal"], line)
        errors, log = self.check_reviewed(records)
        self.assertEqual(errors, [])
        self.assertIn("core reviewed refusals: ['refusal.xr']", log)
        self.assertNotIn("another diagnostic", log)
        records["refusal.xr"]["refusal"] += "!"
        self.assertTrue(self.check_reviewed(records)[0])

    def test_program_that_has_to_fail_is_accepted_by_the_whole_gate(self):
        panic = stage(status="exception", message="[Uncaught Panic] E0430: array index out of range", code=1)

        def grow(programs, rows):
            added = program("panic.xr")
            merged = sorted([*programs, added], key=lambda p: p["id"])
            return merged, sorted([*rows, observation(added) | dict(vm=panic, native=panic)], key=lambda r: r["id"])

        self.edit_inputs(grow)
        errors, log = self.check_reviewed(self.reviewed())
        self.assertEqual(errors, ["core: panic.xr: new program lacks backend agreement"])
        self.assertIn("1 changed programs fail alike on both backends", log)
        # The log holds the review, ready to be added.
        records = gate.reviews.parse(log[log.index("{\n"):].encode())
        self.assertEqual(records, {"panic.xr": self.reviewed()["panic.xr"] | {"exit": 1}})
        errors, log = self.check_reviewed(records)
        self.assertEqual(errors, [])
        self.assertNotIn("fail alike", log)

    def test_reviewed_refusal_explains_only_its_own_share_of_the_totals(self):
        prior, before = gate.load(self.baseline)
        after = deepcopy(before)
        row = next(r for r in before["core"] if r["id"] == "refusal.xr")
        row["check"] = stage()
        line = "refusal.xr:2:4: error: E0331: different expression"
        reject(next(r for r in after["core"] if r["id"] == "refusal.xr"), line)
        records = gate.runner.moved_refusals(before["core"], after["core"], {})
        lost = next(r for r in after["core"] if r["id"] == "ordinary.xr")
        for broken in (False, True):
            if broken:
                reject(lost, "ordinary.xr:2:4: error: E0331: bad expression")
            with (self.subTest(broken=broken), patch.object(gate, "load", side_effect=[(prior, before), (prior, after)]),
                  patch.object(gate, "verify_refusal_origins"), redirect_stdout(StringIO())):
                errors = gate.check(self.baseline, self.candidate, records)
                self.assertEqual(any("core: check fell from" in e for e in errors), broken)
                self.assertEqual(bool(errors), broken)

    def test_lost_tests_cannot_be_added_or_silently_forgotten(self):
        report, rows = gate.load(self.baseline)
        name = "case.xr::blocked"
        lost = dict(report, lost_tests={name: "unsupported"})
        recovered = dict(report, recorded_tests=report["recorded_tests"] + [name])
        for prior, actual, reason in ((report, lost, "added to lost list"),
                                      (lost, report, "removed from lost list"),
                                      (lost, recovered, None)):
            with (self.subTest(reason=reason), patch.object(gate, "verify_refusal_origins"),
                  patch.object(gate, "load", side_effect=[(prior, rows), (actual, rows)]),
                  redirect_stdout(StringIO())):
                errors = gate.check(self.baseline, self.candidate)
                self.assertEqual(errors, [f"regression: {name}: {reason}"] if reason else [])

    def test_reviewed_file_may_retire_a_recorded_test_with_its_source(self):
        name = min(self.inventory["core"]["regression_baseline"])
        file, _, test = ("tests/regression/" + name).partition("::")

        prior, before = gate.load(self.baseline)
        for keep in (False, True):
            with self.subTest(keep=keep):
                after = deepcopy(before)
                row = next(r for r in after["core"] if r["id"] == file)
                row["sha256"] = gate.inputs.digest(b"rewritten")
                if not keep:
                    report = row["test"]["file"]
                    report["cases"] = [c for c in report["cases"] if c["name"] != test]
                actual = dict(prior, recorded_tests=sorted(set(prior["recorded_tests"]) - {name}))
                records = {c["id"]: gate.reviews.record(c)
                           for c in gate.runner.input_changes(before["core"], after["core"])}
                with (patch.object(gate, "load", side_effect=[(prior, before), (actual, after)] * 2),
                      patch.object(gate, "verify_refusal_origins"), redirect_stdout(StringIO())):
                    errors = gate.check(self.baseline, self.candidate, records)
                    self.assertTrue(any("removed from pass baseline" in e
                                        for e in gate.check(self.baseline, self.candidate)))
                self.assertEqual(errors, [f"regression: {name}: removed from pass baseline"] if keep else [])

    def test_a_module_may_leave_only_with_a_reason_and_a_review(self):
        prior, before = gate.load(self.baseline)
        gone = next(r for r in before["core"] if r["id"] == "import:math")
        names = set(gone["smoke_ids"])
        self.assertEqual(names, {"stdlib/math/math.xr", "native:stdlib/math/math.xr"})
        after = dict(before, core=[r for r in before["core"] if r is not gone])
        records = {c["id"]: gate.reviews.record(c)
                   for c in gate.runner.input_changes(before["core"], after["core"])}
        self.assertEqual(records.keys(), {"import:math"})

        def left(reason, *, lose=()):
            actual = deepcopy(prior)
            evidence = actual["smoke_evidence"]
            row = next(r for r in evidence["original"]["cases"] if r["id"] in names)
            if reason is None:
                evidence["original"]["cases"].remove(row)
            else:
                row["removed"] = reason
            for key in names | set(lose):
                del evidence["cases"][key], evidence["rows"][key]
            if reason and not lose:
                metrics = gate.fixed_metrics(evidence["original"], list(evidence["cases"].values()),
                                             list(evidence["rows"].values()))
                self.assertEqual(metrics["original_total"], prior["smoke"]["metrics"]["original_total"] - 1)
                actual["smoke"]["metrics"] = metrics
            return actual

        def errors(actual, reviewed):
            with (patch.object(gate, "load", side_effect=[(prior, before), (actual, after)]),
                  patch.object(gate, "verify_refusal_origins"), redirect_stdout(StringIO())):
                return gate.check(self.baseline, self.candidate, reviewed)

        self.assertEqual(errors(left("moved into the language"), records), [])
        self.assertIn("smoke: stdlib/math/math.xr: removed without a review",
                      errors(left("moved into the language"), {}))
        # The row has to stay. A shorter list is not a registered removal.
        self.assertIn("smoke: original denominator changed", errors(left(None), records))
        other = "native:stdlib/time/time.xr"
        self.assertIn(f"smoke: {other}: missing execution",
                      errors(left("moved into the language", lose=[other]), records))

    def test_reviewed_demo_may_print_something_else(self):
        prior = {"smoke_evidence": dict(original=dict(schema=1, cases=[]), cases={"demo": {"path": "demos/one.xr"}},
                                        rows={"demo": dict(status="pass", exit_code=0, first_diagnostic="",
                                                           commands=[stage(b"one") | dict(stage="run")])}),
                 "smoke": dict(source_hashes_recorded=True, binary_hash_recorded=True,
                               metrics=dict.fromkeys(("original_pass", "original_paired_pass", "original_bytes_equal",
                                                      "original_failed_demo_repaired"), 1))}
        actual = deepcopy(prior)
        row = actual["smoke_evidence"]["rows"]["demo"]
        row["commands"] = [stage(b"two") | dict(stage="run")]
        with redirect_stdout(StringIO()):
            self.assertEqual(gate.compare_smoke(prior, actual), ["smoke: demo: run output changed"])
            self.assertEqual(gate.compare_smoke(prior, actual, {"demos/two.xr"}), ["smoke: demo: run output changed"])
            self.assertEqual(gate.compare_smoke(prior, actual, {"demos/one.xr"}), [])
            row["status"] = "fail"
            self.assertTrue(gate.compare_smoke(prior, actual, {"demos/one.xr"}))

    def test_native_execution_and_agreement_must_not_decrease(self):
        rows = read_rows(self.candidate / "ports.jsonl")
        rows[0]["native"] = stage(status="failure", message="unexpected", code=4)
        self.write_rows(rows, "ports")
        errors = self.compare()
        self.assertTrue(any("native fell" in e for e in errors))
        self.assertTrue(any("equal fell" in e for e in errors))

    def test_complete_but_stale_regression_list_is_a_failed_gate(self):
        rows = read_rows(self.candidate / "core.jsonl")
        test = next(r["test"] for r in rows if "test" in r)
        test["file"]["cases"][0]["status"] = "skipped"
        with redirect_stdout(StringIO()):
            evidence = gate.regression_evidence(self.candidate, ROOT, self.inventory["core"], rows, write=True)
        self.assertEqual(evidence["gate"], 1)
        self.report["regression"] = evidence
        self.write_rows(rows)
        self.assertTrue(any("newly missing" in reason for reason in self.compare()))

    def test_cannot_substitute_independent_regression_summary(self):
        path = self.candidate / "regression.json"
        data = load_json(path)
        data["files"].pop()
        path.write_bytes(gate.encoded(data))
        self.report["regression"]["sha256"] = gate.sha256(path)
        self.path.write_bytes(gate.encoded(self.report))
        with self.assertRaisesRegex(ValueError, "differs from test observations"):
            gate.load(self.candidate)

    def test_dirty_or_incomparable_binary_and_tampered_summaries(self):
        for section, key, value in (("identity", "dirty", True), ("identity", "buildProfile", "different"),
                                    ("identity", "target", "another"), ("metrics", "original_pass", 1000),
                                    ("summary", "equal", 1000)):
            with self.subTest(key=key):
                report = deepcopy(self.report)
                parts = dict(identity=report["compiler"]["identity"], metrics=report["smoke"]["metrics"],
                             summary=report["scopes"]["core"]["summary"])
                parts[section][key] = value
                self.path.write_bytes(gate.encoded(report))
                with self.assertRaises(ValueError):
                    self.compare()

    def test_malformed_observation_does_not_earn_accepted_credit(self):
        for field, value in (("exit_code", 1), ("stdout_sha256", "x" * 64), ("status", "not_run")):
            with self.subTest(field=field):
                rows = read_rows(self.candidate / "ports.jsonl")
                rows[0]["vm"][field] = value
                self.write_rows(rows, "ports")
                with self.assertRaises(ValueError):
                    gate.load(self.candidate)


if __name__ == "__main__":
    unittest.main()
