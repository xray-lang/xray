#!/usr/bin/env python3
"""Select the CTest cases that a change can affect.

    scripts/affected_tests.py [--build build] [--base origin/main]

prints the tests for the change since the merge base of --base and HEAD
(committed, staged, unstaged and untracked files), and the reason for each.
`t.py affected` builds and runs them.

HOW A CHANGE REACHES A TEST

A changed path reaches tests in four ways, and each is followed separately:

1. Build graph. When the path is a build input, Ninja knows exactly which
   outputs it feeds: `ninja -t graph` gives the manifest edges and
   `ninja -t deps` the header dependencies recorded by the last build. Every
   test whose command or environment names a reached build artifact is
   affected. This is exact for compiled C tests and their helper drivers.

2. Test inputs. A path named in a test's command or environment (its script,
   a case file, a corpus directory) affects that test.

3. Path references. Test drivers usually name their data by path inside the
   script. A changed file that is not a build input is looked up in the
   drivers, the C test sources and the compile commands: by its full path,
   its Python module name, its file name within the same test area, the
   drivers in its own directory, and then its parent directories, deepest
   first. The first clue that names a test decides.

4. Area table. The product binary `xray` is a build artifact of almost every
   source file and a dependency of hundreds of script-driven tests, so the
   build graph cannot narrow those. AREAS maps a changed area to the CTest
   labels that own its behaviour, applied to script-driven tests only;
   compiled C tests are always decided by the build graph.

The selection fails closed. A path compiled into `xray` with no area row, a
path that is neither a build input, a test input, a referenced file nor
covered by a row, a build configuration change, and a build tree with
unrecorded header dependencies all select every test and print why.

Exit status 2 means that the selector could not decide (no build tree, an
unreachable base).
"""

from __future__ import annotations

import argparse
import fnmatch
import json
import os
import re
import sys
from collections import defaultdict
from dataclasses import dataclass, field
from pathlib import Path
from typing import Callable, Dict, Iterable, List, Optional, Sequence, Set, Tuple

REPO_ROOT = Path(__file__).resolve().parent.parent
sys.path.insert(0, str(REPO_ROOT / "tests" / "lib"))
from xraytest import platform, proc  # noqa: E402

PRODUCT_ARTIFACTS = frozenset({"xray", "xray.exe"})
OBJECT_SUFFIXES = (".o", ".obj")
TEXT_LIMIT_BYTES = 4 * 1024 * 1024


@dataclass(frozen=True)
class Area:
    """One row of the area table.

    Patterns are fnmatch globs over repository-relative POSIX paths, and `*`
    also matches `/`. The first row with a matching pattern decides the
    path, so specific rows precede general ones. A fallback row applies only
    when the build graph, the test commands and the driver references left
    the path undecided.
    """

    patterns: Tuple[str, ...]
    why: str
    labels: Tuple[str, ...] = ()
    tests: Tuple[str, ...] = ()
    product: bool = False
    scripts: bool = False
    everything: bool = False
    fallback: bool = False


PRODUCT_WIDE = "front and middle end of every program the product compiles"

