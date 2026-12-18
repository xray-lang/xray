"""Check source accounting, review identities and both sides of the ratchet."""
from __future__ import annotations

from contextlib import redirect_stderr, redirect_stdout
from copy import deepcopy
import io
import json
from pathlib import Path
import tempfile
import unittest

from _support import load_module

counters = load_module("lir_counters", Path(__file__).resolve().parents[3] / "scripts/check_lir_counters.py")


def scan(source: str, path: str = "src/lir/example.c") -> dict:
    sites = {}
    counters.scan(path, source, sites)
    return sites


class SourceCounts(unittest.TestCase):
    def test_site_macro_and_helper_are_not_calls(self):
        sites = scan("""
            static bool lower_unsupported(State *s, const char *reason);
            static bool lower_unsupported(State *s, const char *reason) {
                if (!reason) return fail(s, XR_LIR_UNSUPPORTED);
                return fail(s, XR_LIR_UNSUPPORTED);
            }
            #define lower_unsupported(...) LOWER_RECORD(lower_unsupported, __VA_ARGS__)
            #define REJECT(s) lower_unsupported(s, "real site in macro")
            (lower_unsupported)(s, "ordinary");
            lower_unsupported /* comment */ (s, "direct");
        """)
        self.assertEqual(len(sites["lower_unsupported_macro_definitions"]), 1)
        self.assertEqual(len(sites["lower_unsupported_definitions"]), 1)
        self.assertEqual(len(sites["lower_unsupported_calls"]), 3)
        self.assertEqual(len(sites["unsupported_in_helper"]), 1)
        self.assertEqual(len(sites["other_unsupported_sites"]), 1)

    def test_indirect_calls_cannot_disappear(self):
        for source in ("#define reject lower_unsupported\nreject(s, x)",
                       "void *p = &lower_unsupported;", "#define same memcmp\nsame(a, b, n)",
                       "#define lower_unsupported(o) something_else(o)"):
            with self.subTest(source=source), self.assertRaises(ValueError):
                scan(source)

    def test_comparisons_and_enum_declaration_are_not_producers(self):
        sites = scan("""
            enum Status { OK, XR_LIR_UNSUPPORTED, BAD };
            if (code == XR_LIR_UNSUPPORTED || (XR_LIR_UNSUPPORTED) != other) return;
            switch (code) { case XR_LIR_UNSUPPORTED: break; }
            emit(state, XR_LIR_UNSUPPORTED, "direct");
            d->status = XR_LIR_UNSUPPORTED;
            return choice ? XR_LIR_UNSUPPORTED : OK;
        """)
        self.assertEqual(len(sites["unsupported_references"]), 7)
        self.assertEqual(len(sites["unsupported_declarations"]), 1)
        self.assertEqual(len(sites["unsupported_tests"]), 3)
        self.assertEqual(len(sites["other_unsupported_sites"]), 3)

    def test_comments_strings_and_physical_coordinates(self):
        sites = scan(r'''
            // lower_unsupported(state, "old") \
            lower_unsupported(state, "still commented")
            /* XR_LIR_UNSUPPORTED
               strcmp(id.name, "Pipe") */
            char *generated = "lower_unsupported(state, \"quote\")";
            lower_\
unsupported(c, "actual"); lower_unsupported(c, "another");
        ''')
        self.assertEqual(sites, {"lower_unsupported_calls": [
            "src/lir/example.c:7:13", "src/lir/example.c:8:27"]})

    def test_fixed_names_and_local_aliases(self):
        for source in (
            'return memcmp(f->name, "wait", 4);',
            'return (memcmp)(f->name, "wait", 4);',
            'return memcmp(f->name, (const char *)"wait", 4);',
            'const char *n = f->name; return memcmp(n, "wait", 4);',
            'const char *n = "wait"; const char *k = n; return memcmp(f->name, k, 4);',
            '#define METHOD "wait"\nreturn memcmp(f->name, METHOD, 4);',
            '#define METHOD ("wait")\nreturn memcmp(f->name, METHOD, 4);',
            'static const char *const table[] = {[0]="wait"}; return memcmp(f->name, table[0], 4);',
            'static const char *const fields[] = {"a","b"}; return strncmp(fields[i], row->name.bytes, n);',
            'return strcmp(tag(a, b)->name, "Pipe");',
        ):
            with self.subTest(source=source):
                self.assertEqual(len(scan(source)["stdlib_name_comparisons"]), 1)

    def test_other_comparisons_stay_visible(self):
        sites = scan("""
            static const char *name = "wait";
            bool same(Item *a, Item *b, const char *name) {
                if (memcmp(a->name, name, 4)) return false;
                if (memcmp(a->name, b->name, n)) return false;
                if (memcmp(a->module, "stdlib-module-v1:os", n)) return false;
                if (memcmp(a->name, "stdlib-module-v1:io", n)) return false;
                { const char table[] = "Pipe"; }
                return strcmp(table, a->name) && memcmp(data, "other", n);
            }
        """)
        self.assertNotIn("stdlib_name_comparisons", sites)
        self.assertEqual(len(sites["other_comparisons"]), 6)

    def test_operation_table(self):
        sites = scan('/* XR_LIR_OP(X) */ XR_LIR_OP (ABC, "abb", -1)\n'
                     'XR_LIR_OP(\n XYZ, "other", 2)', counters.OPS)
        self.assertEqual([s.split()[-1] for s in sites["lir_operations"]], ["ABC", "XYZ"])
        for source in ('XR_LIR_OP(BROKEN)', 'EXTRA_OP(A, "a", 0)', '#include "extra.def"'):
            with self.subTest(source=source), self.assertRaises(ValueError):
                scan(source, counters.OPS)


