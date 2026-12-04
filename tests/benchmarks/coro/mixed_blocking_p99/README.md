# Mixed blocking task latency

This paired control builds and executes an Xray AOT project and a Go program on
macOS or Linux. It needs the Xray host C toolchain and Go with cgo enabled.
Both programs run the same integer work and the same C `nanosleep` helper.
Every fifth task blocks once. The driver checks the number of samples and a
calculated work checksum for every process.

```sh
python3 tests/benchmarks/coro/mixed_blocking_p99/measure.py \
  --xray build/xray --work /tmp/xray-blocking-p99 \
  --workers 1 --batches 110 --jobs 60 --rounds 24000 --gap 1 --delay 65 --pairs 5
```

Each batch shares one release timestamp. Light-task latency runs from that
timestamp to the clock reading in the task, so it includes submitting the
task. Each runtime joins one batch before an idle gap and the next release.
The C helper separately reports actual wall time inside each blocking call.
Tune the requested delay using those observed durations on the test host.
CPU load is process CPU time divided by measured wall time and nominal worker
count. The output loop lies outside the timed region.

The driver alternates runtime order across fresh processes, saves the first
pair as warmup, and retains every output, per-process statistics, medians and
SHA-256 hashes in the new work directory. The closed-loop batches and optional
one-worker configuration make this a control for Task335's mixed-load gate.
The gate additionally requires comparable load on the target worker capacity.
