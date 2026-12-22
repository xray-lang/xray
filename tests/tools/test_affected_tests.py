"""Self-tests for the affected-test selector (scripts/affected_tests.py).

The unit tests drive the selection on a synthetic CTest inventory and Ninja
graph. The fixture-repository test configures a small real CMake/Ninja
project in a temporary git repository and runs the selector end to end,
including the baseline worktree and the new-failure verdict. When
XRAY_AFFECTED_TESTS_BUILD names a configured tree, the area table is also
checked against the labels and names that tree actually registers.
"""

from __future__ import annotations

import json
import os
import shutil
import subprocess
import sys
import tempfile
import textwrap
import types
import unittest
from pathlib import Path

ROOT = Path(__file__).resolve().parents[2]
sys.path.insert(0, str(ROOT / "scripts"))
import affected_tests as at  # noqa: E402

SELECTOR = ROOT / "scripts" / "affected_tests.py"


def _write(path: Path, text: str) -> None:
    path.parent.mkdir(parents=True, exist_ok=True)
    path.write_text(textwrap.dedent(text), encoding="utf-8")


class AreaTableTests(unittest.TestCase):
    def test_rows_are_well_formed(self):
        for area in at.AREAS:
            self.assertTrue(area.patterns, area)
            self.assertTrue(area.why, area)
            for value in area.labels + area.tests + area.patterns:
                self.assertTrue(value and value == value.strip(), area)

    def test_examples_resolve_to_the_owning_row(self):
        def row(path):
            area = at.match_area(path)
            self.assertIsNotNone(area, path)
            return area

        self.assertEqual(row("src/vm/register/example.c").labels, ("vm", "lir"))
        self.assertIn("native", row("src/lir/xlir_c_example.inc.c").labels)
        self.assertIn("native", row("src/lir/xlir_c.example").labels)
        self.assertNotIn("generated-c", row("src/lir/xlir_callable_example.inc.c").labels)
        self.assertIn("native", row("src/runtime/native/example.c").labels)
        self.assertIn("stdlib", row("stdlib/json/example.xr").labels)
        self.assertTrue(row("stdlib/prelude/example.xr").product)
        self.assertTrue(row("src/xir/example.inc.c").product)
        self.assertIn("lsp", row("src/app/lsp/example.c").labels)
        self.assertTrue(row("CMakeLists.txt").everything)
        self.assertTrue(row("tests/vm/example.cmake").everything)
        self.assertTrue(row("tests/unit/example/CMakeLists.txt").everything)
        self.assertIn("regression_corpus", row("tests/regression/10_stdlib/x.xr").tests)
        self.assertFalse(row("tests/aot/filetests/cgen/x.xr").tests)
        docs = row("README.md")
        self.assertFalse(docs.labels or docs.tests or docs.product or docs.everything)
        fallback = row("tests/brand_new_area/case.xr")
        self.assertTrue(fallback.fallback and fallback.everything)
        self.assertTrue(row("scripts/some_new_tool.py").fallback)
        self.assertIsNone(at.match_area("brand_new_top_level/file.txt"))


