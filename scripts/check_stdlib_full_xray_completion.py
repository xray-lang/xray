#!/usr/bin/env python3
"""Named completion gates for an all-Xray standard library.

The legacy governance gate answers whether each module agrees with the policy
recorded for it in the boundary manifest. Agreement is not ownership: a module
whose recorded policy is `native_library` agrees with itself while every one of
its symbols is still owned by handwritten C. That gate can therefore be green
on a standard library whose meaning lives almost entirely outside Xray.

These gates answer the ownership question instead, one named gate per property
that has to hold before the standard library is written in Xray. Six of them
are derived from the per-symbol inventory, which reads source rather than
policy labels. The execution gates check the hosted module contracts, whether
one program can import the fixed set, and whether generated C rebuilds byte
for byte. Missing execution evidence is `UNRUN`. The final gate aggregates
the other results.

Every gate that fails names the modules or symbols responsible, so a failure
states the remaining work rather than only its size.
"""

from __future__ import annotations

import argparse
import json
import re
import subprocess
import sys
from dataclasses import dataclass, field
from pathlib import Path
from typing import Any

sys.path.insert(0, str(Path(__file__).resolve().parent))

from probe_stdlib_backends import SCHEMA as PROBE_SCHEMA, identity_errors  # noqa: E402
from stdlib_symbol_inventory import (  # noqa: E402
    LEAF_CLASSES,
    ModuleRow,
    NATIVE_LEAF_ALLOWLIST_PATH,
    QUEUE_ORDER,
    SymbolRow,
    build_rows,
    is_semantic_c_owner,
    leaf_is_approved,
    summarize,
)


SCHEMA = 4
SHA256 = re.compile(r"[0-9a-f]{64}")

PASS = "PASS"
FAIL = "FAIL"
UNRUN = "UNRUN"

# Any failing gate outranks any unrun gate: a known defect is a stronger
# result than a missing observation, and the caller has to be able to tell
# the two apart from the exit code alone.
EXIT_PASS = 0
EXIT_FAIL = 1
EXIT_UNRUN = 2

# A failure lists enough offenders to start work on and states the full count,
# so the listing never reads as the whole population.
EVIDENCE_LIMIT = 20

LEGACY_GATE_NOTE = (
    "NOTE: scripts/report_stdlib_self_hosting.py --require-complete is a historical "
    "governance sub-gate over manifest policy agreement only; its passing does not mean "
    "the standard library is self-hosted in Xray."
)

NO_PROBE_EVIDENCE = "no backend probe evidence supplied"

UNRUN_WARNING = "not run; must not be counted as a pass"

UNRUN_BANNER = (
    "UNRUN gates were not run and must not be counted as passing: {names}"
)

# A native leaf is allowlisted only once it carries a class naming which C
# boundary it crosses. The inventory writes that class from a per-symbol
# record in `stdlib/native_leaf_allowlist.toml` -- ABI, ownership, effect,
# provider, deletion trigger -- and leaves the leaf `unclassified` when no
# usable record reaches it.
#
# There is deliberately no list of unapproved spellings here. Approval is
# membership of the inventory's closed `LEAF_CLASSES` set, so a class name
# nobody defined fails the gate; a denylist of `{"", "unclassified"}` would
# have approved every misspelling instead.


@dataclass
class GateResult:
    """One named gate: its verdict, its size and the offenders behind it."""

    name: str
    status: str
    message: str
    observed: int = 0
    expected: int = 0
    evidence: list[str] = field(default_factory=list)
    notes: list[str] = field(default_factory=list)

    @property
    def evidence_total(self) -> int:
        return len(self.evidence)


@dataclass
class ProbeModuleEvidence:
    name: str
    check_ok: bool | None = None
    vm_ok: bool | None = None
    native_build_ok: bool | None = None
    aot_ok: bool | None = None
    parity: bool | None = None
    first_refusal: str = ""
    generated_c_hashes: list[str] = field(default_factory=list)
    generated_c_reproducible: bool | None = None

    def execution_verdict(self) -> tuple[bool | None, str]:
        steps = {
            "check": self.check_ok, "VM": self.vm_ok,
            "native build": self.native_build_ok, "native run": self.aot_ok,
        }
        for stage, verdict in steps.items():
            if verdict is False:
                return False, self.first_refusal or f"{stage} failed"
        if self.parity is False:
            return False, "VM and native output bytes differ"
        if self.parity is None or any(value is None for value in steps.values()):
            return None, "missing product execution or byte comparison"
        return True, "VM and native satisfy the contract and emit the same bytes"