class RatchetTests(unittest.TestCase):
    def setUp(self):
        work = tempfile.TemporaryDirectory()
        self.addCleanup(work.cleanup)
        self.root = Path(work.name)
        self.ops = self.root / counters.OPS
        self.header = self.root / counters.HEADER
        self.ops.parent.mkdir(parents=True)
        self.ops.write_bytes(b'XR_LIR_OP(ADD, "add", 2)\n')
        self.header.write_bytes(b'''typedef enum XrLirOp {
            XR_LIR_OP_INVALID,
            #define XR_LIR_OP(name, text, arity) XR_LIR_##name,
            #include "xlir_ops.def"
            #undef XR_LIR_OP
            XR_LIR_OP_COUNT
        } XrLirOp;\n''')
        self.source = self.ops.parent / "sample.inc.c"
        self.source.write_bytes(b'''
            static bool lower_unsupported(State *s) { return fail(s, XR_LIR_UNSUPPORTED); }
            bool call(State *s) { return lower_unsupported(s); }
            int reject(void) { return XR_LIR_UNSUPPORTED; }
            int check(Item *a) { return strcmp(a->name, "Pipe") || memcmp(a->module, "os", 2); }
        ''')
        self.report = counters.inventory(self.root)
        self.limits = counters.baseline(self.report)
        self.assertEqual(self.limits["counts"], dict.fromkeys(counters.COUNTERS, 1))

    def test_missing_and_duplicate_inputs(self):
        self.ops.write_bytes(self.ops.read_bytes() * 2)
        with self.assertRaisesRegex(ValueError, "duplicate"):
            counters.inventory(self.root)
        self.ops.unlink()
        with self.assertRaisesRegex(ValueError, "missing"):
            counters.inventory(self.root)

    def test_direct_enum_member_is_rejected(self):
        self.header.write_bytes(self.header.read_bytes().replace(
            b"XR_LIR_OP_COUNT", b"XR_LIR_EXTRA, XR_LIR_OP_COUNT"))
        with self.assertRaisesRegex(ValueError, "operation table"):
            counters.inventory(self.root)

    def test_each_counter_is_independent(self):
        for key in counters.COUNTERS:
            with self.subTest(key=key):
                sample = deepcopy(self.report)
                sample["counts"][key] += 1
                sample["sites"][key].append("added")
                self.assertEqual(counters.regressions(self.limits, sample), [f"{key}: 1 -> 2"])
                sample["counts"][key] = 0
                sample["sites"][key].clear()
                self.assertEqual(counters.regressions(self.limits, sample), [])

    def test_invalid_or_inconsistent_counts(self):
        key = "lir_operations"
        for count in (-1, True, "1"):
            with self.subTest(count=count), self.assertRaises(ValueError):
                old = deepcopy(self.limits)
                old["counts"][key] = count
                counters.regressions(old, self.report)
            with self.subTest(count=count), self.assertRaises(ValueError):
                new = deepcopy(self.report)
                new["counts"][key] = count
                counters.regressions(self.limits, new)
        self.report["sites"][key].append("hidden")
        with self.assertRaisesRegex(ValueError, "invalid inventory"):
            counters.regressions(self.limits, self.report)

    def test_review_checks_expressions_and_multiplicity_not_line_numbers(self):
        body = self.source.read_bytes()
        self.source.write_bytes(b"\n" + body)
        self.assertEqual(counters.regressions(self.limits, counters.inventory(self.root)), [])
        for change in (body.replace(b'"os"', b'"io"'), body + b'memcmp(a->module, "os", 2);'):
            self.source.write_bytes(change)
            errors = counters.regressions(self.limits, counters.inventory(self.root))
            self.assertEqual(len(errors), 1)
            self.assertIn("unreviewed LIR comparison", errors[0])

    def test_local_baseline_must_shrink_with_sources(self):
        limits = self.root / counters.BASELINE
        limits.parent.mkdir()
        self.limits["counts"]["lir_operations"] += 1
        limits.write_text(json.dumps(self.limits), encoding="utf-8")
        with redirect_stdout(io.StringIO()), redirect_stderr(io.StringIO()) as errors:
            self.assertEqual(counters.main(["--root", str(self.root)]), 1)
            self.assertIn("stale LIR baseline", errors.getvalue())

    def test_default_gate_and_report(self):
        output = self.root / "evidence" / "report.json"
        args = ["--root", str(self.root), "--report", str(output)]
        limits = self.root / counters.BASELINE
        limits.parent.mkdir()
        with redirect_stdout(io.StringIO()), redirect_stderr(io.StringIO()) as errors:
            self.assertEqual(counters.main(args), 2)
            limits.write_text(json.dumps(self.limits), encoding="utf-8")
            self.assertEqual(counters.main(args), 0)
            self.assertEqual(json.loads(output.read_bytes()), self.report)
            self.ops.write_bytes(self.ops.read_bytes() + b'XR_LIR_OP(SUB, "sub", 2)\n')
            self.assertEqual(counters.main(args), 1)
            self.assertIn("lir_operations: 1 -> 2", errors.getvalue())
            with self.assertRaises(SystemExit):
                counters.main(["--root", str(self.root), "--report", str(limits)])


if __name__ == "__main__":
    unittest.main()
