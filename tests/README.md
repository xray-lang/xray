# Tests

`python3 scripts/t.py` builds everything and runs every test; `CONTRIBUTING.md` says how its
result is judged. `python3 scripts/t.py affected` runs what a change can affect.

## Where a new test goes

| What it shows | Where it goes |
|---|---|
| What a program does: output, exit status, messages | A case of a program catalogue |
| That the checker refuses a program, with these words at this place | `compile_errors/<area>/<name>.xr` and `.xr.expected` |
| Many small facts of one library module or language rule | `test_*` functions in `regression/`, run by `xray test` |
| Something no program can show: a structure inside the compiler or the runtime, a failed allocation, a data race | A C test in `unit/`, `lir/`, `vm/` or `native_runtime/` |
| A command, a network peer, a signal, a file system that fails | `cli/`, `peers/`, `host/` |
| The shape of the generated C | `lir/test_generated_c_shapes.py` |

Prefer the first row that fits. A script of its own needs a reason that the rows above do not
cover, since each one starts its own processes and has its own limits.

## Program catalogues

Every folder below `diff/cases`, `fixtures` and `../demos` with a `cases.json` is a catalogue: one
program for each case, and the exact result it must have.

```json
{
  "closures": {"stdout": "3\n"},
  "missing_file": {"exit": 1, "stderr": "{source}:4:9: panic: no such file\n"},
  "not_built_yet": {"lowering_error": "…the words of the compiler…"}
}
```

- Both backends must do exactly this: the VM through `xray run`, and native code. Nobody
  compares the two with each other, so a defect that both share still shows.
- A new folder or program needs no line anywhere else. A file named `_name.xr` is a module of
  other programs.
- A program that the language allows and the compiler refuses keeps its case with the refusal as
  the stated result. The case fails when the compiler learns to accept it, and then states the
  real result.
- Do not order tasks with `sleep`; let them wait for each other. A program of a folder that runs
  under many schedules must be right for each of them.
- Take the smallest input that shows the defect. A sanitizer build runs it many times slower.

`programs/run_programs.py` documents every key. To run some of them:

```sh
python3 tests/programs/run_programs.py --binary build/xray --output build/programs --case diff/basic
```

It builds up to 32 programs into one native executable, which is why a case costs
milliseconds and a script of its own costs a second.

Output that Windows words in another way goes into `stdout_windows_utf8` beside
`stdout_posix_utf8`. A path behind `{folder}` gets the separators of the host.

## C tests

One line in the `CMakeLists.txt` of the folder builds the program and runs it:

```cmake
xray_c_test(test_hashmap base/test_hashmap.c LINK xray_compile_resources LABELS "runtime")
```

`registrations.cmake` lists the other keys. Every such test compiles without a warning on
each compiler. Do not add a `CMakeLists.txt` for a single program.

A sweep that refuses each allocation in turn goes through `unit/fault_points.h`. It takes a
sample of the points, and each of them with `XRAY_EVERY_ALLOCATION=1`, which the nightly run
sets. A count or a time that depends on the load of the machine is no result: state only what
holds for every schedule. A time limit only stops a test that hangs. It is a minute or more, so
that a busy machine never reaches it.

A server listens on port 0 and says which port it got. Only a program that cannot say so is told
a number, from `xraytest/ports.py`: a number that the system gave and took back may already
belong to another test. Copy an executable before the script starts a second thread, since Linux
does not start a file that a child of another thread holds open for writing.

## Known failures

`quarantine.txt` lists the registered tests that fail, and `compile_errors/known_failures.txt`
the refused programs that do not get the right message. Both only shrink. A program of a
catalogue is never listed there: it states what happens today.
