"""Self-tests for the affected-test selector (scripts/affected_tests.py).

The unit tests drive the selection on a synthetic CTest inventory and Ninja
graph. The fixture-repository test configures a small real CMake/Ninja
project in a temporary git repository and runs the selector end to end. When
XRAY_AFFECTED_TESTS_BUILD names a configured tree, the area table is also
checked against the labels and names that tree actually registers.
"""

from __future__ import annotations

import os
import shutil
import subprocess
import sys
import tempfile
import textwrap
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
        self.assertIn("programs_1", row("tests/diff/cases/basic/x.xr").tests)
        self.assertIn("programs_1", row("tests/fixtures/lir_cli/basics/x.xr").tests)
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
        self.assertEqual(len(selection.tests), len(self.inventory))

    def test_unmapped_path_is_a_superset_that_says_why(self):
        selection = self.select("brand_new/file.txt")
        self.assertTrue(any("brand_new/file.txt" in reason for reason in selection.superset))
        self.assertEqual(selection.paths[0][1], "unmapped")

    def test_documentation_row_selects_nothing(self):
        selection = self.select("docs/guide.txt")
        self.assertEqual((selection.tests, selection.superset), ({}, []))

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


class FixtureRepositoryTest(unittest.TestCase):
    """End to end on a small CMake/Ninja project in a temporary git repository."""

    def test_the_selection_follows_headers_and_inputs_and_fails_closed(self):
        with tempfile.TemporaryDirectory(prefix="affected_repo.") as folder:
            self.repo = Path(folder, "repo")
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
                """)
            _write(self.repo / "alpha.c", '#include "shared.h"\nint main(void) { return SHARED; }\n')
            _write(self.repo / "beta.c", "int main(void) { return 0; }\n")
            _write(self.repo / "shared.h", "#define SHARED 0\n")
            _write(self.repo / "tests/data/case.txt", "case\n")
            _write(self.repo / ".gitignore", "build/\n")
            self.git("init", "-q")
            self.git("add", "-A")
            self.git("commit", "-q", "-m", "fixture base")
            self.git("branch", "-q", "base")
            self.checked("cmake", "-S", str(self.repo), "-B", str(self.repo / "build"), "-G", "Ninja")
            self.checked("cmake", "--build", str(self.repo / "build"))

            _write(self.repo / "shared.h", "#define SHARED 0 /* edited */\n")
            self.assertEqual(self.selected(), ["alpha"])
            self.git("commit", "-q", "-a", "-m", "edit the header")
            self.assertEqual(self.selected(), ["alpha"])
            self.git("branch", "-q", "-f", "base")
            _write(self.repo / "tests/data/case.txt", "edited\n")
            self.assertEqual(self.selected(), ["case_data"])
            _write(self.repo / "notes/new.txt", "untracked\n")
            self.assertEqual(self.selected(), ["alpha", "beta", "case_data"])

    def selected(self):
        output = self.checked(sys.executable, str(SELECTOR), "--build", str(self.repo / "build"), "--base", "base", "-v")
        _, _, names = output.partition("selected ")
        return [line.split()[0] for line in names.splitlines()[1:]]

    def git(self, *args):
        self.checked("git", "-C", str(self.repo), "-c", "user.name=fixture", "-c", "user.email=fixture@example.invalid",
                     "-c", "commit.gpgsign=false", *args)

    def checked(self, *argv):
        result = subprocess.run(argv, capture_output=True, text=True, encoding="utf-8", errors="strict")
        self.assertEqual(result.returncode, 0, result.stdout + result.stderr)
        return result.stdout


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
            self.assertEqual(set(area.labels) - labels, set(), f"labels that no test carries: {area.patterns}")
            self.assertEqual(set(area.tests) - set(self.tree.inventory), set(), f"unknown tests: {area.patterns}")


if __name__ == "__main__":
    unittest.main()
