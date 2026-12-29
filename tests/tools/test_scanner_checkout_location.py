"""Source scanners must give the same answer wherever the checkout lives.

Several CTest source scanners skip build trees, caches and negative fixtures by
directory name. Matching those names against every component of the absolute
path made them fail open: a checkout under a directory called `build` (a CI
workspace such as /x/build/xray) or `fuzz` skipped every file and passed
without scanning anything. Each case here plants the same small tree at a
plain location and under ancestors that carry every skipped name, then
requires the same exit status, the same output once the location is replaced,
and the planted residue reported.
"""
import json
import os
from pathlib import Path
import shutil
import subprocess
import sys
import tempfile
import unittest

ROOT = Path(__file__).resolve().parents[2]
BYTES_SCANNER = ROOT / "scripts/check_bytes_type_residue.py"
SURFACE_DRIFT_SCANNER = ROOT / "scripts/check_surface_drift.py"
BRANCH_HINT_SCANNER = ROOT / "scripts/check_branch_hint_surface_residue.py"
EXACT_SCALAR_SCANNER = ROOT / "scripts/check_exact_scalar_surface.py"

# Every directory name one of the scanners skips or treats as a negative
# fixture, followed by `spec/source`, whose presence in an absolute path once
# made every file look like public documentation.
SKIPPED_NAMES = (
    "build", "build-asan", "build-fuzz", "cmake-build-debug", ".cache", ".git",
    ".mypy_cache", "__pycache__", "node_modules", "fuzz", "negative",
    "compile_errors", "spec", "source",
)
LOCATIONS = {
    "plain": ("plain",),
    "ci workspace": ("ci", "build"),
    "every skipped name": ("deep",) + SKIPPED_NAMES,
}
# Residue spellings are assembled at run time, so the scanners this file drives
# do not report the file itself when they scan the repository.
LET = "le" + "t"
SPAN = "Byte" + "Span"
VIEW = "Byte" + "View"
LEGACY_HELPER = "xr_array_" + "bytes_len"


def write(path, text):
    path.parent.mkdir(parents=True, exist_ok=True)
    path.write_text(text, encoding="utf-8", newline="\n")


def run(command, cwd, location, env=None):
    result = subprocess.run([sys.executable, "-B", *map(str, command)], cwd=cwd, env=env,
                            capture_output=True, text=True, encoding="utf-8",
                            errors="strict")

    def normalize(text):
        text = text.replace(str(location), "<LOC>")
        return text.replace(os.sep, "/") if os.sep != "/" else text

    return result.returncode, normalize(result.stdout), normalize(result.stderr)