AREAS: Tuple[Area, ...] = (
    Area(("CMakeLists.txt", "*/CMakeLists.txt", "*.cmake", "cmake/*"),
         "build configuration can change flags, targets and test registration",
         everything=True),
    Area(("scripts/affected_tests.py", "tests/tools/test_affected_tests.py",
          "CMakePresets.json"),
         "affected-test selector and the build preset",
         tests=("affected_tests_selector",)),
    Area(("README.md", "README_CN.md", "CONTRIBUTING.md", "AGENTS.md", "LICENSE",
          ".github/*",
          ".clang-format", ".clang-tidy", ".gitignore",
          ".git-blame-ignore-revs", "Dockerfile.build"),
         "documentation and repository metadata; a test that reads one names it"),
    Area(("LANGUAGE_SPEC.md", "LANGUAGE_SPEC_CN.md", "spec/*"),
         "language specification sources and their generated documents",
         labels=("spec", "docs")),
    Area(("third_party/unicode/*",),
         "Unicode data that the generated tables are made of",
         tests=("check_unicode_generated",)),
    Area(("bench/*",), "benchmark programs and their runners", labels=("performance",)),
    Area(("tools/stdlibgen/*",), "standard library metadata generator",
         labels=("stdlib", "metadata", "generator")),
    Area(("tools/targetquerygen/*", "xisa/*"),
         "target definitions generated into the product", product=True),
    Area(("tools/*",), "code generators and their self-tests",
         labels=("generator", "meta")),
    Area(("include/*",), "public headers compiled into the product", product=True),
    Area(("stdlib/prelude/*", "stdlib/types/*", "stdlib/defs/*"),
         "prelude, core types and native declarations shape every program",
         product=True),
    Area(("stdlib/*",), "standard library modules",
         labels=("stdlib",), tests=("regression_corpus",)),
    Area(("tests/regression/*",), "language regression corpus",
         tests=("regression_corpus",)),
    Area(("tests/compile_errors/*",), "compile-error corpus and its expectation format",
         tests=("compile_error_tests", "expected_format_self_test", "error_code_coverage")),
    Area(("tests/diff/cases/*", "tests/fixtures/*", "demos/*", "tests/programs/*"),
         "catalogues of programs that state their result",
         tests=("programs_1", "programs_2", "programs_3", "programs_4", "example_programs", "test_run_programs")),
    Area(("tests/diff/*",), "random programs", tests=("random_program_diff", "random_program_diff_contract")),
    Area(("src/vm/*",), "register VM: bytecode execution of LIR",
         labels=("vm", "lir")),
    Area(("src/lir/xlir_c.*", "src/lir/xlir_c_*", "src/lir/xi_cgen*"),
         "LIR-to-C emitter and the generated-C verifier",
         labels=("lir", "native", "aot", "generated-c")),
    Area(("src/lir/*",), "LIR lowering, verification and optimisation feed both backends",
         labels=("lir", "vm", "native")),
    Area(("src/runtime/*",), "native runtime linked into generated programs",
         labels=("native", "native-runtime", "runtime")),
    Area(("src/app/lsp/*",), "language server", labels=("lsp",)),
    Area(("src/app/mcp/*",), "MCP server", labels=("mcp",)),
    Area(("src/app/toolchain/*", "src/toolchain/*"),
         "host C toolchain discovery and native linking",
         labels=("toolchain", "native", "aot", "cross", "link")),
    Area(("src/*",), PRODUCT_WIDE, product=True),
    Area(("scripts/embed_*", "scripts/gen_*", "scripts/generate_*"),
         "generators; one whose output is compiled into xray affects every program",
         labels=("generator", "generated", "metadata"), product=True),
    Area(("scripts/*",), "repository tooling that no test names",
         labels=("tooling", "governance"), fallback=True),
    Area(("tests/lib/*",), "shared Python test harness used by every script-driven test",
         scripts=True),
    Area(("tests/*",),
         "test data that no driver, test command or registering CMake file names",
         everything=True, fallback=True),
)


def match_area(path: str, areas: Sequence[Area] = AREAS) -> Optional[Area]:
    for area in areas:
        if any(fnmatch.fnmatchcase(path, pattern) for pattern in area.patterns):
            return area
    return None


# === Paths ===

def _key(path: str) -> str:
    """Comparison form of an absolute path on this host."""
    return os.path.normcase(os.path.normpath(path))


def _posix(path: str) -> str:
    return path.replace("\\", "/")


def _under(path_key: str, root_key: str) -> bool:
    return path_key.startswith(root_key.rstrip(os.sep) + os.sep)


@dataclass(frozen=True)
class Roots:
    source: str
    build: str

    @property
    def source_key(self) -> str:
        return _key(self.source)

    @property
    def build_key(self) -> str:
        return _key(self.build)

    def node(self, label: str) -> str:
        """Normalise a Ninja node label (absolute or build-relative)."""
        label = label.replace("/", os.sep)
        if not os.path.isabs(label):
            label = os.path.join(self.build, label)
        return _key(label)

    def source_node(self, relative: str) -> str:
        return _key(os.path.join(self.source, relative))

    def build_relative(self, key: str) -> Optional[str]:
        if _under(key, self.build_key):
            return _posix(os.path.relpath(key, self.build_key))
        return None

    def source_relative(self, key: str) -> Optional[str]:
        if _under(key, self.source_key) and not _under(key, self.build_key) and key != self.build_key:
            return _posix(os.path.relpath(key, self.source_key))
        return None


# === Test inventory ===

@dataclass(frozen=True)
class TestCase:
    name: str
    labels: frozenset
    artifacts: frozenset
    inputs: frozenset
    executable: bool
    product: bool
    resolved: bool = True

    @property
    def area_driven(self) -> bool:
        """Whether area rows decide this test.

        A compiled test that never runs the product is decided exactly by the
        build graph; anything that runs `xray` or a script is not.
        """
        return self.product or not self.executable


_TOKEN_SPLIT = re.compile(r"[=;,]" + ("|:" if os.pathsep == ":" else ""))


def _path_tokens(values: Iterable[str]) -> List[str]:
    tokens = []
    for value in values:
        for token in _TOKEN_SPLIT.split(str(value)):
            token = token.strip().strip("\"'")
            if token and os.path.isabs(token):
                tokens.append(token)
    return tokens


