"""Count threads entering real product tasks in a separate, untimed build."""

import os
import subprocess

from run import ROOT

ENTRY = "static XrtTaskStep invoke(XrtSingleScheduler *s,XrtSingleTask *t) {"
SCALAR_ENTRY = "static XrtTaskResult scalar_entry(XrtNativeTaskWorker function, const int64_t *arguments, uint32_t count) {"
OWNED_SCALAR_ENTRY = "static XrtTaskResult scalar_owned_entry(XrtNativeTaskOwnedStart function, void *context) {"
TRACE = """
#include <stdio.h>
static atomic_uint bench_thread_ids;
static XR_THREAD_LOCAL unsigned bench_thread_id;
static void bench_task_entry(void) {
    if (!bench_thread_id) bench_thread_id = 1u + atomic_fetch_add(&bench_thread_ids, 1u);
    fprintf(stderr, "task-entry %u\\n", bench_thread_id);
}
"""


def build_observer(directory, revision):
    source = directory / "observer"
    source.mkdir()
    archive = directory / "source.tar"
    with archive.open("wb") as output:
        subprocess.run(["git", "-C", ROOT, "archive", revision], stdout=output, check=True)
    subprocess.run(["tar", "-xf", archive, "-C", source], check=True)
    archive.unlink()
    unit = source / "src/runtime/native/xnative_task.c"
    original = unit.read_text(encoding="utf-8")
    if original.count(ENTRY) != 1 or original != (ROOT / unit.relative_to(source)).read_text(encoding="utf-8"):
        raise ValueError("the scheduler entry must match the measured revision")
    scalar = unit.with_name("xnative_scalar_worker.inc.c")
    closed = scalar.read_text(encoding="utf-8")
    if closed.count(SCALAR_ENTRY) != 1 or closed.count(OWNED_SCALAR_ENTRY) != 1:
        raise ValueError("expected one scalar dispatch entry")
    for entry in (SCALAR_ENTRY, OWNED_SCALAR_ENTRY):
        closed = closed.replace(entry, entry + "\n    bench_task_entry();")
    scalar.write_text(closed, encoding="utf-8")
    include = '#include "xnative_scalar_worker.inc.c"'
    if original.count(include) != 1:
        raise ValueError("expected one worker implementation include")
    instrumented = original.replace(include, TRACE + include)
    unit.write_text(instrumented.replace(ENTRY, ENTRY +
        "\n    if (!t->step.resume && !t->start.leaf && !t->isolated_scalar) bench_task_entry();"), encoding="utf-8")
    subprocess.run(["cmake", "--preset", "default"], cwd=source, check=True)
    subprocess.run(["cmake", "--build", "build", "--target", "xray", "--parallel", "4"],
                   cwd=source, check=True)
    return source / "build" / ("xray.exe" if os.name == "nt" else "xray")
