"""Exercise scheduling cases on both backends with a single worker."""

import os
from pathlib import Path
import re
import sys
import tempfile


# Interpolations may suspend. Keep those strings in the conservative scan.
NON_CODE = re.compile(r'//[^\n]*|/\*.*?\*/|"(?:\\.|[^"\\\n])*"', re.DOTALL)

# Include operations that can suspend the root, even without an explicit spawn.
SCHEDULING = re.compile(
    r"\b(?:go|await|select|Task)\b|\b(?:from|import)\s+parallel\b"
    r"|\.\s*(?:yieldNow|sleep|wait|awaitResult|acquire|lock|(?:send|recv)(?:Timeout)?)\s*\("
    r"|\bparallel\s*\."
)

# A non-suspending poll on the only worker prevents its peer from running.
MULTI_WORKER = {
    "semantics/coro/poll_try_recv_safepoint.xr": "tryRecv spins before the producer can send",
    "semantics/coro/poll_try_send_safepoint.xr": "trySend spins before the drainer can receive",
    "semantics/coro/scope_wait_begins_cancelled.xr": "the scope polls for release by its parent",
    "semantics/coro/stored_call_failures.xr": "the stored call polls until its caller releases it",
}


def keep_interpolation(match: re.Match) -> str:
    token = match.group()
    return token if token.startswith('"') and "${" in token else " "


def discover(root: Path) -> list[Path]:
    cases = []
    for path in sorted(root.rglob("*.xr")):
        if path.name.startswith("_") or path.relative_to(root).as_posix() in MULTI_WORKER:
            continue
        source = path.read_text(encoding="utf-8")
        if SCHEDULING.search(NON_CODE.sub(keep_interpolation, source)):
            cases.append(path)
    return cases


def main() -> int:
    import run_backend_diff as diff

    cases = discover(diff.CASE_DIR)
    for name, reason in MULTI_WORKER.items():
        if not (diff.CASE_DIR / name).is_file():
            raise ValueError(f"stale multi-worker exception: {name}")
        print(f"Multi-worker only: {name} ({reason})")
    with tempfile.TemporaryDirectory(prefix="xray-one-worker-") as work:
        manifest = Path(work) / "cases.txt"
        manifest.write_text("".join(f"{diff.rel_path(path)}\n" for path in cases), encoding="utf-8")
        os.environ.update(XRAY_WORKERS="1", XRAY_DIFF_BACKENDS="vm,aot",
                          XRAY_DIFF_CASES_FILE=str(manifest), XRAY_DIFF_EXTRA_CASES_FILE="",
                          XRAY_DIFF_SINGLE_CASE="")
        return diff.main(sys.argv)


if __name__ == "__main__":
    sys.exit(main())