@dataclass
class ProbeEvidence:
    available: bool = False
    source: str = ""
    error: str = NO_PROBE_EVIDENCE
    modules: dict[str, ProbeModuleEvidence] = field(default_factory=dict)
    all_import: ProbeModuleEvidence | None = None
    authority: dict[str, Any] = field(default_factory=dict)


def command_ok(receipt: Any, *, semantic: bool = False) -> bool | None:
    if not isinstance(receipt, dict) or type(receipt.get("ok")) is not bool:
        return None
    if not receipt["ok"]:
        return False
    if receipt.get("returncode") != 0 or receipt.get("timed_out") is not False:
        return False
    if semantic:
        verdict = receipt.get("semantic")
        if not isinstance(verdict, dict) or type(verdict.get("ok")) is not bool:
            return None
        return verdict["ok"] and receipt.get("stderr_bytes") == 0
    return True


def output_identity(receipt: Any) -> tuple[tuple[str, int], tuple[str, int]] | None:
    if not isinstance(receipt, dict):
        return None
    identities = []
    for stream in ("stdout", "stderr"):
        digest, length = receipt.get(f"{stream}_sha256"), receipt.get(f"{stream}_bytes")
        if not isinstance(digest, str) or not SHA256.fullmatch(digest) or type(length) is not int or length < 0:
            return None
        identities.append((digest, length))
    return identities[0], identities[1]


def read_module(record: dict[str, Any], name: str) -> ProbeModuleEvidence:
    vm, aot = record.get("vm"), record.get("aot")
    vm_output, aot_output = output_identity(vm), output_identity(aot)
    parity = None
    if type(record.get("parity")) is bool and vm_output is not None and aot_output is not None:
        parity = record["parity"] and vm_output == aot_output
    refusal = record.get("first_refusal")
    diagnostic = refusal.get("diagnostic") if isinstance(refusal, dict) else None
    generated = record.get("generated_c")
    hashes, reproducible = [], None
    if isinstance(generated, dict):
        hashes = [generated.get("first_sha256"), generated.get("second_sha256")]
        if all(isinstance(item, str) and SHA256.fullmatch(item) for item in hashes):
            if type(generated.get("identical")) is bool:
                if command_ok(generated.get("first")) and command_ok(generated.get("second")):
                    reproducible = generated["identical"] and hashes[0] == hashes[1]
        else:
            hashes = []
    return ProbeModuleEvidence(
        name=name, check_ok=command_ok(record.get("check")), vm_ok=command_ok(vm, semantic=True),
        native_build_ok=command_ok(record.get("native_build")), aot_ok=command_ok(aot, semantic=True),
        parity=parity, first_refusal=diagnostic if isinstance(diagnostic, str) else "",
        generated_c_hashes=hashes, generated_c_reproducible=reproducible,
    )


def current_source_commit(root: Path) -> str:
    completed = subprocess.run(
        ["git", "rev-parse", "HEAD"], cwd=str(root), capture_output=True, text=True, check=False, encoding="utf-8", errors="strict"
    )
    return completed.stdout.strip() if completed.returncode == 0 else ""


def probe_authority_errors(payload: dict[str, Any], expected_commit: str) -> list[str]:
    if payload.get("schema") != PROBE_SCHEMA:
        return [f"probe schema {payload.get('schema')!r} is not current schema {PROBE_SCHEMA}"]
    authority = payload.get("authority")
    if not isinstance(authority, dict):
        return ["probe carries no authority record"]
    source, compiler = authority.get("source"), authority.get("compiler")
    if not isinstance(source, dict) or not isinstance(compiler, dict):
        return ["probe carries no exact source/compiler identity"]
    errors = identity_errors(source, compiler)
    if expected_commit and source.get("commit") != expected_commit:
        errors.append("probe source commit differs from the current source commit")
    baseline = payload.get("baseline")
    if not isinstance(baseline, dict) or read_module(baseline, "baseline").execution_verdict()[0] is not True:
        errors.append("probe has no passing import-free control")
    return errors


