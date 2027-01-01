# Scripts

Every script states its purpose, its arguments and its exit status in its own
docstring (`--help` for most of them). This page only says which one to reach for.
All need Python 3.11 or later and run from the repository root.

## Every day

| Script | Use |
|---|---|
| `t.py` | Every test, or a selection with the options of CTest |
| `affected_tests.py` | The tests that a change can affect, with the reasons; `t.py affected` runs them |
| `check_commit_messages.py` | The commit messages of a revision range |
| `compare_checked_code.py` | Whether two builds of the compiler make the same checked code of one tree |

## Rules of the tree, run as tests

| Script | Rule |
|---|---|
| `check_architecture.py` | Include directions, platform macros, allocation, file size, comment text |
| `check_borrowed_pointers.py` | Names borrowed from the syntax tree, element addresses kept across growth |
| `check_builtin_symbol_registry.py` | The table of built-in names in the specification, one program per name |
| `check_example_programs.py` | The programs a reader sees are the programs the tests run |
| `check_lir_counters.py` | Counts of the lowering sources that may only shrink |
| `check_narrowing_rules.py`, `check_spec_examples.py` | The specification agrees with the compiler |
| `check_quarantine.py` | `tests/quarantine.txt` agrees with a complete run |
| `check_subprocess_text_boundaries.py` | Scripts say whether a child process gives bytes or text |
| `check_test_modules.py` | Helper modules of the tests that nothing imports |
| `check_unicode_generated.py` | Generated Unicode tables |

## Generators

`gen_*.py`, `generate_*.py` and `embed_*.py` write files that are checked in or
built. Change the source and run the generator; never edit its output.

## Long runs

| Script | Run |
|---|---|
| `sanitize.py` | The tests in an instrumented tree: `address`, `leak` or `thread`. `lsan.supp` lists the accepted leaks and may only shrink |
| `perf_family_benchmark.py`, `run_scalar_performance.py`, `array_access_benchmark.py`, `new_path_baseline.py`, `perf_vm_layout_probe.py`, `diagnostics/` | Measurements; they need a quiet machine |

## Release

`build_openssl.py`, `check_package_tls.py`, `check_package.py`, `verify_payload_manifest.py`,
`verify_release_identity.py` and `generate_release_evidence.py` are steps of the
release workflow. `bump-version.sh` changes the version before a release;
`package.sh` packs a local build.
