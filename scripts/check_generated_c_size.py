#!/usr/bin/env python3
"""Measure generated C over the core acceptance corpus in an isolated checkout.

Only the compiler runs. Keep the raw byte counts and hashes, and remove host
prefixes only in source-location metadata for comparisons across checkouts.
"""
from __future__ import annotations

import argparse
from collections import Counter, defaultdict
from concurrent.futures import ThreadPoolExecutor
from difflib import SequenceMatcher
from functools import partial
from hashlib import sha256
import json
import os
from pathlib import Path
import re
import subprocess
import sys
import tempfile

ROOT = Path(__file__).resolve().parents[1]
sys.path.insert(0, str(ROOT / "scripts"))
import acceptance_refusals as refusals
import acceptance_reviews as reviews
from stdlib_symbol_inventory import c_definition_names

STRING = rb'"(?:\\.|[^"\\])*"'
BOUNDARY = re.compile(rb"^[ \t]*#(?:\\\r?\n|[^\n])*|//[^\n]*|/\*.*?\*/|" + STRING
                      + rb"|'(?:\\.|[^'\\])*'|[{};]", re.MULTILINE | re.DOTALL)
LOCATION = re.compile(rb'\s*\{\s*(' + STRING + rb'),\s*(\d+),')
NAME = re.compile(rb'\s*\{\s*\(void \(\*\)\(void\)\)(\w+),\s*((?:' + STRING + rb'\s*)+),\s*(\d+)\s*\},')
NUMBER = re.compile("[0-9]+")
# The name of an instance ends with its declaration and its types, as in
# wrap$286:3. A helper that the compiler makes for a type can hold the type's
# number between underscores. A closure has only its number and, when
# specialized, the same declaration and type suffix inside the brackets.
INSTANCE = re.compile(r"\$[0-9]+(?::[0-9]+)*")
HELPER = re.compile(r"(?:xrt|class_dispatch)_\w*")
HELPER_NUMBER = re.compile(r"(?<=_)[0-9]+(?=_|$)")
CLOSURE = re.compile(r"<closure[0-9]+(?:\$[0-9]+(?::[0-9]+)+)?>")
UNNAMED = "<closure#>"
DIGEST = re.compile("[0-9a-f]{64}")
# An exact alignment looks at every pair of equal functions. One input has 80,000
# functions in four crowds of equal ones; the others have at most 1,500 functions.
EXACT_ALIGNMENT = 5000


def require(ok: bool, message: str) -> None:
    if not ok:
        raise ValueError(message)


def unquote(literal: bytes) -> bytes:
    """The emitter quotes backslashes and quotes, and writes other escapes as octal."""
    return re.sub(rb'\\([0-7]{3}|[\\"])',
                  lambda m: bytes([int(m[1], 8)]) if len(m[1]) == 3 else m[1], literal[1:-1])


def text_shape(text: bytes) -> str:
    """Emission ids, location indexes and other numbers move when an earlier function changes."""
    return sha256(NUMBER.sub("#", text.decode("latin1")).encode("latin1")).hexdigest()


def location_delta(body: bytes, roots: tuple[Path, ...]) -> int:
    # Only the prefix and the width of the accompanying length change. Retain
    # all separators, paths relative to the checkout, and source coordinates.
    prefixes = {}
    for root in roots:
        for path, sep in ((str(root), os.sep), (root.as_posix(), "/")):
            prefix = path.encode("utf-8")
            quoted = sum(2 if c in (34, 92) else 4 if c < 32 or c >= 127 else 1 for c in prefix)
            prefixes[prefix + sep.encode()] = (len(prefix), quoted)
    delta = 0
    for line in body.strip().splitlines():
        match = LOCATION.match(line)
        require(match is not None, "unrecognized source location")
        value = unquote(match[1])
        require(len(value) == int(match[2]), "wrong source location length")
        for prefix, (length, quoted) in prefixes.items():
            if value.startswith(prefix):
                replacement = len(b"<checkout>")
                delta += replacement - quoted + len(str(len(value) - length + replacement)) - len(match[2])
                break
    return delta


def source_names(body: bytes) -> dict[str, str]:
    names = {}
    for line in body.strip().splitlines():
        match = NAME.fullmatch(line.rstrip())
        require(match is not None, "unrecognized source function name")
        symbol = match[1].decode("ascii")
        label = b"".join(unquote(s) for s in re.findall(STRING, match[2]))
        require(symbol not in names and len(label) == int(match[3]), f"invalid source name for {symbol}")
        names[symbol] = label.decode("utf-8")
    return names


