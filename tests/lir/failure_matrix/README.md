# Task373 fatal exits and Task362 returning failures

The matrix has 490 rows across seven locations and seven live owner kinds.
Declared errors and cancellation occupy 98 rows. The remaining 392 cover
division, bounds, null unwrap, assertion, forced throws, allocation,
reference-count saturation and output failure. Each program has a control that reads its live owner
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

The driver verifies the CMake cache and test CLI's native-link header.
Instrumented children use fail-fast ASan and UBSan settings. On Linux and
macOS, ASan builds also enable leak detection. The observer records the
sanitizer and paranoid build flags and performs a recoverable leak check on
returning process exit where LSan is enabled. The fast CTest
test_lir_failure_matrix_driver checks driver invariants only.

The task362-matrix.yml workflow builds the checked-out commit in Debug
and runs check_ci.py on four hosts. Linux x86-64, Linux arm64 and macOS
arm64 each require 490 PASS rows with ASan, LSan, UBSan, paranoid and
refund evidence. The additional Windows x86-64 clang-cl job requires 490
product matches with refunds, ASan, UBSan and paranoid. Each Windows row
remains INCOMPLETE with exactly LSan missing. Running run.py directly on
Windows therefore returns a nonzero status. The workflow archives the
raw matrix, observer receipts, CMake cache and guest link header in
failure-matrix-<runner>-<commit> for each host.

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
  Channel, and receives cancellation at the native sleep boundary. Normal
  and caught error probes return status 0. Cancellation returns status 2.
  A fatal probe must leave the callback without a return receipt.
* vm_native calls os.uptime. The VM and generated C both call xrt_os_uptime
  through its native registry entry. A test provider below that function
  injects fatal failures. For the error probe it returns a scalar sentinel
  which the throwing wrapper translates to Failure.Bad. The scalar provider
  cannot report cancellation, so the cancellation probe calls time.sleep.
* native_vm calls parallel.map with a single lane that never waits. The native
  batch scheduler calls rbc_parallel_map_lane in the VM. The caller owns the
  value across that call. The lane catches a declared error locally. Its
  result selects cancellation at the first legal sleep in the caller.
* The test sleep provider records a cancelled scheduler wait before parking.
  The body, defer, deep and task probes cancel and await a real job.

All probes compile through the normal CLI source path. Embedded and callback
harnesses still exercise their own entry points. A fatal panic ends the
process in every case, so the parent observes the exit and diagnostic.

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

Every control and every returning embedded experiment must show matched
nonzero owner counts and zero outstanding allocations on both backends.
An embedded cancellation also records status 2 before host teardown. A
cleanup panic during cancellation ends immediately with exit 70 and a
prior cancellation diagnostic. During a declared error the panic replaces
the error and reports Failure.Bad. Fatal probes run with and without a
faulty defer armed. Both must produce the same exit and streams with the
earlier stdout marker intact and no cleanup, callback return or teardown
receipt. The parent checks exit 1 for panic and 74 for output failure.

Archive configuration.json, matrix.json, matrix.md and the per-program
directories. The report links to each fault's JSON record. Every invocation
also retains its command, selectors, raw streams, expected signature and
observer files. The product and gate columns distinguish a byte match from
complete evidence. No subset can pass the full gate.