def load_probe_evidence(path_text: str, expected_commit: str = "") -> ProbeEvidence:
    if not path_text:
        return ProbeEvidence(error=NO_PROBE_EVIDENCE)
    path = Path(path_text)
    try:
        payload = json.loads(path.read_text(encoding="utf-8"))
    except (OSError, UnicodeError, json.JSONDecodeError) as error:
        return ProbeEvidence(source=str(path), error=f"cannot read probe evidence {path}: {error}")
    if not isinstance(payload, dict):
        return ProbeEvidence(source=str(path), error=f"probe evidence {path} is not an object")
    errors = probe_authority_errors(payload, expected_commit)
    if errors:
        return ProbeEvidence(source=str(path), error=f"probe evidence {path}: {'; '.join(errors)}")
    records = payload.get("modules")
    if not isinstance(records, list) or not records:
        return ProbeEvidence(source=str(path), error=f"probe evidence {path} carries no module records")
    modules: dict[str, ProbeModuleEvidence] = {}
    for record in records:
        name = record.get("module") if isinstance(record, dict) else None
        if not isinstance(name, str) or not name or name in modules:
            return ProbeEvidence(
                source=str(path), error=f"probe evidence {path} has a missing or duplicate module name {name!r}"
            )
        modules[name] = read_module(record, name)
    combined = payload.get("all_import")
    all_import = read_module(combined, "all-import") if isinstance(combined, dict) else None
    return ProbeEvidence(available=True, source=str(path), modules=modules, all_import=all_import,
                         authority=payload["authority"])


def counted_gate(
    name: str,
    subject: str,
    offenders: list[str],
    notes: list[str] | None = None,
    singular: str = "",
) -> GateResult:
    """Build a gate whose property is that a counted population is empty.

    The failure line is read most often once the count is small, so a lone
    offender is named in the singular.
    """
    count = len(offenders)
    status = PASS if count == 0 else FAIL
    if count == 0:
        message = f"0 {subject}"
    elif count == 1:
        message = f"1 {singular or subject} remains (expected 0)"
    else:
        message = f"{count} {subject} remain (expected 0)"
    return GateResult(
        name=name,
        status=status,
        message=message,
        observed=count,
        expected=0,
        evidence=offenders,
        notes=list(notes or []),
    )


def drift_note(gate_subject: str, derived: int, counts: dict[str, Any], key: str) -> list[str]:
    """Report when this file's derivation disagrees with the inventory summary.

    The two are meant to state the same fact. A disagreement means one of them
    drifted, and hiding it would let a gate report a number no one can trace
    back to the inventory, so it is disclosed instead of reconciled.
    """
    summary = counts.get(key)
    if isinstance(summary, int) and summary != derived:
        return [
            f"inventory summary key {key}={summary} disagrees with the {derived} "
            f"{gate_subject} derived here; the stricter count is reported"
        ]
    return []


def gate_source_coverage(
    root: Path, modules: list[ModuleRow], rows: list[SymbolRow], counts: dict[str, Any]
) -> GateResult:
    """Every production module's meaning has to start from a real `.xr` file.

    A recorded `.xr` semantic source is only real when the file exists, holds
    content and is one of the module's own scanned sources; otherwise the
    manifest points at a source the module does not actually have.
    """
    offenders: list[str] = []
    notes: list[str] = []
    xray_owned: dict[str, int] = {}
    for row in rows:
        if row.xray_body:
            xray_owned[row.module] = xray_owned.get(row.module, 0) + 1

    for module in sorted(modules, key=lambda m: m.name):
        if module.audience != "production":
            continue
        source = module.semantic_source
        if not source.endswith(".xr"):
            offenders.append(
                f"{module.name}: semantic source {source or '<none>'} is not an .xr source "
                f"(policy {module.policy or '<none>'})"
            )
            continue
        path = root / source
        if not path.is_file():
            offenders.append(f"{module.name}: declared .xr semantic source {source} does not exist")
            continue
        if path.stat().st_size == 0:
            offenders.append(f"{module.name}: declared .xr semantic source {source} is empty")
            continue
        if source not in module.xr_sources:
            offenders.append(
                f"{module.name}: declared .xr semantic source {source} is not among the "
                f"module's scanned .xr sources"
            )
            continue
        if not xray_owned.get(module.name):
            notes.append(
                f"{module.name}: {source} exists but contributes no Xray-owned symbol row, "
                f"so the inventory cannot show what the file owns"
            )

    result = counted_gate(
        "stdlib_full_xray_source_coverage",
        "production modules without a real .xr semantic source",
        offenders,
        notes,
        singular="production module without a real .xr semantic source",
    )
    result.notes.extend(
        drift_note(
            "production modules without a real .xr semantic source",
            len(offenders),
            counts,
            "production_modules_without_xray_source",
        )
    )
    return result


