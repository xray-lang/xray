# Scheduler reference measurements

From the source checkout, build the usual Release P0 C reference and run the
reference sampler. Give each timed run its own idle host.

```sh
cmake --preset default
cmake --build build --target native_bench_reference
python3 bench/native/coro/scheduler_baseline/run.py --quick --output quick.json
python3 bench/native/coro/scheduler_baseline/run.py --output scheduler.json
```

Use `--c-reference PATH` for another build directory. `--case` can repeat;
`--case spawn-single --case ping-single` runs only the Go and C single-worker
controls. These cases require a C11 compiler to build the model. Use `--cc` to
select GCC, Clang or MSVC from a developer shell. The mixed workload uses cgo
with its own host C toolchain (`go env CC CGO_ENABLED`). For Windows, install
a Go-compatible MinGW-w64 toolchain for cgo and pass `--cc cl` when measuring
the model built with MSVC.

The sampler runs each program in a fresh process, alternates paired program
order across repeats, records the samples and takes their medians (at least
five repeats). Quick mode reduces the work sizes for result validation. Each
row includes its workload size, unit and checksum. Runner, source and binary
hashes plus Go settings and C compiler identities are included in the JSON.

| Case | Timed work and unit |
| --- | --- |
| fib | P0's ordinary C and equivalent Go `fib(32)`, output 2178309. Both are wall-timed through process exit, as in the native P0 runner. Use the same metric for the Xray executable. |
| spawn, spawn-single | Create a million goroutines, each with its own one-value buffered result channel, then observe each result in launch order. Report ns per task. The default and single-P variants use the same workload. |
| ping-single, ping-default | Two unbuffered channels, one million strict request/reply exchanges and the sum of their replies. Report ns per complete round trip. Default-P leaves placement to Go's scheduler. Confirm actual CPU affinity separately for claims about cross-core handoffs. |
| parked | Start 100,000 goroutines waiting on a single release channel. Snapshot runtime memory after they have all entered the workload and completed a GC, release all and join. Report growth in Go's reserved process memory per task plus stack and heap deltas. The Go control and the C model's task-record size describe different allocations. |
| sleep | Time creating, sleeping and joining 100,000 goroutines with 100 ms timers. Check every timed sleep and count every completion. The independent timer wheel runner measures timer creation and cancellation. |
| echo | Eight loopback TCP clients, 32,768 sequential request/reply exchanges across those clients. Each carries a sequence number in a 1 KiB payload. Verify every returned byte and count the returned payload bytes once for throughput. |
| alloc | 32 parallel workers allocate 131,072 16 KiB buffers in total. Each worker touches all pages and retains the last 32 buffers. Report the nearest-rank p99 of allocation, touching and ring insertion, with heap allocation volume and GC cycle count. |
| compute-single, compute-eight | The same 64 independent integer recurrences, two million dependent rounds each, at one or eight Ps. Verify the combined result by affine exponentiation and divide the one-P median by the eight-P median. An eight-core speedup requires that eight cores were available. |
| mixed | Eight Ps; by default inject 120,000 tasks/s at constant intervals. Every fifth task computes for a calibrated 20 µs, blocks its OS thread for a requested 100 µs (cgo nanosleep or Windows high-resolution waitable timer), then computes another 20 µs. Other tasks draw CPU work from an exponential distribution of mean 50 µs. Report the light tasks' p99 intended-arrival to start after dropping the first 10% of arrivals, actual process CPU fraction over eight cores, achieved throughput and producer lag. Check every task's computation independently. |

The single-worker C model adapts the task, FIFO/LIFO queue, rendezvous and
join logic from the 2026-11-02 scheduling evaluation appendix. Its spawn and
ping results measure a stackless algorithm with a compact record and no
runtime ownership, cancellation checks or cross-core synchronization. Product
performance qualification needs the executable Xray workloads.

For mixed-load comparisons, inspect the observed CPU fraction and producer
lag. The 72% figure is a load condition. `--mixed-rate` lets the operator
calibrate a host. The runner fixes the CPU iteration count for every repeat
using the median of five host calibrations. Set `--mixed-iterations-per-us`
to the recorded count and reuse it with the same arrival rate on both runtimes.
Attribution to scheduler wait requires accounting for the reported producer
lag. The sampler reports measurements at the rate supplied.

