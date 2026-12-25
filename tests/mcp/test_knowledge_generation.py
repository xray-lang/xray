#!/usr/bin/env python3
"""Regression checks for generated MCP knowledge sources."""

from __future__ import annotations

import argparse
import importlib.util
import json
import re
import subprocess
import sys
import tempfile
from pathlib import Path

FENCE_RE = re.compile(r"```xray\n(.*?)\n```", re.S)
SOURCE_FENCE_ID_RE = re.compile(r"^```xray[ \t]+@id=([A-Za-z0-9_.:-]+)(?:[ \t]+@(?:run|check|fragment|error=E\d{4}))?[ \t]*$", re.M)
SYMBOL_RE = re.compile(
    r"\.module = \"(?P<module>[^\"]+)\".*?\.symbols = (?P<symbols>_symbols_[A-Za-z0-9_]+|NULL),"
    r".*?\.symbol_count = (?P<count>[^,]+),",
    re.S,
)
SYMBOL_ARRAY_RE = re.compile(
    r"static const XmcpGeneratedStdlibSymbol (?P<name>_symbols_[A-Za-z0-9_]+)\[\] = \{(?P<body>.*?)\n\};",
    re.S,
)
SYMBOL_NAME_RE = re.compile(r"\.name = \"([^\"]+)\"")

SPEC_QUALITY_BASELINES = {
    "LANGUAGE_SPEC_CN.md": {
        "nonblank_lines": 4080,
        "headings": 340,
        "h2": 26,
        "xray_fences": 155,
        "ebnf_fences": 60,
        "tables": 100,
    },
    "LANGUAGE_SPEC.md": {
        "nonblank_lines": 1098,
        "headings": 138,
        "h2": 26,
        "xray_fences": 64,
        "ebnf_fences": 4,
        "tables": 24,
    },
}


def heading_anchor(heading: str) -> str:
    text = heading.strip().lower()
    text = re.sub(r"^#+\s*", "", text)
    text = text.replace("`", "")
    text = re.sub(r"[^\w\u4e00-\u9fff\s-]", "", text)
    text = re.sub(r"[\s]+", "-", text)
    text = re.sub(r"-+", "-", text)
    return "#" + text.strip("-")


def load_spec_anchors(root: Path) -> set[str]:
    anchors: set[str] = set()
    for line in (root / "LANGUAGE_SPEC_CN.md").read_text(encoding="utf-8").splitlines():
        if line.startswith("#"):
            anchors.add(heading_anchor(line))
    return anchors


def collect_fence_refs(value: object) -> list[str]:
    refs: list[str] = []
    if isinstance(value, dict):
        for key, child in value.items():
            if key == "fences":
                if not isinstance(child, list):
                    refs.append("<invalid>")
                else:
                    refs.extend(str(item) for item in child)
            else:
                refs.extend(collect_fence_refs(child))
    elif isinstance(value, list):
        for item in value:
            refs.extend(collect_fence_refs(item))
    return refs


def section_fence_ids(root: Path) -> set[str]:
    return set(section_fence_index(root))


def section_fence_index(root: Path) -> dict[str, Path]:
    ids: dict[str, Path] = {}
    for path in sorted((root / "spec/source/sections").glob("*.md")):
        for fid in SOURCE_FENCE_ID_RE.findall(path.read_text(encoding="utf-8")):
            ids[fid] = path
    return ids


def check_card_sources(root: Path) -> list[str]:
    cards_root = root / "spec/source/cards"
    legacy_root = root / "spec/source/knowledge"
    fence_ids = section_fence_ids(root)
    anchors = load_spec_anchors(root)
    errors: list[str] = []
    for subdir in ("topics", "resources", "stdlib"):
        legacy_dir = legacy_root / subdir
        if legacy_dir.exists():
            errors.append(f"{legacy_dir.relative_to(root)}: legacy markdown source directory must not exist")
        card_dir = cards_root / subdir
        if not card_dir.is_dir():
            errors.append(f"{card_dir.relative_to(root)}: missing card source directory")
            continue
        paths = sorted(card_dir.glob("*.json"))
        for path in paths:
            try:
                card = json.loads(path.read_text(encoding="utf-8"))
            except json.JSONDecodeError as err:
                errors.append(f"{path.relative_to(root)}: invalid JSON: {err}")
                continue
            stem = path.stem
            if subdir in {"topics", "resources"} and card.get("id") != stem:
                errors.append(f"{path.relative_to(root)}: id must equal filename stem")
            if subdir == "stdlib" and card.get("module") != stem:
                errors.append(f"{path.relative_to(root)}: module must equal filename stem")
            if subdir == "topics":
                spec = card.get("spec_anchor")
                if not spec:
                    errors.append(f"{path.relative_to(root)}: missing spec_anchor")
                elif spec not in anchors:
                    errors.append(f"{path.relative_to(root)}: unknown spec_anchor {spec}")
            for ref in collect_fence_refs(card):
                if ref == "<invalid>":
                    errors.append(f"{path.relative_to(root)}: fences must be a list")
                elif ref not in fence_ids:
                    errors.append(f"{path.relative_to(root)}: unknown fence id {ref}")
    return errors