def stable_name(name: str) -> str:
    """Drop the numbers that move when an earlier type or declaration changes."""
    if CLOSURE.fullmatch(name):
        return UNNAMED
    if HELPER.fullmatch(name):
        return HELPER_NUMBER.sub("#", name)
    return INSTANCE.sub(lambda part: NUMBER.sub("#", part[0]), name)


def inspect_c(raw: bytes, roots: tuple[Path, ...] = ()) -> dict:
    """Find outermost definitions. Strings, comments, directives and data own no braces."""
    functions, names = {}, {}
    start = depth = delta = 0
    for token in BOUNDARY.finditer(raw):
        value = token[0]
        if value == b"{":
            if depth == 0:
                opening = token.start()
                header = raw[start:opening].strip()
                begin = opening - len(raw[start:opening].lstrip())
            depth += 1
        elif value == b"}":
            depth -= 1
            require(depth >= 0, "unmatched closing brace")
            if depth:
                continue
            end = token.end()
            if header == b"static const XrtSourceLocation xrl_locations[] =":
                delta += location_delta(raw[opening + 1:end - 1], roots)
            elif header == b"static const XrtFunctionName xrl_functions[] =":
                require(not names, "duplicate function map")
                names = source_names(raw[opening + 1:end - 1])
            elif b"=" not in header and (header.endswith(b")") or not header.startswith(
                    (b"typedef ", b"struct ", b"union ", b"enum "))):
                # Reuse the declarator scanner for attributes and callback parameters.
                declared = c_definition_names(header.decode("latin1") + "{")
                require(len(declared) == 1, f"unknown top-level declaration: {header[:120]!r}")
                name = declared[0][0]
                require(name not in functions, f"duplicate definition: {name}")
                functions[name] = {"offset": begin, "bytes": end - begin, "shape": text_shape(raw[begin:end]),
                                   "signature": text_shape(header)}
            start = end
        elif not depth and (value == b";" or value.lstrip().startswith(b"#") or (
                value.startswith((b"//", b"/*")) and not raw[start:token.start()].strip())):
            start = token.end()
    require(depth == 0 and functions and not raw[start:].strip(), "incomplete generated C or no definitions")
    for symbol, name in names.items():
        require(symbol in functions, f"missing source function definition: {symbol}")
        functions[symbol]["source_name"] = name
    return {"bytes": len(raw), "normalized_bytes": len(raw) + delta,
            "sha256": sha256(raw).hexdigest(), "functions": functions}


def reviewed(source: dict) -> bool:
    return source["group"] != "ports" and source["id"] in refusals.RULES


def source_root(source: dict, checkout: Path | None) -> Path | None:
    """A baseline can borrow a reviewed input, never the compiler or its library."""
    if "probe_root" not in source:
        return checkout
    key, raw = source["id"], source["probe_root"]
    require(reviewed(source) and source["group"] == "source" and source["path"] == key
            and not source.get("aliases") and isinstance(raw, str) and Path(raw).is_absolute()
            and str(Path(raw)) == raw and ".." not in Path(raw).parts,
            f"{key}: invalid C generation probe")
    return Path(raw)


def units(core: dict) -> list[dict]:
    """Count a source once when multiple invocations differ only in runtime data."""
    result, seen = {}, set()
    for row in core["programs"]:
        key = row["id"]
        require(key and key not in seen and DIGEST.fullmatch(row["sha256"]), f"invalid input: {key}")
        seen.add(key)
        unit = row["path"] or key
        source = result.setdefault(unit, {**row, "aliases": []})
        require(source["group"] == row["group"] and source["sha256"] == row["sha256"]
                and source.get("probe_root") == row.get("probe_root")
                and source["path"] == row["path"], f"inconsistent invocations of {unit}")
        if key != unit:
            source["aliases"].append(key)
    require(result and any(row["group"] == "stdlib" for row in result.values()),
            "expected core programs and standard-library imports")
    for key, row in result.items():
        require(key == row["id"], f"missing primary input: {key}")
    return list(result.values())