class GraphParsingTests(unittest.TestCase):
    def setUp(self):
        self.temp = Path(tempfile.mkdtemp(prefix="affected_graph."))
        self.roots = at.Roots(source=str(self.temp), build=str(self.temp / "build"))

    def tearDown(self):
        shutil.rmtree(self.temp, ignore_errors=True)

    def test_manifest_edges_deps_and_order_only_inputs(self):
        src = (self.temp / "src" / "a.c").as_posix()
        gen = (self.temp / "gen.py").as_posix()
        graph_text = "\n".join([
            'digraph ninja {',
            f'"0x1" [label="{src}"]',
            '"0x2" [label="obj/a.o"]',
            '"0xe1" [label="C_COMPILER", shape=ellipse]',
            '"0xe1" -> "0x2"',
            '"0x1" -> "0xe1" [arrowhead=none]',
            '"0x9" [label="ordering_only"]',
            '"0x9" -> "0xe1" [arrowhead=none style=dotted]',
            '"0x3" [label="test_a"]',
            '"0x2" -> "0x3" [label=" C_EXECUTABLE_LINKER"]',
            f'"0x4" [label="{gen}"]',
            '"0x5" [label="generated.c"]',
            '"0x4" -> "0x5" [label=" CUSTOM_COMMAND"]',
            '}',
        ])
        header = (self.temp / "src" / "a.h").as_posix()
        deps_text = f"obj/a.o: #deps 2, deps mtime 1 (VALID)\n    {src}\n    {header}\n\n"
        graph = at.parse_graph(graph_text, deps_text, self.roots)
        test_a = self.roots.node("test_a")
        self.assertIn(test_a, graph.reach([self.roots.source_node("src/a.c")]))
        self.assertIn(test_a, graph.reach([self.roots.source_node("src/a.h")]))
        self.assertNotIn(test_a, graph.reach([self.roots.node("ordering_only")]))
        self.assertIn(self.roots.node("generated.c"), graph.reach([self.roots.source_node("gen.py")]))
        self.assertEqual(graph.unrecorded_objects, set())

    def test_objects_without_recorded_deps_are_reported(self):
        src = (self.temp / "b.c").as_posix()
        graph_text = f'"0x1" [label="{src}"]\n"0x2" [label="b.o"]\n"0x1" -> "0x2" [label=" CC"]\n'
        graph = at.parse_graph(graph_text, "", self.roots)
        self.assertEqual(graph.unrecorded_objects, {self.roots.node("b.o")})


