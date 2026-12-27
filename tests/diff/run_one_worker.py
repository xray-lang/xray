"""Exercise scheduling cases on both backends with a single worker."""

from collections import defaultdict
import os
from pathlib import Path
import re
import sys
import tempfile


# Read relative imports before discarding quoted text. The same scan keeps
# imports inside comments from turning ordinary callers into scheduling cases.
SOURCE_TOKEN = re.compile(
    r'//[^\n]*|/\*.*?\*/|\b(?:from|import)\s+"(\.\.?/[^"\n]+)"|"(?:\\.|[^"\\\n])*"', re.DOTALL
)

# Include operations that can suspend the root, even without an explicit spawn.
# A module can hide a wait behind a renamed import or a method on its result.
SCHEDULING = re.compile(
    r"\b(?:go|await|select|Task|yield|produce|merge)\b"
    r"|\b(?:from|import)\s+(?:parallel|cluster|http2?|net|os|sync|ws)\b"
    r"|\bfrom\s+time\b"
    r"|\.\s*(?:spawn|yieldNow|sleep(?:Until|Micros)?|wait|awaitResult|acquire|lock|(?:send|recv)(?:Timeout)?)\s*\("
    r"|\bparallel\s*\."
)

# A non-suspending poll on the only worker prevents its peer from running.
MULTI_WORKER = {
    "semantics/coro/poll_try_recv_safepoint.xr": "tryRecv spins before the producer can send",
    "semantics/coro/poll_try_send_safepoint.xr": "trySend spins before the drainer can receive",
    "semantics/coro/scope_wait_begins_cancelled.xr": "the scope polls for release by its parent",
    "semantics/coro/stored_call_failures.xr": "the stored call polls until its caller releases it",
}


def scheduling_source(path: Path, callers: dict[Path, set[Path]]) -> str:
    def inspect(match: re.Match) -> str:
        name = match.group(1)
        if name:
            module = Path(os.path.normpath(path.parent / name))
            callers[module if module.suffix == ".xr" else Path(f"{module}.xr")].add(path)
        # Interpolations can themselves suspend.
        token = match.group()
        return token if token.startswith('"') and "${" in token else " "

    return SOURCE_TOKEN.sub(inspect, path.read_text(encoding="utf-8"))


def discover(root: Path) -> list[Path]:
    cases = set()
    callers = defaultdict(set)
    for path in root.rglob("*.xr"):
        if SCHEDULING.search(scheduling_source(path, callers)):
            cases.add(path)

    # Helpers take part in discovery, but only their callers are runnable.
    pending = list(cases)
    while pending:
        for caller in callers.get(pending.pop(), ()):
            if caller not in cases:
                cases.add(caller)
                pending.append(caller)
    return sorted(path for path in cases if not path.name.startswith("_")
                  and path.relative_to(root).as_posix() not in MULTI_WORKER)


def main() -> int:
    import run_backend_diff as diff

    cases = discover(diff.CASE_DIR)
    for case in cases:
        policy = diff.backend_cases.read_policy(case)
        if policy.backends and set(policy.backends) != {"vm", "aot"}:
            raise ValueError(f"{case}: the single-worker comparison needs both VM and AOT")
    for name, reason in MULTI_WORKER.items():
        if not (diff.CASE_DIR / name).is_file():
            raise ValueError(f"stale multi-worker exception: {name}")
        print(f"Multi-worker only: {name} ({reason})")
    with tempfile.TemporaryDirectory(prefix="xray-one-worker-") as work:
        manifest = Path(work) / "cases.txt"
        manifest.write_text("".join(f"{diff.rel_path(path)}\n" for path in cases), encoding="utf-8")
        os.environ.update(XRAY_WORKERS="1", XRAY_DIFF_BACKENDS="vm,aot",
                          XRAY_DIFF_CASES_FILE=str(manifest), XRAY_DIFF_EXTRA_CASES_FILE="",
                          XRAY_DIFF_SINGLE_CASE="", XRAY_DIFF_SHARD_TOTAL="1", XRAY_DIFF_SHARD_INDEX="0")
        return diff.main(sys.argv)


if __name__ == "__main__":
    sys.exit(main())