def compile_one(row: dict, *, root: Path, binary: Path, scratch: Path, jobs: int) -> dict:
    from acceptance_runner import _file, _invoke

    key = row["id"]
    source_base = source_root(row, root)
    if "probe_root" in row:
        import acceptance_inputs as inputs
        require(row["probe_root"] == str(inputs.ROOT) and not (root / key).exists(),
                f"{key}: invalid C generation probe root")
    with tempfile.TemporaryDirectory(dir=scratch, prefix="xc-") as tmp:
        work = Path(tmp).resolve()
        if row["path"] is None:
            source = work / "source.xr"
            source.write_bytes(row["text"].encode("utf-8"))
        else:
            source = _file(source_base, row["path"])
        require(sha256(source.read_bytes()).hexdigest() == row["sha256"], f"{key}: changed input")
        output = work / "program.c"
        env = dict(os.environ, XRAY_STDLIB_PATH=str(root / "stdlib"), XRAY_BACKTRACE="0", NO_COLOR="1")
        command = [binary, "build", "-c", source, "-o", output]
        result = _invoke("build", command, env, work, b"", 30, source, source_base, key, jobs)
        require(sha256(source.read_bytes()).hexdigest() == row["sha256"], f"{key}: source changed during build")
        result.update(id=key, argv=list(map(str, command)))
        if result["status"] == "pass":
            require(output.is_file() and output.resolve() == output, f"{key}: missing C output")
            try:
                result.update(inspect_c(output.read_bytes(), (work, root)))
            except ValueError as exc:
                raise ValueError(f"{key}: {exc}") from exc
        else:
            require(not os.path.lexists(output), f"{key}: failed generation left a C output")
        return result


# C emission runs after common lowering. Its own diagnostics do not
# predict a VM result. In both cases the native build must independently
# reproduce the entire diagnostic before it can be counted.
C_DIAGNOSTICS = {
    "operation has no admitted portable C implementation",
    "C value has no receiving physical projection",
    "suspending callable requires scalar captures and parameters",
    "suspending call has an unsupported result or error payload",
    "task continuation parameter type",
    "task continuation with managed or borrowed local storage",
}
CORE_ASSERTIONS = "memory-module-v1:id=23:xray-core-assertions-v1"


def invalid_project(row: dict):
    """The manifest loader reports XR_MANIFEST_INVALID before source checking."""
    if row["status"] == "failure":
        return re.fullmatch(re.escape(row["id"]) + r"(: source authority failed \(2\): ([^\r\n\x00]*))",
                            row["first_diagnostic"])


def totals(rows: list[dict]) -> dict:
    generated = [row for row in rows if row["status"] == "pass"]
    invalid = sum(bool(invalid_project(r)) for r in rows)
    failed = [r["first_diagnostic"] for r in rows if r["status"] == "failure"]
    unlocated = sum(line.startswith("error: ") for line in failed)
    emission = sum(line.rpartition(": ")[2] in C_DIAGNOSTICS and not line.startswith("error: ")
                   for line in failed)
    maximum = max(((fn["bytes"], row["id"], symbol) for row in generated
                   for symbol, fn in row["functions"].items()), default=(0, "", ""))
    return dict(programs=len(rows), generated=len(generated),
                refused=sum(r["status"] == "rejected" for r in rows),
                invalid_projects=invalid,
                unlocated_errors=unlocated, emission_failures=emission,
                post_check_failures=len(failed) - invalid - unlocated,
                bytes=sum(row["bytes"] for row in generated),
                normalized_bytes=sum(row["normalized_bytes"] for row in generated),
                functions=sum(len(row["functions"]) for row in generated),
                largest=dict(zip(("bytes", "program", "symbol"), maximum)))


def check_diagnostic(key: str, check: dict, *messages: str) -> None:
    """The check command appends a stage summary when no source location is available."""
    require(check["status"] == "failure" and check["exit_code"] == 1
            and check["stdout_bytes"] == 0 and check["stdout_sha256"] == sha256(b"").hexdigest()
            and "sanitizer" not in check
            and any(check["first_diagnostic"] == message.partition("\n")[0]
                    and check["stderr_bytes"] == len(message.encode())
                    and check["stderr_sha256"] == sha256(message.encode()).hexdigest()
                    for message in messages), f"{key}: inconsistent check diagnostic")


