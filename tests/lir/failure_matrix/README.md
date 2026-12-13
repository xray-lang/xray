# Task362 failure matrix

The matrix has 441 rows. Each program has a control that reads its live owner
after the failure site. Fault selection happens at run time. Each invocation
uses a fresh process and working directory. The VM and generated executable
see the same absolute source file and the same input. The driver requires
each exit code, stdout and stderr to match an independent byte oracle and
each other. A red product comparison, missing row or missing witness makes
the command fail.

## Running

From an MSVC developer prompt with the project dependencies available, run a
Release diagnostic pass in a new directory.

~~~bat
chcp 65001
set CC=cl.exe
cmake --preset default -G Ninja -B E:/xray/matrix-build
cmake --build E:/xray/matrix-build --target xray_task362 --parallel 2
python -B -X utf8 tests/lir/failure_matrix/run.py --build E:/xray/matrix-build --work E:/xray/matrix-results --jobs 1
~~~

A Release pass can verify products and billing. It returns a nonzero result
because the sanitizer evidence is absent. For the full gate on a Linux CI
runner with Clang, use an independent instrumented build.

~~~sh
cmake -S . -G Ninja -B "$RUNNER_TEMP/matrix-build" -DCMAKE_BUILD_TYPE=Debug \
    -DCMAKE_C_COMPILER=clang -DENABLE_ASAN=ON -DENABLE_UBSAN=ON -DXR_XIR_PARANOID=ON
cmake --build "$RUNNER_TEMP/matrix-build" --target xray_task362 --parallel 2
python3 -B -X utf8 tests/lir/failure_matrix/run.py --build "$RUNNER_TEMP/matrix-build" \
    --work "$RUNNER_TEMP/matrix-results" --jobs 2
~~~

The driver verifies the CMake cache and test CLI's native-link header. On
Linux ASan builds it enforces leak checking and fail-fast sanitizer settings
on every child. The observer records the sanitizer and paranoid build flags
and performs a recoverable leak check on process exit. The fast CTest
test_lir_failure_matrix_driver checks driver invariants only.

Use a fresh --work directory on every run. Optional --site, --owner, --family
and --retry PREVIOUS/matrix.json narrow the experiment. The retry flag reruns
whole programs containing failed cells. Unrun coordinates stay visible.
Use --cli for a nondefault executable path. Without --build this is an
exploratory run and cannot establish sanitizer evidence.

## Observed boundaries

* body, defer, deep and task exercise ordinary code, a lexical cleanup, three
  calling frames and a task resumed after Task.yieldNow().
* host_callback invokes the guest through xrt_main_reentrant_call and
  xrt_main_callback_run. A synchronous callback cannot drive a second root.
  It observes a live Task with poll, uses trySend and tryRecv on a buffered
  Channel, and receives cancellation from the OS provider described below.
  The guest handler catches recoverable panic. The cancellation and embedded
  fatal probes check that the enclosing foreign call returns the same status.
* vm_native calls os.uptime. The VM dispatches XR_RBC_NATIVE_OS_UPTIME and
  generated C calls xrt_os_uptime. Only in the test object the OS provider
  below this native standard-library function injects runtime failures. The
  real dispatch and generated callers read the pending status. Cancellation
  uses the OS cancellation result. The A14 scalar math export has a distinct,
  infallible double-returning ABI and is outside this probe.
* native_vm calls parallel.map with a single nosuspend lane. The native
  batch scheduler calls rbc_parallel_map_lane in the VM. The caller owns the
  value across that call, so the callback can remain nonsuspending even in
  Task and Channel rows. Its cancellation probe uses the native OS failure
  inside the callback. The body, defer, deep and task probes cancel and
  await a job.

The matrix CLI passes process_root=false to the normal source compiler for
callbacks and embedded probes on both backends. It checks that the resulting
module has recovered code and no fast or process-only bodies. Ordinary
process-owned probes retain the CLI default. When a standalone process and
an embedded execution need the same source, the driver builds two distinct
native images. Each build record includes its boundary selectors.

## Evidence and ownership

Only the explicitly requested xray_task362 target and its generated guests
link the observer. Its injected cases fail the billing allocator, attempt a
saturated retain on a test counter, or reject a marked stdout write below
the print lock. The refcount hook leaves the real shared count untouched.
The observer preserves the production allocation function and its identity
checks. Immediately before the last physical free of a billing owner, it
samples the block and byte ledgers relative to the owner's own allocation.
A receipt records owners created, owners retired and both residual counts.
An owner that never reaches final release fails the first comparison even
when the other owners each retired with no residual allocation.

The control and the returning failure must both show matched nonzero owner
counts and zero outstanding allocations on both backends. An ordinary
standalone fatal exit can call _Exit. The additional embedded probe therefore
checks status 4 or cancellation status 3 and the post-teardown ledger. Status
4 must skip guest cleanup. Each physical row checks the double-fault rule
with a recoverable companion at that same site and owner. Exit 70 terminates
immediately by design and no post-exit refund receipt is claimed for it.

Archive configuration.json, matrix.json, matrix.md and the per-program
directories. The report links to each fault's JSON record. Every invocation
also retains its command, selectors, raw streams, expected signature and
observer files. The product and gate columns distinguish a byte match from
complete evidence. No subset can pass the full gate.