class SelectionTests(unittest.TestCase):
    """Selection over a synthetic inventory and graph."""

    def setUp(self):
        self.temp = Path(tempfile.mkdtemp(prefix="affected_select."))
        self.source = self.temp
        self.build = self.temp / "build"
        self.roots = at.Roots(source=str(self.source), build=str(self.build))
        python = sys.executable
        b, s = self.build, self.source

        def test(name, command, labels):
            return {"name": name, "command": [str(part) for part in command],
                    "properties": [{"name": "LABELS", "value": labels}]}

        payload = {"tests": [
            test("vm_unit", [b / "test_vm_unit"], ["unit"]),
            test("other_unit", [b / "test_other"], ["unit"]),
            test("vm_cli", [python, s / "tests/cli/run_vm.py", b / "xray"], ["vm", "cli"]),
            test("stdlib_cli", [python, s / "tests/cli/run_stdlib.py", b / "xray"], ["stdlib"]),
            test("scan", [python, s / "scripts/check_scan.py", "--root", s / "src"], ["meta"]),
            test("asan", [python, s / "scripts/run_asan.py"], ["sanitizer", "asan"]),
            test("corpus", [python, s / "tests/corpus/run.py", "--xray=" + str(b / "xray")],
                 ["regression"]),
            test("vm_native", [b / "test_vm_native", b / "xray"], ["vm"]),
        ]}
        self.inventory = at.parse_inventory(payload, self.roots)
        nodes = {
            "a_c": (self.source / "src/vm/a.c").as_posix(),
            "o_c": (self.source / "src/other/o.c").as_posix(),
            "a_o": "obj/a.o", "o_o": "obj/o.o", "core": "libcore.a",
            "vm_unit": "test_vm_unit", "other": "test_other", "xray": "xray",
            "vm_native": "test_vm_native",
        }
        lines = [f'"{key}" [label="{label}"]' for key, label in nodes.items()]
        for source, target in (("a_c", "a_o"), ("o_c", "o_o"), ("a_o", "core"),
                               ("core", "vm_unit"), ("core", "xray"), ("o_o", "other"),
                               ("core", "vm_native")):
            lines.append(f'"{source}" -> "{target}" [label=" rule"]')
        header = (self.source / "src/vm/a.h").as_posix()
        deps = (f"obj/a.o: #deps 2, deps mtime 1 (VALID)\n    {nodes['a_c']}\n    {header}\n"
                f"obj/o.o: #deps 1, deps mtime 1 (VALID)\n    {nodes['o_c']}\n")
        self.graph = at.parse_graph("\n".join(lines), deps, self.roots)
        self.areas = (
            at.Area(("src/vm/*",), "vm", labels=("vm",)),
            at.Area(("src/*",), "product", product=True),
            at.Area(("docs/*",), "documentation"),
            at.Area(("tests/*",), "unnamed test data", everything=True, fallback=True),
        )

    def tearDown(self):
        shutil.rmtree(self.temp, ignore_errors=True)

    def select(self, *paths, areas=None):
        references = at.ReferenceIndex(self.roots, self.inventory, self.graph,
                                       lambda keys: self._tests(keys), None)
        return at.select(list(paths), self.inventory, self.roots, self.graph, references,
                         self.areas if areas is None else areas)

    def _tests(self, keys):
        names = set()
        for key in keys:
            relative = self.roots.build_relative(key)
            for test in self.inventory.values():
                if relative in test.artifacts and relative not in at.PRODUCT_ARTIFACTS:
                    names.add(test.name)
        return names

    def test_inventory_classifies_commands(self):
        self.assertTrue(self.inventory["vm_unit"].executable)
        self.assertFalse(self.inventory["vm_unit"].area_driven)
        self.assertTrue(self.inventory["vm_cli"].product)
        self.assertTrue(self.inventory["corpus"].product)
        self.assertTrue(self.inventory["vm_native"].area_driven)
        self.assertIn("src", self.inventory["scan"].inputs)
        self.assertTrue(self.inventory["asan"].sanitizer)

    def test_vm_source_selects_graph_and_vm_label_tests(self):
        for path in ("src/vm/a.c", "src/vm/a.h"):
            selection = self.select(path)
            self.assertEqual(selection.superset, [])
            self.assertEqual(set(selection.tests), {"vm_unit", "vm_cli", "vm_native", "scan"})
            self.assertTrue(any(r.startswith("rebuilds test_vm_unit")
                                for r in selection.tests["vm_unit"]))

    def test_product_row_selects_every_test_that_runs_xray(self):
        selection = self.select("src/other/o.c")
        self.assertEqual(set(selection.tests), {"other_unit", "scan"})
        selection = self.select("src/vm/a.c", areas=(at.Area(("src/*",), "p", product=True),))
        self.assertEqual(set(selection.tests),
                         {"vm_unit", "vm_cli", "stdlib_cli", "corpus", "vm_native", "scan"})

    def test_product_input_without_row_is_a_superset(self):
        selection = self.select("src/vm/a.c", areas=())
        self.assertTrue(any("no area row" in reason for reason in selection.superset))
        self.assertEqual(len(selection.tests), len(self.inventory) - 1)
        self.assertEqual(selection.sanitizer, {})

    def test_unmapped_path_is_a_superset_that_says_why(self):
        selection = self.select("brand_new/file.txt")
        self.assertTrue(any("brand_new/file.txt" in reason for reason in selection.superset))
        self.assertNotIn("asan", selection.tests)
        self.assertEqual(selection.paths[0][1], "unmapped")

    def test_documentation_row_selects_nothing(self):
        selection = self.select("docs/guide.txt")
        self.assertEqual((selection.tests, selection.superset), ({}, []))

    def test_sanitizer_lane_is_reported_not_selected(self):
        selection = self.select("scripts/run_asan.py")
        self.assertEqual(selection.tests, {})
        self.assertIn("asan", selection.sanitizer)

    def test_driver_reference_decides_test_data(self):
        _write(self.source / "tests/corpus/run.py",
               'CASES = ROOT / "tests" / "corpus" / "cases"\n')
        selection = self.select("tests/corpus/cases/a.xr")
        self.assertEqual(selection.superset, [])
        self.assertEqual(set(selection.tests), {"corpus"})

    def test_deeper_literal_path_does_not_name_its_parent(self):
        _write(self.source / "tests/corpus/run.py", 'ONLY = "tests/corpus/cases/b.xr"\n')
        _write(self.source / "tests/cli/run_vm.py", 'here = SCRIPT_DIR\n')
        selection = self.select("tests/corpus/cases/a.xr")
        self.assertEqual(set(selection.tests), {"corpus"})
        self.assertTrue(any("runner in tests/corpus" in r for r in selection.tests["corpus"]))

    def test_unnamed_test_data_falls_back_to_the_superset(self):
        selection = self.select("tests/orphan/data.txt")
        self.assertTrue(any("unnamed test data" in reason for reason in selection.superset))

    def test_tests_without_a_command_force_the_superset(self):
        payload = {"tests": [{"name": "unbuilt", "properties": []}]}
        self.inventory.update(at.parse_inventory(payload, self.roots))
        self.assertFalse(self.inventory["unbuilt"].resolved)
        selection = self.select("docs/guide.txt")
        self.assertTrue(any("not built" in reason for reason in selection.superset))

    def test_unrecorded_header_dependencies_force_the_superset(self):
        self.graph.unrecorded_objects = {self.roots.node("obj/new.o")}
        selection = self.select("src/vm/a.c")
        self.assertTrue(any("header dependencies" in r for r in selection.superset))

    def test_reference_clues_cover_the_spellings_drivers_use(self):
        needles = [clue.needle for clue in at.reference_clues("tests/vm/modules/lib_case.xr")]
        self.assertEqual(needles[0], "tests/vm/modules/lib_case.xr")
        self.assertIn('"lib_case.xr"', needles)
        self.assertIn("modules beside tests/vm", needles)
        self.assertIn("tests/vm", needles)
        self.assertNotIn("tests", needles)
        pattern = at._path_pattern("tests/regression")
        self.assertTrue(pattern.search('ROOT / "tests" / "regression"'))
        self.assertTrue(pattern.search("root/'tests/regression'"))
        self.assertTrue(pattern.search('f"tests/regression/{name}"'))
        self.assertFalse(pattern.search('"tests/regression/10_stdlib"'))
        self.assertFalse(pattern.search('"tests" / "regression" / "fixtures"'))
        self.assertFalse(pattern.search('"tests/regression_extra"'))


