# Repository agent gates

## Build and test rules

**Ninja is the only build generator, on every platform.** There is no Makefiles
or Visual Studio path, and no fallback to one — a missing `ninja` is an error
with an install hint, never a silent switch to another generator.

- Configure locally with `cmake --preset default` (Ninja + Release in `build/`).
  Release is deliberate: this is a compute-heavy compiler, so optimized test runs
  dominate the edit/build/test loop far more than the slightly longer compile.
- Ninja is single-config. A build tree has exactly one binary location —
  `build/xray` (`build/xray.exe` on Windows). Never add a `Release/` or `Debug/`
  subdirectory probe, and never pass `--config` to `cmake --build`/`cmake --install`.
- On Windows, Ninja needs `cl.exe` on PATH; CI does this with
  `ilammy/msvc-dev-cmd`. Every `cmake -B` in `.github/workflows/` passes `-G Ninja`.

**Debug info follows the build type.** `Release`/`MinSizeRel` compile without
`-g`; `RelWithDebInfo` is the "optimized with symbols" build. Do not add `-g`
back to Release — it slows compile and link, inflates `libxray_core.a` roughly
4x (which is what makes the per-test static link expensive), and lowers the
ccache hit rate. Debug a release-only crash by rebuilding with `RelWithDebInfo`.

**Diagnostics colour themselves only for a terminal.** `xr_diag_use_color()` in
`src/frontend/xdiag_fmt.h` gates on `isatty(stderr)` plus the `NO_COLOR`
convention. Piped or redirected output is therefore plain text, and test
harnesses must not strip ANSI escapes — if you find yourself adding a `sed`
to remove colour, the gate is what needs fixing.

**There is one test suite.** `python3 scripts/t.py` builds everything and runs
it, `python3 scripts/t.py affected` runs what a change can affect, and
`python3 scripts/sanitize.py address|leak|thread` runs it instrumented.
`tests/README.md` says where a new test goes. The usual place is a program in a
catalogue with its exact result, which both backends must produce; a script or
a C test of its own needs a reason. The suite is quick because one process
checks many programs and no test waits for a fixed time. Keep it so: a new test
that takes more than a few seconds needs a better design, and one that uses
several cores says so with `PROCESSORS`.

**When to run what** is settled in `xray-docs/rules/verification-policy.md`:
the affected tests before a commit, complete runs on the Windows and the Mac
machine before `main`, and Linux and the sanitizers in the cloud. A complete run
must match `tests/quarantine.txt`. A failed check stays a failure, and a check
that did not run is reported as not run. Never skip a test, loosen a limit or
change an expected result to get a pass.

**Compiler memory safety remains mandatory.** Strings and metadata crossing
AST, HIR, XIR, LIR, plan or generated-C boundaries must be copied into the
receiving owner or transferred explicitly. Never retain a dynamic-array
member pointer across an operation that can grow the array. Preserve the
allocation and owned-lifetime checks in the affected metadata/runtime tests.
External input receives complete validation; what the same process made is
verified again only in the `XR_XIR_PARANOID` build. The generated-C W1-W4
verifier remains enabled: never add a bypass, downgrade its failure, or send
malformed C to a compiler. Keep `.xr` language inputs and their exact results
when retiring an old C harness.

**Generated C is portable C11 first.** The AOT backend and its runtime headers
must compile with supported MSVC, Clang, GCC, and Zig C providers for the
selected target.

- Never emit GNU statement expressions (`({ ... })`) or another
  provider-specific language extension on an unconditional generated-C path.
- Express multi-statement value production with ordinary scoped statements or
  a typed runtime helper. Provider intrinsics are allowed only behind an owned,
  capability-gated runtime boundary with a portable implementation where the
  feature is part of the supported language surface.
- Automatic native compilation currently supports host MSVC and Clang on
  Windows, and host Clang and GCC on Unix. Cross-target and Zig automatic
  compilation are temporarily unavailable. On Windows, discovery prefers a
  ready MSVC, then Clang. A fallback records a failed capability probe.
- A generated-C portability change needs a regression gate that compiles real
  generated output with MSVC and rejects newly introduced GNU statement
  expressions; a synthetic SDK probe alone is insufficient evidence.

Document any platform-only LeakSanitizer suppression in `scripts/lsan.supp`; the suppression budget may shrink but may not grow without an explicit contract review.

## Coding and commit rules

The full coding standard lives in the sibling `xray-docs` repository, checked
out next to this repo in the umbrella directory (`../xray-docs` from the
primary checkout; from a worktree under `.claude/worktrees/`, resolve it via
the primary tree). Read the file that matches the work:

- `xray-docs/rules/c-coding-standards.md` — memory, visibility, assertion
  density, naming, size caps, the file-header template, and the comment rules.
- `xray-docs/rules/architecture.md` — the L0→L8 include DAG, `XR_OS_*`
  platform macros, native types via the prelude table, and the task-218/219
  ownership and RC contracts.
- `xray-docs/rules/dev-workflow.md` — build/test/debug entry points, the
  test machines, and the shared-worktree git rules
  (no `git stash`, `reset --hard`, or `checkout -- <file>` in a shared tree;
  commit with pathspecs).
- `xray-docs/rules/design-principles.md` and
  `xray-docs/rules/concurrency-ownership-surface.md` — the language's type and
  sharing model rationale. Accepted language definitions live in `spec/source`;
  older docs that still show `shared` declarations or `any` do not restore them.

The rules agents break most often:

- **All C comments and all commit messages are in English and self-contained.**
  Never reference a `.md` document path from a source comment or a commit
  message, and never use phase talk (`Phase A/B/C`, `Step 2`, `P0/P1`,
  `Round 2`, 本次重构) — docs move and phases expire, but code history must
  stand alone. State the fact and the reason; long-lived design intent belongs
  in the doc comment of the owning function or type.
- **Commits carry no AI attribution or process-specific trailers.** No
  `Co-Authored-By` trailer naming Claude or any other tool, no tool as author
  or committer, and no `CONTRACT-CHANGE:` trailer. Keep design rationale in
  the ordinary self-contained subject/body.
- **Allocate only through `xr_malloc`/`xr_free`**, check for NULL, and pass
  `xr_realloc` results through a temporary pointer. Non-`static` functions
  carry `XRAY_API`/`XR_FUNC`; preprocessor OS checks use `XR_OS_*`, never
  `_WIN32`/`__APPLE__`/`__linux__`.
- **Bugs are zero-tolerance.** Fix the root cause with a regression test now,
  or report immediately and record it in `xray-docs/known_bugs.md`. Never
  skip-and-continue, and never mask a bug with catch-and-ignore or a skipped
  test.

## Design decisions and verification

Accepted language rules are owned by the specification source organized under
`spec/source/README.md`, including the accepted target definitions migrated
from roadmap tasks. The sibling `xray-docs` repository owns proposals, rationale,
implementation plans and evidence. Update the normative definition, translations,
affected tests and task references together; implementation behavior never
automatically overrides an accepted rule. Ordinary tests enforce these rules;
there is no separate contract registry, digest anchor or contract gate. Never refresh a
runtime, schema, provider, ABI, or artifact fingerprint merely to silence a
failure.