def parse_inventory(payload: dict, roots: Roots) -> Dict[str, TestCase]:
    """Read `ctest --show-only=json-v1` into test records."""
    inventory: Dict[str, TestCase] = {}
    for test in payload.get("tests") or []:
        name = test.get("name")
        if not isinstance(name, str) or not name:
            continue
        properties = {item.get("name"): item.get("value")
                      for item in test.get("properties") or []}
        if properties.get("DISABLED") is True:
            continue
        command = [str(value) for value in test.get("command") or []]
        environment = [str(value) for value in properties.get("ENVIRONMENT") or []]
        artifacts, inputs = set(), set()
        for token in _path_tokens(command + environment):
            key = _key(token)
            built = roots.build_relative(key)
            if built:
                artifacts.add(built)
                continue
            relative = roots.source_relative(key)
            if relative:
                inputs.add(relative)
        first = roots.build_relative(_key(command[0])) if command and os.path.isabs(command[0]) else None
        inventory[name] = TestCase(
            name=name,
            labels=frozenset(properties.get("LABELS") or ()),
            artifacts=frozenset(artifacts),
            inputs=frozenset(inputs),
            executable=bool(first) and first not in PRODUCT_ARTIFACTS,
            product=bool(artifacts & PRODUCT_ARTIFACTS),
            resolved=bool(command),
        )
    return inventory


# === Build graph ===

_EDGE = re.compile(r'^"([^"]+)" -> "([^"]+)"(?: \[(.*)\])?$')
_NODE = re.compile(r'^"([^"]+)" \[label="(.*)"(, shape=ellipse)?\]$')


@dataclass
class BuildGraph:
    """Forward dependency edges between normalised paths."""

    forward: Dict[str, Set[str]] = field(default_factory=lambda: defaultdict(set))
    unrecorded_objects: Set[str] = field(default_factory=set)

    def __contains__(self, key: str) -> bool:
        return key in self.forward

    def reach(self, starts: Iterable[str]) -> Set[str]:
        seen = set(starts)
        pending = list(seen)
        while pending:
            for successor in self.forward.get(pending.pop(), ()):
                if successor not in seen:
                    seen.add(successor)
                    pending.append(successor)
        return seen


def parse_graph(graph_text: str, deps_text: str, roots: Roots) -> BuildGraph:
    """Combine `ninja -t graph` (manifest) and `ninja -t deps` (headers).

    Order-only inputs are ordering constraints, not content dependencies, so
    they are not followed.
    """
    labels: Dict[str, str] = {}
    edge_nodes: Set[str] = set()
    edges: List[Tuple[str, str, bool]] = []
    for line in graph_text.splitlines():
        match = _EDGE.match(line)
        if match:
            edges.append((match.group(1), match.group(2), "dotted" in (match.group(3) or "")))
            continue
        match = _NODE.match(line)
        if match:
            if match.group(3):
                edge_nodes.add(match.group(1))
            else:
                labels[match.group(1)] = roots.node(match.group(2))

    graph = BuildGraph()
    edge_outputs: Dict[str, Set[str]] = defaultdict(set)
    for source, target, _ in edges:
        if source in edge_nodes and target in labels:
            edge_outputs[source].add(labels[target])
    outputs: Set[str] = set()
    for source, target, order_only in edges:
        if order_only or source in edge_nodes or source not in labels:
            continue
        if target in edge_nodes:
            reached = edge_outputs.get(target, set())
        elif target in labels:
            reached = {labels[target]}
        else:
            continue
        graph.forward[labels[source]].update(reached)
        outputs.update(reached)
    for node in labels.values():
        graph.forward.setdefault(node, set())

    recorded: Set[str] = set()
    current: Optional[str] = None
    for line in deps_text.splitlines():
        if not line.strip():
            continue
        if not line[0].isspace():
            head, separator, _ = line.partition(": #deps ")
            current = roots.node(head) if separator else None
            if current:
                recorded.add(current)
        elif current:
            graph.forward[roots.node(line.strip())].add(current)
    graph.unrecorded_objects = {node for node in outputs
                                if node.endswith(OBJECT_SUFFIXES) and node not in recorded}
    return graph


# === Path references ===

_TEXT_SUFFIXES = (".py", ".sh", ".ps1", ".cmake", ".c", ".h", ".inc", ".json", ".toml",
                  ".txt", ".xr", ".def", ".yml", ".yaml", ".cfg", ".ini")


def _read_text(path: str) -> Optional[str]:
    try:
        if os.path.getsize(path) > TEXT_LIMIT_BYTES:
            return None
        with open(path, "rb") as handle:
            data = handle.read()
    except OSError:
        return None
    if b"\0" in data:
        return None
    return data.decode("utf-8", "replace")


