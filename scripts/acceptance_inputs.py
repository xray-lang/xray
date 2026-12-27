"""Enumerate the source and input identities shared by the acceptance runners."""
from __future__ import annotations

from collections import Counter, defaultdict
import hashlib
import json
from pathlib import Path, PurePosixPath
import re
import subprocess
import sys

ROOT = Path(__file__).resolve().parents[1]
sys.path.insert(0, str(ROOT / "tests/lib"))
sys.path.insert(0, str(ROOT / "tests/smoke"))
from xraytest import diagnostics, host_blocking
import acceptance_refusals as refusals
import run_smoke
import check_regression_corpus as gate
import gen_conversion_inventory as conversions
import run_regression_tests as reg
import stdlib_manifest as stdlib
from xray_progress import present

# Scheduling hints only. Every case still needs isolation, a timeout and a
# bounded worker pool, including calls hidden in an imported module.
_EXCLUSIVE = re.compile(
    rb"\.(?:listen|listenTCP|bind|serve|serveHTTP|dial|connect|fetch|httpGet|download|webSocket|request)\s*\("
    rb"|\b(?:Process|process|sys|os|Thread)\.(?:spawn|spawnShell|run|exec|execFile|system|launch|command|popen)\s*\("
    rb"|\b(?:io|os|fs|File|Directory|path|Path)\.(?:remove|delete|write|open|mkdir|rename|symlink|link|copy|create|make|chdir)\w*\s*\("
    rb"|\b(?:import|from)\s+(?:net|http|http2|ws|cluster)\b|\bgo\s*\(\s*pinned\b"
    rb"|[A-Z]:[/\\]|/tmp/|/etc/|/usr/|/var/|/dev/|/Users/"
)


def digest(data: bytes) -> str:
    return hashlib.sha256(data).hexdigest()


def _git(root: Path, *args: str) -> str:
    return subprocess.check_output(["git", "-C", str(root), *args]).decode("utf-8")


def _sources(root: Path, prefix: str = "") -> tuple[str, set[str]]:
    if Path(_git(root, "rev-parse", "--show-toplevel").strip()).resolve() != root:
        raise ValueError(f"expected the repository root: {root}")
    head = _git(root, "rev-parse", "HEAD").strip()
    patterns = [prefix + suffix for suffix in ("*.xr", "*.args", "*.stdin")]
    raw = _git(root, "ls-files", "-z", "--cached", "--others", "--exclude-standard", "--", *patterns)
    paths = set(filter(None, raw.split("\0")))
    if not any(name.endswith(".xr") for name in paths):
        raise ValueError(f"empty source inventory: {root}")
    return head, paths


def _bytes(root: Path, name: str) -> bytes:
    path = root / name
    if (not name or Path(name).anchor or "\\" in name or ".." in PurePosixPath(name).parts
            or PurePosixPath(name).as_posix() != name or path.resolve(strict=True) != path
            or not path.is_relative_to(root) or not path.is_file()):
        raise ValueError(f"aliased or out-of-tree input: {name}")
    return path.read_bytes()


def checkout(root: Path) -> Path:
    """Reject mixed imports when several checkouts share one Python process."""
    modules = (run_smoke, reg, gate, stdlib, conversions, diagnostics, host_blocking, refusals, sys.modules["suite_catalog"],
               sys.modules["xray_progress"], sys.modules["xray_crypto_suite"], sys.modules["trace_oracle"])
    # The same measurement tools may run against a separate baseline checkout.
    # Mixing helper revisions inside a process would make the two runs incomparable.
    root = root.resolve(strict=True)
    if not (root / "tests/smoke/cases.json").is_file() or any(
            not Path(m.__file__).resolve().is_relative_to(ROOT) for m in modules):
        raise ValueError("run acceptance tools from the checkout being measured")
    return root


def _oracle(code: int, stdout: bytes, stderr: bytes) -> dict:
    return dict(exit=code, stdout_sha256=digest(stdout), stderr_sha256=digest(stderr))