The Go allocation and mixed-load latency samples use the monotonic clock recorded in `tools.go_latency_clock`. Windows uses QueryPerformanceCounter so sub-millisecond operations can be measured individually. All mixed-workload arrival, launch and start timestamps share that clock.

### Native mixed-load pacing diagnostic

On macOS or Linux, configure a separate Release build and run the matched
native and Go workload. Both processes use the same POSIX blocking helper and
per-task arrival schedule.

```sh
cmake --preset default -DXR_SCHEDULER_TRACE=ON
cmake --build --preset default --target xray
python3 bench/native/coro/scheduler_baseline/mixed_product/measure.py \
  --xray build/xray --work /tmp/xray-mixed-product
```

The generated native program records enqueue and first entry in the scheduler.
This keeps the integer-only light task eligible for scalar workers. The runner
checks every result, reports actual pool participation, and retains every
process sample. Its report includes intended-arrival latency and producer lag,
plus the duration of actual blocking calls. Trace collection is disabled in
normal builds. This diagnostic uses fixed integer work and an AOT-only local
C fixture. The canonical mixed-load gate also needs comparable CPU utilization
and qualifying samples across the target hosts.

### Product progress during a blocking open

Run the FIFO comparison on macOS or Linux after building the Release compiler.

```sh
python3 bench/native/coro/scheduler_baseline/product_blocking.py --output blocking-product.json
```

One task opens a FIFO for reading while another records progress by creating
a file. The observer arms the unrelated task after the reader announces entry,
then checks for progress before supplying the FIFO writer. A task scheduled
before the reader must wait cooperatively for the observation window. The check
compares the VM and an ordinary `xray build` executable with a Go control at
one and eight requested workers. Every child must subsequently return the
same result and leave the progress file. The report records each result, the
wait duration, compiler identity and source and binary hashes.

Use `--require-progress` to fail if either Xray execution path cannot run the
second task while the FIFO reader is blocked. Without the flag, the command
also records measurements on builds that lack blocking compensation. The
Go control must make progress in either mode.

### Product channel round trips

Build Xray in Release and sample the original million-round-trip program:

```sh
cmake --build build --target xray
python bench/native/coro/scheduler_baseline/product_ping.py --output ping-pong.json
```

The sampler runs `bench/native/coro/ping_pong.xr` once on the VM, compiles
the same source to a native executable, then times that executable and the
Go `ping` reference with `GOMAXPROCS=1`. Each process must complete one
million round trips through two unbuffered channels and produce the checksum
500000500000. Xray also checks the received value and awaits its peer before
returning. Both measurements include process startup and shutdown. One warmup
pair precedes nine fresh-process pairs with alternating launch order. The
JSON records every elapsed time, medians, ratio, host and build identities.
Pass `--build DIR` for a different CMake build. Windows and macOS Release
jobs archive `current-evidence/ping-pong.json`. Incorrect results fail the
check. Timings on shared runners are observations for comparison.

The coroutine reference workflow also runs the sampler with `--case spawn-single`.
It executes `spawn_await.xr` in the VM, then measures the compiled native program
and single-P Go creating and joining one million tasks. Each must report
`500000500000`. The artifact `measurements/product-spawn.json` records per-task
wall time, process samples, hashes, and the Go and native compiler identities.

## Timer expiry in the product

After a Release build, run `python3 bench/native/coro/scheduler_baseline/product_sleep.py --output product-sleep.json`.
Xray and Go launch 100,000 tasks, sleep for 100 ms in each task, and join all
tasks. Each sleeper checks its own elapsed time. The driver verifies both Xray
backends and compares in-process elapsed time between native Xray and Go.
Each scored round uses fresh processes and rotates the order. The report keeps
the completion checksum, program identities, and the native-to-Go ratio.

Use `--baseline-build /path/to/build` to add the same program built by a prior
Xray compiler to every round. `--workers 1` and `--workers 8` let both runtimes
run with the same explicit capacity. The default leaves worker counts to the
runtimes.

## Allocation-heavy work in the product