@dataclass(frozen=True)
class Clue:
    """One way a driver can name a changed path.

    When `area` is set, only drivers under that directory count, which keeps
    a bare file name from matching an unrelated driver elsewhere. When
    `location` is set, only drivers that live directly in that directory
    count, for names spelled relative to the driver itself.
    """

    needle: str
    pattern: "re.Pattern[str]"
    area: str = ""
    location: str = ""


SCRIPT_SUFFIXES = (".py", ".sh", ".ps1")
_IMPORT = re.compile(r'from\s+"(\.{1,2}/[^"]+)"')


def _path_pattern(needle: str) -> "re.Pattern[str]":
    """Match `a/b/c` as one string or as quoted components joined in code.

    Drivers spell the same directory as "tests/regression",
    ROOT / "tests" / "regression" or os.path.join("tests", "regression").
    A mention followed by a further literal component names a different,
    deeper path and does not count; one followed by a computed component
    (an f-string field, a variable) does.
    """
    slash = r"(?<![\w.-])" + re.escape(needle) + r"(?![\w-]|/[\w.-])"
    parts = needle.split("/")
    if len(parts) < 2:
        return re.compile(slash)
    joined = (r"\s*[/,]\s*".join(r"[\"']" + re.escape(part) + r"[\"']" for part in parts)
              + r"(?!\s*[/,]\s*[\"'])")
    return re.compile(slash + "|" + joined)


def reference_clues(path: str) -> List[Clue]:
    """Ways a driver could name `path`, most specific first."""
    parts = path.split("/")
    name = parts[-1]
    clues = [Clue(path, _path_pattern(path))]
    if len(name) >= 4:
        clues.append(Clue(f'"{name}"', re.compile(r"[\"']" + re.escape(name) + r"[\"']")))
    if name.endswith(".py") and len(name) >= 9:
        stem = name[:-3]
        clues.append(Clue(stem, re.compile(r"(?<![\w])" + re.escape(stem) + r"(?![\w])")))
    if len(parts) >= 3 and len(name) >= 8:
        area = "/".join(parts[:2])
        clues.append(Clue(f"{name} under {area}", _path_pattern(name), area=area))
    for depth in range(len(parts) - 1, 1, -1):
        location = "/".join(parts[:depth])
        relative = parts[depth:]
        for size in range(len(relative), 0, -1):
            needle = "/".join(relative[:size])
            if size == 1:
                pattern = re.compile(r"[\"']" + re.escape(needle) + r"(?:[\"']|/)")
            else:
                pattern = _path_pattern(needle)
            clues.append(Clue(f"{needle} beside {location}", pattern, location=location))
    clues.extend(Clue("/".join(parts[:depth]), _path_pattern("/".join(parts[:depth])))
                 for depth in range(len(parts) - 1, 1, -1))
    return clues


