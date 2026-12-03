# Stealable timer wheel comparison

Run from the repository root with a C++20 compiler, Python 3 and Go. The default
compilers are `c++` on Unix and `cl` in a Visual Studio developer shell.
Each run builds the two executables in a temporary directory.

```sh
python3 bench/native/coro/timer_wheel/run.py --quick
python3 bench/native/coro/timer_wheel/run.py --output timers.json
```

The quick run checks the same four layouts, timer invariants and output schema
using small timing workloads. A measurement runs at least five rounds
(`--rounds N`); it rotates the four layouts and the Go and host-clock controls
and records each sample, its median, the compiler versions and source hashes.
Use an idle machine because the delay measurement includes real OS scheduling.

## What is compared

The candidates follow the [timer decision](../../../../spec/source/accepted/335-coroutine-execution-and-scheduler-cn.md#68-计时器c10).

- `beam` uses the archive's 16,384-slot near/far geometry, 1 ms and 8,192 ms
  strides, promotion one far slot before its deadline group, segmented occupancy
  counts (512 slots per segment), and a next-wake cache invalidated by
  cancellation. These algorithms are adapted from
  `archive/carrier-final:src/coro/xtimer_wheel.c`. This is a stealable prototype
  without the archive's worker, scheduler statistics or TLS dependencies.
- `64`, `256`, `1024` use six, four and three levels respectively. Occupancy
  bitmaps and a summary of nonempty words find the next occupied slot. Promotion
  moves a node down until its original millisecond deadline.
- All four use intrusive wait records and the same lock on every public wheel
  operation. A helper can advance any wheel. A cancellation must claim a live
  generation. Advancement processes at most 128 nodes per lock acquisition.
  The virtual-clock workload chooses ticks explicitly. Each wait fires exactly
  once at its deadline or is cancelled. Boundary, wrap, reuse, concurrent
  cancellation and partially drained buckets are checked before each sample.

## Workloads and units

| Output | Measurement |
| --- | --- |
| `set_cancel_ns` | One million register/stop pairs, delay `1000 + i % 5000` ms. The Go control uses the same loop with `time.NewTimer` and `Stop`. |
| `all_expire_ns_per_timer` | Register 100,000 waits with seeded random delays in 1–1,000 ms, then advance virtual time through all expirations. Includes insertion, cascades and delivery. |
| `next_cached_ns` | Repeatedly query a fixed populated wheel. The BEAM candidate can return its cached deadline. |
| `next_after_cancel_ns` | Cancel the earliest wait and time the first subsequent lookup. Each timed lookup includes one steady-clock sampling interval. |
| `busy_owner_p99_ns` | The owner continuously computes. A second OS thread advances the owner's wheel and timestamps every wake. P99 is the 99th percentile of lateness against the absolute deadline, over 10,000 waits in 1–1,000 ms. The separate `clock` control uses the same threads and deadlines with an already sorted table to expose host wake jitter. |
| `worker_bytes`, `wait_record_bytes` | Actual object sizes, including mutex/index state for the wheel and verification fields in the intrusive record. |

The candidates model timer delivery up to publication of a wake. End-to-end
Xray sleep, task resumption and scheduler fairness require the product
scheduler. The comparison uses direct locked removal on all four candidates;
the remote-cancellation stack remains a separate implementation choice. The
Go four-ary heap design was excluded in the decision and is not a wheel
candidate. The measured Go timer API provides the same-host set/stop reference.

The measured report lists the hierarchical widths whose median times for all
five time metrics are at most 1.10 times the BEAM prototype on this machine.
The busy-owner control and individual samples show how much host scheduling
contributes to that comparison. Use per-host evidence before choosing the
hosted geometry. The single-worker and freestanding designs retain a
hierarchical wheel if hosted selects BEAM.
