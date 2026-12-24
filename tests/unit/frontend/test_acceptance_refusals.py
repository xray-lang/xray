"""Bind both versions of a refusal to independent compiler executions."""
import base64
import hashlib
from collections import Counter
from copy import deepcopy
import os
from pathlib import Path
import sys
import tempfile
import unittest
from unittest.mock import patch

sys.path.insert(0, str(Path(__file__).resolve().parents[3] / "scripts"))
import acceptance_corpus as gate
import acceptance_refusals as refusals
import check_generated_c_size as size
from test_acceptance_corpus import observation, program, stage, trace_stage

ROOT = gate.ROOT
OLD = ROOT.parent / "old-xray"
EXE = ".exe" if os.name == "nt" else ""
SOURCE = "tests/fixtures/lir_cli/array_capacity/capacity_argument.xr"
LOWERING = "tests/fixtures/lir_cli/array_lower/reject_string_capture_write.xr"
UNCHANGED = "tests/fixtures/lir_cli/array_capacity/capacity_collection_hint.xr"
STAGES = ("check", "vm", "build", "emit")


def compiler(root):
    return root / "build" / ("xray" + EXE)


def capture(key, prior):
    rule = refusals.RULES[key]
    item = program(key, sha256=rule["sha256"])
    root = OLD if prior else ROOT
    if prior:
        item["probe_root"] = str(ROOT)
    row = observation(item)
    diagnostic = rule["prior" if prior else "current"]
    source_error = ": error:" in diagnostic
    path = str(ROOT / key)
    temp = root / "tmp"
    product = temp / "xa-unit" / "link-unit" / ("program" + EXE)
    commands = (["check", path], ["run", path], ["build", path, "-o", str(product)],
                ["build", "-c", path, "-o", str(temp / "xc-unit" / "program.c")])
    for index, (name, argv) in enumerate(zip(STAGES, commands, strict=True)):
        accepted = name == "check" and not source_error
        status = "pass" if accepted else "rejected" if source_error else "failure"
        record = stage(status=status, code=int(not accepted), message="" if accepted else key + diagnostic)
        number = (10 if prior else 20) + index
        record.update(argv=[str(compiler(root)), *argv], pid=number, start_ns=number * 1_000_000_000)
        trace_stage(record, b"", b"" if accepted else (path + diagnostic + "\n").encode())
        if name in {"build", "emit"}:
            record["output_absent"] = True
        row[name] = record
    row["native"] = {"status": "not_run", "reason": "build failed"}
    generated = dict(row.pop("emit"), id=key)
    return item, row, generated


def pair(key, emission=False):
    previous, prior, old_c = capture(key, True)
    source, current, new_c = capture(key, False)
    return previous, old_c if emission else prior, source, new_c if emission else current