class ReferenceIndex:
    """Find the tests whose drivers name a path, loaded on first use.

    Drivers are the repository files named by test commands, the build
    inputs outside the product sources (C test sources and their headers),
    and the preprocessor definitions of the compile commands, which often
    carry fixture paths.
    """

    def __init__(self, roots: Roots, inventory: Dict[str, TestCase],
                 graph: Optional[BuildGraph], tests_from_artifacts: Callable[[Set[str]], Set[str]],
                 compile_commands: Optional[str]) -> None:
        self.roots = roots
        self.inventory = inventory
        self.graph = graph
        self.tests_from_artifacts = tests_from_artifacts
        self.compile_commands = compile_commands
        self._drivers: Optional[List[Tuple[str, str, Callable[[], Set[str]]]]] = None
        self._cache: Dict[Clue, Tuple[Set[str], List[str]]] = {}
        self._scripts: Dict[str, Set[str]] = defaultdict(set)
        self._imports: Optional[Dict[str, Set[str]]] = None
        for test in inventory.values():
            for item in test.inputs:
                if item.endswith(SCRIPT_SUFFIXES) and "/" in item:
                    self._scripts[item.rsplit("/", 1)[0]].add(test.name)

    def _graph_tests(self, key: str) -> Callable[[], Set[str]]:
        def resolve() -> Set[str]:
            if self.graph is None:
                return set()
            return self.tests_from_artifacts(self.graph.reach([key]))
        return resolve

    def _load(self) -> List[Tuple[str, str, Callable[[], Set[str]]]]:
        drivers: List[Tuple[str, str, Callable[[], Set[str]]]] = []
        owners: Dict[str, Set[str]] = defaultdict(set)
        for test in self.inventory.values():
            for item in test.inputs:
                owners[item].add(test.name)
        for item, names in sorted(owners.items()):
            text = _read_text(os.path.join(self.roots.source, item))
            if text is not None:
                drivers.append((item, text, lambda names=names: set(names)))
        if self.graph is not None:
            for key in sorted(self.graph.forward):
                relative = self.roots.source_relative(key)
                if (not relative or relative in owners or
                        relative.startswith(("src/", "include/", "stdlib/")) or
                        not relative.endswith(_TEXT_SUFFIXES)):
                    continue
                text = _read_text(key)
                if text is not None:
                    drivers.append((relative, text, self._graph_tests(key)))
        if self.compile_commands:
            try:
                entries = json.loads(self.compile_commands)
            except ValueError:
                entries = []
            for entry in entries if isinstance(entries, list) else []:
                command = entry.get("command") or " ".join(entry.get("arguments") or [])
                # Fixture locations reach C tests through definitions; include
                # directories name whole trees and would tie every object to them.
                command = " ".join(token for token in command.split() if token.startswith("-D"))
                output = entry.get("output")
                directory = entry.get("directory") or self.roots.build
                if not output or not command:
                    continue
                key = _key(output if os.path.isabs(output) else os.path.join(directory, output))
                drivers.append(("compile command of " + (self.roots.build_relative(key) or output),
                                command, self._graph_tests(key)))
        return drivers

    def _resolve(self, clue: Clue) -> Tuple[Set[str], List[str]]:
        if clue not in self._cache:
            assert self._drivers is not None
            names: Set[str] = set()
            where: List[str] = []
            for driver, text, resolve in self._drivers:
                if clue.area and not driver.startswith(clue.area + "/"):
                    continue
                if clue.location and driver.rpartition("/")[0] != clue.location:
                    continue
                if not clue.pattern.search(text):
                    continue
                found = resolve()
                if found:
                    names |= found
                    where.append(driver)
            self._cache[clue] = (names, where)
        return self._cache[clue]

    def lookup(self, path: str) -> Optional[Tuple[str, Set[str], List[str]]]:
        """Return (clues, tests, drivers) for every clue that names a test.

        Clues are united rather than ranked: a driver that names a parent
        directory may walk all of it, so a precise mention of the file by
        one driver does not clear the others.
        """
        if self._drivers is None:
            self._drivers = self._load()
        needles: List[str] = []
        names: Set[str] = set()
        where: List[str] = []
        for clue in reference_clues(path):
            found, drivers = self._resolve(clue)
            if found:
                needles.append(clue.needle)
                names |= found
                where.extend(d for d in drivers if d not in where)
        if not names:
            return None
        return ", ".join(needles), names, where

    def importers(self, path: str) -> List[str]:
        """Xray sources that import `path`, directly or through other imports.

        A library module is reached only through the cases that import it,
        so the importers stand in for it when looking up owners.
        """
        if self._imports is None:
            self._imports = defaultdict(set)
            listing = proc.run(["git", "-C", self.roots.source, "grep", "-n", "-E",
                                r'from[[:space:]]+"\.{1,2}/', "--", "*.xr"])
            for line in listing.stdout.decode("utf-8", "replace").splitlines():
                importer, _, rest = line.partition(":")
                _, _, text = rest.partition(":")
                for target in _IMPORT.findall(text):
                    resolved = _posix(os.path.normpath(os.path.join(os.path.dirname(importer), target)))
                    if not resolved.endswith(".xr"):
                        resolved += ".xr"
                    self._imports[resolved].add(importer)
        found: List[str] = []
        pending = [path]
        while pending and len(found) < 200:
            for importer in sorted(self._imports.get(pending.pop(), ())):
                if importer != path and importer not in found:
                    found.append(importer)
                    pending.append(importer)
        return found

    def nearest_runners(self, path: str) -> Optional[Tuple[str, Set[str]]]:
        """Tests whose scripts live in the nearest enclosing directory that has any.

        A runner often finds its cases relative to its own location, so no
        text names them. Used only when no clue names the path; top-level
        directories are too broad to imply ownership.
        """
        parts = path.split("/")
        for depth in range(len(parts) - 1, 1, -1):
            directory = "/".join(parts[:depth])
            if directory in self._scripts:
                return directory, set(self._scripts[directory])
        return None


# === Selection ===

@dataclass
class Selection:
    tests: Dict[str, List[str]] = field(default_factory=dict)
    paths: List[Tuple[str, str]] = field(default_factory=list)
    superset: List[str] = field(default_factory=list)