class BaselineTests(unittest.TestCase):
    def setUp(self):
        self.temp = Path(tempfile.mkdtemp(prefix="affected_baseline."))

    def tearDown(self):
        shutil.rmtree(self.temp, ignore_errors=True)

    def test_compare_names_new_failures_and_new_passes(self):
        report = at.compare(
            {"a": "failed", "b": "failed", "c": "passed", "d": "failed", "e": "skipped",
             "f": "passed"},
            {"a": "passed", "b": "failed", "c": "failed", "d": "absent", "e": "failed"})
        self.assertEqual(report["new failures"], ["a"])
        self.assertEqual(report["still failing"], ["b"])
        self.assertEqual(report["new passes"], ["c"])
        self.assertEqual(report["failing, absent at base"], ["d"])

    def test_store_is_keyed_by_commit_and_identity(self):
        identity = {"buildType": "Release", "compiler": "/usr/bin/cc", "options": {"X": "ON"}}
        store = at.BaselineStore(self.temp, "a" * 40, identity)
        self.assertEqual(store.load(), {})
        store.save({"t1": "failed", "t2": "passed"})
        self.assertEqual(store.load(), {"t1": "failed", "t2": "passed"})
        saved = json.loads(store.path.read_text(encoding="utf-8"))
        self.assertEqual(saved["failing"], ["t1"])
        self.assertTrue(store.path.is_relative_to(self.temp / "affected-tests" / "baselines"))
        for other in (at.BaselineStore(self.temp, "b" * 40, identity),
                      at.BaselineStore(self.temp, "a" * 40, dict(identity, buildType="Debug"))):
            self.assertNotEqual(other.path, store.path)
            self.assertEqual(other.load(), {})

    def test_store_rejects_an_entry_for_another_identity(self):
        store = at.BaselineStore(self.temp, "c" * 40, {"buildType": "Release"})
        store.save({"t": "passed"})
        payload = json.loads(store.path.read_text(encoding="utf-8"))
        payload["identity"] = {"buildType": "Debug"}
        store.path.write_text(json.dumps(payload), encoding="utf-8")
        with self.assertRaises(at.Failure):
            store.load()

    def test_junit_outcomes(self):
        report = self.temp / "r.xml"
        report.write_text(
            '<testsuite><testcase name="p" status="run"/>'
            '<testcase name="f" status="fail"><failure message="x"/></testcase>'
            '<testcase name="s" status="notrun"><skipped message="SKIP_RETURN_CODE=77"/></testcase>'
            '<testcase name="m" status="notrun"><skipped message="Unable to find executable"/>'
            '</testcase><testcase name="t" status="fail"><failure message="Timeout"/></testcase>'
            '</testsuite>', encoding="utf-8")
        self.assertEqual(at.parse_junit(report), {"p": "passed", "f": "failed", "s": "skipped",
                                                  "m": "failed", "t": "failed"})


