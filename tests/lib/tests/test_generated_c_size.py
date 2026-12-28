"""Exercise generated C accounting without compiling or running a program."""
import base64
from copy import deepcopy
from hashlib import sha256
import json
from pathlib import Path
import sys
import tempfile
from types import SimpleNamespace
import unittest
from unittest.mock import patch

from _support import load_module


size = load_module("generated_c_size", Path(__file__).resolve().parents[3] / "scripts/check_generated_c_size.py")
from acceptance_runner import _input as runner_input, input_changes
C = b"static int f(void) { return 1; }\n"
CLI = {"target": "host", "buildProfile": "Release"}
CHECKOUT = Path(__file__).resolve().parent / "source"
BINARY = CHECKOUT / "build" / "xray"


def invocation(key, *, path=None, work=None):
    if work is None:
        work = CHECKOUT.parent / "generated-c" / ("xc-" + sha256(key.encode()).hexdigest()[:8])
    source_path = work / "source.xr" if path is None else CHECKOUT / path
    return [str(BINARY), "build", "-c", str(source_path), "-o", str(work / "program.c")]


def streams(stdout, stderr):
    return dict(stdout_bytes=len(stdout), stdout_sha256=sha256(stdout).hexdigest(),
                stderr_bytes=len(stderr), stderr_sha256=sha256(stderr).hexdigest())


def success(output):
    return dict(status="pass", first_diagnostic="", exit_code=0, seconds=0.125,
                **streams(f"Generated: {output}\n".encode(), b""))


def generated(key, raw=C, *, path=None, work=None):
    argv = invocation(key, path=path, work=work)
    return dict(id=key, argv=argv, **success(argv[-1]), **size.inspect_c(raw))


def program(*definitions):
    """Definitions as symbol, name in the report list or None, and body."""
    listed = b"".join(b'    { (void (*)(void))%s, "%s", %d },\n' % (s, n, len(n)) for s, n, _ in definitions if n)
    return b"".join(b"static int %s(void) { %s }\n" % (s, body) for s, _, body in definitions) + (
        b"static const XrtFunctionName xrl_functions[] = {\n" + listed + b"};\n")


def rejection():
    key = "demo.xr"
    suffix = ":2:4: error[E0331]: unknown name"
    raw = f"{CHECKOUT / key}{suffix}\n    use(missing)\n        ^~~~~~~\n".encode()
    record = dict(status="rejected", first_diagnostic=key + suffix, exit_code=1, seconds=0.25,
                  **streams(b"", raw))
    row = dict(record, id=key, argv=invocation(key, path=key))
    peer = dict(id=key, path=key, check=record.copy(), build=record.copy(), vm=record.copy(),
                native=dict(status="not_run", reason="build failed"))
    return row, peer


def source(key, group="source"):
    return dict(id=key, group=group, sha256=sha256(key.encode()).hexdigest(),
                path=None, text=key, aliases=[], args=[], stdin=None,
                stdin_sha256=sha256(b"").hexdigest(), test=False)


def snapshot(*rows):
    return CLI, [source(row["id"]) for row in rows], list(rows)


def refusal_pair(key, *, probe):
    rule = size.refusals.RULES[key]
    root = size.ROOT if probe else CHECKOUT
    program = dict(source(key), path=key, text=None, sha256=rule["sha256"], args=[], stdin=None,
                   stdin_sha256=sha256(b"").hexdigest(), smoke_ids=[], fixed_ids=[])
    if probe:
        program["probe_root"] = str(root)
    suffix = rule["prior" if probe else "current"]
    raw = (str(root / key) + suffix + "\n").encode()
    argv = invocation(key, path=key)
    argv[3] = str(root / key)
    row = dict(id=key, status="rejected" if ": error:" in suffix else "failure", exit_code=1,
               argv=argv, first_diagnostic=key + suffix, pid=17, start_ns=100 if probe else 200,
               stdout_base64="", stderr_base64=base64.b64encode(raw).decode("ascii"),
               output_absent=True, seconds=0.25, **streams(b"", raw))
    return program, row


class Parsing(unittest.TestCase):
    def test_declarations_and_quoted_braces(self):
        raw = br'''#define LBRACE {
static int f(void);
static const int values[] = {1,2};
typedef struct { void (*call)(int); } Call;
static int f(void) {
    if (1) { return '{'; }
    /* } */
    return 0;
}
struct Result *g(void (*call)(int)) {
    print("} \" {"); // {
    return NULL;
}
'''
        report = size.inspect_c(raw)
        self.assertEqual(set(report["functions"]), {"f", "g"})
        start = raw.index(b"static int f(void) {")
        end = raw.index(b"\nstruct Result")
        self.assertEqual(report["functions"]["f"], {
            "offset": start, "bytes": end - start, "shape": size.text_shape(raw[start:end]),
            "signature": size.text_shape(b"static int f(void)")})
        self.assertEqual(report["bytes"], len(raw))
        self.assertEqual(report["normalized_bytes"], len(raw))
        self.assertEqual(report["sha256"], sha256(raw).hexdigest())

    def test_malformed_c_does_not_count_as_a_shrink(self):
        for raw in (b"", b"int f(void);", C + C, C + b"int g(void) {", C + b"}", C + b"partial"):
            with self.subTest(raw=raw), self.assertRaises(ValueError):
                size.inspect_c(raw)

    def test_only_location_table_prefix_and_length_are_normalized(self):
        def inspect(prefix, literal):
            path = (prefix + "/a.xr").encode()
            raw = (b"static const XrtSourceLocation xrl_locations[] = {\n"
                   b'    { "' + path + b'", ' + str(len(path)).encode() + b", 0 },\n};\n"
                   b'const char *p = "' + literal + b'";\n' + C)
            return size.inspect_c(raw, (Path(prefix),))

        before = inspect("/src", b"/src/a.xr")
        after = inspect("/much/longer/location", b"/src/a.xr")
        self.assertNotEqual(before["bytes"], after["bytes"])
        self.assertEqual(before["normalized_bytes"], after["normalized_bytes"])
        dynamic = inspect("/much/longer/location", b"/much/longer/location/a.xr")
        self.assertGreater(dynamic["normalized_bytes"], after["normalized_bytes"])

    def test_source_name_map_and_escaped_paths(self):
        raw = (b"static const XrtFunctionName xrl_functions[] = {\n"
               b'    { (void (*)(void))f, "<" "init" ">", 6 },\n};\n' + C)
        self.assertEqual(size.inspect_c(raw)["functions"]["f"]["source_name"], "<init>")
        self.assertEqual(size.unquote(br'"C:\\src\\\346\225\260"'), "C:\\src\\数".encode())
        with self.assertRaisesRegex(ValueError, "missing source function"):
            size.inspect_c(raw.replace(b"))f,", b"))ghost,"))
        with self.assertRaisesRegex(ValueError, "invalid source name"):
            size.inspect_c(raw.replace(b", 6 ", b", 7 "))