def select(changed: Sequence[str], inventory: Dict[str, TestCase], roots: Roots,
           graph: Optional[BuildGraph], references: Optional[ReferenceIndex],
           areas: Sequence[Area] = AREAS) -> Selection:
    picked: Dict[str, List[str]] = defaultdict(list)
    selection = Selection()
    by_artifact: Dict[str, Set[str]] = defaultdict(set)
    for test in inventory.values():
        for artifact in test.artifacts:
            by_artifact[artifact].add(test.name)

    def add(names: Iterable[str], reason: str) -> None:
        for name in names:
            if reason not in picked[name]:
                picked[name].append(reason)

    unresolved = sorted(t.name for t in inventory.values() if not t.resolved)
    if unresolved:
        selection.superset.append(
            f"{len(unresolved)} test(s) have no command yet because their executables are not "
            f"built (first: {unresolved[0]}); build the tree once so their inputs are known")
    if graph is None:
        selection.superset.append("no Ninja build graph is available")
    elif graph.unrecorded_objects:
        selection.superset.append(
            f"{len(graph.unrecorded_objects)} object(s) have no recorded header dependencies; "
            "build the tree once so Ninja records them")

    manifest = roots.node("build.ninja")

    def configure_only(node: str) -> bool:
        """Whether `node` feeds only CMake's regeneration of the manifest.

        Files CMake reads while configuring (included scripts, templates,
        data it parses) reach build.ninja and nothing else; the graph says
        nothing about which tests they change, so they are decided like any
        other non-build file.
        """
        return graph is not None and graph.reach([node]) - {node} <= {manifest}

    def decide(path: str, origin: str) -> Tuple[bool, List[str]]:
        """Select the tests `path` reaches; `origin` is the changed path behind it."""
        notes: List[str] = []
        decided = False
        cause = path if path == origin else f"{origin} via {path}"
        area = match_area(path, areas)
        node = roots.source_node(path)
        in_graph = graph is not None and node in graph and not configure_only(node)
        product = False
        if in_graph:
            decided = True
            reached = {roots.build_relative(key) for key in graph.reach([node])}
            reached.discard(None)
            product = bool(reached & PRODUCT_ARTIFACTS)
            artifacts = sorted(a for a in reached if a not in PRODUCT_ARTIFACTS and a in by_artifact)
            for artifact in artifacts:
                add(by_artifact[artifact], f"rebuilds {artifact} ({cause})")
            notes.append(f"build input of {len(artifacts)} test artifact(s)"
                         + (" and xray" if product else ""))
            if product and (area is None or area.fallback):
                selection.superset.append(f"{cause} is compiled into xray but no area row "
                                          "says which tests own it")
        direct = sorted(test.name for test in inventory.values()
                        if any(path == item or path.startswith(item + "/") for item in test.inputs))
        if direct:
            decided = True
            add(direct, f"test input ({cause})")
            notes.append(f"named by {len(direct)} test command(s)")
        if not in_graph and references is not None:
            found = references.lookup(path)
            if found:
                decided = True
                needle, names, where = found
                add(sorted(names), f"driver names {needle} ({cause})")
                shown = ", ".join(where[:3]) + (f" +{len(where) - 3}" if len(where) > 3 else "")
                notes.append(f"{needle} is named by {shown} ({len(names)} test(s))")
            runners = references.nearest_runners(path) if not direct and not found else None
            if runners:
                decided = True
                directory, names = runners
                add(sorted(names), f"runner in {directory} ({cause})")
                notes.append(f"{len(names)} test(s) run scripts in {directory}")
        if area is not None and area.fallback and decided:
            area = None
        decided_elsewhere = decided
        if area is not None:
            decided = True
            notes.append("area " + "|".join(area.patterns[:2]) + f": {area.why}")
            if area.everything:
                selection.superset.append(f"{cause}: {area.why}")
            # Labels and the product row stand in for the build graph only
            # where it cannot narrow: through xray. A build input that never
            # reaches xray is already decided exactly. The product row also
            # covers a file this tree does not build (a host-specific source,
            # say) when nothing else decided it.
            owned_by_graph = in_graph and not product
            if area.product and (product or (not in_graph and not decided_elsewhere)):
                add(sorted(t.name for t in inventory.values() if t.product),
                    f"runs xray ({cause}: {area.why})")
            if area.scripts:
                add(sorted(t.name for t in inventory.values() if not t.executable),
                    f"script-driven ({cause}: {area.why})")
            for label in () if owned_by_graph else area.labels:
                add(sorted(t.name for t in inventory.values()
                           if t.area_driven and label in t.labels),
                    f"label {label} ({cause})")
            add([name for name in area.tests if name in inventory], f"named by area row ({cause})")
        return decided, notes

    for path in changed:
        decided, notes = decide(path, path)
        node = roots.source_node(path)
        if (path.endswith(".xr") and references is not None and
                (graph is None or node not in graph or configure_only(node))):
            importers = references.importers(path)
            for importer in importers:
                if decide(importer, path)[0]:
                    decided = True
            if importers:
                notes.append(f"imported by {len(importers)} source file(s)")
        if not decided:
            selection.superset.append(f"{path}: no build edge, test input, driver reference "
                                      "or area row covers it")
            notes.append("unmapped")
        selection.paths.append((path, "; ".join(notes)))

    if selection.superset:
        for test in inventory.values():
            picked[test.name].insert(0, "conservative superset")
    for name in sorted(picked):
        test = inventory.get(name)
        if test is None:
            continue
        selection.tests[name] = picked[name]
    return selection