def run(cmd: list[str], cwd: Path) -> subprocess.CompletedProcess[str]:
    return subprocess.run(cmd, cwd=str(cwd), text=True, encoding="utf-8", errors="strict",
                          stdout=subprocess.PIPE, stderr=subprocess.PIPE, timeout=15)


def check_xray_fences(root: Path, xray: Path) -> list[str]:
    errors: list[str] = []
    for path in sorted((root / "docs/knowledge/topics").glob("*.md")):
        text = path.read_text(encoding="utf-8")
        for idx, match in enumerate(FENCE_RE.finditer(text), 1):
            code = match.group(1).strip() + "\n"
            with tempfile.NamedTemporaryFile("w", suffix=".xr", delete=False, encoding="utf-8") as tmp:
                tmp.write(code)
                tmp_path = Path(tmp.name)
            try:
                # --syntax-only: knowledge-base fences are illustrative
                # snippets that frequently reference placeholder identifiers
                # (`identity`, `nullable_expr`, etc.). The intent of this
                # check is to ensure they at least parse; semantic
                # resolution is not expected to succeed in isolation.
                proc = run([str(xray), "check", "--syntax-only", str(tmp_path)], root)
                if proc.returncode != 0:
                    errors.append(
                        f"{path.relative_to(root)} fence #{idx} failed\n{proc.stdout}{proc.stderr}"
                    )
            finally:
                tmp_path.unlink(missing_ok=True)
    return errors


def generated_symbol_index(generated: Path) -> dict[str, set[str]]:
    text = generated.read_text(encoding="utf-8")
    arrays: dict[str, set[str]] = {}
    for match in SYMBOL_ARRAY_RE.finditer(text):
        arrays[match.group("name")] = set(SYMBOL_NAME_RE.findall(match.group("body")))

    result: dict[str, set[str]] = {}
    for match in SYMBOL_RE.finditer(text):
        module = match.group("module")
        symbols = match.group("symbols")
        if symbols == "NULL":
            result[module] = set()
        else:
            result[module] = arrays.get(symbols, set())
    return result


def source_symbol_index(root: Path) -> dict[str, set[str]]:
    with tempfile.NamedTemporaryFile("w", suffix=".json", delete=False, encoding="utf-8") as tmp:
        inventory_path = Path(tmp.name)
    try:
        inv = run(
            [
                sys.executable,
                str(root / "scripts/gen_api_inventory.py"),
                "--root",
                str(root),
                "--json",
                str(inventory_path),
                "--check-docs",
            ],
            root,
        )
        if inv.returncode != 0:
            raise RuntimeError(inv.stderr or inv.stdout)
        data = json.loads(inventory_path.read_text(encoding="utf-8"))
    finally:
        inventory_path.unlink(missing_ok=True)

    index: dict[str, set[str]] = {}
    for item in data.get("items", []):
        if item.get("doc_surface") != "stdlib":
            continue
        module = item.get("doc_module") or item.get("namespace")
        name = item.get("name", "")
        if not module or not name or item.get("kind") == "module":
            continue
        namespace = item.get("namespace", "")
        qualified = item.get("qualified", name)
        if namespace and namespace != module:
            name = qualified
        index.setdefault(module, set()).add(name)
    return index


def check_symbol_subset(root: Path) -> list[str]:
    generated = generated_symbol_index(root / "src/app/mcp/xmcp_knowledge_generated.c")
    source = source_symbol_index(root)
    errors: list[str] = []
    for module, symbols in sorted(generated.items()):
        extra = symbols - source.get(module, set())
        if extra:
            preview = ", ".join(sorted(extra)[:8])
            errors.append(f"{module}: generated symbols missing from source API inventory: {preview}")
    for module, symbols in sorted(source.items()):
        missing = symbols - generated.get(module, set())
        if missing:
            preview = ", ".join(sorted(missing)[:8])
            errors.append(f"{module}: source API symbols missing from generated knowledge: {preview}")
    return errors