def _candidate(source: Path, build: Path):
    """The parts of a Tree the baseline layout reads."""
    return types.SimpleNamespace(roots=at.Roots(source=str(source), build=str(build)),
                                 build=build)


class BaselineLayoutTests(unittest.TestCase):
    """Where the merge-base checkout and its build tree live."""

    def setUp(self):
        self.temp = Path(tempfile.mkdtemp(prefix="affected_layout.")).resolve()
        self.source = self.temp / "xray"

    def tearDown(self):
        shutil.rmtree(self.temp, ignore_errors=True)

    def test_checkout_is_a_sibling_with_the_build_where_the_candidates_is(self):
        checkout, build = at.baseline_paths(_candidate(self.source, self.source / "build"))
        self.assertEqual(checkout.parent, self.source.parent)
        self.assertTrue(checkout.name.startswith("xray.affected-baseline-"), checkout)
        self.assertEqual(build, checkout / "build")
        nested = at.baseline_paths(_candidate(self.source, self.source / "out" / "release"))
        self.assertEqual(nested[1], nested[0] / "out" / "release")

    def test_out_of_tree_build_keeps_the_baseline_build_in_its_cache(self):
        outside = self.temp / "elsewhere"
        checkout, build = at.baseline_paths(_candidate(self.source, outside))
        self.assertEqual(checkout.parent, self.source.parent)
        self.assertEqual(build, outside / "affected-tests" / "merge-base-build")

    def test_each_build_tree_owns_its_checkout(self):
        first = at.baseline_paths(_candidate(self.source, self.source / "build"))
        second = at.baseline_paths(_candidate(self.source, self.source / "build-release"))
        self.assertNotEqual(first[0], second[0])
        self.assertEqual(first, at.baseline_paths(_candidate(self.source, self.source / "build")))

    @unittest.skipUnless(shutil.which("git"), "needs git")
    def test_a_directory_that_is_not_the_checkout_is_never_checked_out(self):
        # The candidate is a worktree nested in the main checkout, so a plain
        # directory at the baseline path resolves to the main checkout.
        main = self.temp / "main"
        main.mkdir()
        tracked = main / "tracked.txt"
        tracked.write_text("base\n", encoding="utf-8")
        (main / ".gitignore").write_text("wt*\n", encoding="utf-8")

        def git(*args):
            subprocess.run(["git", "-C", str(main), "-c", "user.name=fixture",
                            "-c", "user.email=fixture@example.invalid",
                            "-c", "commit.gpgsign=false", *args],
                           check=True, capture_output=True)

        git("init", "-q")
        git("add", "-A")
        git("commit", "-q", "-m", "base")
        commit = subprocess.run(["git", "-C", str(main), "rev-parse", "HEAD"], check=True,
                                capture_output=True, text=True, encoding="utf-8", errors="strict").stdout.strip()
        worktree = main / "wt"
        git("worktree", "add", "-q", "--detach", str(worktree), commit)
        candidate = _candidate(worktree, worktree / "build")
        leftover = at.baseline_paths(candidate)[0]
        leftover.mkdir()
        (leftover / "stray.txt").write_text("stray\n", encoding="utf-8")
        tracked.write_text("uncommitted\n", encoding="utf-8")
        with self.assertRaises(at.Failure):
            at.baseline_checkout(candidate, commit)
        self.assertEqual(tracked.read_text(encoding="utf-8"), "uncommitted\n")


def _tool(name):
    return shutil.which(name)


@unittest.skipUnless(all(_tool(t) for t in ("git", "cmake", "ninja", "ctest")),
                     "needs git, cmake, ninja and ctest")