def verify_failure(row: dict, peer: dict | None, checkout: Path | None, paths: set[str]) -> None:
    """Verify the complete diagnostic against each independent producer."""
    from acceptance_runner import _apply_oracle, _classify

    key = row["id"]
    line = row["first_diagnostic"]
    require(type(row.get("exit_code")) is int and row["exit_code"] == 1
            and type(row.get("stdout_bytes")) is int and row["stdout_bytes"] == 0
            and row.get("stdout_sha256") == sha256(b"").hexdigest()
            and type(row.get("stderr_bytes")) is int and row["stderr_bytes"] > 0
            and isinstance(row.get("stderr_sha256"), str) and DIGEST.fullmatch(row["stderr_sha256"])
            and not {"functions", "bytes", "normalized_bytes", "sha256", "sanitizer"}.intersection(row)
            and _classify("build", 1, line) == row["status"],
            f"{key}: invalid unsuccessful C generation")
    if row["status"] == "rejected":
        # Source rejections can carry more than one diagnostic. Compare both
        # streams with the independent native build, including all later lines.
        build = (peer or {}).get("build", {})
        require(peer and peer.get("id") == key and peer.get("native", {}).get("status") == "not_run"
                and "sanitizer" not in build and valid_time(row)
                and all(type(build.get(field)) is type(row[field]) and build[field] == row[field]
                        for field in ("status", "exit_code", "first_diagnostic", "stdout_bytes",
                                      "stdout_sha256", "stderr_bytes", "stderr_sha256")),
                f"{key}: native build did not reproduce the source rejection")
        return
    require(row["status"] == "failure" and peer is not None and peer["id"] == key
            and peer["native"]["status"] == "not_run" and checkout and checkout.is_absolute(),
            f"{key}: unconfirmed compiler failure: {line}")
    check = peer["check"]
    project = invalid_project(row)
    stages = [("build", peer["build"]), ("emit", row)]
    shared = True
    if project:
        name = key
        suffix, message = project.groups()
        detail = f"error: {message}\n" if message else ""
        require(peer["path"] == key, f"{key}: unexpected project entry")
        check_diagnostic(key, check, detail + "source build failed (stage=2 status=invalid)\n")
    elif re.fullmatch(r"error: [^\r\n\x00]+", line):
        name, suffix = None, line
        check_diagnostic(key, check, *(f"{line}\nsource build failed (stage=4 status={status})\n"
                                      for status in ("budget", "not-found", "source-rejected")))
    else:
        match = re.fullmatch(r"([^\r\n\x00]+?)(:(?:[1-9]\d*:[1-9]\d*|0:0): ([^\r\n\x00]+))", line)
        require(check["status"] == "pass" and check["exit_code"] == 0 and match,
                f"{key}: unconfirmed compiler failure: {line}")
        name, suffix, message = match.groups()
        shared = message not in C_DIAGNOSTICS
        if not shared:
            vm = peer["vm"]
            require(vm["status"] in {"pass", "exception", "expected_exception", "failure", "wrong_output"}
                    and type(vm["exit_code"]) is int and 0 <= vm["exit_code"] < 0xC0000000
                    and "sanitizer" not in vm, f"{key}: incomplete independent VM observation")
    if shared:
        stages.append(("vm", peer["vm"]))

    # Reconstruct the entire one-line diagnostic, including the LF, separately
    # for each command. Only a known input's temporary source prefix may differ.
    for stage, record in stages:
        require(type(record["exit_code"]) is int and record["exit_code"] == 1,
                f"{key}: {stage} did not return a compiler diagnostic")
        actual = _classify("vm" if stage == "vm" else "build", record["exit_code"], line)
        require(record["first_diagnostic"] == line and actual == "failure"
                and record["stdout_bytes"] == 0 and record["stdout_sha256"] == row["stdout_sha256"]
                and "sanitizer" not in record, f"{key}: {stage} did not reproduce the compiler failure")
        if name is None or name == CORE_ASSERTIONS:
            origin = name or ""
        elif name == key and peer["path"] is None:
            origin = Path(record.get("temporary_source", ""))
            prefix = "xc-" if stage == "emit" else "xa-"
            require(origin.is_absolute() and ".." not in origin.parts and origin.name == "source.xr"
                    and origin.parent.name.startswith(prefix), f"{key}: invalid {stage} source")
        else:
            require(Path(name).as_posix() in paths, f"{key}: unknown diagnostic origin {name}")
            origin = checkout / name
        raw = (str(origin) + suffix + "\n").encode("utf-8")
        require(record["stderr_bytes"] == len(raw) and record["stderr_sha256"] == sha256(raw).hexdigest(),
                f"{key}: {stage} diagnostic is not exactly one complete line")
        # An expected output can make a failed VM compile a wrong_output.
        # Verify that verdict on a copy. Never alter or credit the VM result.
        expected = dict(record, status=actual)
        if stage == "vm":
            _apply_oracle(expected, peer.get("oracle"))
        require(expected["status"] in {"failure", "wrong_output"} and expected["status"] == record["status"],
                f"{key}: inconsistent {stage} result")