def smoke_manifest(root: Path) -> tuple[dict, list, dict]:
    root = checkout(root)
    directory = root / "tests/smoke"
    sources = run_smoke.discover(root)
    current = run_smoke.load_cases(directory / "cases.json", root, sources)
    original = json.loads(_bytes(directory, "original-baseline.json"))
    return sources, current, original


def _smoke(root: Path) -> tuple[dict, dict, dict, dict]:
    sources, current, original = smoke_manifest(root)
    cases = {case["id"]: case for case in current}
    pairs = defaultdict(list)
    oracles = {}
    special = {"suite", "crypto_suite", "stdout_traces", "stdout_channels"}
    for case in current:
        pairs[case["path"]].append(case["id"])
        # Variable complete traces and executable test catalogs have dedicated
        # verifiers. A single stdout digest cannot stand in for those checks.
        if case["mode"] != "build-run" and case["expect"] == "pass" and not special.intersection(case):
            oracles[case["path"]] = _oracle(case["exit_code"], _bytes(root, case["stdout"]), b"")
    fixed = defaultdict(list)
    groups = Counter()
    seen = set()
    kept = {case["id"] for case in present(original["cases"])}
    for case in original["cases"]:
        key = case["id"]
        name = case["path"]
        if key in seen:
            raise ValueError(f"duplicate fixed smoke identity: {key}")
        seen.add(key)
        if key not in kept:
            if name in sources or name in pairs:
                raise ValueError(f"a removed smoke program still exists: {key}")
            groups["native" if case["mode"] == "build-run" else name.split("/", 1)[0]] += 1
            continue
        if key not in cases or cases[key]["path"] != name or cases[key]["mode"] != case["mode"]:
            raise ValueError(f"missing or changed fixed smoke identity: {key}")
        fixed[name].append(key)
        groups["native" if case["mode"] == "build-run" else sources[name].group] += 1
    if original["schema"] != 1 or groups != {"demos": 22, "stdlib": 28, "readme": 6, "native": 3}:
        raise ValueError(f"wrong fixed smoke denominator: {groups}")
    return sources, pairs, fixed, oracles


# Successful array fixtures use their existing sibling output verbatim.
# A bounds panic instead names the rejected index and the array length.
_ARRAY_RUNTIME = {
    "callable_string_binding": (0, ""),
    "class_recursive_read": (0, ""),
    "fixed_field_order": (0, ""),
    "view_copy_wide": (0, ""),
    "view_display": (0, ""),
    "panic_fixed_field_bounds": (1, "[Uncaught Panic] E0430: array index out of range: 2 (length 2)\n"),
}


# The corpus runs every fixture file by itself, without arguments. The expectations
# of a case with one of these keys hold only in its own test, so the corpus runs the
# program without them. An earlier revision is read with these lists too: keep a key
# that the tables dropped until the revision to compare with no longer uses it.
_FIXTURE_EXCLUDED = {
    "directory_link",  # The test first makes a link that the program reads.
    "lowering_error",  # Neither backend can lower the program yet.
    "native_lowering_error",  # Only the VM has this result. The native build is refused.
    "record_times",  # The output holds times, which the test replaces before it compares.
    "source_error",  # The checker refuses the program.
    "stdlib_module",  # The program compiles only at the end of the source of that module.
    "temp_directories",  # The test counts what is left in a temporary directory of its own.
}
_VARIANT_EXCLUDED = {
    "arguments",  # The program prints arguments that the test passes.
    "directory",  # The program starts in a directory that is deleted or has no text name.
    "stdout_posix_utf8",  # The output differs between platforms.
    "stdout_windows_utf8",  # The output differs between platforms.
    "unset_env",  # The program reads variables that the test removes.
}