def check_generated_symbol_names(root: Path) -> list[str]:
    generated = generated_symbol_index(root / "src/app/mcp/xmcp_knowledge_generated.c")
    errors: list[str] = []
    for module, symbols in sorted(generated.items()):
        private = [symbol for symbol in symbols if any(part.startswith("_") for part in symbol.split("."))]
        if private:
            preview = ", ".join(sorted(private)[:8])
            errors.append(f"{module}: generated stdlib API exposes private symbol(s): {preview}")
    return errors


def check_generated_stdlib_api_tables(root: Path) -> list[str]:
    text = (root / "src/app/mcp/xmcp_knowledge_generated.c").read_text(encoding="utf-8")
    required = [
        '"## API\\n"',
        '`csv.parseReport`',
        '`http.requestText`',
        '`http.router`',
        '`io.readFile`',
        '`net.dialEndpoint`',
        '`Coro.yield`',
        '`os.run`',
        '`Process.tryWait`',
        '`JSON.parse` | `<T: JSON.Decodable>(text: string, unknown?: JSON.UnknownFields) throws(JSON.ParseError): T`',
        '`JSON.parseWithRest` | `<T: JSON.Decodable>(text: string, nestedUnknownFields?: JSON.UnknownFields) throws(JSON.ParseError): JSON.WithRest<T>`',
        '`JSON.value` | `<T: JSON.Encodable>(value: T): JSON.Value`',
    ]
    return [f"generated stdlib API table missing {needle}" for needle in required if needle not in text]


def check_generated_is_current(root: Path) -> list[str]:
    with tempfile.NamedTemporaryFile("w", suffix=".json", delete=False, encoding="utf-8") as tmp:
        inventory_path = Path(tmp.name)
    try:
        inv = run(
            [
                sys.executable,
                str(root / "scripts/gen_api_inventory.py"),
                "--root",
                str(root),
                "--json",
                str(inventory_path),
                "--check-docs",
            ],
            root,
        )
        if inv.returncode != 0:
            return [inv.stderr or inv.stdout]
        check = run(
            [
                sys.executable,
                str(root / "scripts/gen_mcp_knowledge.py"),
                "--docs",
                str(root / "docs/knowledge"),
                "--spec",
                str(root / "LANGUAGE_SPEC_CN.md"),
                "--api-inventory",
                str(inventory_path),
                "--out",
                str(root / "src/app/mcp/xmcp_knowledge_generated.c"),
                "--check",
            ],
            root,
        )
    finally:
        inventory_path.unlink(missing_ok=True)
    if check.returncode != 0:
        return [check.stderr or check.stdout]
    return []


def spec_quality_metrics(path: Path) -> dict[str, int]:
    text = path.read_text(encoding="utf-8")
    lines = text.splitlines()
    return {
        "nonblank_lines": sum(1 for line in lines if line.strip()),
        "headings": sum(1 for line in lines if line.startswith("#")),
        "h2": sum(1 for line in lines if line.startswith("## ")),
        "xray_fences": text.count("```xray"),
        "ebnf_fences": text.count("```ebnf"),
        "tables": sum(1 for line in lines if line.startswith("|") and "--" in line),
    }



def check_spec_quality_gate(root: Path) -> list[str]:
    errors: list[str] = []
    for rel, baseline in SPEC_QUALITY_BASELINES.items():
        path = root / rel
        metrics = spec_quality_metrics(path)
        for key, minimum in baseline.items():
            actual = metrics[key]
            if actual < minimum:
                errors.append(f"{rel}: {key} dropped below quality baseline: {actual} < {minimum}")
    return errors


def check_topic_metadata_lists(root: Path) -> list[str]:
    topics = sorted(path.stem for path in (root / "spec/source/cards/topics").glob("*.json"))
    paths = [
        root / "src/app/mcp/xmcp_tools.c",
        root / "src/app/mcp/xmcp_resources.c",
    ]
    errors: list[str] = []
    for path in paths:
        text = path.read_text(encoding="utf-8")
        for topic in topics:
            if topic not in text:
                errors.append(f"{path.relative_to(root)}: topic metadata list missing {topic}")
    return errors