def gate_no_whole_module_native_policy(
    modules: list[ModuleRow], rows: list[SymbolRow], counts: dict[str, Any]
) -> GateResult:
    """No production module may declare its whole body native.

    A whole-module native policy states that the module has no Xray body at
    all, which is the coarsest form of the defect the other gates count symbol
    by symbol.
    """
    offenders: list[str] = []
    for m in sorted(modules, key=lambda m: m.name):
        if m.audience != "production" or m.policy not in {"native_primitive", "native_library"}:
            continue
        offenders.append(
            f"{m.name}: policy {m.policy} (layer {m.layer or '<none>'}, "
            f"semantic source {m.semantic_source or '<none>'})"
        )
    result = counted_gate(
        "stdlib_no_whole_module_native_policy",
        "production modules declared native_primitive or native_library",
        offenders,
        [],
        singular="production module declared native_primitive or native_library",
    )
    result.notes.extend(
        drift_note(
            "whole-module native policies",
            len(offenders),
            counts,
            "whole_module_native_policy",
        )
    )
    return result


def gate_no_public_native_surface(
    modules: list[ModuleRow], counts: dict[str, Any]
) -> GateResult:
    """No public standard-library symbol may be a native binding.

    A public native symbol is C semantics exposed directly as the module's API,
    so it cannot be replaced without changing what callers depend on.
    """
    offenders: list[str] = []
    for module in sorted(modules, key=lambda m: m.name):
        if module.audience != "production":
            continue
        for symbol in module.public_native:
            offenders.append(f"{module.name}::{symbol} (policy {module.policy or '<none>'})")
    result = counted_gate(
        "stdlib_no_public_native_surface",
        "public native symbols in production modules",
        offenders,
        singular="public native symbol in a production module",
    )
    result.notes.extend(
        drift_note("public native symbols", len(offenders), counts, "public_native_symbols")
    )
    return result


def gate_native_leaf_allowlist(rows: list[SymbolRow], counts: dict[str, Any]) -> GateResult:
    """Every native leaf has to carry an approved allowlist class.

    A leaf is the one form of C the completion definition keeps, so each one
    needs a record stating which boundary it crosses and what would have to
    become true for it to be deleted. Without that record the leaf is undecided
    residue, not an accepted boundary.

    Approval is membership of the closed class set the inventory defines, so a
    class name nobody defined fails the gate rather than passing it by not
    being one of the two known unapproved spellings.
    """
    offenders = [
        f"{row.module}::{row.symbol} (kind {row.kind}, class "
        f"{row.leaf_class or '<none>'}"
        + (f"; {row.leaf_reason}" if row.leaf_reason else "")
        + ")"
        for row in sorted(rows, key=lambda r: (r.module, r.symbol))
        if row.native_leaf and not leaf_is_approved(row)
    ]
    total_leaves = sum(1 for row in rows if row.native_leaf)
    notes = [
        f"{total_leaves} native leaves in total; an approved class needs a per-symbol "
        f"record in {NATIVE_LEAF_ALLOWLIST_PATH.as_posix()} naming ABI, ownership, "
        f"effect, provider and deletion trigger",
        f"approved classes: {', '.join(sorted(LEAF_CLASSES))}",
    ]
    result = counted_gate(
        "stdlib_native_leaf_allowlist",
        "native leaves without an approved allowlist class",
        offenders,
        notes,
        singular="native leaf without an approved allowlist class",
    )
    result.notes.extend(
        drift_note(
            "unapproved native leaves",
            len(offenders),
            counts,
            "unclassified_native_leaf",
        )
    )
    return result