def valid_time(row: dict) -> bool:
    seconds = row.get("seconds")
    return type(seconds) in (int, float) and 0 <= seconds < float("inf")


def emission_command(source: dict, row: dict, checkout: Path | None) -> tuple[str, Path]:
    """Verify recorded paths without opening files on the replay host."""
    key = source["id"]
    source_base = source_root(source, checkout)
    args = row.get("argv")
    require(isinstance(args, list) and len(args) == 6
            and all(isinstance(arg, str) and arg and "\0" not in arg for arg in args)
            and args[1:3] == ["build", "-c"] and args[4] == "-o"
            and all(Path(arg).is_absolute() and ".." not in Path(arg).parts for arg in (args[0], args[3], args[5]))
            and valid_time(row), f"{key}: invalid C generation command or duration")
    output = Path(args[5])
    work = output.parent
    require(output.name == "program.c" and str(output) == args[5] and work.name.startswith("xc-"),
            f"{key}: unexpected C output path")
    if source["path"] is None:
        require(args[3] == str(work / "source.xr") and row.get("temporary_source", args[3]) == args[3],
                f"{key}: different temporary source")
    else:
        require(source_base and args[3] == str(source_base / source["path"]) and "temporary_source" not in row,
                f"{key}: different source path")
    if reviewed(source):
        require(checkout and checkout.is_absolute(), f"{key}: missing C generation checkout")
        refusals.verify_emission(source, row, checkout, Path(args[0]), earlier=True)
    return args[0], output


def verified_summary(directory: Path, compiler: dict, core: dict, programs: list[dict], rows: list[dict],
                     *, earlier=False) -> dict:
    from acceptance_corpus import load as load_acceptance

    # Both measurements must agree on the checkout and compiler even if all inputs succeed.
    folder = directory.parent / "report"
    report, groups = load_acceptance(folder, earlier=earlier)
    require(report["compiler"] == compiler and json.loads((folder / "inputs.json").read_bytes())["core"] == core,
            "different acceptance compiler or core inputs")
    peers = {r["id"]: r for r in groups["core"]}
    checkout = Path(report["scopes"]["core"]["root"])
    peer_launches = {}
    for source, row in zip(programs, rows, strict=True):
        binary, _ = emission_command(source, row, checkout)
        require(binary == report["smoke_evidence"]["binary"], f"{source['id']}: different compiler path")
        if reviewed(source):
            key = source["id"]
            peer = peers[key]
            require(peer.get("probe_root") == source.get("probe_root"), f"{key}: different refusal source roots")
            attempts = [peer[stage] for stage in refusals.STAGES] + [row]
            launches = {(record["start_ns"], record["pid"]) for record in attempts}
            require(len(launches) == len(attempts), f"{key}: reused refusal execution")
            peer_launches[key] = [[r["start_ns"], r["pid"]] for r in attempts[:-1]]
    summary = validate(programs, rows, peers, checkout, core.get("support", ()))
    summary["refusal_peers"] = peer_launches
    return summary


def validate(programs: list[dict], rows: list[dict], peers: dict | None = None,
             checkout: Path | None = None, support=()) -> dict:
    core, stdlib, supplemental = [], [], []
    paths = {p["path"] for p in (*programs, *support) if p["path"]}
    for source, row in zip(programs, rows, strict=True):
        key = source["id"]
        require(row.get("id") == key and type(row.get("exit_code")) is int and "sanitizer" not in row
                and isinstance(row.get("first_diagnostic"), str),
                f"{key}: incomplete C generation: {row.get('status')}")
        if source["group"] == "stdlib":
            stdlib.append(row)
        if "probe_root" in source:
            supplemental.append(key)
        else:
            core.append(row)
        if row["status"] in {"rejected", "failure"}:
            verify_failure(row, (peers or {}).get(key), source_root(source, checkout), paths)
            continue
        require(row["status"] == "pass" and row["exit_code"] == 0,
                f"{key}: C generation {row['status']}: {row['first_diagnostic']}")
        _, output = emission_command(source, row, checkout)
        message = f"Generated: {output}\n".encode("utf-8")
        require(row.get("first_diagnostic") == ""
                and type(row.get("stdout_bytes")) is int and row["stdout_bytes"] == len(message)
                and row.get("stdout_sha256") == sha256(message).hexdigest()
                and type(row.get("stderr_bytes")) is int and row["stderr_bytes"] == 0
                and row.get("stderr_sha256") == sha256(b"").hexdigest(),
                f"{key}: missing or unexpected successful C generation output")
        require(DIGEST.fullmatch(row["sha256"]) and row["functions"]
                and type(row["bytes"]) is int and row["bytes"] > 0
                and type(row["normalized_bytes"]) is int, f"{key}: invalid C measurement")
        end = 0
        for symbol, fn in sorted(row["functions"].items(), key=lambda pair: pair[1]["offset"]):
            size, offset = fn["bytes"], fn["offset"]
            require(symbol and type(size) is int and size > 0 and type(offset) is int
                    and offset >= end, f"{key}: invalid function interval: {symbol}")
            require(all(isinstance(fn.get(field), str) and DIGEST.fullmatch(fn[field])
                        for field in ("shape", "signature")), f"{key}: invalid function shape: {symbol}")
            end = offset + size
        require(end <= row["bytes"] and sum(f["bytes"] for f in row["functions"].values())
                <= row["normalized_bytes"], f"{key}: function outside generated C")
    result = {"core": totals(core), "stdlib": totals(stdlib)}
    if supplemental:
        result["supplemental"] = supplemental
    require(result["stdlib"]["generated"] and result["core"]["generated"] > result["stdlib"]["generated"],
            "expected successful C generation for both standard-library imports and other inputs")
    return result


