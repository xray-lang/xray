"""Language surface fixtures run on both back ends against independent expectations.

Each source under tests/fixtures/xir_language has one of the following oracles:
  <name>.out     exact stdout, empty stderr and exit 0 on both back ends
  <name>.out with <name>.fault
                 exact stdout before termination, exact stderr and exit 1 on
                 both back ends. Source locations use the shared fixture syntax.
  <name>.reject  one line that must appear in the `xray check` diagnostic; the
                 program is rejected with a nonzero status and builds nothing
  <name>.out with <name>.refusal
                 the program is valid and .out holds its result, but both back
                 ends still stop at the exact lowering diagnostic in .refusal.
                 The first build that gets past it fails until it is deleted.
  <name>.out with <name>.native-refusal
                 the same, for a diagnostic of the native back end alone; the
                 VM must print .out.
With --exports, exported_cases.json supplies the invocation and both streams
for each standalone fixture. A nonempty stderr requires a fatal exit. A case
with "lowering_refusal" names the exact diagnostic both back ends still stop
at; the first build that gets past it fails until the entry is deleted.
"native_refusal" is the same for a diagnostic of the native back end alone.
The expectations are written from the language rules, not captured from a run.
"""
import argparse
import json
import os
import re
import shutil
import subprocess
import sys
import tempfile
import unittest
from pathlib import Path

sys.path.insert(0, str(Path(__file__).resolve().parents[1] / "lib"))
from xraytest.diagnostics import fixture_stderr
from xraytest.lir_refusal import paranoid_build, valid_lowering_refusal

XRAY = None
FIXTURES = Path(__file__).resolve().parent.parent / "fixtures" / "xir_language"


def run(argv, **kwargs):
    return subprocess.run(argv, capture_output=True, timeout=30, **kwargs)


class LanguageSurface(unittest.TestCase):
    def check_program(self, source, stdout, stderr=None, native_refusal=None):
        def verify(result):
            self.assertEqual(result.returncode, 0 if stderr is None else 1,
                             result.stderr.decode(errors="replace"))
            self.assertEqual(result.stderr, b"" if stderr is None else stderr)
            self.assertEqual(result.stdout, stdout)

        with self.subTest(backend="vm"):
            verify(run([XRAY, "run", str(source)]))
        with self.subTest(backend="native"), tempfile.TemporaryDirectory(prefix="xray-lang-") as directory:
            exe = Path(directory) / "program.exe"
            built = run([XRAY, "build", str(source), "-o", str(exe)])
            if native_refusal is not None:
                self.assertEqual((built.returncode, built.stderr.decode(errors="replace")),
                                 (1, f"{source.parent}{os.sep}{native_refusal}\n"))
                self.assertFalse(os.path.lexists(exe))
                return
            self.assertEqual(built.returncode, 0, built.stderr.decode(errors="replace"))
            verify(run([str(exe)]))

    def check_export(self, source, case):
        # Each call starts with fresh module state. Keep sibling imports and
        # source coordinates intact when adding the top-level invocation. It
        # makes a script of the module, which has nobody to export to.
        with tempfile.TemporaryDirectory(prefix="xray-export-") as directory:
            program = Path(directory).resolve() / source.name
            for sibling in source.parent.glob("*.xr"):
                if sibling != source:
                    shutil.copyfile(sibling, program.parent / sibling.name)
            body = re.sub(r"(?m)^export (?=\w)", " " * len("export "), source.read_text(encoding="utf-8"))
            if "prelude" in case:
                body = case["prelude"] + "\n" + body
            program.write_text(body + "\n" + case["call"] + "\n", encoding="utf-8")
            location = program.parent / case.get("location", source.name)
            if "lowering_refusal" in case:
                self.check_refusal(program, case["lowering_refusal"])
                return
            stderr = fixture_stderr(case["stderr"], location)
            self.check_program(program, case["stdout"].encode("utf-8"), stderr or None,
                               case.get("native_refusal"))

    def check_refusal(self, program, refusal):
        filename, separator, detail = refusal.partition(":")
        origin = program.parent / filename
        self.assertTrue(separator and origin.parent == program.parent and origin.is_file(), refusal)
        paranoid = paranoid_build(Path(XRAY))
        diagnostics = []
        with tempfile.TemporaryDirectory(prefix="xray-lang-") as directory:
            exe = Path(directory) / "program.exe"
            for backend, argv in (("vm", ["run", str(program)]), ("native", ["build", str(program), "-o", str(exe)])):
                with self.subTest(backend=backend):
                    result = run([XRAY, *argv])
                    actual = result.returncode, result.stdout, result.stderr
                    diagnostics.append(result.stderr)
                    self.assertTrue(valid_lowering_refusal(
                        program, separator + detail, actual, paranoid=paranoid, diagnostic_path=origin),
                        (refusal, actual))
            self.assertFalse(os.path.lexists(exe))
            self.assertEqual(len(diagnostics), 2)
            self.assertEqual(diagnostics[0], diagnostics[1])

    def check_reject(self, source, fragment):
        result = run([XRAY, "check", str(source)])
        self.assertNotEqual(result.returncode, 0)
        self.assertIn(fragment, result.stderr.decode(errors="replace"))