class RefusalTests(unittest.TestCase):
    def test_pinned_tree_determines_which_programs_are_supplemental(self):
        revision = "4" * 40
        old = [capture(key, True)[1] for key in refusals.RULES]
        current = [capture(key, False)[1] for key in refusals.RULES]
        entries = []
        for key in refusals.RULES:
            raw = (ROOT / key).read_bytes()
            oid = hashlib.sha1(f"blob {len(raw)}\0".encode() + raw).hexdigest()
            entries.append(f"100644 blob {oid}\t{key}\0")
        with patch.object(gate.inputs, "_git", return_value=""):
            gate.verify_refusal_origins(revision, old)
            same = next(r for r in old if r["id"] == UNCHANGED)
            same["probe_root"] = str(OLD)
            with self.assertRaises(ValueError):
                gate.verify_refusal_origins(revision, old)
            del same["probe_root"]
            with self.assertRaises(ValueError):
                gate.verify_refusal_origins(revision, old)
        with patch.object(gate.inputs, "_git", return_value="".join(entries)):
            gate.verify_refusal_origins(revision, current)
            with self.assertRaises(ValueError):
                gate.verify_refusal_origins(revision, old)

    def test_capture_uses_the_same_fixture_with_each_compiler_and_its_library(self):
        with tempfile.TemporaryDirectory() as temp:
            work = Path(temp).resolve()
            (work / "baseline" / "stdlib").mkdir(parents=True)
            for key in (SOURCE, LOWERING):
                for old, root in ((True, work / "baseline"), (False, ROOT)):
                    item, expected, expected_c = capture(key, old)
                    expected["emit"] = expected_c
                    calls = []

                    def child(argv, *, env, stderr, on_started, **kwargs):
                        name = STAGES[len(calls)]
                        calls.append(name)
                        self.assertEqual(argv[0], str(compiler(root)))
                        self.assertIn(str(ROOT / key), argv)
                        self.assertEqual(env["XRAY_STDLIB_PATH"], str(root / "stdlib"))
                        on_started(expected[name]["pid"])
                        stderr.write(base64.b64decode(expected[name]["stderr_base64"]))
                        return expected[name]["exit_code"]

                    with patch.object(gate.runner, "run_child", child):
                        row = gate.runner._run(root, item, compiler(root), root / "stdlib",
                                               30, work, gate.runner.STAGES, 1)
                        generated = size.compile_one(item, root=root, binary=compiler(root), scratch=work, jobs=1)
                    self.assertEqual(tuple(calls), STAGES)
                    refusals.verify_program(row, root, compiler(root))
                    refusals.verify_emission(item, generated, root, compiler(root))

    def test_reviewed_inventory_and_exact_four_commands_on_both_compilers(self):
        self.assertEqual(len(refusals.RULES), 17)
        self.assertEqual(Counter(": error:" in r["current"] for r in refusals.RULES.values()),
                         {True: 15, False: 2})
        self.assertEqual(refusals.RULES[SOURCE]["prior"],
                         ":1:44: error: E0352: this value has another type than this place needs")
        self.assertEqual(refusals.RULES[SOURCE]["current"],
                         ":1:44: error: E0352: this value has another type than this place needs: `string` instead of `i64`")
        self.assertEqual(refusals.RULES[LOWERING]["current"],
                         ":3:11: String closure capture requires read-only access is not supported by LIR lowering yet")
        inputs, probes, rows = [], [], []
        for key, rule in refusals.RULES.items():
            with self.subTest(key=key):
                self.assertEqual(gate.sha256(ROOT / key), rule["sha256"])
                previous, prior, before_c = capture(key, True)
                source, current, after_c = capture(key, False)
                for root, item, row, generated in ((OLD, previous, prior, before_c),
                                                   (ROOT, source, current, after_c)):
                    refusals.verify_program(row, root, compiler(root))
                    refusals.verify_emission(item, generated, root, compiler(root))
                    gate.validate({"programs": [item], "groups": {"source": 1}}, [row], root, compiler(root))
                    self.assertEqual(size.emission_command(item, generated, root)[0], str(compiler(root)))
                    size.verify_failure(generated, row, size.source_root(item, root), {key})
                refusals.verify_transition(previous, prior, source, current)
                refusals.verify_transition(previous, before_c, source, after_c, emission=True)
                inputs.append(source)
                probes.append(prior)
                rows.append(current)
        refusals.require_inventory(inputs)
        with self.assertRaises(ValueError):
            refusals.require_inventory(inputs[:-1])
        self.assertEqual(gate.runner.compare(probes, rows), [])
        before = gate.runner.summarize(probes)
        after = gate.runner.summarize(rows)
        self.assertEqual((before["programs"], before["check"]), (0, 0))
        self.assertCountEqual(before["supplemental"], refusals.RULES)
        self.assertEqual((after["programs"], after["check"]), (17, 2))
        self.assertEqual(after["supplemental"], [])
        for totals in (before, after):
            for name in ("vm", "build", "native", "agreement", "equal", "semantic_pairs"):
                self.assertEqual(totals[name], 0, name)
        probes[0]["build"]["output_absent"] = False
        self.assertTrue(gate.runner.compare(probes, rows))

    def test_replayed_refusals_add_no_generated_bytes_or_matched_functions(self):
        cli = dict(target="synthetic", buildProfile="Release")
        good = program("ok.xr", aliases=[])
        result = dict(id=good["id"], status="pass", bytes=20, normalized_bytes=15,
                      functions={"body": {"offset": 0, "bytes": 12, "shape": "body", "signature": "body"}})

        def report(old):
            inputs, rows = [good], [result]
            for key in (SOURCE, LOWERING):
                item, observation_row, generated = capture(key, old)
                generated["peer_launches"] = [[observation_row[s]["start_ns"], observation_row[s]["pid"]]
                                              for s in refusals.STAGES]
                inputs.append(dict(item, aliases=[]))
                rows.append(generated)
            return cli, inputs, rows

        before, after = report(True), report(False)
        summary, errors = size.compare(before, after)
        self.assertEqual(errors, [])
        self.assertEqual(summary["reviewed_refusals"], {"source": [SOURCE], "lowering": [LOWERING]})
        self.assertEqual(summary["functions"]["matched"], 1)
        self.assertEqual(summary["newly_generated"]["generated"], 0)
        for side in ("before", "after"):
            self.assertEqual(summary[side]["generated"], 1)
            self.assertEqual(summary[side]["normalized_bytes"], 15)
        for left, right in ((before, after), (after, before)):
            for launch in right[2][-1]["peer_launches"]:
                mutated = deepcopy(left)
                mutated[2][-1].update(start_ns=launch[0], pid=launch[1])
                with self.assertRaisesRegex(ValueError, "reused refusal"):
                    size.compare(mutated, right) if left is before else size.compare(right, mutated)
        after[2][-1]["exit_code"] = 0
        with self.assertRaises(ValueError):
            size.compare(before, after)

    def test_each_original_is_required_even_if_the_other_commands_agree(self):
        for key in (SOURCE, LOWERING):
            for name in STAGES:
                emission = name == "emit"
                original = pair(key, emission)
                for side in (1, 3):
                    fields = ("argv", "pid", "start_ns", "stdout_base64", "stderr_base64",
                              "stdout_bytes", "stderr_bytes", "stdout_sha256", "stderr_sha256",
                              "exit_code", "first_diagnostic", "status", "seconds")
                    if name in ("build", "emit"):
                        fields += ("output_absent",)
                    for field in fields:
                        args = deepcopy(original)
                        record = args[side] if emission else args[side][name]
                        del record[field]
                        with self.subTest(key=key, side=side, stage=name, field=field), \
                                self.assertRaises(ValueError):
                            refusals.verify_transition(*args, emission=emission)

    def test_recomputed_hashes_cannot_hide_extra_output_or_a_different_source(self):
        for key in (SOURCE, LOWERING):
            for name in STAGES:
                emission = name == "emit"
                for side in (1, 3):
                    for change in ("stdout", "tail", "path", "newline"):
                        args = pair(key, emission)
                        record = args[side] if emission else args[side][name]
                        error = base64.b64decode(record["stderr_base64"])
                        if change == "tail":
                            error += b"second diagnostic\n"
                        elif change == "path":
                            error = b"other/" + error
                        elif change == "newline":
                            error = error[:-1] if error else b"\n"
                        trace_stage(record, b"extra" if change == "stdout" else b"", error)
                        with self.subTest(key=key, side=side, stage=name, change=change), \
                                self.assertRaises(ValueError):
                            refusals.verify_transition(*args, emission=emission)

    def test_other_version_diagnostic_is_invalid_even_with_consistent_raw_bytes(self):
        for key in (SOURCE, UNCHANGED):
            for name in STAGES:
                emission = name == "emit"
                args = pair(key, emission)
                record = args[3] if emission else args[3][name]
                wrong = refusals.RULES[key]["prior"]
                self.assertNotEqual(wrong, refusals.RULES[key]["current"])
                record["first_diagnostic"] = key + wrong
                trace_stage(record, b"", (str(ROOT / key) + wrong + "\n").encode())
                with self.subTest(key=key, stage=name), self.assertRaises(ValueError):
                    refusals.verify_transition(*args, emission=emission)

    def test_only_the_baseline_may_have_the_earlier_text(self):
        for key in (SOURCE, LOWERING):
            _, row, generated = capture(key, True)
            del row["probe_root"]
            item = program(key, sha256=refusals.RULES[key]["sha256"])
            changed = refusals.RULES[key]["prior"] != refusals.RULES[key]["current"]
            here = [gate.ROOT, compiler(OLD)]
            refusals.verify_program(row, *here, earlier=True)
            refusals.verify_emission(item, generated, *here, earlier=True)
            if changed:
                with self.assertRaises(ValueError):
                    refusals.require_current([row])
                with self.assertRaises(ValueError):
                    refusals.verify_program(row, *here)
            else:
                refusals.require_current([row])
            refusals.require_current([capture(key, False)[1]])

    def test_changed_outcome_or_incomplete_call_is_never_a_refusal(self):
        for key in (SOURCE, LOWERING):
            for name in STAGES:
                emission = name == "emit"
                variants = [dict(exit_code=True), dict(exit_code=-6), dict(status="timeout"),
                            dict(first_diagnostic="wrong"), dict(stderr_sha256="0" * 64),
                            dict(stdout_bytes=10), dict(sanitizer="runtime error"), dict(pid=0),
                            dict(start_ns=-1), dict(seconds=float("nan"))]
                if name in ("build", "emit"):
                    variants.append(dict(output_absent=False))
                for fields in variants:
                    args = pair(key, emission)
                    record = args[3] if emission else args[3][name]
                    record.update(fields)
                    with self.subTest(key=key, stage=name, fields=fields), self.assertRaises(ValueError):
                        refusals.verify_transition(*args, emission=emission)
        for field in ("check", "vm", "build", "native"):
            args = pair(SOURCE)
            args[1][field] = None
            with self.subTest(field=field), self.assertRaises(ValueError):
                refusals.verify_transition(*args)

    def test_command_source_compiler_and_output_are_bound_to_the_checkout(self):
        for old, root in ((True, OLD), (False, ROOT)):
            item, row, generated = capture(LOWERING, old)
            for name in STAGES:
                record = generated if name == "emit" else row[name]
                for index, arg in ((0, str(root / "other")), (1, "test"), (-1, "../program")):
                    wrong = deepcopy(record)
                    wrong["argv"][index] = arg
                    with self.subTest(old=old, stage=name, index=index), self.assertRaises(ValueError):
                        if name == "emit":
                            refusals.verify_emission(item, wrong, root, compiler(root))
                        else:
                            refusals.verify_program(dict(row, **{name: wrong}), root, compiler(root))
            with self.assertRaises(ValueError):
                refusals.verify_emission(item, dict(generated, id=SOURCE), root, compiler(root))
            wrong = deepcopy(generated)
            wrong["argv"].remove("-c")
            with self.assertRaises(ValueError):
                refusals.verify_emission(item, wrong, root, compiler(root))
        args = pair(SOURCE, True)
        args[1]["argv"][3] = None
        with self.assertRaises(ValueError):
            refusals.verify_transition(*args, emission=True)

    def test_reused_execution_is_invalid_even_when_the_diagnostic_is_unchanged(self):
        for name in STAGES:
            emission = name == "emit"
            args = pair(UNCHANGED, emission)
            old, new = (args[1], args[3]) if emission else (args[1][name], args[3][name])
            new.update(pid=old["pid"], start_ns=old["start_ns"])
            with self.subTest(stage=name), self.assertRaises(ValueError):
                refusals.verify_transition(*args, emission=emission)
        args = pair(SOURCE)
        args[1]["vm"].update(pid=args[1]["check"]["pid"], start_ns=args[1]["check"]["start_ns"])
        with self.assertRaises(ValueError):
            refusals.verify_transition(*args)

    def test_only_the_reviewed_input_can_introduce_a_refusal(self):
        for fields in (dict(id="other.xr", path="other.xr"), dict(sha256="0" * 64),
                       dict(path=LOWERING), dict(group="regression"), dict(workers=3), dict(workers=2.0),
                       dict(args=["x"]), dict(stdin="case.stdin"), dict(stdin_sha256="0" * 64),
                       dict(test=True), dict(fixed_ids=["fixed"]), dict(smoke_ids=["smoke"]),
                       dict(oracle={"exit": 1})):
            for emission in (False, True):
                args = pair(SOURCE, emission)
                for i in (0, 2):
                    args[i].update(fields)
                    if not emission:
                        args[i + 1].update(fields)
                with self.subTest(fields=fields, emission=emission), self.assertRaises(ValueError):
                    refusals.verify_transition(*args, emission=emission)
        for index in (0, 1, 2, 3):
            args = pair(UNCHANGED)
            if index < 2:
                del args[index]["probe_root"]
            else:
                args[index]["probe_root"] = str(ROOT)
            with self.subTest(index=index), self.assertRaises(ValueError):
                refusals.verify_transition(*args)


if __name__ == "__main__":
    unittest.main()
