# Public smoke gate

Run against the freshly built CLI:

```powershell
ctest --test-dir D:\xray-build\d-rel -R '^smoke$|^smoke_runner$' --output-on-failure
```

CTest supplies the matching runtime archive and host C compiler for the
Crypto catalog. The gate runs all 67 tests from the seven sealed files in the
register VM and executes native binaries compiled from those same C projections.

`cases.json` records every demo, every Xray fence in both README files, and
every public `stdlib/<module>/<module>.xr` entry. Internal `_probe` and
`codegen` are excluded. A module can contain supporting files: `io` still has
one public entry. `json` has no `json.xr`, and prelude types have no module
entry. Every input, including network demos, is executed through `run` and `build-run`. A server that does not finish within 30 seconds fails the gate.

The runner discovers these inputs on every invocation and rejects missing or
duplicate manifest entries. The current README denominator is **6**, including
both languages and all three examples in each. The older homepage-only census
used 1. Every VM case, including every gap, must have a native companion with the same verdict, first diagnostic and output oracle. Source and expected-output paths are relative to the repository; README
paths use `#xray-N` to identify the Nth Xray fence.

## Current architecture baseline

The input identities in `original-baseline.json` remain frozen at 59, including
20 originally failing demos. The frozen set began with 60 cases; the `simd` row
left with the module itself. Since then no row leaves. A program that is removed
on purpose has no source to run: its row stays and names the reason in `removed`,
and `scripts/acceptance_reviews.json` has to review the removal, or the
acceptance comparison fails. The historical verdicts do not override the current
architecture manifest. The execution cutover explicitly rebases `cases.json`.
Subsequent passing-case demotion or removal is rejected by `smoke_ratchet`.
Every original source and oracle is retained, including catalogs for currently
rejected concurrency and crypto examples. Combination imports are additional
rows and never increase the original denominator.

The testing example requires its real six-test catalog on both engines before
it scores. While `test` is unavailable, both engines must still execute the
original initializer, followed by the real public `test` command. Its exact
unavailable diagnostic is a named suite gap. An initializer failure, timeout,
changed rejection or unexpectedly successful test command fails the gate.
Initializer-only success never counts as a repaired demo.

## Verdicts and ratchet

- `pass`: exit zero, exact stdout bytes, no stderr. Oracles are reviewed against
  the example's semantics; they are not regenerated automatically. Expected
  files retain LF bytes on every checkout host.
- `gap`: the exact recorded exit-1 rejection, empty stdout, and the same first
  diagnostic. Source-root and temporary-source paths are normalized; diagnostic
  content and locations are preserved. Each entry names its F item or target milestone. Both engines must produce the same exact first diagnostic.
- `fail`: a passing example regressed, a known gap unexpectedly succeeded,
  the rejection changed, a process timed out/crashed, or a required tool or
  output disappeared. A gap that succeeds must be reviewed, given an output
  oracle, and promoted to `pass` with its native companion in the same change.

The original goroutines, shared_data and select_and_scope examples may bind
`stdout_traces` to an independently reviewed set of complete LF traces. The
exact schema binds the source's canonical SHA256; the ordinary stdout file
must belong to that set, and both companions must name the same set. Each
engine must emit one whole permitted trace. Their saved raw stdout must also
be byte-identical in the same gate invocation: two different legal traces
fail the differential check. Missing output or a failed companion fails the
other side too. The runner never sorts lines, normalizes output, or learns a
golden trace from execution.

A server example runs until it is stopped, so its two cases share a `session`
file: the port that the example is written with and the requests to send. The
runner rewrites only that port to a free one, waits until the program accepts
a connection, compares the status, body and named headers of every reply, and
stops the program. A reply that differs, a server that accepts no connection
and a server that ends on its own all fail the case.

The channels example uses a source-bound `stdout_channels` catalog instead of
enumerating fanout assignments. It checks all nine fixed prefix lines, all
nine jobs exactly once, worker IDs 1–3 and the complete two-line suffix. Each
worker's jobs increase; FIFO reachability is replayed with at most one received
but unprinted job per worker. This rejects impossible assignments that merely
contain each job once. The two saved engine outputs must still match byte for
byte; this predicate never rewrites their order or newline bytes.

The native companions build through the ordinary LIR-to-C
CLI path and execute against their original, complete VM output oracles.
Provider and explicit input identities, private workspace/output ownership,
C11/W1-W4 validation, cancellation and owned-child cleanup remain required.
This ordinary host-toolchain boundary is not a hermetic Windows loader
namespace proof or a native sandbox. The old replay receipt is retired
with its consumers; it is not replaced by a fabricated run count.

The base64 VM entry now passes its original `import base64; print(1)` oracle.
This checks module import, not the complete encoding/decoding property cases.
The crypto gap location follows the unchanged `HEX_DIGITS.slice` expression
after Builder removal; encoding advances past admitted `bytes()` to the
existing unsupported `runes()` contract. Both remain exact feature gaps,
with unchanged algorithms, outputs, exit codes and classification rules.

Separate fresh Windows observation on 2026-10-21 at `6856eb80a`: the existing
legacy `xray build` path built and ran hello, control_flow, and the time import
probe with matching output. This differs from the historical native failure
record. It is not evidence that the new direct-C path has been implemented.

The summary counts actual `pass` results, not accepted known failures. The
following is the historical 2026-10-21 observation; current counts come from
`results.json` and the project status:

```text
smoke: demos 3/23 stdlib 2/29 readme 0/6 native 5/5
smoke gate: pass=10 gap=53 fail=0 not_run=0
```

Each invocation writes a current `results.json` and a fresh log directory under
`--output`. A manifest failure replaces the previous summary with a failed
report, so stale evidence cannot be mistaken for the latest run. Build stdout
is separate from program stdout. The shared process runner kills timed-out
process trees; no failed case is retried into a pass.

## Gate purpose and cost

This L1 gate detects broken official examples and imports, output regressions,
unclassified failures, and forgotten promotions. It closes the missing product
coverage that allowed only 2 of 22 demos and 1 of 29 public modules to work while
internal tests passed. The fresh Windows Release CTest run measured 3.90 seconds
for `smoke` and 0.54 seconds for `smoke_runner` (4.44 seconds combined). Total
wall time was 102.89 seconds, including collection of the full test registry.
The gate is sequential (`PROCESSORS 1`) and tagged `smoke;fast`.
Each executed command has a 30-second timeout and CTest caps the gate at 300
seconds. This is a functional cost observation, not a performance benchmark.

`smoke_runner` tests inventory coverage, positive and negative verdicts,
timeouts/crashes, the pending-path boundary, and native output separation.
The required manual regression exercise uses a temporary copy of the manifest:
replace hello's stdout oracle (and its native companion's) with `one.txt`; the
real gate must return 1 with `FAIL demos/01-basics/hello.xr`. Do not modify the
official example or commit the intentionally incorrect manifest.