def add_cases():
    for source in sorted(FIXTURES.glob("*.xr")):
        out = source.with_suffix(".out")
        reject = source.with_suffix(".reject")
        fault = source.with_suffix(".fault")
        if reject.is_file():
            if out.is_file() or fault.is_file():
                raise SystemExit(f"{source.name}: .reject is exclusive")
            fragment = reject.read_text(encoding="utf-8").strip()
            setattr(LanguageSurface, f"test_{source.stem}",
                    lambda self, s=source, f=fragment: self.check_reject(s, f))
            continue
        if not out.is_file():
            raise SystemExit(f"{source.name}: missing .out")
        stdout = out.read_text(encoding="utf-8").encode("utf-8")
        refusal = source.with_suffix(".refusal")
        if refusal.is_file():
            if fault.is_file():
                raise SystemExit(f"{source.name}: .refusal excludes .fault")
            setattr(LanguageSurface, f"test_{source.stem}",
                    lambda self, s=source, r=refusal.read_text(encoding="utf-8").strip(): self.check_refusal(s, r))
            continue
        stderr = None
        if fault.is_file():
            stderr = fixture_stderr(fault.read_text(encoding="utf-8"), source)
            if not stderr.startswith(b"[Uncaught Panic] "):
                raise SystemExit(f"{source.name}: expected a complete panic diagnostic")
        native = source.with_suffix(".native-refusal")
        native_refusal = native.read_text(encoding="utf-8").strip() if native.is_file() else None
        setattr(LanguageSurface, f"test_{source.stem}",
                lambda self, s=source, o=stdout, e=stderr, n=native_refusal: self.check_program(s, o, e, n))


def add_exports():
    cases = json.loads((FIXTURES / "exported_cases.json").read_text(encoding="utf-8"))
    for relative, entries in cases.items():
        source = (FIXTURES.parent / relative).resolve(strict=True)
        for name, case in entries.items():
            if case["stderr"] and not case["stderr"].startswith("[Uncaught Panic] "):
                raise SystemExit(f"{relative} {name}: expected a complete panic diagnostic")
            test = f"test_{relative[:-3].replace('/', '_')}_{name}"
            if hasattr(LanguageSurface, test):
                raise SystemExit(f"duplicate exported case {test}")
            setattr(LanguageSurface, test,
                    lambda self, s=source, c=case: self.check_export(s, c))


def add_explicit_cases(pairs):
    for index, (source_name, expected_name) in enumerate(pairs):
        source = Path(source_name).resolve(strict=True)
        expected = Path(expected_name).resolve(strict=True).read_bytes()
        setattr(LanguageSurface, f"test_explicit_{index}_{source.stem}",
                lambda self, s=source, e=expected: self.check_program(s, e))


if __name__ == "__main__":
    parser = argparse.ArgumentParser()
    parser.add_argument("--xray", required=True)
    mode = parser.add_mutually_exclusive_group()
    mode.add_argument("--exports", action="store_true")
    mode.add_argument("--case", nargs=2, action="append", metavar=("SOURCE", "EXPECTED"))
    args, rest = parser.parse_known_args()
    XRAY = str(Path(args.xray).resolve())
    if args.exports:
        add_exports()
    elif args.case:
        add_explicit_cases(args.case)
    else:
        add_cases()
    unittest.main(argv=[sys.argv[0]] + rest)