def _expects(catalog: Path, name: str, spec: dict, required: set, optional: set, excluded: set) -> bool:
    """Tell whether the corpus can check a case. Ignoring an unlisted key would lose its expectations unnoticed."""
    if not required <= spec.keys():
        return False
    unknown = spec.keys() - required - optional - excluded
    if unknown:
        raise ValueError(f"unknown fixture key in {catalog}: {name}: {', '.join(sorted(unknown))}")
    return not excluded & spec.keys()


def _fixtures(root: Path) -> dict[str, dict]:
    """Attach exact runtime expectations for the checkout being measured."""
    result = {}
    for name, (code, template) in _ARRAY_RUNTIME.items():
        key = f"tests/fixtures/lir_cli/array_lower/{name}.xr"
        source = root / key
        if not source.exists():  # A baseline may predate the fixture.
            continue
        stdout = b"" if code else _bytes(root, source.with_suffix(".out").relative_to(root).as_posix())
        result[key] = {"oracle": _oracle(code, stdout, diagnostics.fixture_stderr(template, source))}
    for catalog in sorted((root / "tests/fixtures/lir_cli").rglob("cases.json")):
        for name, spec in json.loads(_bytes(root, catalog.relative_to(root).as_posix())).items():
            if isinstance(spec, dict) and "source" in spec:
                # Fixture variants share an input. Use only the corpus worker count
                # and leave other registered variants to their dedicated tests.
                required = {"exit", "source", "stdout_utf8", "stderr_utf8", "set_env"}
                if (not _expects(catalog, name, spec, required, {"c_count"}, _VARIANT_EXCLUDED)
                        or spec["set_env"] != {"XRAY_WORKERS": "2"}):
                    continue
                file = spec["source"]
                if not isinstance(file, str) or Path(file).name != file or not file.endswith(".xr"):
                    raise ValueError(f"invalid fixture source in {catalog}: {name}")
                name = file[:-3]
                spec = dict(exit=spec["exit"], stdout=spec["stdout_utf8"], stderr=spec["stderr_utf8"],
                            set_env=spec["set_env"])
            required = {"exit", "stdout", "stderr"}
            optional = {"c_count", "set_env", "trace", "whole_module"}
            if not isinstance(spec, dict) or not _expects(catalog, name, spec, required, optional, _FIXTURE_EXCLUDED):
                continue
            env = spec.get("set_env", {})
            if set(env) - {"XRAY_WORKERS"}:
                continue
            path = catalog.parent / (name + ".xr")
            if path.parent != catalog.parent or not path.is_file():
                raise ValueError(f"missing or invalid fixture in {catalog}: {name}")
            if (type(spec["exit"]) is not int or not isinstance(spec["stdout"], str)
                    or not isinstance(spec["stderr"], str)):
                raise ValueError(f"invalid fixture expectations in {catalog}: {name}")
            metadata = {}
            if env:
                workers = int(env["XRAY_WORKERS"])
                if not 1 <= workers <= 256:
                    raise ValueError(f"invalid worker count in {catalog}: {name}")
                metadata["workers"] = workers
            # A place in a file depends on the checkout, so such a text is no exact expectation.
            if not any(place in spec["stderr"] for place in ("{source}", "{raw_source}", "{stdlib}")):
                metadata["oracle"] = _oracle(spec["exit"], spec["stdout"].encode(), spec["stderr"].encode())
            key = path.relative_to(root).as_posix()
            if key in result and metadata != result[key]:
                raise ValueError(f"conflicting fixture expectations for {key}")
            result[key] = metadata
    return result


def _invocations(root: Path, paths: set[str], name: str) -> list[dict]:
    """Preserve both input conventions when a program has distinct samples."""
    result = []
    for stem in (name[:-3], name):
        argv = stem + ".args"
        stdin = stem + ".stdin"
        if argv not in paths and stdin not in paths:
            continue
        args = _bytes(root, argv).decode("utf-8").split() if argv in paths else []
        payload = _bytes(root, stdin) if stdin in paths else b""
        if any("\0" in arg for arg in args):
            raise ValueError(f"invalid arguments for {name}")
        result.append(dict(args=args, stdin=stdin if stdin in paths else None,
                           stdin_sha256=digest(payload)))
    return result or [dict(args=[], stdin=None, stdin_sha256=digest(b""))]


