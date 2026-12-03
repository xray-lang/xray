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

## Product recursion

From the repository root, configure the Release build and build `xray`. Run
the product sampler once per native compiler from its host toolchain shell.

```sh
python3 bench/native/coro/call_abi/product_fib.py --cc clang --output product-fib.json
```

`product_fib.xr` runs the same recursive function in both regimes. A small
F(6) waits at each F(0) leaf, resumes, and prints 8. The timed F(38) takes
its trigger from the host clock, completes synchronously and prints 39088169
and the elapsed nanoseconds. The runner checks both the VM and a normal
`xray build` executable. A separate untimed build observes the generated
frame calls, requires the five cold sleeps and caller spills, and rejects
any frame allocations or spills during the timed workload.

The timed builds use the original generated C without those observation
hooks and the same optimization level as the ordinary C control. Four linked
padding objects vary the actual recursive kernel address of each C program.
The report includes the checked offsets, all fresh-process samples, SHA-256
identities and the median of the four per-layout Xray/Go and Xray/C ratios.
Measurements use each program's own monotonic clock around the recursion.
The host workflow archives this JSON, including ratios over the target.
The rare indirect loop also has a product measurement. Run `product_rare.py` with the same options as `product_stored.py`. The program builds a seeded 65,536-element array before timing, resumes a real sleep during its cold scan, and checks the complete unsigned sum after 1,024 hot scans. The VM correctness run uses two hot scans.

## Product stored callable

`product_stored.xr` creates a closure capturing two integers and passes it to
the same sum loop for both runs. Its cold call sleeps at index 1 and returns
37038 after resuming. The timed run creates a fresh closure before starting
the clock and completes 200 million indirect calls. The negative clock value
keeps the sleep branch reachable to the compiler. VM verification uses the
same program with 100,000 hot calls so every child command has a 30-second
limit. Both the normal native executable and the four measured native layouts
check the full-size sum. The separate observer requires one cold sleep, a
caller spill, and zero hot sleep, caller, or ordinary frame allocations.

```sh
python3 bench/native/coro/call_abi/product_stored.py --cc clang --output product-stored.json
```

The sampler links four layouts using 0, 80, 160 and 240 bytes of padding.
At each layout the default run warms up once and scores five fresh processes
per implementation. The ordinary native executable above only checks the
result. The three-host workflow archives each layout's samples, actual loop
address offset and ratio. The JSON `performance_gate` compares the median of
the four Xray/C ratios with the 1.15 limit and the 1.05 target. Individual
layouts can exceed a limit even when that aggregate passes.