def measure(root: Path, binary: Path, output: Path, jobs: int) -> dict:
    from acceptance_corpus import encoded, inputs, product, sha256 as file_hash

    require(1 <= jobs <= 8, "expected 1 to 8 workers")
    compiler = product(root, binary)
    core = inputs.discover(root)["core"]
    programs = units(core)
    output.mkdir(parents=True, exist_ok=False)
    manifest, observations = output / "inputs.json", output / "observations.jsonl"
    manifest.write_bytes(encoded(core))
    rows = []
    compile_unit = partial(compile_one, root=root, binary=binary, scratch=output, jobs=jobs)
    with observations.open("xb") as stream, ThreadPoolExecutor(max_workers=jobs) as pool:
        for row in pool.map(compile_unit, programs):
            stream.write(encoded(row))
            rows.append(row)
            if len(rows) % 100 == 0:
                print(f"generated C: {len(rows)}/{len(programs)}", flush=True)
    # These tools also measure the baseline, which may hold earlier versions of the programs.
    earlier = core["head"] != inputs._git(ROOT, "rev-parse", "HEAD").strip()
    summary = verified_summary(output, compiler, core, programs, rows, earlier=earlier)
    require(product(root, binary) == compiler and inputs.discover(root)["core"] == core,
            "compiler or input changed while measuring")
    report = dict(schema=1, compiler=compiler, summary=summary,
                  inputs_sha256=file_hash(manifest), observations_sha256=file_hash(observations))
    (output / "report.json").write_bytes(encoded(report))
    return summary


def load(directory: Path, *, earlier=False) -> tuple[dict, list[dict], list[dict]]:
    """With `earlier` the programs with their own rules may be those of before their last change."""
    from acceptance_corpus import sha256 as file_hash, validate_product

    report = json.loads((directory / "report.json").read_bytes())
    manifest, observations = directory / "inputs.json", directory / "observations.jsonl"
    require(report["schema"] == 1 and report["inputs_sha256"] == file_hash(manifest)
            and report["observations_sha256"] == file_hash(observations), "invalid measurement digests")
    core = json.loads(manifest.read_bytes())
    validate_product(report["compiler"], core["head"])
    programs = units(core)
    with observations.open("rb") as stream:
        rows = [json.loads(line) for line in stream]
    summary = verified_summary(directory, report["compiler"], core, programs, rows, earlier=earlier)
    require(report["summary"] == summary, "C size summary mismatch")
    # Only use launch identities reconstructed from the validated command logs.
    for row in rows:
        if row["id"] in summary["refusal_peers"]:
            row["peer_launches"] = summary["refusal_peers"][row["id"]]
    return report["compiler"]["identity"], programs, rows