def gate_no_handwritten_c_semantic_owner(
    modules: list[ModuleRow], rows: list[SymbolRow], counts: dict[str, Any]
) -> GateResult:
    """No production symbol's meaning may be owned by handwritten C.

    This is the quantity the completion definition drives to zero. Per-module
    loaders and native leaves are excluded because they are residue of their
    own kinds, each with its own gate.
    """
    # Selection is by the row's own audience, matching the inventory summary.
    # A C owner that no manifest module claims is still a C owner, and being
    # ungoverned makes it worse rather than exempt, so it is counted here and
    # called out separately instead of being held to one side.
    manifest_modules = {m.name for m in modules}
    offending_rows = [
        row
        for row in sorted(rows, key=lambda r: (r.module, r.kind, r.symbol))
        if row.audience == "production" and is_semantic_c_owner(row)
    ]
    offenders = [
        f"{row.module}::{row.symbol} (kind {row.kind}, C owner "
        f"{row.handwritten_c_body or '<unknown>'})"
        for row in offending_rows
    ]
    orphans = [row for row in offending_rows if row.module not in manifest_modules]
    notes: list[str] = []
    if orphans:
        orphan_modules = sorted({row.module for row in orphans})
        notes.append(
            f"{len(orphans)} of the count above have no owning manifest module "
            f"({', '.join(orphan_modules)}), so no module policy governs them at all"
        )
    result = counted_gate(
        "stdlib_no_handwritten_c_semantic_owner",
        "handwritten C semantic owners",
        offenders,
        notes,
        singular="handwritten C semantic owner",
    )
    result.notes.extend(
        drift_note(
            "handwritten C semantic owners",
            len(offenders),
            counts,
            "handwritten_c_semantic_owner",
        )
    )
    return result


def gate_no_module_specific_c_loader(
    modules: list[ModuleRow], rows: list[SymbolRow], counts: dict[str, Any]
) -> GateResult:
    """No module may be loaded by a C factory written for that module.

    A per-module C loader keeps the module's registration in C even once its
    bodies are Xray, so a generic source-derived load path has to replace every
    one of them.
    """
    production = {m.name for m in modules if m.audience == "production"}
    loader_rows = [
        row
        for row in sorted(rows, key=lambda r: (r.module, r.symbol))
        if row.kind == "module-factory"
    ]
    offenders = [
        f"{row.module}::{row.symbol} ({row.factory_loader or row.semantic_source})"
        for row in loader_rows
    ]
    test_only = sorted({row.module for row in loader_rows if row.module not in production})
    notes: list[str] = []
    if test_only:
        notes.append(
            f"{len(loader_rows) - len(test_only)} of these loaders belong to production modules; "
            f"the remaining {len(test_only)} belong to non-production modules "
            f"({', '.join(test_only)}) and are counted here because the generic load path has to "
            f"replace them too"
        )
    result = counted_gate(
        "stdlib_no_module_specific_c_loader",
        "module-specific C loaders",
        offenders,
        notes,
        singular="module-specific C loader",
    )
    result.notes.extend(
        drift_note(
            "module-specific C loaders",
            len(offenders),
            counts,
            "module_specific_c_loaders",
        )
    )
    return result