# === Build tree access ===

def read_cmake_cache(build: Path) -> Dict[str, Tuple[str, str]]:
    cache: Dict[str, Tuple[str, str]] = {}
    path = build / "CMakeCache.txt"
    for line in path.read_bytes().decode("utf-8", errors="replace").splitlines():
        if not line or line.startswith(("#", "//")):
            continue
        head, separator, value = line.partition("=")
        name, colon, kind = head.partition(":")
        if separator and colon:
            cache[name] = (kind, value)
    return cache


def cache_value(cache: Dict[str, Tuple[str, str]], name: str, default: str = "") -> str:
    return cache.get(name, ("", default))[1]


class Failure(RuntimeError):
    """An environment problem that stops the selector before any verdict."""


def run_tool(argv: Sequence[str], cwd: Optional[Path] = None) -> str:
    result = proc.run(list(argv), cwd=cwd)
    if not result.ok:
        raise Failure(f"{' '.join(str(a) for a in argv)} failed:\n{result.combined_text()}")
    return result.stdout.decode("utf-8", "replace")


@dataclass
class Tree:
    """One configured Ninja build tree and the source tree it belongs to."""

    build: Path
    cache: Dict[str, Tuple[str, str]]
    roots: Roots
    inventory: Dict[str, TestCase]
    ninja: str
    ctest: str
    cmake: str
    _graph: Optional[BuildGraph] = None
    _targets: Optional[Set[str]] = None

    @classmethod
    def open(cls, build: Path) -> "Tree":
        build = build.resolve()
        if not (build / "CMakeCache.txt").is_file():
            raise Failure(f"{build} is not a configured build tree (cmake --preset default)")
        cache = read_cmake_cache(build)
        if cache_value(cache, "CMAKE_GENERATOR") != "Ninja":
            raise Failure(f"{build} was not generated by Ninja")
        source = cache_value(cache, "CMAKE_HOME_DIRECTORY")
        cache_dir = cache_value(cache, "CMAKE_CACHEFILE_DIR", str(build))
        roots = Roots(source=source, build=cache_dir)
        cmake = cache_value(cache, "CMAKE_COMMAND", "cmake")
        ctest = cache_value(cache, "CMAKE_CTEST_COMMAND", "ctest")
        ninja = cache_value(cache, "CMAKE_MAKE_PROGRAM", "ninja")
        payload = json.loads(run_tool([ctest, "--show-only=json-v1"], cwd=build))
        return cls(build=build, cache=cache, roots=roots,
                   inventory=parse_inventory(payload, roots),
                   ninja=ninja, ctest=ctest, cmake=cmake)

    @property
    def targets(self) -> Set[str]:
        if self._targets is None:
            listing = run_tool([self.ninja, "-C", str(self.build), "-t", "targets", "all"])
            self._targets = {_posix(line.rsplit(": ", 1)[0])
                             for line in listing.splitlines() if ": " in line}
        return self._targets

    @property
    def graph(self) -> BuildGraph:
        if self._graph is None:
            artifacts = sorted({a for t in self.inventory.values() for a in t.artifacts} &
                               self.targets)
            graph_text = run_tool([self.ninja, "-C", str(self.build), "-t", "graph", "all",
                                   *artifacts])
            deps_text = run_tool([self.ninja, "-C", str(self.build), "-t", "deps"])
            self._graph = parse_graph(graph_text, deps_text, self.roots)
        return self._graph

    def references(self) -> ReferenceIndex:
        by_artifact: Dict[str, Set[str]] = defaultdict(set)
        for test in self.inventory.values():
            for artifact in test.artifacts:
                by_artifact[artifact].add(test.name)

        def tests_from_artifacts(keys: Set[str]) -> Set[str]:
            names: Set[str] = set()
            for key in keys:
                relative = self.roots.build_relative(key)
                if relative and relative not in PRODUCT_ARTIFACTS:
                    names |= by_artifact.get(relative, set())
            return names

        commands = self.build / "compile_commands.json"
        text = commands.read_bytes().decode("utf-8", errors="replace") if commands.is_file() else None
        return ReferenceIndex(self.roots, self.inventory, self.graph, tests_from_artifacts, text)

    def refresh(self) -> "Tree":
        """Re-run CMake when the manifest is stale and reload the inventory.

        `ctest -N` and `ninja -t` never trigger Ninja's regeneration rule, so
        without this a newly registered test would be missing from the
        selection.
        """
        run_tool([self.cmake, "--build", str(self.build), "--target", "build.ninja"])
        return Tree.open(self.build)

    def build_targets(self, names: Iterable[str]) -> List[str]:
        wanted = {a for name in names for a in self.inventory[name].artifacts}
        if wanted & PRODUCT_ARTIFACTS:
            # The drivers of whole catalogues look for this tool beside the compiler.
            wanted.add(platform.exe_name("program_image"))
        return sorted(wanted & self.targets)

    def resolve_all(self) -> "Tree":
        """Build everything when a test's command is unknown, then reload.

        CTest omits the command of a test whose executable does not exist
        yet, so its build target cannot be derived from the inventory.
        """
        unresolved = [t.name for t in self.inventory.values() if not t.resolved]
        if not unresolved:
            return self
        print(f"==> {len(unresolved)} test executable(s) not built yet (first: {unresolved[0]}); "
              "building all", flush=True)
        build(self, ["all"])
        return Tree.open(self.build)