def match_functions(before: dict, after: dict) -> tuple[dict[str, str], list[tuple]]:
    """Find the later definition of each function, and the names that fit several.

    A function's number depends on the functions around it, and the compiler
    names only the functions that a stack report may need. A name that is unique
    on both sides decides first, then an unchanged text. What is left has changed:
    equal names or signatures match in emission order between the known pairs.
    A closure has no name of its own, so its text and its place decide.
    In a very large program a crowd of equal functions does not start a match
    there. It extends the matches next to it, and the rest matches as a group.
    """
    def by_name(fn):
        name = fn.get("source_name")
        return fn["kind"], None if name == UNNAMED else name

    def by_shape(fn):
        return fn["kind"], fn["shape"]

    def by_signature(fn):
        return fn["kind"], fn["signature"]

    def entry(symbol, fn):
        named = {"source_name": stable_name(fn["source_name"])} if "source_name" in fn else {}
        return dict(fn, symbol=symbol, kind=NUMBER.sub("#", symbol), **named)

    old, new = ([entry(symbol, fn)
                 for symbol, fn in sorted(functions.items(), key=lambda pair: pair[1]["offset"])]
                for functions in (before, after))
    pairs, origin, ambiguous = {}, {}, []

    def join(left, right):
        for prior, current in zip(left, right):
            names = {prior.get("source_name"), current.get("source_name")} - {None}
            if prior["symbol"] not in pairs and current["symbol"] not in origin and len(names) < 2:
                pairs[prior["symbol"]] = current["symbol"]
                origin[current["symbol"]] = prior["symbol"]

    def groups(functions, used, key):
        found = defaultdict(list)
        for fn in functions:
            if fn["symbol"] not in used and None not in key(fn):
                found[key(fn)].append(fn)
        return found

    def align(key):
        left = [fn["symbol"] if fn["symbol"] in pairs else key(fn) for fn in old]
        right = [origin.get(fn["symbol"]) or key(fn) for fn in new]
        matcher = SequenceMatcher(None, left, right, autojunk=len(right) > EXACT_ALIGNMENT)
        for i, j, n in matcher.get_matching_blocks():
            join(old[i:i + n], new[j:j + n])

    def anywhere(key):
        left, right = groups(old, pairs, key), groups(new, origin, key)
        for group in sorted(left.keys() & right.keys()):
            yield group, left[group], right[group]

    for _, left, right in anywhere(by_name):
        if len(left) == len(right) == 1:
            join(left, right)
    align(by_shape)
    for _, left, right in anywhere(by_shape):
        join(left, right)
    for group, left, right in anywhere(by_name):
        if len(left) == len(right):
            join(left, right)
        else:
            ambiguous.append(group)
    align(by_signature)
    for _, left, right in anywhere(by_signature):
        if len(left) == len(right):
            join(left, right)
    return pairs, ambiguous


def compare_functions(before: dict, after: dict, failures: list[str]) -> Counter:
    key = before["id"]
    old, new = before["functions"], after["functions"]
    pairs, ambiguous = match_functions(old, new)
    failures.extend(f"{key}: ambiguous function identity: {group}" for group in ambiguous)
    for prior, current in sorted(pairs.items()):
        if new[current]["bytes"] >= 2 * old[prior]["bytes"]:
            failures.append(f"{key}: {prior} -> {current}: {old[prior]['bytes']} -> {new[current]['bytes']} C bytes")
    if not pairs:
        failures.append(f"{key}: no matching function definitions")
    return Counter(matched=len(pairs), removed=len(old) - len(pairs), added=len(new) - len(pairs))


def reviewed_inputs(before: list[dict], after: list[dict], records: dict[str, dict]) -> tuple[dict, dict]:
    """The changed programs, and the refusals stated for programs that did not change."""
    if not records:
        return {}, {}
    from acceptance_runner import input_changes, stated_refusals

    return (reviews.accepted(input_changes(before, after), records),
            stated_refusals({row["id"]: row for row in after}, records))