def gate_generated_c_reproducibility(
    modules: list[ModuleRow], probe: ProbeEvidence
) -> GateResult:
    """Generated C has to rebuild identically from the same source and toolchain.

    Without that, the C checked in cannot be shown to be the source's output,
    and deleting a handwritten owner in favour of a generated one moves the
    trust rather than removing it. A static reader cannot observe this, so
    absent probe evidence the gate is unrun.
    """
    name = "stdlib_generated_c_reproducibility"
    if not probe.available:
        return GateResult(
            name=name,
            status=UNRUN,
            message=probe.error,
            notes=[UNRUN_WARNING],
        )

    production = [m.name for m in modules if m.audience == "production"]
    mismatched: list[str] = []
    uncovered: list[str] = []
    for module_name in production:
        record = probe.modules.get(module_name)
        verdict = record.generated_c_reproducible if record else None
        if verdict is None:
            uncovered.append(module_name)
        elif not verdict:
            digests = record.generated_c_hashes if record else []
            detail = " != ".join(digests) if len(digests) >= 2 else "probe reports non-reproducible"
            mismatched.append(f"{module_name}: {detail}")

    if mismatched:
        result = counted_gate(
            name,
            "modules whose generated C did not rebuild identically",
            mismatched,
            singular="module whose generated C did not rebuild identically",
        )
        if uncovered:
            result.notes.append(
                f"{len(uncovered)} production "
                f"{'module carries' if len(uncovered) == 1 else 'modules carry'} no "
                f"reproducibility verdict: {', '.join(uncovered)}"
            )
        return result

    if uncovered:
        return GateResult(
            name=name,
            status=UNRUN,
            message=(
                f"probe evidence covers {len(production) - len(uncovered)} of {len(production)} "
                f"production modules; the rest carry no reproducibility verdict"
            ),
            observed=len(uncovered),
            evidence=[f"{module_name}: no reproducibility verdict" for module_name in uncovered],
            notes=[UNRUN_WARNING, f"probe evidence: {probe.source}"],
        )

    return GateResult(
        name=name,
        status=PASS,
        message=f"generated C rebuilt identically for all {len(production)} production modules",
        notes=[f"probe evidence: {probe.source}"],
    )


def gate_host_backend_parity(modules: list[ModuleRow], probe: ProbeEvidence) -> GateResult:
    """Require both real product executions and an exact stdout/stderr comparison."""
    name = "stdlib_host_backend_parity"
    if not probe.available:
        return GateResult(name=name, status=UNRUN, message=probe.error, notes=[UNRUN_WARNING])

    production = [m.name for m in modules if m.audience == "production"]
    divergent: list[str] = []
    uncovered: list[str] = []
    for module_name in production:
        record = probe.modules.get(module_name)
        if record is None:
            uncovered.append(module_name)
            continue
        verdict, reason = record.execution_verdict()
        if verdict is None:
            uncovered.append(module_name)
        elif not verdict:
            divergent.append(f"{module_name}: {reason}")

    if divergent:
        result = counted_gate(
            name, "modules that fail the VM and native product contract", divergent,
            singular="module that fails the VM and native product contract",
        )
        if uncovered:
            result.notes.append(f"missing execution evidence for {', '.join(uncovered)}")
        return result
    if uncovered:
        return GateResult(
            name=name, status=UNRUN,
            message=f"{len(uncovered)} production modules lack completed product comparisons",
            observed=len(uncovered), evidence=uncovered, notes=[UNRUN_WARNING, f"probe evidence: {probe.source}"],
        )
    return GateResult(
        name=name, status=PASS,
        message=f"VM and native satisfy the contract and emit identical bytes for all {len(production)} production modules",
        notes=[f"probe evidence: {probe.source}"],
    )


def gate_all_stdlib_imports(probe: ProbeEvidence) -> GateResult:
    name = "stdlib_all_imports_one_program"
    if not probe.available:
        return GateResult(name=name, status=UNRUN, message=probe.error, notes=[UNRUN_WARNING])
    if probe.all_import is None:
        return GateResult(name=name, status=UNRUN, message="missing combined import observation",
                          notes=[UNRUN_WARNING])
    verdict, reason = probe.all_import.execution_verdict()
    status = UNRUN if verdict is None else PASS if verdict else FAIL
    return GateResult(name=name, status=status, message=reason)


def gate_completion(components: list[GateResult]) -> GateResult:
    """Aggregate the component gates.

    A single failure fails the aggregate, and an unrun component leaves it
    unrun: completion is the conjunction of the properties, so an unobserved
    property cannot be counted toward it.
    """
    failed = [g for g in components if g.status == FAIL]
    unrun = [g for g in components if g.status == UNRUN]
    if failed:
        status = FAIL
    elif unrun:
        status = UNRUN
    else:
        status = PASS
    message = (
        f"{len(failed)} of {len(components)} component gates FAIL and {len(unrun)} are UNRUN "
        f"(expected {len(components)} PASS)"
        if status != PASS
        else f"all {len(components)} component gates pass"
    )
    return GateResult(
        name="stdlib_full_xray_self_hosting_complete",
        status=status,
        message=message,
        observed=len(failed) + len(unrun),
        expected=0,
        evidence=[f"{g.status} {g.name}: {g.message}" for g in components if g.status != PASS],
        notes=[UNRUN_WARNING] if status == UNRUN else [],
    )