def _group(name: str, regression: set[str]) -> str:
    if name in regression:
        return "regression"
    if name.startswith("tests/regression/"):
        return "regression_fixture"
    if name.startswith("tests/compile_errors/"):
        return "negative"
    if name.startswith("tests/diff/"):
        return "diff"
    return "source"


def _imports(paths: set[str], modules: set[str]) -> dict[str, str]:
    probes = {f"import:{module}": f"import {module}\nprint(1)\n" for module in modules}
    for name in paths:
        parts = PurePosixPath(name).with_suffix("").parts
        if (not name.endswith(".xr") or len(parts) < 3 or parts[0] != "stdlib"
                or parts[1] not in modules or parts[1:] == (parts[1], parts[1])):
            continue
        if all(part.isascii() and part.isidentifier() for part in parts[1:]):
            logical = "std/" + "/".join(parts[1:])
            probes[f"import:{logical}"] = f'import "{logical}" as subject\nprint(1)\n'
    return probes


def _program_rows(root, paths, name, group, *, pairs=(), fixed=(), extras=None):
    data = _bytes(root, name)
    detail = extras or {}
    for index, sample in enumerate(_invocations(root, paths, name)):
        identity = name if index == 0 else name + "#xr-input"
        yield dict(id=identity, path=name, text=None, sha256=digest(data), group=group,
                   smoke_ids=list(pairs) if not index else [], fixed_ids=list(fixed) if not index else [],
                   exclusive=bool(_EXCLUSIVE.search(data)), test=bool(reg.TEST_ANNOTATION.search(data)),
                   **sample, **(detail if not index else {}))


def _regression_files(root: Path, paths: set[str]) -> set[str]:
    selected = {p.relative_to(root).as_posix() for p in reg.collect_cases(root / "tests/regression")}
    if not selected or selected - paths:
        raise ValueError("regression discovery and source inventory disagree")
    return selected


def regression_inputs(root: Path) -> list[dict]:
    """Enumerate the complete regression directory without walking the rest of the project."""
    root = checkout(root)
    _, paths = _sources(root, "tests/regression/")
    selected = _regression_files(root, paths)
    return [row for name in sorted(paths) if name.endswith(".xr")
            for row in _program_rows(root, paths, name, _group(name, selected))]


def host_plan(row: dict, platform: str):
    """Reconstruct the fixture independently of the recorded oracle and process settings."""
    key = row["id"]
    plan = None if row["group"] == "ports" else host_blocking.plan_for(key, platform)
    if plan is None:
        if "host_fixture" in row:
            raise ValueError(f"{key}: unexpected host fixture")
        return None
    expected = plan.manifest()
    observed = {name: row.get(name) for name in expected}
    if (row["group"] != "source" or row["path"] != key or row["args"] != []
            or row["stdin"] is not None or row["stdin_sha256"] != digest(b"")
            or row.get("exclusive") is not True or row.get("has_tests") or row.get("test")
            or row.get("fixed_ids") or row.get("smoke_ids") or row.get("text") is not None
            or json.dumps(expected, sort_keys=True) != json.dumps(observed, sort_keys=True)):
        raise ValueError(f"{key}: invalid host fixture")
    return plan


