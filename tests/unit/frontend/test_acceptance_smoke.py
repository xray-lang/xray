"""Exercise the reader with synthetic temporary receipts, never a product score."""
from __future__ import annotations

from collections import Counter
from copy import deepcopy
import json
from pathlib import Path
import sys
import tempfile
import unittest
from unittest import mock

ROOT = Path(__file__).resolve().parents[3]
sys.path.insert(0, str(ROOT / "scripts"))
import acceptance_inputs as inputs
from acceptance_smoke import read_smoke

# The reader must hold a refused program to its recorded diagnostic even while
# the checkout lists none, so both cases of this one are read as refused.
REFUSED = "demos/01-basics/hello.xr"


def _with_refusal(load):
    def cases(*args):
        rows = deepcopy(load(*args))
        for case in rows:
            if case["path"] == REFUSED:
                case.update(expect="gap", exit_code=1, stdout="tests/smoke/expected/empty.txt",
                            gap=dict(feature="F02", first_diagnostic=REFUSED + ":1:1: synthetic refusal"))
        return rows
    return cases


def _catalog(case, smoke, logs, invoke, vm):
    native = case["mode"] == "build-run"
    engine = "native" if native else "vm"
    crypto = "crypto_suite" in case
    prefix = "crypto" if crypto else "suite"
    wanted = (smoke.expected_crypto_catalog if crypto else smoke.expected_catalog)(case, ROOT)
    hashes = {}
    suites = []
    for i, item in enumerate(wanted["suites"] if crypto else [wanted]):
        entries = [dict(e, function=n + 1) for n, e in enumerate(item["entries"])]
        stem = f"crypto_suite_{i}" if crypto else "suite"
        stage = f"crypto-suite-{i}" if crypto else "suite"
        passing = [f"TEST {e['name']} PASS" for e in entries if e["role"] == 1]
        skipped = len(entries) - len(passing)
        passing.append(f"original catalog: {len(passing)} PASS, {skipped} SKIP")
        part_path = logs / f"{stem}-{engine}.json"
        generated = vm / (stem + ".c")
        if native:
            executable = logs / (stem if crypto else "suite-native")
            invoke(stage + ("-build" if crypto else "-compile"), ["test-compiler", generated, "-o", executable])
            command = [executable, part_path]
        else:
            generated.write_bytes(b"/* sample */\n")
            command = ["lir_test_suite_vm", ROOT, ROOT / "stdlib", item["source"], generated, part_path]
        hashes[stem + ".c"] = inputs.digest(b"/* sample */\n")
        invoke(stage + "-" + engine, command, ("\n".join(passing) + "\n").encode())
        if crypto:
            part = dict(item, entries=entries, schema=1, passed=len(entries), skipped=0, failed=0)
            (logs / f"{stem}-{engine}.json").write_bytes(json.dumps(part).encode())
            suites.append(dict(item, entries=[dict(e, executed=True, passed=True) for e in entries]))
        else:
            actual = dict(item, entries=entries)
    if crypto:
        actual = dict(schema=1, suites=suites, discovered=67, executed=67, passed=67, skipped=0, failed=0)
    report = logs / f"{prefix}-{engine}.json"
    report.write_bytes(json.dumps(actual).encode())
    return dict(status="pass", executed=True, matches_vm=native, engine=engine, catalog=actual,
                report=str(report), report_sha256=inputs.digest(report.read_bytes()),
                generated_c_sha256=hashes if crypto else hashes["suite.c"])


def _record(smoke, case, spec, binary, folder, index, directories):
    work = folder / f"case-{index}"
    logs = folder / "run-test" / f"{index:03d}"
    logs.mkdir(parents=True)
    commands = []

    def invoke(stage, args, stdout=b"", stderr=b"", exit_code=0):
        commands.append(dict(stage=stage, argv=list(map(str, args)), timed_out=False, exit_code=exit_code,
                             stdout_sha256=inputs.digest(stdout), stderr_sha256=inputs.digest(stderr)))
        (logs / f"{stage}.stdout").write_bytes(stdout)
        (logs / f"{stage}.stderr").write_bytes(stderr)

    native = case["mode"] == "build-run"
    copied = spec.text is not None or "session" in case
    source = work / "source.xr" if copied else ROOT / spec.path
    name = case["path"]
    diagnostic = case.get("gap", {}).get("first_diagnostic", "")
    stderr = (diagnostic + "\n").encode() if diagnostic else b""
    expected = (ROOT / case["stdout"]).read_bytes()
    program = [work / "program"] if native else [binary, "run", source]
    if native:
        invoke("build", [binary, "build", source, "-o", program[0]], b"", stderr, case["exit_code"])
    if not native or case["expect"] == "pass":
        invoke("run", program, expected, stderr, case["exit_code"])
    data = (ROOT / spec.path).read_bytes() if spec.text is None else spec.text.encode()
    row = dict(id=case["id"], source_sha256=inputs.digest(data), log_directory=str(logs), executed=True, commands=commands,
               group="native" if native else spec.group, status=case["expect"], exit_code=case["exit_code"],
               first_diagnostic=diagnostic)
    if name in smoke.SINGLE_WORKER_BYTE_CASES:
        invoke("single-worker", program, expected)
        row["byte_receipt"] = dict(workers=1, stage="single-worker", status="pass")
    for key in ("crypto_suite", "suite"):
        if key in case:
            row[key] = _catalog(case, smoke, logs, invoke, directories[case["path"]])
    return row