class FixtureRepositoryTest(unittest.TestCase):
    """End to end on a small CMake/Ninja project in a temporary git repository."""

    def setUp(self):
        self.temp = Path(tempfile.mkdtemp(prefix="affected_repo."))
        self.repo = self.temp / "repo"
        self.build = self.repo / "build"
        _write(self.repo / "CMakeLists.txt", """\
            cmake_minimum_required(VERSION 3.21)
            project(affected_fixture C)
            enable_testing()
            add_executable(test_alpha alpha.c)
            add_executable(test_beta beta.c)
            add_test(NAME alpha COMMAND test_alpha)
            add_test(NAME beta COMMAND test_beta)
            add_test(NAME case_data COMMAND ${CMAKE_COMMAND} -E cat
                     ${CMAKE_SOURCE_DIR}/tests/data/case.txt)
            add_test(NAME scan COMMAND ${CMAKE_COMMAND} -P ${CMAKE_SOURCE_DIR}/scan.cmake
                     ${CMAKE_SOURCE_DIR}/data)
            """)
        # Behaves like the repository's source scanners: it skips every path
        # with a component named build and also reads a sibling checkout.
        _write(self.repo / "scan.cmake", """\
            get_filename_component(root "${CMAKE_ARGV3}" DIRECTORY)
            file(GLOB_RECURSE paths "${CMAKE_ARGV3}/*" "${root}/../neighbour/*")
            foreach(path IN LISTS paths)
              if(path MATCHES "/build/")
                continue()
              endif()
              file(READ "${path}" text)
              if(text MATCHES "residue")
                message(FATAL_ERROR "residue in ${path}")
              endif()
            endforeach()
            """)
        _write(self.repo / "data/notes.txt", "clean\n")
        self.neighbour = self.temp / "neighbour"
        _write(self.repo / "alpha.c", '#include "shared.h"\nint main(void) { return SHARED; }\n')
        _write(self.repo / "beta.c", "int main(void) { return 0; }\n")
        _write(self.repo / "shared.h", "#define SHARED 0\n")
        _write(self.repo / "tests/data/case.txt", "case\n")
        _write(self.repo / ".gitignore", "build/\n.*.xray-build.lock*\n")
        self.git("init", "-q")
        self.git("add", "-A")
        self.git("commit", "-q", "-m", "fixture base")
        self.git("branch", "-q", "base")
        self.run_checked(["cmake", "-S", str(self.repo), "-B", str(self.build), "-G", "Ninja",
                          "-DCMAKE_BUILD_TYPE=Release"])
        self.run_checked(["cmake", "--build", str(self.build)])

    def tearDown(self):
        subprocess.run(["git", "-C", str(self.repo), "worktree", "prune"], capture_output=True)
        shutil.rmtree(self.temp, ignore_errors=True)

    def git(self, *args):
        self.run_checked(["git", "-C", str(self.repo), "-c", "user.name=fixture",
                          "-c", "user.email=fixture@example.invalid",
                          "-c", "commit.gpgsign=false", *args])

    def run_checked(self, argv):
        result = subprocess.run(argv, capture_output=True, text=True, encoding="utf-8", errors="strict")
        self.assertEqual(result.returncode, 0, result.stdout + result.stderr)
        return result

    def selector(self, *args):
        env = dict(os.environ, XR_BUILD_LOCK_TIMEOUT="60")
        return subprocess.run([sys.executable, str(SELECTOR), "--build", str(self.build),
                               "--base", "base", *args],
                              capture_output=True, text=True, env=env, encoding="utf-8", errors="strict")

    def selection(self):
        result = self.selector("--json")
        self.assertEqual(result.returncode, 0, result.stdout + result.stderr)
        return json.loads(result.stdout)

    def test_selection_follows_headers_inputs_and_fails_closed(self):
        _write(self.repo / "shared.h", "#define SHARED 0 /* edited */\n")
        self.assertEqual(sorted(self.selection()["tests"]), ["alpha"])
        self.git("checkout", "-q", "--", "shared.h")
        _write(self.repo / "tests/data/case.txt", "edited\n")
        self.assertEqual(sorted(self.selection()["tests"]), ["case_data"])
        self.git("checkout", "-q", "--", "tests/data/case.txt")
        _write(self.repo / "notes/new.txt", "untracked\n")
        selection = self.selection()
        self.assertTrue(selection["superset"])
        self.assertEqual(sorted(selection["tests"]), ["alpha", "beta", "case_data", "scan"])

    def test_run_compares_with_a_baseline_built_at_the_merge_base(self):
        _write(self.repo / "beta.c", "int main(void) { return 1; }\n")
        self.git("commit", "-q", "-am", "break beta")
        result = self.selector("--run", "-j", "2")
        output = result.stdout + result.stderr
        self.assertEqual(result.returncode, 1, output)
        self.assertIn("new failures: 1\n  beta", output)
        baselines = list((self.build / "affected-tests" / "baselines").glob("*.json"))
        self.assertEqual(len(baselines), 1, output)
        stored = json.loads(baselines[0].read_text(encoding="utf-8"))
        self.assertEqual(stored["results"], {"beta": "passed"})
        # A second run reuses the cached baseline instead of running it again.
        again = self.selector("--run", "-j", "2")
        self.assertEqual(again.returncode, 1, again.stdout + again.stderr)
        self.assertNotIn("not cached yet", again.stdout)

    def assert_scan_still_fails_at_base(self):
        """Commit an edit that selects only `scan`; its failure at `base` is not new."""
        if "build" in self.temp.resolve().parts:
            self.skipTest("the temporary directory has a component named build")
        _write(self.repo / "data/notes.txt", "still clean\n")
        self.git("commit", "-q", "-am", "touch the scanned data")
        result = self.selector("--run", "-j", "2")
        output = result.stdout + result.stderr
        self.assertIn("selected 1 of 4", output)
        self.assertIn("new failures: 0\n", output)
        self.assertIn("still failing: 1\n  scan", output)
        self.assertEqual(result.returncode, 0, output)
        # The baseline checkout is the candidate's sibling, with its build
        # tree inside it at the candidate's relative path.
        siblings = sorted(p.name for p in self.temp.iterdir() if p.name.startswith("repo."))
        self.assertEqual(len(siblings), 1, siblings)
        self.assertTrue((self.temp / siblings[0] / "build" / "CMakeCache.txt").is_file(), output)
        cached = sorted(p.name for p in (self.build / "affected-tests").iterdir() if p.is_dir())
        self.assertEqual(cached, ["baselines"])

    def test_failure_at_base_under_ancestor_sensitive_scanner_is_not_new(self):
        _write(self.repo / "data/residue.txt", "residue\n")
        self.git("add", "-A")
        self.git("commit", "-q", "-m", "red at base")
        self.git("branch", "-q", "-f", "base")
        self.assert_scan_still_fails_at_base()

    def test_failure_from_a_sibling_checkout_is_seen_at_base(self):
        _write(self.neighbour / "residue.txt", "residue\n")
        self.assert_scan_still_fails_at_base()


