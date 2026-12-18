"""Exercise generated C accounting without compiling or running a program."""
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
C = b"static int f(void) { return 1; }\n"
CLI = {"target": "host", "buildProfile": "Release"}


def generated(key, raw=C):
    return dict(id=key, status="pass", first_diagnostic="", exit_code=0, **size.inspect_c(raw))


def source(key, group="source"):
    return dict(id=key, group=group, sha256=sha256(key.encode()).hexdigest(),
                path=None, text=key, aliases=[])


def snapshot(*rows):
    return CLI, [source(row["id"]) for row in rows], list(rows)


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
        self.assertEqual(report["functions"]["f"], {"offset": start, "bytes": end - start})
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

    def test_identity_survives_renumbering_but_ambiguous_groups_fail(self):
        before = generated("case")
        before["functions"] = {"xrl_f7": {"source_name": "main", "bytes": 20}}
        after = generated("case")
        after["functions"] = {"xrl_f3": {"source_name": "main", "bytes": 40}}
        _, errors = size.compare(snapshot(before), snapshot(after))
        self.assertIn("xrl_f7 -> xrl_f3", errors[0])
        after["functions"]["xrl_f4"] = {"source_name": "main", "bytes": 2}
        _, errors = size.compare(snapshot(before), snapshot(after))
        self.assertIn("ambiguous", errors[0])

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

    def test_incomplete_or_invalid_output_fails(self):
        for status in ("timeout", "host_error", "sanitizer", "crash", "failure"):
            with self.subTest(status=status), self.assertRaises(ValueError):
                size.validate(self.programs, [{**self.rows[0], "status": status}, self.rows[1]])
        with self.assertRaises(ValueError):
            size.validate(self.programs, self.rows[:-1])
        with self.assertRaises(ValueError):
            size.validate(self.programs, self.rows[::-1])
        self.rows[0]["functions"]["f"]["offset"] += 100
        with self.assertRaisesRegex(ValueError, "outside"):
            size.validate(self.programs, self.rows)

    def test_compiler_only_measurement_and_sealed_evidence(self):
        work = tempfile.TemporaryDirectory()
        self.addCleanup(work.cleanup)
        root = Path(work.name)
        output, binary = root / "evaluation", root / "xray"
        core = dict(head="revision", programs=self.programs)

        def invoke(stage, command, env, directory, data, timeout, path, checkout, key):
            self.assertEqual(stage, "build")
            self.assertEqual(command, [binary, "build", "-c", path, "-o", directory / "program.c"])
            self.assertEqual((data, timeout, checkout), (b"", 30, root))
            self.assertEqual(path.read_bytes(), key.encode())
            command[-1].write_bytes(C)
            return dict(id=key, status="pass", first_diagnostic="", exit_code=0)

        runner = SimpleNamespace(_invoke=invoke, _file=None)
        corpus = SimpleNamespace(
            product=lambda root, binary: {"identity": CLI},
            validate_product=lambda compiler, head: self.assertEqual(head, "revision"),
            inputs=SimpleNamespace(discover=lambda root: {"core": core}),
            encoded=lambda item: (json.dumps(item) + "\n").encode(),
            sha256=lambda path: sha256(path.read_bytes()).hexdigest())
        with patch.dict(sys.modules, acceptance_runner=runner, acceptance_corpus=corpus):
            with self.assertRaisesRegex(ValueError, "workers"):
                size.measure(root, binary, output, 42)
            summary = size.measure(root, binary, output, 2)
            self.assertEqual(summary["stdlib"]["generated"], 1)
            self.assertEqual(summary["core"]["bytes"], 2 * len(C))
            evidence = size.load(output)
            self.assertEqual(size.compare(evidence, evidence)[1], [])
            (output / "observations.jsonl").write_bytes(b"")
            with self.assertRaisesRegex(ValueError, "digest"):
                size.load(output)


if __name__ == "__main__":
    unittest.main()