class ReceiptTests(unittest.TestCase):
    @classmethod
    def setUpClass(cls):
        temporary = tempfile.TemporaryDirectory()
        cls.addClassCleanup(temporary.cleanup)
        folder = Path(temporary.name).resolve()
        cls.binary = folder / "mock-binary"
        cls.binary.write_bytes(b"synthetic test input only")
        cls.path = folder / "test-report.json"
        smoke = inputs.run_smoke
        refused = mock.patch.object(smoke, "load_cases", _with_refusal(smoke.load_cases))
        refused.start()
        cls.addClassCleanup(refused.stop)
        sources, cases, original = inputs.smoke_manifest(ROOT)
        _, pairs, fixed, _ = inputs._smoke(ROOT)
        programs = []
        for name, source in sources.items():
            key = "import:" + Path(name).stem if source.group == "stdlib" else name
            data = source.text.encode() if source.text is not None else (ROOT / name).read_bytes()
            programs.append(dict(id=key, path=name if source.text is None else None, text=source.text,
                                 group=source.group, sha256=inputs.digest(data), smoke_ids=pairs[name],
                                 fixed_ids=fixed.get(name, [])))
        cls.core = dict(head=inputs._git(ROOT, "rev-parse", "HEAD").strip(), programs=programs, support=[])
        cls.identity = dict(commit=cls.core["head"], product="xray-lang", buildProfile="synthetic",
                            features=["vm", "aot"], dirty=False)
        directories = {c["id"]: folder / "run-test" / f"{i:03d}" for i, c in enumerate(cases)}
        rows = [_record(smoke, case, sources[case["path"]], cls.binary, folder, i, directories)
                for i, case in enumerate(cases)]
        counts = Counter(row["status"] for row in rows)
        cls.original = dict(schema=1, gate="pass", binary=str(cls.binary), identity=cls.identity, cases=rows,
                            binary_sha256=inputs.digest(cls.binary.read_bytes()),
                            manifest_sha256=inputs.digest((ROOT / "tests/smoke/cases.json").read_bytes()),
                            original_baseline_sha256=inputs.digest((ROOT / "tests/smoke/original-baseline.json").read_bytes()),
                            counts={key: counts[key] for key in ("pass", "fail", "gap", "not_run")},
                            single_worker_byte_failures=0, metrics=smoke.fixed_metrics(original, cases, rows))

    def setUp(self):
        self.data = deepcopy(self.original)
        self.by_id = {r["id"]: r for r in self.data["cases"]}

    def read(self, core=None):
        self.path.write_bytes(json.dumps(self.data).encode())
        return read_smoke(ROOT, core or self.core, self.binary, self.path, self.identity)

    def test_recompute_all_identities_without_reading_a_claim_as_a_score(self):
        result = self.read()
        self.assertEqual(result["metrics"]["original_total"], 59)
        self.assertEqual(len(result["programs"]), len(self.core["programs"]))
        self.assertEqual(result["metrics"], self.original["metrics"])
        self.assertTrue(result["binary_hash_recorded"])
        self.assertTrue(result["source_hashes_recorded"])
        self.data["metrics"]["original_pass"] += 1
        with self.assertRaisesRegex(ValueError, "metrics differ"):
            self.read()

    def test_missing_receipt_hashes_never_earn_credit(self):
        for key in ("binary_sha256", "manifest_sha256", "original_baseline_sha256"):
            with self.subTest(key=key):
                original = self.data.pop(key)
                with self.assertRaises(ValueError):
                    self.read()
                self.data[key] = original
        self.data["cases"][0].pop("source_sha256")
        with self.assertRaisesRegex(ValueError, "stale source"):
            self.read()

    def test_gate_state_missing_run_and_wrong_executable(self):
        for key, value in (("gate", "running"), ("gate", "fail"), ("binary", "other"),
                           ("binary_sha256", "0" * 64), ("manifest_sha256", "0" * 64),
                           ("original_baseline_sha256", "0" * 64), ("cases", self.data["cases"][:-1])):
            original = self.data[key] if key in self.data else None
            with self.subTest(key=key, value=type(value)), self.assertRaises(ValueError):
                self.data[key] = value
                self.read()
            if original is None:
                del self.data[key]
            else:
                self.data[key] = original

    def test_changed_checkout_or_generated_input_is_rejected(self):
        core = deepcopy(self.core)
        core["head"] = "1" * 40
        with self.assertRaisesRegex(ValueError, "different source"):
            self.read(core)
        core = deepcopy(self.core)
        next(p for p in core["programs"] if p["group"] == "readme")["text"] = "print(123)\n"
        with self.assertRaisesRegex(ValueError, "source identity"):
            self.read(core)
        self.data["cases"][0]["source_sha256"] = "2" * 64
        with self.assertRaisesRegex(ValueError, "stale source"):
            self.read()

    def test_initializer_only_and_partial_crypto_catalog_are_rejected(self):
        demo = self.by_id["demos/07-advanced/testing.xr"]
        removed = demo["commands"].pop()
        with self.assertRaisesRegex(ValueError, "command sequence"):
            self.read()
        demo["commands"].append(removed)
        crypto = self.by_id["demos/07-advanced/crypto_entropy.xr"]
        crypto["crypto_suite"]["catalog"]["suites"].pop()
        with self.assertRaisesRegex(ValueError, "suite report"):
            self.read()

    def test_wrong_first_diagnostic_or_timeout_is_rejected(self):
        row = self.by_id[REFUSED]
        self.assertEqual(row["status"], "gap")
        row["first_diagnostic"] = "different"
        with self.assertRaises(ValueError):
            self.read()
        self.data["cases"][0]["commands"][0]["timed_out"] = True
        with self.assertRaisesRegex(ValueError, "timeout"):
            self.read()

    def test_rehashed_wrong_channel_trace_still_fails(self):
        row = self.by_id["demos/05-concurrency/channels.xr"]
        stdout = Path(row["log_directory"]) / "run.stdout"
        self.addCleanup(stdout.write_bytes, stdout.read_bytes())
        stdout.write_bytes(b"fabricated fanout\n")
        row["commands"][0]["stdout_sha256"] = inputs.digest(stdout.read_bytes())
        with self.assertRaisesRegex(ValueError, "complete traces"):
            self.read()

    def test_single_worker_streams_are_not_inferred_from_normal_run(self):
        row = self.by_id["native:demos/05-concurrency/goroutines.xr"]
        row["commands"][-1]["stdout_sha256"] = inputs.digest(b"changed\n")
        with self.assertRaisesRegex(ValueError, "single-worker: stale stdout"):
            self.read()

    def test_generated_c_and_native_catalog_must_be_the_same_products(self):
        row = self.by_id["native:demos/07-advanced/crypto_entropy.xr"]
        row["crypto_suite"]["generated_c_sha256"]["crypto_suite_0.c"] = "0" * 64
        with self.assertRaisesRegex(ValueError, "generated C differs"):
            self.read()

    def test_substituted_native_source_is_not_accepted(self):
        row = self.by_id["native:demos/07-advanced/testing.xr"]
        row["commands"][-2]["argv"][1] = "other.c"
        with self.assertRaisesRegex(ValueError, "VM projection"):
            self.read()

    def test_a_server_example_must_run_as_the_copy_of_its_own_case(self):
        name = "demos/06-networking/http_server.xr"
        vm, build = self.by_id[name]["commands"][0], self.by_id["native:" + name]["commands"][0]
        folder = Path(vm["argv"][2]).parent.parent
        for command, wrong, reason in (
                (vm, ROOT / name, "wrong generated source"),
                (vm, folder / "elsewhere/source.xr", "wrong generated source"),
                (vm, folder / "case-0/other.xr", "wrong generated source"),
                (build, folder / "case-none/source.xr", "different generated source directory")):
            with self.subTest(stage=command["stage"], wrong=wrong.name):
                original, command["argv"][2] = command["argv"][2], str(wrong)
                with self.assertRaisesRegex(ValueError, reason):
                    self.read()
                command["argv"][2] = original
        self.read()


if __name__ == "__main__":
    unittest.main()
