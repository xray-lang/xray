#!/usr/bin/env python3
"""Check that the default backend differential refusal list only shrinks.

Compare against a trusted copy of the previous main list. This checks selection
and membership. The differential run separately proves that each removal builds.
A listed program may be deleted when the acceptance reviews record its removal.
"""
from __future__ import annotations

import argparse
import json
from pathlib import Path, PurePosixPath
import subprocess
import sys
import tempfile


ROOT = Path(__file__).resolve().parents[1]
sys.path.insert(0, str(ROOT / "scripts"))
import acceptance_reviews as reviews

LIST = "tests/diff/known_failures_not_comparable.txt"
REVIEWS = "scripts/acceptance_reviews.json"
MAIN = f"refs/remotes/origin/main:{LIST}"
# The initial inventory also bounds a supplied reference list. Every subsequent
# ceiling is the exact set of still-listed cases on the preceding main revision.
INITIAL_MAX = 352


def runner_for(root: Path):
    directory = str(root / "tests/diff")
    sys.path.insert(0, directory)
    try:
        import run_backend_diff as runner
    finally:
        sys.path.remove(directory)
    if runner.PROJECT_DIR != root:
        raise ValueError("differential runner belongs to a different checkout")
    return runner


def read_list(path: Path, ratchet) -> set[str]:
    if not path.is_file():
        raise ValueError(f"missing differential refusal list: {path}")
    ids = ratchet.read_baseline(path)
    # The runner's set parser intentionally collapses duplicates. A checked-in
    # list must have exactly one physical entry per identity.
    lines = path.read_text(encoding="utf-8").splitlines()
    if sum(bool(line.partition("#")[0].strip()) for line in lines) != len(ids):
        raise ValueError(f"duplicate differential refusal: {path}")
    for key in sorted(ids):
        item = PurePosixPath(key)
        if (item.as_posix() != key or "\\" in key or ".." in item.parts
                or not key.startswith("tests/") or item.suffix != ".xr"):
            raise ValueError(f"{path}: invalid differential identity: {key}")
    return ids


def reference(root: Path, baseline: Path | None, ratchet) -> set[str]:
    if baseline is not None:
        if baseline.is_file() and baseline.samefile(root / LIST):
            raise ValueError("the current refusal list cannot be its own baseline")
        allowed = read_list(baseline, ratchet)
    else:
        try:
            result = subprocess.run(["git", "-C", str(root), "show", MAIN],
                                    capture_output=True, check=True, timeout=30)
        except (OSError, subprocess.SubprocessError) as exc:
            raise ValueError(f"cannot read {MAIN}, fetch origin/main or pass --baseline "
                             "with its exported refusal list") from exc
        with tempfile.TemporaryDirectory(prefix="xray-diff-coverage-") as tmp:
            exported = Path(tmp) / Path(LIST).name
            exported.write_bytes(result.stdout)
            allowed = read_list(exported, ratchet)
    if len(allowed) > INITIAL_MAX:
        raise ValueError(f"invalid baseline: {len(allowed)} exceeds the initial {INITIAL_MAX} refusals")
    return allowed


def selection(runner) -> dict[str, str]:
    extra = runner.SCRIPT_DIR / "coro_regression_cases.txt"
    if not extra.is_file() or not runner.CASE_DIR.is_dir():
        raise ValueError("missing default differential case directory or regression manifest")
    selected = {}
    for path in runner.collect_cases("", str(extra)):
        if path.name.startswith("_"):
            continue
        if (not path.is_file() or path.resolve() != path or not path.is_relative_to(runner.PROJECT_DIR)
                or path.suffix != ".xr"):
            raise ValueError(f"missing or noncanonical differential input: {path}")
        key = runner.rel_path(path)
        if key in selected:
            raise ValueError(f"duplicate differential input: {key}")
        policy = runner.backend_cases.read_policy(path)
        if not policy.backends or set(policy.backends) == {"vm", "aot"}:
            selected[key] = "pair"
        else:
            selected[key] = "rejection_contract" if policy.aot_reject else "single_backend"
    if "pair" not in selected.values():
        raise ValueError("no default VM and native differential inputs")
    return selected


def reviewed_removals(root: Path, missing: list[str]) -> list[str]:
    """The missing programs that are gone from the tree and whose removal is recorded.

    The acceptance comparison holds each record to the exact program that was
    removed. A program that only left the selection still has its file.
    """
    gone = [key for key in missing if not (root / key).exists()]
    records = reviews.load(root / REVIEWS) if gone else {}
    return [key for key in gone if "removed" in records.get(key, {})]


def inventory(root: Path, baseline: Path | None = None) -> dict:
    runner = runner_for(root)
    listed = read_list(root / LIST, runner.ratchet)
    trusted = reference(root, baseline, runner.ratchet)
    selected = selection(runner)
    change = runner.ratchet.evaluate(failed=listed, baseline=trusted)
    # A removal must still be measured on both sides. Moving the old input to
    # a single-backend lane would otherwise resemble a newly comparable program.
    unavailable = {key: selected.get(key, "missing") for key in sorted(listed | trusted)
                   if selected.get(key) != "pair"}
    deleted = reviewed_removals(root, [key for key, policy in unavailable.items()
                                       if policy == "missing" and key not in listed])
    for key in deleted:
        del unavailable[key]
    return dict(schema=1, baseline_count=len(trusted), backend_diff_not_comparable=len(listed),
                selected=len(selected), paired=sum(v == "pair" for v in selected.values()),
                listed=sorted(listed), added=change.new_failures, removed=change.now_passing,
                deleted=deleted, not_paired=unavailable)


def main(argv=None) -> int:
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--root", type=Path, default=ROOT)
    parser.add_argument("--report", type=Path, required=True)
    parser.add_argument("--baseline", type=Path, help="trusted main refusal list exported as UTF-8")
    args = parser.parse_args(argv)
    root = args.root.resolve()
    try:
        for path in (root / LIST, args.baseline):
            if path is not None and (path.resolve() == args.report.resolve()
                                     or (path.is_file() and args.report.is_file() and path.samefile(args.report))):
                raise ValueError("report would overwrite the current or reference list")
        report = inventory(root, args.baseline)
        args.report.parent.mkdir(parents=True, exist_ok=True)
        args.report.write_bytes((json.dumps(report, indent=2) + "\n").encode())
        print(f"{report['paired']} paired inputs out of {report['selected']}, "
              f"listed refusals: {report['baseline_count']} -> {report['backend_diff_not_comparable']}")
        for name in report["added"]:
            print(f"new incomparable program: {name}", file=sys.stderr)
        for name, policy in report["not_paired"].items():
            print(f"missing VM/native comparison: {name} ({policy})", file=sys.stderr)
        return int(bool(report["added"] or report["not_paired"]))
    except (OSError, ValueError, ImportError, TypeError) as error:
        print(f"invalid backend differential coverage: {error}", file=sys.stderr)
        return 2


if __name__ == "__main__":
    sys.exit(main())
