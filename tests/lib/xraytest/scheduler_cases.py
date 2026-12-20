"""Select the same scheduler fixtures for execution and archived gate verification."""
from pathlib import PurePosixPath

from .lir_refusal import read_catalogue


# Cases whose result depends on a specific worker count have a dedicated runner.
DEFAULT_FIXTURES = (
    "await_cancel",
    "channel_blocking",
    "channel_local",
    "channel_select",
    "channel_timeout",
    "invoke_defer/suspending",
    "invoke_defer/task_exit",
    "invoke_try_assert",
    "main_affinity",
    "streams",
    "task_await",
    "task_background",
    "task_check_cancelled",
    "task_errors",
    "task_handles",
    "task_pinned",
    "task_scope",
    "thread_spawn",
    "time_sleep",
)


def scheduler_inputs(root, directories, selected):
    """Yield cases in draw order. A refusal without a runtime oracle is not a draw."""
    seen = set()
    matches = set()
    for directory in directories or DEFAULT_FIXTURES:
        relative = PurePosixPath(directory)
        if (not relative.parts or relative.is_absolute() or ".." in relative.parts
                or "\\" in directory or ":" in directory or str(relative) != directory):
            raise ValueError(f"Invalid scheduler fixture directory: {directory}")
        fixtures = root / "tests/fixtures/lir_cli" / relative
        manifest = fixtures / "cases.json"
        if not manifest.is_file() or manifest.resolve() != manifest:
            raise ValueError(f"Missing or redirected scheduler catalogue: {directory}")
        table = read_catalogue(manifest)
        utf8 = any("source" in case for case in table.values())
        stdout, stderr = ("stdout_utf8", "stderr_utf8") if utf8 else ("stdout", "stderr")
        for name, row in table.items():
            if "source_error" in row or "setup" in row:
                continue
            if "lowering_error" in row:
                if "native_lowering_error" in row:
                    raise ValueError(f"Conflicting refusals in {directory}/{name}")
                if not {"exit", stdout, stderr}.intersection(row):
                    continue
            label = f"{directory}/{name}"
            if selected and label not in selected and name not in selected:
                continue
            if label in seen or not {"exit", stdout, stderr}.issubset(row):
                raise ValueError(f"Duplicate or incomplete scheduler case: {label}")
            seen.add(label)
            matches.update((label, name))
            source = fixtures / row.get("source", f"{name}.xr")
            if (not source.is_relative_to(fixtures) or source.resolve() != source or not source.is_file()):
                raise ValueError(f"Missing or redirected scheduler fixture: {source}")
            yield label, source, row, stdout, stderr
    if selected - matches:
        raise ValueError(f"Unknown scheduler cases: {sorted(selected - matches)}")