def compare(before: tuple, after: tuple, records: dict[str, dict] | None = None) -> tuple[dict, list[str]]:
    old_cli, old_inputs, old_rows = before
    new_cli, new_inputs, new_rows = after
    for field in ("target", "buildProfile"):
        require(old_cli[field] == new_cli[field], f"different compiler {field}")
    for rows in (old_rows, new_rows):
        for row in rows:
            require(row["status"] in {"pass", "rejected", "failure"},
                    f"{row['id']}: incomplete C generation: {row['status']}")
    old = {src["id"]: (src, row) for src, row in zip(old_inputs, old_rows, strict=True)}
    new = {src["id"]: (src, row) for src, row in zip(new_inputs, new_rows, strict=True)}
    failures, lhs, rhs, added = [], [], [], []
    reviewed_refusals = {"source": [], "lowering": []}
    records = records or {}
    accepted, stated = reviewed_inputs(old_inputs, new_inputs, records)
    functions = Counter()
    for key in sorted(old.keys() | new.keys()):
        if key not in new:
            if key not in accepted:
                failures.append(f"{key}: missing input")
            continue
        source, current = new[key]
        require("probe_root" not in source, f"{key}: unexpected candidate C generation probe")
        if key in old:
            previous, prior = old[key]
            rewritten = any(previous[field] != source[field] for field in ("sha256", "group", "path"))
            # Another invocation of the same source has a review of its own, which
            # the acceptance comparison verifies. It does not change this output.
            invocations = set(previous["aliases"]) ^ set(source["aliases"])
            if (rewritten and key not in accepted) or invocations - records.keys():
                failures.append(f"{key}: changed input requires review")
                continue
            if rewritten:
                # The sizes of two different programs say nothing about the compiler.
                if prior["status"] == "pass" and current["status"] != "pass":
                    failures.append(f"{key}: C generation lost: {current['first_diagnostic']}")
                elif current["status"] == "failure" and prior["status"] != "failure":
                    failures.append(f"{key}: changed input failed after check")
                continue
            if "probe_root" in previous:
                refusals.verify_transition(previous, prior, source, current, emission=True)
                # The two emissions must also be distinct from the other revision's
                # check, VM and native build. Neither per-revision check sees those.
                launches = set()
                for record in (prior, current):
                    peers = record.get("peer_launches")
                    require(isinstance(peers, list) and len(peers) == len(refusals.STAGES)
                            and all(isinstance(pair, list) and len(pair) == 2
                                    and all(type(n) is int and n > 0 for n in pair) for pair in peers),
                            f"{key}: incomplete refusal launch evidence")
                    launches.update(map(tuple, peers))
                    launches.add((record["start_ns"], record["pid"]))
                require(len(launches) == 2 * (len(refusals.STAGES) + 1), f"{key}: reused refusal execution")
                require(current["status"] in {"rejected", "failure"}, f"{key}: expected a C generation refusal")
                reviewed_refusals["source" if current["status"] == "rejected" else "lowering"].append(key)
                continue
            if prior["status"] == "pass":
                if current["status"] != "pass":
                    failures.append(f"{key}: C generation lost: {current['first_diagnostic']}")
                    continue
                lhs.append(prior)
                rhs.append(current)
                functions.update(compare_functions(prior, current, failures))
                continue
            if (current["status"] != "pass" and current["first_diagnostic"] != stated.get(key)
                    and any(prior[k] != current[k] for k in ("status", "exit_code", "first_diagnostic"))):
                failures.append(f"{key}: C refusal or compiler failure changed")
        elif current["status"] == "failure":
            failures.append(f"{key}: new input failed after check")
        if current["status"] == "pass":
            added.append(current)
    previous, current = totals(lhs), totals(rhs)
    n, m = previous["normalized_bytes"], current["normalized_bytes"]
    if not n or 10 * m > 11 * n:
        failures.append(f"comparable generated C total: {n} -> {m} bytes")

    def library(rows):
        return totals([row for row in rows if new[row["id"]][0]["group"] == "stdlib"])

    return dict(before=previous, after=current, functions=dict(functions), newly_generated=totals(added),
                stdlib=dict(before=library(lhs), after=library(rhs), newly_generated=library(added)),
                reviewed_refusals=reviewed_refusals, reviewed_inputs=sorted(accepted),
                new_ids=[row["id"] for row in added]), failures


def main(argv=None) -> int:
    parser = argparse.ArgumentParser(description=__doc__)
    commands = parser.add_subparsers(dest="action", required=True)
    run = commands.add_parser("measure", help="generate C for every distinct core program")
    run.add_argument("--root", type=Path, default=ROOT)
    run.add_argument("--xray", type=Path, required=True)
    run.add_argument("--output", type=Path, required=True)
    run.add_argument("--jobs", type=int, default=4)
    check = commands.add_parser("check", help="compare a cleanup expansion with its baseline")
    check.add_argument("--baseline", type=Path, required=True)
    check.add_argument("--candidate", type=Path, required=True)
    args = parser.parse_args(argv)
    try:
        if args.action == "measure":
            summary = measure(args.root.resolve(strict=True), args.xray.resolve(strict=True),
                              args.output.resolve(), args.jobs)
            failures = []
        else:
            summary, failures = compare(load(args.baseline, earlier=True), load(args.candidate), reviews.load())
        print(json.dumps(summary, sort_keys=True))
        for error in failures:
            print(error, file=sys.stderr)
        return int(bool(failures))
    except (ValueError, OSError, KeyError, TypeError, AttributeError, subprocess.SubprocessError) as error:
        print(f"invalid generated C measurement: {error}", file=sys.stderr)
        return 2


if __name__ == "__main__":
    sys.exit(main())