class Comparison(unittest.TestCase):
    def test_only_measured_refusal_pairs_are_listed_and_never_count_as_generated(self):
        def measurement(probe):
            _, programs, rows = snapshot(generated("same"))
            for key in sorted(size.refusals.RULES):
                spec, emitted = refusal_pair(key, probe=probe)
                emitted["peer_launches"] = [[emitted["start_ns"] + i, emitted["pid"]] for i in (1, 2, 3)]
                programs.append(spec)
                rows.append(emitted)
            return CLI, programs, rows

        before, after = measurement(True), measurement(False)
        report, failures = size.compare(before, after)
        self.assertFalse(failures)
        for kind, count in (("source", 15), ("lowering", 1)):
            keys = sorted(k for k in size.refusals.RULES if size.refusals.kind(k) == kind)
            self.assertEqual(len(keys), count)
            self.assertEqual(report["reviewed_refusals"][kind], keys)
        self.assertEqual(report["before"]["programs"], 1)
        self.assertEqual(report["after"]["programs"], 1)
        self.assertEqual(report["newly_generated"]["programs"], 0)
        self.assertEqual(report["new_ids"], [])
        for change in ({"start_ns": 100}, {"stderr_base64": ""}, {"output_absent": False}):
            modified = deepcopy(after)
            modified[2][1].update(change)
            with self.subTest(change=change), self.assertRaises(ValueError):
                size.compare(before, modified)
        with self.assertRaisesRegex(ValueError, "candidate"):
            size.compare(before, before)

    def test_incomplete_observations_are_not_a_comparable_pair(self):
        accepted = generated("same")
        refused, _ = rejection()
        complete = snapshot(accepted, refused)
        self.assertEqual(size.compare(complete, complete)[1], [])
        for status in ("timeout", "host_error", "sanitizer", "crash"):
            partial = snapshot(accepted, dict(refused, status=status, exit_code=None))
            for before, after in ((partial, partial), (partial, complete), (complete, partial)):
                with self.subTest(status=status, before=before is partial, after=after is partial):
                    with self.assertRaises(ValueError):
                        size.compare(before, after)

    def test_total_boundary_and_newly_generated_program(self):
        before = generated("same", C.ljust(100))
        rejected = dict(id="previously-rejected", status="rejected")
        for length, errors in ((110, 0), (111, 1)):
            with self.subTest(length=length):
                current = generated("same", C.ljust(length))
                new = generated("previously-rejected", C.ljust(1000))
                report, problems = size.compare(snapshot(before, rejected), snapshot(current, new))
                self.assertEqual(len(problems), errors)
                self.assertEqual(report["after"]["normalized_bytes"], length)
                self.assertEqual(report["newly_generated"]["normalized_bytes"], 1000)
                self.assertEqual(report["new_ids"], [new["id"]])

    def test_function_doubling_fails_when_total_is_unchanged(self):
        old = generated("case", C.ljust(200))
        length = old["functions"]["f"]["bytes"]
        for added, count in ((length - 1, 0), (length, 1), (length + 1, 1)):
            new = generated("case", C.replace(b"return", b" " * added + b"return").ljust(200))
            _, errors = size.compare(snapshot(old), snapshot(new))
            self.assertEqual(len(errors), count)
            if count:
                self.assertIn("case: f -> f", errors[0])

    def functions(self, before, after):
        report, errors = size.compare(snapshot(generated("case", program(*before).ljust(4000))),
                                      snapshot(generated("case", program(*after).ljust(4000))))
        return report["functions"], errors

    def test_identity_survives_renumbering_but_ambiguous_groups_fail(self):
        before = [(b"xrl_f7", b"main", b"return 1;")]
        _, errors = self.functions(before, [(b"xrl_f3", b"main", b"return 1; " * 9)])
        self.assertIn("xrl_f7 -> xrl_f3", errors[0])
        grown = [(b"xrl_f3", b"main", b"return 1; " * 9), (b"xrl_f4", b"main", b"return;")]
        _, errors = self.functions(before, grown)
        self.assertEqual(errors, ["case: ambiguous function identity: ('xrl_f#', 'main')",
                                  "case: xrl_f7 -> xrl_f3: 37 -> 118 C bytes"])
        # The same text settles which one is new.
        counts, errors = self.functions(before, [grown[0], (b"xrl_f4", b"main", b"return 2;")])
        self.assertEqual((counts, errors), ({"matched": 1, "removed": 0, "added": 1}, []))

    def test_functions_match_after_the_report_list_drops_their_names(self):
        bodies = (b"init", b"return 1;"), (b"init", b"return f(2);"), (b"init", b"while (g(3)) {}")
        before = [(b"xrl_f%d" % n, name, body) for n, (name, body) in enumerate(bodies)]
        for kept in range(3):
            after = [(symbol, name if n == kept else None, body) for n, (symbol, name, body) in enumerate(before)]
            with self.subTest(kept=kept):
                self.assertEqual(self.functions(before, after), ({"matched": 3, "removed": 0, "added": 0}, []))

    def test_nameless_functions_match_by_text_and_order_and_not_by_number(self):
        before = [(b"xrl_f1", None, b"return 1;"), (b"xrl_f2", None, b"return f(2);"),
                  (b"xrl_edge_2_1_1", None, b"return e(xrl_f1);"), (b"xrl_f3", None, b"while (g(3)) {}")]
        # A new function moves every number, and the one after the edge grows.
        after = [(b"xrl_f1", None, b"for (;;) h(1);"), (b"xrl_f2", None, b"return 1;"),
                 (b"xrl_f3", None, b"return f(2);"), (b"xrl_edge_3_1_1", None, b"return e(xrl_f2);"),
                 (b"xrl_f4", None, b"while (g(3)) {}")]
        self.assertEqual(self.functions(before, after), ({"matched": 4, "removed": 0, "added": 1}, []))
        after[-1] = (b"xrl_f4", None, b"while (g(3)) {} " * 9)
        counts, errors = self.functions(before, after)
        self.assertEqual(counts, {"matched": 4, "removed": 0, "added": 1})
        self.assertEqual(len(errors), 1)
        self.assertIn("case: xrl_f3 -> xrl_f4: ", errors[0])

    def test_a_crowd_of_equal_functions_matches_without_comparing_all_pairs(self):
        def crowd(first, text, *more):
            names = [first, *(f"xrl_f{n}" for n in range(size.EXACT_ALIGNMENT)), *more]
            return {name: {"offset": n, "bytes": 9, "shape": text if name.startswith("xrl_f") else name,
                           "signature": "f" if name.startswith("xrl_f") else name} for n, name in enumerate(names)}

        class Recorded(size.SequenceMatcher):
            def get_matching_blocks(self):
                positions.append(max(map(len, self.b2j.values()), default=0))
                return super().get_matching_blocks()

        for text in ("same", "changed"):
            positions = []
            with self.subTest(text=text), patch.object(size, "SequenceMatcher", Recorded):
                pairs, ambiguous = size.match_functions(crowd("old", "same"), crowd("new", text, "last"))
                self.assertEqual((len(pairs), ambiguous), (size.EXACT_ALIGNMENT, []))
                self.assertLess(max(positions), size.EXACT_ALIGNMENT // 10)

    def test_numbers_that_the_compiler_puts_into_a_name_do_not_identify_a_function(self):
        for form in (b"xrt_json_encode_union_%d", b"xrt_nullable_enum_%d_equal", b"class_dispatch_%d_1", b"wrap$%d:7"):
            bodies = b"return 1;", b"return f(2); " * 9, b"while (g(3)) {} " * 90
            before = [(b"xrl_f%d" % n, form % n, body) for n, body in enumerate(bodies)]
            after = [(b"xrl_f9", b"added", b"return 0;")]
            after += [(b"xrl_f%d" % (n - 1), form % (n - 1), body) for n, body in enumerate(bodies, 2)]
            with self.subTest(form=form):
                self.assertEqual(self.functions(before, after), ({"matched": 3, "removed": 0, "added": 1}, []))
        # These numbers are the program's own, or name a type.
        for old, new in ((b"crc_32", b"crc_64"), (b"xrt_nullable_i32_equal", b"xrt_nullable_i64_equal")):
            counts, _ = self.functions([(b"xrl_f1", old, b"return 1;")], [(b"xrl_f1", new, b"return 1;")])
            self.assertEqual(counts["matched"], 0)

    def test_a_closure_is_known_by_its_place_and_not_by_its_number(self):
        bodies = b"return 1;", b"return f(2); " * 9, b"while (g(3)) {} " * 90
        before = [(b"xrl_f%d" % n, b"<closure%d>" % (n + 40), body) for n, body in enumerate(bodies)]
        # One more function in a library moves the number of every closure behind it.
        moved = [(symbol, b"<closure%d>" % (n + 41), body) for n, (symbol, _, body) in enumerate(before)]
        self.assertEqual(self.functions(before, moved), ({"matched": 3, "removed": 0, "added": 0}, []))
        # A closure that grows is reported, also beside a new one.
        grown = moved[:1] + [(b"xrl_f1", moved[1][1], bodies[1] * 9)] + moved[2:]
        new = [(b"xrl_f8", b"<closure40>", b"return 0 - h();")]
        for after, added in ((grown, 0), (new + grown, 1), (grown + new, 1)):
            with self.subTest(after=[symbol for symbol, *_ in after]):
                counts, errors = self.functions(before, after)
                self.assertEqual(counts, {"matched": 3, "removed": 0, "added": added})
                self.assertEqual(len(errors), 1)
                self.assertIn("case: xrl_f1 -> xrl_f1: ", errors[0])

    def test_specialized_closures_move_with_their_bodies(self):
        # Two wrappers have the same text shape. After renumbering, the large
        # closure inherits the first wrapper's entire former display name.
        rows = [(31, 81, b":2:2", b"return f(1);"), (35, 80, b":2:2", b"return f(2);"),
                (36, 79, b":2", b"return g(3);"), (37, 82, b":2:2", b"while (h()) {} " * 9)]

        def emitted(shift):
            return [(b"xrl_f%d" % (symbol - shift), b"<closure%d$%d%s>" % (decl - shift, decl - shift, args), body)
                    for symbol, decl, args, body in rows]

        before, after = emitted(0), emitted(1)
        expected = {"matched": 4, "removed": 0, "added": 0}
        self.assertEqual(self.functions(before, after), (expected, []))
        symbol, name, body = after[2]
        after[2] = symbol, name, body * 9
        counts, errors = self.functions(before, after)
        self.assertEqual(counts, expected)
        self.assertEqual(len(errors), 1)
        self.assertIn("case: xrl_f36 -> xrl_f35: ", errors[0])

    def test_only_complete_internal_closure_names_are_anonymous(self):
        for name in ("closure7$7:2", "<closure7$7>", "<closure7$7:>", "<closure7$7:2>tail", "<other7$7:2>"):
            with self.subTest(name=name):
                self.assertNotEqual(size.stable_name(name), size.UNNAMED)

    def test_different_names_never_match(self):
        counts, errors = self.functions([(b"xrl_f1", b"open", b"return 1;")], [(b"xrl_f1", b"close", b"return 1;")])
        self.assertEqual(counts, {"matched": 0, "removed": 1, "added": 1})
        self.assertEqual(errors, ["case: no matching function definitions"])

    def test_missing_changed_and_refused_inputs_remain_red(self):
        left = snapshot(generated("same"), generated("other"))
        right = snapshot(generated("same"))
        self.assertIn("missing input", size.compare(left, right)[1][0])
        right = deepcopy(left)
        right[1][1]["sha256"] = "a" * 64
        self.assertIn("changed input", size.compare(left, right)[1][0])
        right = snapshot(generated("same"), dict(id="other", status="rejected", first_diagnostic="bad"))
        self.assertIn("C generation lost", size.compare(left, right)[1][0])
        with self.assertRaisesRegex(ValueError, "buildProfile"):
            size.compare(left, ({**CLI, "buildProfile": "Debug"}, right[1], right[2]))


    def test_review_replaces_a_size_comparison_but_not_the_generated_program(self):
        before = snapshot(generated("same"), generated("edited", C.ljust(200)), generated("gone"))
        after = deepcopy(snapshot(generated("same"), generated("edited", C.replace(b"return", b" " * 99 + b"return"))))
        after[1][1].update(text="new text", sha256=sha256(b"new text").hexdigest())
        records = {c["id"]: size.reviews.record(c) for c in input_changes(before[1], after[1])}
        self.assertEqual(records.keys(), {"edited", "gone"})
        self.assertEqual(len(size.compare(before, after)[1]), 2)
        report, errors = size.compare(before, after, records)
        self.assertEqual((errors, report["reviewed_inputs"]), ([], ["edited", "gone"]))
        self.assertEqual(report["before"], report["after"])
        for key in records:
            self.assertEqual(len(size.compare(before, after, {key: records[key]})[1]), 1)
        for status in ("rejected", "failure"):
            after[2][1] = dict(id="edited", status=status, first_diagnostic="bad", exit_code=1)
            self.assertEqual(size.compare(before, after, records)[1], ["edited: C generation lost: bad"])
        before[2][1] = dict(id="edited", status="rejected", first_diagnostic="other", exit_code=1)
        self.assertEqual(size.compare(before, after, records)[1], ["edited: changed input failed after check"])

    def test_additional_invocation_needs_a_review_and_keeps_the_size_comparison(self):
        before = snapshot(generated("case", C.ljust(200)))
        after = deepcopy(before)
        after[1][0]["aliases"] = ["case#xr-input"]
        records = {"case#xr-input": {"input": "a" * 64}}
        self.assertIn("changed input", size.compare(before, after)[1][0])
        self.assertEqual(size.compare(before, after, records)[1], [])
        body = C.replace(b"return", b" " * 200 + b"return")
        after[2][0] = generated("case", body.ljust(200))
        self.assertTrue(any("case: f -> f" in e for e in size.compare(before, after, records)[1]))


class Evidence(unittest.TestCase):
    def setUp(self):
        self.programs = [source("ordinary"), source("import:module", "stdlib")]
        self.rows = [generated(item["id"]) for item in self.programs]

    def test_same_file_with_two_invocations_counts_once(self):
        first = source("test.xr")
        first["path"], first["text"] = "test.xr", None
        entries = [first, {**first, "id": "test.xr#xr-input"}, self.programs[1]]
        units = size.units({"programs": entries})
        self.assertEqual(len(units), 2)
        self.assertEqual(units[0]["aliases"], ["test.xr#xr-input"])
        with self.assertRaisesRegex(ValueError, "invalid input"):
            size.units({"programs": entries + [first]})

    def test_probe_uses_only_the_reviewed_source_from_the_tools_checkout(self):
        key = next(iter(size.refusals.RULES))
        spec, row = refusal_pair(key, probe=True)

        def invoke(stage, command, env, work, data, timeout, path, root, name, jobs):
            self.assertEqual((stage, root, path, name, jobs), ("build", size.ROOT, size.ROOT / key, key, 2))
            self.assertEqual(command, [BINARY, "build", "-c", path, "-o", work / "program.c"])
            self.assertEqual(env["XRAY_STDLIB_PATH"], str(CHECKOUT / "stdlib"))
            return dict(row)

        runner = SimpleNamespace(_invoke=invoke, _file=lambda root, name: root / name)
        with tempfile.TemporaryDirectory() as folder, patch.dict(sys.modules, acceptance_runner=runner):
            options = dict(root=CHECKOUT, binary=BINARY, scratch=Path(folder), jobs=2)
            actual = size.compile_one(spec, **options)
            self.assertEqual(actual["argv"][3], str(size.ROOT / key))
            with self.assertRaises(ValueError):
                size.compile_one(spec, root=size.ROOT, binary=BINARY, scratch=Path(folder), jobs=2)
            for change in ({"probe_root": str(CHECKOUT)}, {"id": "other.xr"}, {"group": "ports"}):
                with self.subTest(change=change), self.assertRaises(ValueError):
                    size.compile_one(dict(spec, **change), **options)

    def test_refusal_archive_requires_the_correct_origin_and_a_fourth_launch(self):
        report = {"compiler": CLI, "scopes": {"core": {"root": str(CHECKOUT)}},
                  "smoke_evidence": {"binary": str(BINARY)}}
        for kind in ("source", "lowering"):
            key = next(k for k in size.refusals.RULES if size.refusals.kind(k) == kind)
            spec, row = refusal_pair(key, probe=True)
            programs = self.programs + [spec]
            core = {"programs": programs}
            peer = dict(spec, native={"status": "not_run", "reason": "build failed"})
            for index, (stage, verb) in enumerate((("check", "check"), ("vm", "run"), ("build", "build")), 1):
                argv = [str(BINARY), verb, str(size.ROOT / key)]
                if stage == "build":
                    argv.extend(["-o", str(CHECKOUT / "xa-1/link-1/program")])
                peer[stage] = dict(row, argv=argv, start_ns=index)
            if kind == "lowering":
                peer["check"].update(status="pass", exit_code=0, stderr_base64="", first_diagnostic="",
                                     **streams(b"", b""))
            size.refusals.verify_program(peer, CHECKOUT, BINARY)
            loaded = SimpleNamespace(load=lambda _, earlier: (report, {"core": self.programs + [peer]}))
            with tempfile.TemporaryDirectory() as temp, patch.dict(sys.modules, acceptance_corpus=loaded):
                directory = Path(temp) / "generated-c"
                folder = Path(temp) / "report"
                folder.mkdir()
                (folder / "inputs.json").write_text(json.dumps({"core": core}), encoding="utf-8")

                def summary(**change):
                    return size.verified_summary(directory, CLI, core, programs, self.rows + [dict(row, **change)])

                actual = summary()
                self.assertEqual(actual["supplemental"], [key])
                self.assertEqual(actual["core"], size.totals(self.rows))
                for change in ({"start_ns": 1}, {"start_ns": 2}, {"start_ns": 3},
                               {"argv": invocation(key, path=key)}, {"output_absent": False}):
                    with self.subTest(kind=kind, change=change), self.assertRaises(ValueError):
                        summary(**change)

    def test_incomplete_or_invalid_output_fails(self):
        for status in ("timeout", "host_error", "sanitizer", "crash", "failure"):
            with self.subTest(status=status), self.assertRaises(ValueError):
                size.validate(self.programs, [{**self.rows[0], "status": status}, self.rows[1]])
        with self.assertRaises(ValueError):
            size.validate(self.programs, self.rows[:-1])
        with self.assertRaises(ValueError):
            size.validate(self.programs, self.rows[::-1])
        for change in ({}, {"shape": "f" * 63}, {"signature": None}):
            rows = deepcopy(self.rows)
            fn = rows[0]["functions"]["f"]
            fn.update(change) if change else fn.pop("shape")
            with self.subTest(change=change), self.assertRaisesRegex(ValueError, "function shape"):
                size.validate(self.programs, rows)
        self.rows[0]["functions"]["f"]["offset"] += 100
        with self.assertRaisesRegex(ValueError, "outside"):
            size.validate(self.programs, self.rows)

    def test_success_requires_a_timed_complete_command_and_exact_streams(self):
        work = CHECKOUT.parent / "build with spaces" / "雪" / "xc-12345678"
        row = generated(self.programs[0]["id"], work=work)
        output = row["argv"][-1]
        self.assertEqual(size.validate(self.programs, [row, self.rows[1]])["core"]["generated"], 2)
        for field in ("argv", "seconds", "first_diagnostic", "stdout_bytes", "stdout_sha256",
                      "stderr_bytes", "stderr_sha256"):
            with self.subTest(missing=field), self.assertRaises(ValueError):
                size.validate(self.programs, [{k: v for k, v in row.items() if k != field}, self.rows[1]])
        for change in (dict(seconds=-1), dict(seconds=float("inf")), dict(seconds=float("nan")),
                       dict(first_diagnostic="unexpected"), dict(stderr_bytes=1),
                       dict(stderr_sha256=sha256(b"warning").hexdigest()), dict(stdout_bytes=-1),
                       dict(stdout_bytes=row["stdout_bytes"] - 1), dict(stdout_sha256="a" * 64),
                       streams(f"Generated: {output}\r\n".encode(), b""),
                       streams(f"Generated: {output}\n".encode(), b"extra\n"),
                       streams(f"Generated: {work / 'another.c'}\n".encode(), b"")):
            with self.subTest(change=change), self.assertRaises(ValueError):
                size.validate(self.programs, [dict(row, **change), self.rows[1]])

    def test_success_requires_the_original_temporary_source_and_target(self):
        key = self.programs[0]["id"]
        work = CHECKOUT / "xc-measure"
        for invalid in (Path("xc-relative"), work / ".." / "xc-other", CHECKOUT / "xa-other"):
            with self.subTest(work=invalid), self.assertRaises(ValueError):
                size.validate(self.programs, [generated(key, work=invalid), self.rows[1]])
        for source_path, output in ((work / "wrong.xr", work / "program.c"),
                                    (CHECKOUT / "xc-other/source.xr", work / "program.c"),
                                    (work / "source.xr", work / "other.c")):
            row = generated(key, work=work)
            row["argv"][3], row["argv"][-1] = str(source_path), str(output)
            row.update(success(output))
            with self.subTest(source=source_path, output=output), self.assertRaises(ValueError):
                size.validate(self.programs, [row, self.rows[1]])

    def failure(self):
        key = "demo.xr"
        line = key + ":41:11: checked class Invoke contract is not supported by LIR lowering yet"
        stderr = (str(CHECKOUT / line[:len(key)]) + line[len(key):] + "\n").encode()
        row = dict(id=key, status="failure", exit_code=1, first_diagnostic=line, seconds=0.25,
                   **streams(b"", stderr))
        peer = dict(id=key, path=key, check=dict(status="pass", exit_code=0),
                    vm=row.copy(), build=row.copy(), native=dict(status="not_run"))
        return row, peer

    def test_confirmed_lowering_failure_is_not_a_source_refusal(self):
        row, peer = self.failure()
        src = dict(source(row["id"]), path=row["id"])
        inputs = self.programs + [src]
        cases = self.rows + [row]
        evidence = {row["id"]: peer}
        counts = size.validate(inputs, cases, evidence, CHECKOUT)["core"]
        self.assertEqual((counts["generated"], counts["refused"], counts["post_check_failures"]), (2, 0, 1))
        refused, companion = rejection()
        counts = size.validate(inputs, self.rows + [refused], {row["id"]: companion}, CHECKOUT)["core"]
        self.assertEqual((counts["refused"], counts["post_check_failures"]), (1, 0))
        self.assertTrue(size.compare(snapshot(*cases), snapshot(*self.rows, refused))[1])
        self.assertTrue(size.compare(snapshot(*self.rows), snapshot(*cases))[1])

    def test_unchanged_program_may_be_refused_with_the_stated_diagnostic_only(self):
        old, _ = rejection()
        new, _ = self.failure()
        kept = self.rows[0]
        before, after = snapshot(kept, old), snapshot(kept, new)
        change = ["demo.xr: C refusal or compiler failure changed"]
        self.assertEqual(size.compare(before, after)[1], change)
        identity = size.reviews.digest(runner_input(after[1][1]))
        stated = {"demo.xr": {"input": identity, "refusal": new["first_diagnostic"]}}
        self.assertEqual(size.compare(before, after, stated)[1], [])
        for other in ({"refusal": old["first_diagnostic"]}, {"input": "a" * 64}):
            with self.subTest(other=other):
                self.assertEqual(size.compare(before, after, {"demo.xr": stated["demo.xr"] | other})[1], change)
        self.assertEqual(size.compare(snapshot(kept, generated("demo.xr")), after, stated)[1],
                         [f"demo.xr: C generation lost: {new['first_diagnostic']}"])

    def test_multiline_rejection_requires_the_whole_native_build_diagnostic(self):
        row, peer = rejection()
        key = row["id"]
        # Runtime arguments can cause a separate VM command-line diagnostic.
        message = "xray run: '--' separator not supported by this command"
        peer["vm"] = dict(status="failure", first_diagnostic=message, exit_code=1, seconds=0.1,
                          **streams(b"", (message + "\n").encode()))
        size.verify_failure(row, peer, CHECKOUT, {key})
        for broken in (None, dict(peer, id="other.xr"), dict(peer, native=dict(status="pass"))):
            with self.subTest(peer=broken), self.assertRaises(ValueError):
                size.verify_failure(row, broken, CHECKOUT, {key})
        for change in (dict(status="failure"), dict(exit_code=2), dict(stdout_bytes=1),
                       dict(stdout_sha256="b" * 64), dict(stderr_bytes=1), dict(stderr_sha256="a" * 64),
                       dict(first_diagnostic="demo.xr:2:4: error[E0331]: different")):
            with self.subTest(change=change), self.assertRaises(ValueError):
                size.verify_failure(row, dict(peer, build=dict(peer["build"], **change)), CHECKOUT, {key})
        for change in (dict(stderr_bytes=1), dict(stderr_sha256="a" * 64),
                       dict(first_diagnostic="other.xr:2:4: error[E0331]: unknown name")):
            with self.subTest(emit=change), self.assertRaises(ValueError):
                size.verify_failure(dict(row, **change), peer, CHECKOUT, {key})

    def test_invalid_project_requires_the_complete_check_and_three_build_diagnostics(self):
        for detail in ("", "E-EXPORT-SCHEMA: duplicate export 'sub'"):
            row, peer = self.failure()
            key = row["id"]
            error = f": source authority failed (2): {detail}"
            data = (str(CHECKOUT / key) + error + "\n").encode()
            row.update(first_diagnostic=key + error, stderr_bytes=len(data), stderr_sha256=sha256(data).hexdigest())
            prefix = f"error: {detail}\n" if detail else ""
            check = (prefix + "source build failed (stage=2 status=invalid)\n").encode()
            peer.update(vm=row.copy(), build=row.copy(),
                        check=dict(row, stderr_bytes=len(check), stderr_sha256=sha256(check).hexdigest(),
                                   first_diagnostic=check.decode().splitlines()[0]))
            size.verify_failure(row, peer, CHECKOUT, {key})
            counts = size.totals([row])
            self.assertEqual((counts["invalid_projects"], counts["refused"], counts["post_check_failures"]),
                             (1, 0, 0))
            for change in (dict(status="pass", exit_code=0), dict(stderr_sha256="a" * 64),
                           dict(stderr_bytes=len(check) + 1), dict(first_diagnostic="invalid"),
                           dict(stdout_bytes=2), dict(sanitizer="detected")):
                with self.subTest(change=change), self.assertRaises(ValueError):
                    size.verify_failure(row, dict(peer, check=dict(peer["check"], **change)), CHECKOUT, {key})
            for stage in ("vm", "build"):
                with self.assertRaises(ValueError):
                    size.verify_failure(row, dict(peer, **{stage: dict(row, stderr_sha256="a" * 64)}),
                                        CHECKOUT, {key})

    def test_unlocated_errors_need_both_the_source_error_and_check_stage(self):
        row, peer = self.failure()
        line = "error: module not found"
        raw = (line + "\n").encode()
        row.update(first_diagnostic=line, stderr_bytes=len(raw), stderr_sha256=sha256(raw).hexdigest())
        peer.update(vm=row.copy(), build=row.copy())
        for status in ("not-found", "source-rejected", "invalid"):
            message = raw + f"source build failed (stage=4 status={status})\n".encode()
            peer["check"] = dict(row, stderr_bytes=len(message), stderr_sha256=sha256(message).hexdigest())
            if status == "invalid":
                with self.assertRaises(ValueError):
                    size.verify_failure(row, peer, CHECKOUT, set())
            else:
                size.verify_failure(row, peer, CHECKOUT, set())
        counts = size.totals([row])
        self.assertEqual((counts["unlocated_errors"], counts["post_check_failures"]), (1, 0))
        with self.assertRaises(ValueError):
            size.verify_failure(row, dict(peer, check=row), CHECKOUT, set())

    def test_only_paired_zero_coordinates_and_the_builtin_module_have_no_disk_location(self):
        row, peer = self.failure()
        key = row["id"]
        for origin, loc, valid in ((key, ":0:0", True), (key, ":0:1", False), (key, ":1:0", False),
                                   (size.CORE_ASSERTIONS, ":4:11", True), ("memory-module-v1:other", ":4:11", False)):
            suffix = loc + ": panic or cleanup frontier is not supported by LIR lowering yet"
            raw = ((str(CHECKOUT / origin) if origin == key else origin) + suffix + "\n").encode()
            row.update(first_diagnostic=origin + suffix, stderr_bytes=len(raw), stderr_sha256=sha256(raw).hexdigest())
            peer.update(vm=row.copy(), build=row.copy())
            if valid:
                size.verify_failure(row, peer, CHECKOUT, {key})
            else:
                with self.assertRaises(ValueError):
                    size.verify_failure(row, peer, CHECKOUT, {key})

    def test_emitter_diagnostic_needs_independent_vm_result_and_matching_native_build(self):
        row, peer = self.failure()
        key = row["id"]
        vm = dict(status="pass", exit_code=0)
        for message in sorted(size.C_DIAGNOSTICS):
            suffix = ":0:0: " + message
            raw = (str(CHECKOUT / key) + suffix + "\n").encode()
            row.update(first_diagnostic=key + suffix, stderr_bytes=len(raw), stderr_sha256=sha256(raw).hexdigest())
            peer.update(vm=vm, build=row.copy())
            size.verify_failure(row, peer, CHECKOUT, {key})
            self.assertEqual(vm["status"], "pass")
            for change in (dict(build=dict(row, stderr_sha256="0" * 64)),
                           dict(vm=dict(vm, status="timeout", exit_code=None)),
                           dict(vm=dict(vm, status="crash", exit_code=-11))):
                with self.assertRaises(ValueError):
                    size.verify_failure(row, dict(peer, **change), CHECKOUT, {key})
        counts = size.totals([row])
        self.assertEqual((counts["emission_failures"], counts["post_check_failures"]), (1, 1))
        unknown, shared = self.failure()
        with self.assertRaises(ValueError):
            size.verify_failure(unknown, dict(shared, vm=vm), CHECKOUT, {key})

    def test_unknown_diagnostics_and_broken_evidence_are_not_refusals(self):
        row, peer = self.failure()
        inputs = self.programs + [dict(source(row["id"]), path=row["id"])]
        for changes in (dict(exit_code=-11), dict(exit_code=2), dict(exit_code=0xC0000005),
                        dict(status="host_error"), dict(status="timeout"), dict(status="sanitizer"),
                        dict(status="rejected"), dict(stdout_bytes=1), dict(stderr_bytes=0), dict(functions={}),
                        dict(sanitizer="detected"), dict(first_diagnostic="cannot stage generated C"),
                        dict(first_diagnostic="host compiler discovery failed")):
            with self.subTest(changes=changes), self.assertRaises(ValueError):
                size.validate(inputs, self.rows + [dict(row, **changes)], {row["id"]: peer}, CHECKOUT)
        for changes in (dict(check=dict(status="rejected", exit_code=1)), dict(native=dict(status="pass")),
                        dict(vm=dict(row, status="crash")), dict(build=dict(row, stderr_sha256="a" * 64)),
                        dict(vm=dict(row, status="timeout", exit_code=None)),
                        dict(build=dict(row, status="host_error", exit_code=None))):
            with self.subTest(changes=changes), self.assertRaises(ValueError):
                size.validate(inputs, self.rows + [row], {row["id"]: dict(peer, **changes)}, CHECKOUT)
        with self.assertRaises(ValueError):
            size.validate(inputs, self.rows + [row])

    def test_lowering_failure_needs_same_sealed_product_and_inventory(self):
        row, peer = self.failure()
        row["argv"] = invocation(row["id"], path=row["id"])
        programs = self.programs + [dict(source(row["id"]), path=row["id"])]
        core = {"programs": programs}
        cases = self.rows + [row]
        report = {"compiler": CLI, "scopes": {"core": {"root": str(CHECKOUT)}},
                  "smoke_evidence": {"binary": str(BINARY)}}
        fake = SimpleNamespace(load=lambda _, earlier: (report, {"core": self.programs + [peer]}))
        with tempfile.TemporaryDirectory() as work, patch.dict(sys.modules, acceptance_corpus=fake):
            directory = Path(work) / "generated-c"
            folder = Path(work) / "report"
            folder.mkdir()
            (folder / "inputs.json").write_text(json.dumps({"core": core}), encoding="utf-8")
            summary = size.verified_summary(directory, CLI, core, programs, cases)
            self.assertEqual(summary["core"]["post_check_failures"], 1)
            for earlier in (False, True):
                asked = []
                with patch.object(fake, "load", lambda _, earlier: asked.append(earlier) or (
                        report, {"core": self.programs + [peer]})):
                    size.verified_summary(directory, CLI, core, programs, cases, earlier=earlier)
                self.assertEqual(asked, [earlier])
            for compiler, inventory in (({}, core), (CLI, {})):
                with self.assertRaisesRegex(ValueError, "different acceptance"):
                    size.verified_summary(directory, compiler, inventory, programs, cases)
            for index, value in ((0, str(CHECKOUT / "other")), (3, str(CHECKOUT / "different.xr"))):
                changed = deepcopy(cases)
                changed[-1]["argv"][index] = value
                with self.subTest(index=index), self.assertRaises(ValueError):
                    size.verified_summary(directory, CLI, core, programs, changed)

    def test_success_only_and_rejected_commands_are_bound_to_the_same_acceptance_run(self):
        rejected, peer = rejection()
        key = "src/example.xr"
        programs = [dict(source(key), path=key), self.programs[1]]
        rows = [generated(key, path=key), self.rows[1]]
        report = {"compiler": CLI, "scopes": {"core": {"root": str(CHECKOUT)}},
                  "smoke_evidence": {"binary": str(BINARY)}}
        with tempfile.TemporaryDirectory() as work:
            folder = Path(work) / "report"
            folder.mkdir()
            directory = folder.parent / "generated-c"

            def load(path, earlier):
                self.assertEqual(path, folder)
                return report, {"core": programs[:2] + ([peer] if len(programs) == 3 else [])}

            with patch.dict(sys.modules, acceptance_corpus=SimpleNamespace(load=load)):
                for add_refusal in (False, True):
                    if add_refusal:
                        programs.append(dict(source(rejected["id"]), path=rejected["id"]))
                        rows.append(rejected)
                    core = {"programs": programs}
                    (folder / "inputs.json").write_text(json.dumps({"core": core}), encoding="utf-8")
                    summary = size.verified_summary(directory, CLI, core, programs, rows)
                    self.assertEqual(summary["core"]["generated"], 2)
                    self.assertEqual(summary["core"]["refused"], int(add_refusal))
                    for compiler, inventory in (({}, core), (CLI, {})):
                        with self.assertRaisesRegex(ValueError, "different acceptance"):
                            size.verified_summary(directory, compiler, inventory, programs, rows)
                    for i in range(len(rows)):
                        for index, value in ((0, str(CHECKOUT / "wrong-xray")), (1, "run"), (2, "-v"),
                                             (3, str(CHECKOUT / "other.xr")), (4, "--append")):
                            changed = deepcopy(rows)
                            changed[i]["argv"][index] = value
                            with self.subTest(row=i, index=index), self.assertRaises(ValueError):
                                size.verified_summary(directory, CLI, core, programs, changed)

    def test_temporary_diagnostics_keep_their_exact_original_hash_and_vm_verdict(self):
        row, peer = self.failure()
        peer["path"] = None
        peer["oracle"] = dict(exit=0, stdout_sha256=sha256(b"ok").hexdigest(),
                              stderr_sha256=sha256(b"").hexdigest())
        peer["vm"]["status"] = "wrong_output"
        for item, prefix in ((row, "xc-case"), (peer["build"], "xa-other"), (peer["vm"], "xa-other")):
            original = str(CHECKOUT / prefix / "source.xr")
            raw = (original + item["first_diagnostic"][len(row["id"]):] + "\n").encode()
            item.update(temporary_source=original, stderr_bytes=len(raw), stderr_sha256=sha256(raw).hexdigest())
        self.assertNotEqual(row["stderr_sha256"], peer["build"]["stderr_sha256"])
        size.verify_failure(row, peer, CHECKOUT, set())
        self.assertEqual(peer["vm"]["status"], "wrong_output")
        for changed in (dict(row, temporary_source=""), dict(row, temporary_source=peer["build"]["temporary_source"]),
                        dict(row, stderr_sha256=peer["build"]["stderr_sha256"])):
            with self.assertRaises(ValueError):
                size.verify_failure(changed, peer, CHECKOUT, set())
        del peer["oracle"]
        with self.assertRaises(ValueError):
            size.verify_failure(row, peer, CHECKOUT, set())

    def test_matching_partial_or_extra_stderr_is_not_a_lowering_refusal(self):
        row, peer = self.failure()
        complete = (str(CHECKOUT / row["id"]) + row["first_diagnostic"][len(row["id"]):] + "\n").encode()
        for raw in (complete[:-1], complete + b"unexpected\n", complete.replace(b":41:", b":42:")):
            for record in (row, peer["build"], peer["vm"]):
                record.update(stderr_bytes=len(raw), stderr_sha256=sha256(raw).hexdigest())
            with self.assertRaisesRegex(ValueError, "one complete line"):
                size.verify_failure(row, peer, CHECKOUT, {row["id"]})

    def test_failed_generation_must_not_leave_an_output(self):
        row, _ = self.failure()
        def invoke(stage, command, *args):
            command[-1].write_bytes(C)
            return row
        runner = SimpleNamespace(_invoke=invoke, _file=None)
        with tempfile.TemporaryDirectory() as folder, patch.dict(sys.modules, acceptance_runner=runner):
            root = Path(folder)
            with self.assertRaisesRegex(ValueError, "left a C output"):
                size.compile_one(source(row["id"]), root=root, binary=root / "xray", scratch=root, jobs=1)

    def test_failed_generation_preserves_the_exact_compiler_invocation(self):
        with tempfile.TemporaryDirectory() as folder:
            root = Path(folder).resolve()
            binary = root / "xray"
            for row, _ in (self.failure(), rejection()):
                key = row["id"]
                (root / key).write_bytes(key.encode())
                observed = []

                def invoke(stage, command, *args):
                    observed.append(list(map(str, command)))
                    return {k: v for k, v in row.items() if k != "argv"}

                runner = SimpleNamespace(_invoke=invoke, _file=lambda checkout, name: checkout / name)
                with patch.dict(sys.modules, acceptance_runner=runner):
                    result = size.compile_one(dict(source(key), path=key), root=root, binary=binary, scratch=root, jobs=1)
                self.assertEqual([result["argv"]], observed)
                self.assertEqual(result["argv"][:-1], [str(binary), "build", "-c", str(root / key), "-o"])
                self.assertEqual(Path(result["argv"][-1]).name, "program.c")
                self.assertEqual(result["status"], row["status"])

    def test_compiler_only_measurement_and_sealed_evidence(self):
        work = tempfile.TemporaryDirectory()
        self.addCleanup(work.cleanup)
        root = Path(work.name).resolve()
        output, binary = root / "evaluation", root / "xray"
        core = dict(head="revision", programs=self.programs)
        report = root / "report"
        report.mkdir()
        (report / "inputs.json").write_text(json.dumps({"core": core}), encoding="utf-8")
        calls = {}

        def invoke(stage, command, env, directory, data, timeout, path, checkout, key, jobs):
            self.assertEqual(jobs, 2)
            self.assertEqual(stage, "build")
            self.assertEqual(command, [binary, "build", "-c", path, "-o", directory / "program.c"])
            self.assertEqual((data, timeout, checkout), (b"", 30, root))
            self.assertEqual(path.read_bytes(), key.encode())
            calls[key] = list(map(str, command))
            command[-1].write_bytes(C)
            return success(command[-1])

        asked = []

        def load(folder, earlier):
            self.assertEqual(folder, report)
            asked.append(earlier)
            return ({"compiler": {"identity": CLI}, "scopes": {"core": {"root": str(root)}},
                     "smoke_evidence": {"binary": str(binary)}}, {"core": self.programs})

        runner = SimpleNamespace(_invoke=invoke, _file=None)
        corpus = SimpleNamespace(
            load=load,
            product=lambda root, binary: {"identity": CLI},
            validate_product=lambda compiler, head: self.assertEqual(head, "revision"),
            inputs=SimpleNamespace(discover=lambda root: {"core": core}, _git=lambda root, *args: tools + "\n"),
            encoded=lambda item: (json.dumps(item) + "\n").encode(),
            sha256=lambda path: sha256(path.read_bytes()).hexdigest())
        with patch.dict(sys.modules, acceptance_runner=runner, acceptance_corpus=corpus):
            with self.assertRaisesRegex(ValueError, "workers"):
                size.measure(root, binary, output, 42)
            # The tools of a later revision measure the programs of this one.
            tools = "later"
            size.measure(root, binary, root / "baseline", 2)
            tools = "revision"
            summary = size.measure(root, binary, output, 2)
            self.assertEqual(asked, [True, False])
            self.assertEqual(summary["stdlib"]["generated"], 1)
            self.assertEqual(summary["core"]["bytes"], 2 * len(C))
            evidence = size.load(output)
            self.assertEqual({row["id"]: row["argv"] for row in evidence[2]}, calls)
            self.assertEqual(size.compare(evidence, evidence)[1], [])
            (output / "observations.jsonl").write_bytes(b"")
            with self.assertRaisesRegex(ValueError, "digest"):
                size.load(output)


if __name__ == "__main__":
    unittest.main()