After a Release build, run `python3 bench/native/coro/scheduler_baseline/product_alloc.py --output product-alloc.json`.
Xray and Go run the `alloc` workload above: 32 workers allocate 131,072
16 KiB buffers in total, write each page and keep their last 32 buffers. The
driver checks the VM and the native program against the same checksum, takes
the nearest-rank p99 of every sample in each process and compares the median
p99 of native Xray and Go over alternating rounds. Xray's samples come from
`time.nanos`, whose resolution is the host monotonic clock's.

## Independent CPU tasks in the product

Run `python3 bench/native/coro/scheduler_baseline/product_compute.py --output product-compute.json`
after a Release build of `xray`. The traced compiler is built in a temporary
directory from the recorded Git revision. The benchmark and scheduler sources
must match that revision. On Linux, `--affinity-cpus 8` restricts the runner
and every child to eight CPUs within its initial mask. A smaller inherited
cgroup quota still applies. On macOS the report records active logical CPUs.

Both Xray backends and the Go control spawn 64 independent computations with
different seeds, execute two million dependent affine updates per task and
check the same modulo-2^64 checksum against an independent logarithmic-time
oracle. Each new process measures spawn through completion on a monotonic
clock. One warmup precedes five rotating rounds. Each Go process reports its
actual GOMAXPROCS. By default the product receives XRAY_WORKERS=1 or 8. A separate
untimed build assigns a thread-local identifier on each thread entering a
fresh task and checks that it recorded all 64 entries in both backends. The
report shows the observed number of threads executing these tasks, including
the root driving thread when it executes all the work itself.

The Task335 eight-worker scaling gate requires an observed change from one
to eight participating product threads and an available CPU ceiling of at
least eight. Until both conditions hold the report retains the raw timings
and the ratio between the two requested configurations.

### First multi-worker integration boundary

On the single-worker path, `xrt_sched_enqueue` in
`src/runtime/native/xnative_task_record.h` links a ready task into one FIFO.
`run_one` in `src/runtime/native/xnative_task.c` takes the item, installs
the scheduler's single `current` pointer, calls its start/resume function
and settles the step. Completion, cancellation, waiter links, failure
observation and reclamation all use that same scheduler owner.

The archived `archive/carrier-final` tree (4db048c39b) contains the bounded
Chase–Lev ring in `src/coro/xsteal_queue.c` and the old scheduling policy in
`xworker_runq.c`. That policy keeps oldest-first durable work, spills local
bursts to global injection and supports stealing a batch from a victim.
Its entries are the task shells of that time. The overflow list mutates the
shell's `sched_link`, and the LIFO and injection paths depend on the old
worker/runtime fields, scheduler clock, wakeup policy and statistics.

The first integration point is the ownership transfer between ready
publication and execution. A worker must receive exclusive authority to run
one task once. For a first slice, pass a pinned runnable with captured
arguments to the worker, bind the execution context on that thread, and
return its owned result or failure to the scheduler that settles waiters.
VM workers also need their own activation stack. Keep the existing root
path for SINGLE and validate shutdown, enqueue rollback and cancellation
during transfer. The archived fixed-capacity ring and its owner/thief tests
can be adapted to this runnable type once its lifetime is explicit. Calling
the current `run_one` concurrently would race the shared current task and
intrusive state, even with a correct ready queue.

Native runs accept an explicit `XRAY_WORKERS` count up to the runtime limit
of 64. A pool starts on demand when two independent runnable tasks exist and
the head is a generated closed integer leaf. The scheduler transfers pinned
scalar jobs to a mutex-protected deque. Pool threads steal the oldest jobs,
and the owner can take the newest after exhausting its private ready queue.
Both paths publish completion back to the owner. Busy or blocking operations,
timers, cancellation of waiting tasks and managed value retirement still run
on that owner. A queued stealable job can be withdrawn until an executor
claims it. SINGLE keeps the original inline driving loop. In the register VM,
sealed bytecode consisting only of scalar register operations, branches and
return can use a billed private activation and the existing interpreter on an
executor. Tasks using references, managed values, calls, suspension, or a
borrowed raw bytecode descriptor keep their ordinary owner-thread activation.

Use `product_compute.py --parallel-request 2 --samples 9 --output result.json`
for the two-worker control. The default compares one against eight. The
observer records the distribution of all 64 real task entries. The report
only evaluates Task335's eight-worker CPU scaling criterion when the task
and host observations qualify.
