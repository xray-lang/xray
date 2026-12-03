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
