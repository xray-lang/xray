"""Compare scheduling cases on both backends with a fixed worker count."""

import argparse
from collections import defaultdict
import os
from pathlib import Path
import re
import sys
import tempfile


STRING = r'"(?:\\.|[^"\\\n])*"'
TOKEN = re.compile(r'//[^\n]*|/\*|' + STRING)
BLOCK = re.compile(r'/\*|\*/')
IMPORT_OR_STRING = re.compile(r'\b(?:from|import)\s+"(\.\.?/[^"\n]+)"|' + STRING)

# Include operations that can suspend the root, even without an explicit spawn.
# A module can hide a wait behind a renamed import or a method on its result.
SCHEDULING = re.compile(
    r"\b(?:go|await|select|Task|yield|produce|merge)\b"
    r"|\b(?:from|import)\s+(?:parallel|cluster|http2?|net|os|sync|ws)\b"
    r"|\bfrom\s+time\b"
    r"|\.\s*(?:spawn|yieldNow|sleep(?:Until|Micros)?|wait|awaitResult|acquire|lock|(?:send|recv)(?:Timeout)?)\s*\("
    r"|\bparallel\s*\."
)

# These cases occupy one worker while waiting for progress on another.
# The same paths select the two-worker run and exclude single-worker deadlocks.
MULTI_WORKER = {
    "liveness/busy_poll_progress.xr": "the polling root cannot yield to the producer",
    "semantics/coro/poll_try_recv_safepoint.xr": "tryRecv spins before the producer can send",
    "semantics/coro/poll_try_send_safepoint.xr": "trySend spins before the drainer can receive",
    "semantics/coro/scope_wait_begins_cancelled.xr": "the scope polls for release by its parent",
    "semantics/coro/stored_call_failures.xr": "the stored call polls until its caller releases it",
    "semantics/stdlib/parallel_calls_keep_to_their_own_body.xr": "two calls must meet at an OS barrier",
}


def without_comments(source: str) -> str:
    """Comments can separate import tokens. Block comments nest, even around quotes."""
    parts = []
    start = pos = 0
    while token := TOKEN.search(source, pos):
        pos = token.end()
        if token.group().startswith('"'):
            continue
        parts.append(source[start:token.start()])
        if token.group() == "/*":
            depth = 1
            for mark in BLOCK.finditer(source, pos):
                depth += 1 if mark.group() == "/*" else -1
                if not depth:
                    pos = mark.end()
                    break
            else:
                return " ".join(parts)
        start = pos
    parts.append(source[start:])
    return " ".join(parts)


def scheduling_source(path: Path, callers: dict[Path, set[Path]]) -> str:
    def inspect(match: re.Match) -> str:
        name = match.group(1)
        if name:
            module = Path(os.path.normpath(path.parent / name))
            source = module if module.suffix == ".xr" else Path(f"{module}.xr")
            callers[source if source.is_file() else module / "index.xr"].add(path)
        # Interpolations can themselves suspend.
        token = match.group()
        return token if token.startswith('"') and "${" in token else " "

    return IMPORT_OR_STRING.sub(inspect, without_comments(path.read_text(encoding="utf-8")))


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


def main(argv: list[str]) -> int:
    import run_backend_diff as diff

    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("xray")
    parser.add_argument("--workers", required=True, choices=("1", "2"))
    args = parser.parse_args(argv)

    for name, reason in MULTI_WORKER.items():
        if not (diff.CASE_DIR / name).is_file():
            raise ValueError(f"stale multi-worker exception: {name}")
        print(f"Multi-worker only: {name} ({reason})")
    cases = (discover(diff.CASE_DIR) if args.workers == "1" else
             sorted(diff.CASE_DIR / name for name in MULTI_WORKER))
    if not cases:
        raise ValueError(f"no cases for {args.workers} worker(s)")
    for case in cases:
        policy = diff.backend_cases.read_policy(case)
        if policy.backends and set(policy.backends) != {"vm", "aot"}:
            raise ValueError(f"{case}: the comparison needs both VM and AOT")
        if args.workers == "2" and (policy.posix or diff.read_expected_stdout(case) is None):
            raise ValueError(f"{case}: each two-worker case needs a portable expected result")
    with tempfile.TemporaryDirectory(prefix="xray-worker-diff-") as work:
        manifest = Path(work) / "cases.txt"
        manifest.write_text("".join(f"{diff.rel_path(path)}\n" for path in cases), encoding="utf-8")
        os.environ.update(XRAY_WORKERS=args.workers, XRAY_DIFF_BACKENDS="vm,aot",
                          XRAY_DIFF_CASES_FILE=str(manifest), XRAY_DIFF_EXTRA_CASES_FILE="",
                          XRAY_DIFF_SINGLE_CASE="", XRAY_DIFF_SHARD_TOTAL="1", XRAY_DIFF_SHARD_INDEX="0")
        return diff.main([sys.argv[0], args.xray])


if __name__ == "__main__":
    sys.exit(main(sys.argv[1:]))