def check_prompt_smoke_examples(root: Path, xray: Path) -> list[str]:
    examples = {
        "code-review": "fn add(a: i64, b: i64) -> i64 {\n    return a + b\n}\nprint(add(1, 2))\n",
        "explain-error": (
            "const (tx, rx) = Channel<i64>(1)\n"
            "_ = tx.send(42)\n"
            "var value = rx.recv()\n"
        ),
        "convert-to-xray": (
            "var status = 200\n"
            "var label = match (status) {\n"
            "    200 => \"ok\",\n"
            "    _ => \"other\",\n"
            "}\n"
        ),
        "concurrency-pattern": (
            "fn worker(input: i64) -> i64 {\n"
            "    return input * 2\n"
            "}\n"
            "var task = go worker(21)\n"
            "var result = await task\n"
        ),
        "write-test": (
            "enum Refusal { Denied }\n"
            "@test\n"
            "fn test_add() {\n"
            "    expectEqual(1 + 1, 2)\n"
            "    expect(2 > 1)\n"
            "    expectThrows(() => { throw Refusal.Denied })\n"
            "}\n"
            "@test(panics: \"E0430\")\n"
            "fn test_bounds() {\n"
            "    const values = [3, 4]\n"
            "    print(values[2])\n"
            "}\n"
        ),
    }
    errors: list[str] = []
    for name, code in examples.items():
        with tempfile.NamedTemporaryFile("w", suffix=".xr", delete=False, encoding="utf-8") as tmp:
            tmp.write(code)
            tmp_path = Path(tmp.name)
        try:
            for command in (("check", "test") if name == "write-test" else ("check",)):
                proc = run([str(xray), command, str(tmp_path)], root)
                if proc.returncode != 0:
                    errors.append(f"prompt {name} {command} smoke example failed\n{proc.stdout}{proc.stderr}")
                    break
        finally:
            tmp_path.unlink(missing_ok=True)
    return errors


def check_fence_expectations(root: Path) -> list[str]:
    """Expectation metadata must not hide a card's source or eat its output."""
    path = root / "scripts/gen_language_docs.py"
    spec = importlib.util.spec_from_file_location("language_docs", path)
    if spec is None or spec.loader is None:
        return [f"cannot load {path}"]
    module = importlib.util.module_from_spec(spec)
    spec.loader.exec_module(module)
    errors: list[str] = []
    for expectation in ("", " @run", " @check", " @fragment", " @error=E0331"):
        source = (
            f"```xray @id=example{expectation}\nprint(1)\n```\n"
            "```output\n1\n```\n\n"
            "```xray @id=next @fragment\nprint(2)\n```\n"
        )
        registry: dict[str, dict[str, str]] = {}
        module.extract_fences(path, {"cn": source, "en": source}, registry)
        if registry != {
            "example": {"cn": "print(1)", "en": "print(1)"},
            "next": {"cn": "print(2)", "en": "print(2)"},
        }:
            errors.append(f"fence extraction crossed an output boundary: {expectation!r}")
        rendered = module.strip_fence_id_markers(source)
        expected = source.replace(" @id=example", "").replace(" @id=next", "")
        if rendered != expected:
            errors.append(f"rendering lost expectation metadata: {expectation!r}")
        if SOURCE_FENCE_ID_RE.findall(source) != ["example", "next"]:
            errors.append(f"card validation lost annotated fence IDs: {expectation!r}")
    snippet_path = root / "scripts/check_spec_xray_snippets.py"
    snippet_spec = importlib.util.spec_from_file_location("spec_snippets", snippet_path)
    if snippet_spec is None or snippet_spec.loader is None:
        return errors + [f"cannot load {snippet_path}"]
    snippets = importlib.util.module_from_spec(snippet_spec)
    snippet_spec.loader.exec_module(snippets)
    if snippets.classify("fn main() { print(1) }\nmain()\n") != "runnable":
        errors.append("entry call silently classified as a fragment")
    return errors


def main(argv: list[str]) -> int:
    parser = argparse.ArgumentParser()
    parser.add_argument("--root", required=True, type=Path)
    parser.add_argument("--xray", required=True, type=Path)
    args = parser.parse_args(argv)

    root = args.root.resolve()
    xray = args.xray.resolve()
    errors: list[str] = []
    errors.extend(check_fence_expectations(root))

    # spec/source/ is tracked in-repo; docs/knowledge/ is generated at
    # configure time and may not exist in CI until spec source is present.
    has_docs = (root / "spec/source/cards").is_dir()
    has_knowledge = (root / "docs/knowledge/topics").is_dir()

    if has_docs:
        errors.extend(check_card_sources(root))
        errors.extend(check_topic_metadata_lists(root))
    if has_knowledge:
        errors.extend(check_xray_fences(root, xray))
    if has_docs and has_knowledge:
        errors.extend(check_generated_is_current(root))

    errors.extend(check_spec_quality_gate(root))
    errors.extend(check_symbol_subset(root))
    errors.extend(check_generated_symbol_names(root))
    errors.extend(check_generated_stdlib_api_tables(root))
    errors.extend(check_prompt_smoke_examples(root, xray))

    if errors:
        for err in errors:
            print(err, file=sys.stderr)
        return 1
    return 0


if __name__ == "__main__":
    raise SystemExit(main(sys.argv[1:]))