def git(root: Path, *args: str) -> str:
    return run_tool(["git", "-C", str(root), *args])


def changed_paths(root: Path, base: str) -> Tuple[str, List[str]]:
    """Return the merge-base commit and every path changed since it."""
    merge_base = git(root, "merge-base", base, "HEAD").strip()
    found: Set[str] = set()
    for argv in (("diff", "--name-only", "--no-renames", "-z", merge_base, "HEAD"),
                 ("diff", "--name-only", "--no-renames", "-z", "HEAD"),
                 ("ls-files", "--others", "--exclude-standard", "-z")):
        found.update(item for item in git(root, *argv).split("\0") if item)
    return merge_base, sorted(found)


def build(tree: Tree, targets: Sequence[str]) -> None:
    if not targets:
        return
    print(f"==> building {len(targets)} target(s)", flush=True)
    argv = [tree.cmake, "--build", str(tree.build)]
    for target in targets:
        argv += ["--target", target]
    if proc.run_passthrough(argv) != 0:
        raise Failure("build failed; no test result is valid for this source state")


# === Reporting ===

def print_selection(selection: Selection, merge_base: str, base: str, total: int,
                    verbose: bool) -> None:
    print(f"affected_tests: {len(selection.paths)} changed path(s) since "
          f"{base} (merge base {merge_base[:12]})")
    for path, note in selection.paths:
        print(f"  {path}: {note}")
    if selection.superset:
        print("conservative superset, because:")
        for reason in selection.superset:
            print(f"  - {reason}")
    print(f"selected {len(selection.tests)} of {total} test(s)")
    if verbose or (not selection.superset and len(selection.tests) <= 300):
        width = min(48, max((len(n) for n in selection.tests), default=0))
        for name, reasons in sorted(selection.tests.items()):
            extra = f" (+{len(reasons) - 1} more)" if len(reasons) > 1 else ""
            print(f"  {name:<{width}}  {reasons[0]}{extra}")


def report(tree: Tree, base: str, verbose: bool = False) -> List[str]:
    """Print the selection for the change since `base` and return its tests."""
    root = Path(tree.roots.source)
    top = Path(git(root, "rev-parse", "--show-toplevel").strip())
    if top.resolve() != root.resolve():
        raise Failure(f"{tree.build} belongs to {root}, not to the git tree {top}")
    merge_base, changed = changed_paths(root, base)
    selection = select(changed, tree.inventory, tree.roots, tree.graph, tree.references())
    print_selection(selection, merge_base, base, len(tree.inventory), verbose)
    return sorted(selection.tests)


def main(argv: Optional[Sequence[str]] = None) -> int:
    parser = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    parser.add_argument("--build", type=Path, default=REPO_ROOT / "build", help="configured Ninja build tree")
    parser.add_argument("--base", default="origin/main", help="git ref whose merge base with HEAD is the base")
    parser.add_argument("-v", "--verbose", action="store_true", help="list every selected test")
    args = parser.parse_args(argv)
    try:
        report(Tree.open(args.build), args.base, args.verbose)
    except Failure as error:
        print(f"affected_tests: {error}", file=sys.stderr)
        return 2
    return 0


if __name__ == "__main__":
    sys.exit(main())