def render(results: list[GateResult], verbose: bool) -> list[str]:
    lines: list[str] = []
    for result in results:
        lines.append(f"{result.status} {result.name}: {result.message}")
        if not verbose:
            continue
        shown = result.evidence[:EVIDENCE_LIMIT]
        for item in shown:
            lines.append(f"    - {item}")
        if result.evidence_total > len(shown):
            lines.append(
                f"    ... {result.evidence_total - len(shown)} more "
                f"({result.evidence_total} total)"
            )
        elif shown:
            lines.append(f"    ({result.evidence_total} total)")
        for note in result.notes:
            lines.append(f"    note: {note}")
    # The unrun warning is printed without --verbose as well: a reader who sees
    # only the gate lines has to be told that an unrun gate is not a pass.
    unrun = [r.name for r in results if r.status == UNRUN]
    if unrun:
        lines.append(UNRUN_BANNER.format(names=", ".join(unrun)))
    return lines


def exit_code(results: list[GateResult]) -> int:
    if any(r.status == FAIL for r in results):
        return EXIT_FAIL
    if any(r.status == UNRUN for r in results):
        return EXIT_UNRUN
    return EXIT_PASS


def main(argv: list[str]) -> int:
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--root", default=".", help="repository root")
    parser.add_argument(
        "--probe-json",
        default="",
        help="backend probe evidence; without it the two evidence-backed gates report UNRUN",
    )
    parser.add_argument("--json", dest="json_path", help="write the machine-readable gate results")
    parser.add_argument(
        "--verbose",
        action="store_true",
        help="list the modules and symbols behind each gate",
    )
    args = parser.parse_args(argv)

    root = Path(args.root).resolve()
    modules, rows, _defects = build_rows(root)
    counts = summarize(modules, rows)
    probe = load_probe_evidence(args.probe_json, current_source_commit(root))

    components = [
        gate_source_coverage(root, modules, rows, counts),
        gate_no_whole_module_native_policy(modules, rows, counts),
        gate_no_public_native_surface(modules, counts),
        gate_native_leaf_allowlist(rows, counts),
        gate_no_handwritten_c_semantic_owner(modules, rows, counts),
        gate_no_module_specific_c_loader(modules, rows, counts),
        gate_generated_c_reproducibility(modules, probe),
        gate_host_backend_parity(modules, probe),
        gate_all_stdlib_imports(probe),
    ]
    results = components + [gate_completion(components)]
    code = exit_code(results)

    for line in render(results, args.verbose):
        print(line)
    print(LEGACY_GATE_NOTE)

    if args.json_path:
        payload = {
            "schema": SCHEMA,
            "source_commit": current_source_commit(root),
            "status": results[-1].status,
            "exit_code": code,
            "probe_evidence": {
                "supplied": bool(args.probe_json),
                "available": probe.available,
                "source": probe.source,
                "error": "" if probe.available else probe.error,
                "modules": len(probe.modules),
                "authority": probe.authority,
            },
            "counts": counts,
            "queue": {key: counts["queue"].get(key, 0) for key in QUEUE_ORDER},
            "gates": [
                {
                    "name": g.name,
                    "status": g.status,
                    "message": g.message,
                    "observed": g.observed,
                    "expected": g.expected,
                    "evidence_total": g.evidence_total,
                    "evidence": g.evidence,
                    "notes": g.notes,
                }
                for g in results
            ],
            "legacy_gate_note": LEGACY_GATE_NOTE,
        }
        path = Path(args.json_path)
        path.parent.mkdir(parents=True, exist_ok=True)
        path.write_text(json.dumps(payload, indent=2) + "\n", encoding="utf-8")

    return code


if __name__ == "__main__":
    raise SystemExit(main(sys.argv[1:]))