def _inventory(root: Path, *, external: bool, platform: str = sys.platform) -> dict:
    head, paths = _sources(root)
    sources, pairs, fixed, oracles = ({}, {}, {}, {}) if external else _smoke(root)
    fixtures = {} if external else _fixtures(root)
    regression = set() if external else _regression_files(root, paths)
    programs, support = [], []
    for name in sorted(p for p in paths if p.endswith(".xr")):
        if not external and (name.startswith("stdlib/") or name == "src/xir/xcore_declarations.xr"):
            # Import entries exercise the module in its namespace. Type declarations,
            # private dependencies and prelude sources are compiler inputs.
            support.append(dict(path=name, sha256=digest(_bytes(root, name))))
            continue
        group = "ports" if external else sources[name].group if name in sources else _group(name, regression)
        extras = {"oracle": oracles[name]} if name in oracles else fixtures.get(name)
        plan = None if external else host_blocking.plan_for(name, platform)
        if plan is not None:
            if extras:
                raise ValueError(f"{name}: conflicting fixture settings")
            extras = plan.manifest()
        programs.extend(_program_rows(root, paths, name, group, pairs=pairs.get(name, ()),
                                      fixed=fixed.get(name, ()), extras=extras))

    if not external:
        # A new fixture has no path in the earlier checkout. Exercise its exact
        # bytes with that checkout's compiler and library, apart from its totals.
        for name in sorted(refusals.RULES.keys() - paths):
            if root == ROOT or (root / name).exists():
                raise ValueError(f"{name}: missing or untracked refusal fixture")
            programs.extend(_program_rows(ROOT, {name}, name, "source", extras={"probe_root": str(ROOT)}))
        refusals.require_inventory(programs)
    inventory = dict(head=head, programs=programs, support=support)
    if external:
        entries = sorted(p.relative_to(root).as_posix() for p in conversions.port_entries(root))
        if set(entries) - paths:
            raise ValueError("governed port entries missing from inventory")
        inventory["port_entries"] = entries
    else:
        modules = stdlib.loadable_modules(root)
        generated = _imports(paths, modules)
        smoke_names = {}
        for name, source in sources.items():
            if source.text is None:
                continue
            key = "import:" + PurePosixPath(name).stem if source.group == "stdlib" else name
            if key in smoke_names or (source.group == "stdlib" and key not in generated):
                raise ValueError(f"invalid generated smoke input: {name}")
            generated[key] = source.text
            smoke_names[key] = name
        for key, text in generated.items():
            name = smoke_names.get(key)
            group = sources[name].group if name is not None else "stdlib"
            extras = {"oracle": oracles[name]} if name in oracles else {}
            data = text.encode("utf-8")
            programs.append(dict(id=key, path=None, text=text, sha256=digest(data),
                                 group=group, args=[], stdin=None, stdin_sha256=digest(b""),
                                 smoke_ids=pairs.get(name, []), fixed_ids=fixed.get(name, []),
                                 exclusive=bool(_EXCLUSIVE.search(data)),
                                 test=bool(reg.TEST_ANNOTATION.search(data)), **extras))
        expected = Counter(c for ids in pairs.values() for c in ids)
        if Counter(c for row in programs for c in row["smoke_ids"]) != expected:
            raise ValueError("inventory does not cover every smoke identity exactly once")
        baseline = gate.read_baseline(root / "tests/regression/xir_passing.txt")
        if (not baseline or len(baseline) != len(set(baseline))
                or any("tests/regression/" + k.split("::")[0] not in paths for k in baseline)):
            raise ValueError("missing or inconsistent regression baseline")
        inventory["regression_baseline"] = sorted(baseline)
        inventory["regression_lost"] = gate.read_lost(root / "tests/regression" / gate.LOST)
        inventory["modules"] = sorted(modules)
    programs.sort(key=lambda row: row["id"])
    if len({row["id"] for row in programs}) != len(programs):
        raise ValueError("duplicate program identity")
    inventory["groups"] = dict(sorted(Counter(row["group"] for row in programs).items()))
    return inventory


def discover(root: Path, ports: Path | None = None, *, platform: str = sys.platform) -> dict:
    core = _inventory(checkout(root), external=False, platform=platform)
    external = _inventory(ports.resolve(strict=True), external=True) if ports is not None else None
    return {"schema": 1, "core": core, "ports": external}