class LiveTreeTests(unittest.TestCase):
    """Check the area table against the tree CTest registered this test in."""

    @classmethod
    def setUpClass(cls):
        build = os.environ.get("XRAY_AFFECTED_TESTS_BUILD")
        if not build or not (Path(build) / "CMakeCache.txt").is_file():
            raise unittest.SkipTest("XRAY_AFFECTED_TESTS_BUILD does not name a configured tree")
        cls.tree = at.Tree.open(Path(build))

    def test_every_row_names_registered_labels_and_tests(self):
        labels = {label for test in self.tree.inventory.values() for label in test.labels}
        for area in at.AREAS:
            if area.labels:
                self.assertTrue(set(area.labels) & labels, f"no test carries {area.labels}")
            if area.tests:
                self.assertTrue(set(area.tests) & set(self.tree.inventory),
                                f"none of {area.tests} is registered")

    def test_presets_partition_on_the_sanitizer_label(self):
        presets = json.loads((ROOT / "CMakePresets.json").read_text(encoding="utf-8"))
        tests = {preset["name"]: preset for preset in presets["testPresets"]}
        pattern = "^" + at.SANITIZER_LABEL + "$"
        self.assertEqual(tests["default"]["filter"]["exclude"]["label"], pattern)
        self.assertEqual(tests["sanitizer"]["filter"]["include"]["label"], pattern)
        lanes = {"asan_focused", "tsan_focused", "lsan_strict", "aot_ubsan", "ffi_asan_smoke"}
        registered = lanes & set(self.tree.inventory)
        for name in registered:
            self.assertTrue(self.tree.inventory[name].sanitizer, name)


if __name__ == "__main__":
    unittest.main()
