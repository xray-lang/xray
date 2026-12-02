# Call ABI baseline

Measure the synchronous path of a call that can suspend. Each workload has
ordinary C and Go controls and three separately compiled C models: status with
an out parameter, a context flag, and a value/status struct. The sources adapt
the call and loop models in the [design decision](https://github.com/xray-lang/xray-docs/blob/623d5481f/analysis/335-decision-may-suspend-fast-path-gate-2026-11-12-cn.md).

Run once per compiler on a quiet, native host with Go on PATH. On Windows use
a Visual Studio developer shell with the host toolchain selected.

```sh
python3 run.py --cc clang --output clang.json
python3 run.py --cc gcc --output gcc.json
python run.py --cc cl.exe --output msvc.json
```

Supply `--go PATH` to select another Go toolchain. Add `--quick` for small
workloads, one timing round, and full oracle/layout checks. Quick reports omit
performance ratios. Each measured sample runs in a fresh process with an
in-process monotonic timer. Compilation, initialization, and process startup
are outside the timed interval.

| Workload | Inputs per full sample | Design comparison |
| --- | --- | --- |
| Recursive calls | fib(38) with both recursive calls evaluated | Elapsed time ≤ Go. Target ≤ 1.30 × ordinary C. |
| Stored callable | 200 million indirect calls with a captured integer | Elapsed time ≤ 1.15 × ordinary C. Target ≤ 1.05 ×. |
| Rare call in a hot loop | 1,024 scans of 65,536 seeded array elements; call on values divisible by 4,096 | Same C bounds as the stored callable. |

A separate object before the C workload adds 0, 80, 160, or 240 bytes of no-op
instructions. Its function runs once before timing. The runner checks the entry
offset of the measured workload in each executable, requires four distinct
offsets for both the timed entry and the recursive kernel or loop function, and saves them in the report. Compilation uses the host C optimizer
with ordinary inlining. All four layouts and the Go control rotate through five
rounds. For each layout, divide the candidate's median time by the control's
median time. The reported ratio is the median of these four ratios.

Python independently checks each result using the input workload. There is no
per-call counter. The ordinary C and Go controls perform no suspension check.
Before timing each candidate, a dynamically selected leaf argument forces the
suspension branch after at least one value has been computed. The caller records live values and program position; their digest and
the number of reified frames must match the oracle. The model stops at unwind.
A timed run must produce the full result with zero spilled frames. The report
includes every timing sample, the compiler and host identity, and source hashes.
Use measurements of Xray-generated code for the eventual product performance gate.