class ScannerCheckoutLocation(unittest.TestCase):
    def setUp(self):
        tmp = tempfile.TemporaryDirectory(prefix="xray-scanner-location-")
        self.addCleanup(tmp.cleanup)
        self.base = Path(tmp.name).resolve()

    def same_everywhere(self, plant, command, env=None, base=None):
        """Run `command` at every location and return the plain result.

        `plant(location, repo)` writes the tree, `command(repo)` builds the
        scanner invocation, and `env(location)` optionally sets its environment.
        """
        results = {}
        for name, parts in LOCATIONS.items():
            location = (base or self.base).joinpath(*parts)
            repo = location / "xray"
            repo.mkdir(parents=True)
            plant(location, repo)
            results[name] = run(command(repo), repo, location,
                                env(location) if env else None)
        plain = results["plain"]
        for name, result in results.items():
            self.assertEqual(result, plain, f"scanner output under the {name} location "
                                            "differs from the plain checkout")
        return plain

    def test_bytes_type_residue(self):
        def plant(location, repo):
            write(repo / "tests/live.xr", f"var span: {SPAN} = make()\n")
            write(repo / "src/live.c", f"{LEGACY_HELPER}(values);\n")
            write(repo / "tests/build/stale.xr", f"var view: {VIEW} = make()\n")
            write(repo / "stdlib/node_modules/stale.json", f"var view: {VIEW} = make()\n")

        status, out, err = self.same_everywhere(plant, lambda repo: [
            BYTES_SCANNER, "--root", repo, "--fail-on-public", "--fail-on-internal-legacy",
            "--max-per-category", "0"])
        self.assertEqual(status, 1, err)
        self.assertIn(f"tests/live.xr:1: var span: {SPAN}", out)
        self.assertIn(f"src/live.c:1: {LEGACY_HELPER}", out)
        self.assertNotIn(VIEW, out)

    def test_residue_inventory_order_and_token_forms(self):
        repo = self.base / "build" / "tree"
        legacy = "XI_" + "BYTES_NEW"
        public = "By" + "tes"
        paths = [repo / "src" / f"case_{n:03d}.c" for n in range(131)]
        for path in reversed(paths):
            write(path, f'int {SPAN};\n{legacy}();\nconst char *s = "{VIEW}";\n')
        write(repo / "stdlib" / "another.xr", f"var data: {public}\n")
        write(repo / "tests" / "both.c", f'{legacy}("{VIEW}");\n')
        write(repo / "tests" / "upper.c", f"{legacy}();\n")
        write(repo / "tests" / "suffix.c", "xrt_array_" + "bytes(x);\n")
        write(repo / "tests" / "later.c", f"{LEGACY_HELPER}(x);\n")
        (repo / "src" / "invalid.c").write_bytes(legacy.encode() + b"\n\xff\n")
        result = subprocess.run([
            sys.executable, "-B", BYTES_SCANNER, "--root", repo, "--json", "--fail-on-internal-legacy",
        ], cwd=repo, capture_output=True)
        self.assertEqual(result.returncode, 1, result.stderr)
        inventory = json.loads(result.stdout)
        self.assertEqual(set(inventory), {
            "INTERNAL_LEGACY_BYTES_NAMING", "PUBLIC_SIGNATURE_BYTES", "PUBLIC_TYPE_BYTEVIEW",
            "CONSTRUCTOR_OPCODE_BYTES",
        })
        self.assertEqual([item["text"] for item in inventory["CONSTRUCTOR_OPCODE_BYTES"]],
                         [f'{legacy}("{VIEW}");'])
        internal = inventory["INTERNAL_LEGACY_BYTES_NAMING"]
        self.assertEqual([(Path(hit["path"]).as_posix(), hit["line"]) for hit in internal],
                         [(f"src/{p.name}", 2) for p in paths] +
                         [("tests/both.c", 1), ("tests/later.c", 1), ("tests/suffix.c", 1), ("tests/upper.c", 1)])
        self.assertEqual([(Path(hit["path"]).as_posix(), hit["line"]) for hit in inventory["PUBLIC_TYPE_BYTEVIEW"]],
                         [(f"src/{p.name}", 3) for p in paths])
        self.assertEqual(inventory["PUBLIC_SIGNATURE_BYTES"][0]["text"], f"var data: {public}")

    def test_surface_drift(self):
        def plant(location, repo):
            write(repo / "tests/live.xr", f"{LET} live = 1\n")
            write(repo / "tests/numbers.xr", "var count: int64 = 1\n")
            write(repo / "docs/knowledge/guide.md", "Counters are int64.\n")
            write(repo / "tests/fuzz/corpus.xr", f"{LET} fuzzed = 1\n")
            write(repo / "tests/build/stale.xr", f"{LET} stale = 1\n")
            write(repo / "tests/stdlib/contracts/demo/probes/legacy.xr", f"{LET} oracle = 1\n")
            knowledge = location / "xray-docs/knowledge"
            write(knowledge / "page.md", f"{LET} page = 1\n")
            write(knowledge / "negative/rejected.md", f"{LET} rejected = 1\n")

        status, out, err = self.same_everywhere(plant, lambda repo: [
            SURFACE_DRIFT_SCANNER, "--root", repo, "--fail-on-hit", "--max-per-category", "0"])
        self.assertEqual(status, 1, err)
        self.assertIn(f"tests/live.xr:1: {LET} live = 1", out)
        self.assertIn("docs/knowledge/guide.md:1: Counters are int64.", out)
        self.assertIn(f"xray-docs/knowledge/page.md:1: {LET} page = 1", out)
        self.assertIn("TOTAL: 3", out)
        for excluded in ("int64 = 1", "fuzzed", "stale", "oracle", "rejected"):
            self.assertNotIn(excluded, out)

    def test_self_tests_under_skipped_temporary_directory(self):
        # Both self-tests build their fixture tree in the temporary directory
        # and require planted residue to be rejected, so a TMPDIR under skipped
        # names exercises the same file walk as a checkout there.
        def temporary_directory(location):
            env = dict(os.environ)
            for name in ("TMPDIR", "TEMP", "TMP"):
                env[name] = str(location)
            return env

        for scanner in (BRANCH_HINT_SCANNER, EXACT_SCALAR_SCANNER):
            with self.subTest(scanner=scanner.name):
                status, out, err = self.same_everywhere(
                    lambda location, repo: None, lambda repo: [scanner, "--self-test"],
                    temporary_directory, base=self.base / scanner.stem)
                self.assertEqual(status, 0, err)
                self.assertIn("self-test: PASS", out)


if __name__ == "__main__":
    unittest.main()
