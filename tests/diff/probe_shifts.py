"""Compares ways to write a shift of a signed integer in the C that MSVC compiles."""

from __future__ import annotations

from pathlib import Path
import re
import subprocess
import sys
import tempfile

REPO = Path(__file__).resolve().parents[2]
sys.path[:0] = [str(REPO / "scripts"), str(REPO / "tests" / "diff")]

from random_program_gen import generate  # noqa: E402

xray, build = Path(sys.argv[1]).resolve(), Path(sys.argv[2]).resolve()
work = Path(tempfile.mkdtemp(prefix="xray-shift-"))
FLAGS = ["/nologo", "/std:c11", "/utf-8", "/fp:precise", "/w"]
WAYS = (["/Od"], ["/O1"], ["/O2"], ["/O2", "/d2SSAOptimizer-"])
NAMES = ['aot_portable_c11_fixed-array_msvc', 'aot_standalone_suite', 'backend_diff', 'language_surface_cli', 'lir_payloaded_enum_tuple', 'lir_value_ref_cleanup', 'lir_value_ref_owners', 'lir_vm_json_owned_capture', 'lir_vm_json_taken', 'nominal_struct_carriers', 'regression_corpus', 'smoke', 'stdlib_embedded_private_source', 'test_assertion_nullable_values', 'test_lir_catalog_json_class', 'test_lir_catalog_json_indexed_nested_array_field', 'test_lir_catalog_json_lexical_reader_authority', 'test_lir_catalog_json_lexical_scalar_map_array', 'test_lir_catalog_json_materialized_record_array', 'test_lir_catalog_json_materialized_scalar_map_array', 'test_lir_catalog_json_public', 'test_lir_catalog_json_public_write', 'test_lir_catalog_json_write', 'test_lir_cli_array_native', 'test_lir_cli_assertions', 'test_lir_cli_channel_blocking', 'test_lir_cli_channel_local', 'test_lir_cli_class_field_edits', 'test_lir_cli_class_method_calls', 'test_lir_cli_cluster_peers', 'test_lir_cli_cluster_protocol', 'test_lir_cli_host_directory', 'test_lir_cli_host_environment', 'test_lir_cli_invoke_borrowed_slice', 'test_lir_cli_invoke_try_assert', 'test_lir_cli_json_scalar', 'test_lir_cli_math_rounding', 'test_lir_cli_module_state', 'test_lir_cli_nullable_edits', 'test_lir_cli_ordered_record_map', 'test_lir_cli_rune_equality', 'test_lir_cli_scope_release', 'test_lir_cli_struct_align', 'test_lir_cli_sync_products', 'test_lir_cli_target_platform', 'test_lir_cli_task_await', 'test_lir_cli_task_scope', 'test_map_literal_semantics', 'test_named_arguments', 'test_nullable_struct_field', 'xir_exported_surface_cli', 'xir_typed_nullable_cli', 'xir_typed_numeric_literal_cli']


def say(text: str) -> None:
    print(text.encode("ascii", "backslashreplace").decode("ascii"), flush=True)


def execute(command: list, limit: float = 300) -> tuple[int | None, str]:
    try:
        done = subprocess.run([str(c) for c in command], timeout=limit, stdin=subprocess.DEVNULL, stdout=subprocess.PIPE,
                              stderr=subprocess.STDOUT, cwd=work)
    except subprocess.TimeoutExpired as late:
        return None, (late.stdout or b"").decode("utf-8", "replace")
    return done.returncode, done.stdout.decode("utf-8", "replace")


def shifts() -> None:
    source = REPO / "tests/diff/probe_shifts.c"
    right: list[str] = []
    for n, way in enumerate(WAYS):
        made = work / f"s{n}.exe"
        status, log = execute(["cl", *FLAGS, *way, source, f"/Fo{work}\\\\s{n}.obj", f"/Fe{made}"])
        if status:
            say(f"{way}: cl says {status}: {log[-600:]}")
            continue
        rows = execute([made])[1].splitlines()
        right = right or rows
        wrong = [f"{row}  (instead of {good.rsplit(':', 1)[1]})" for row, good in zip(rows, right) if row != good]
        say(f"{' '.join(way)}: {len(rows)} rows, {len(wrong)} differ")
        for row in wrong:
            say("    " + row)


def program(name: str, text: str) -> None:
    source = work / f"{re.sub('[^a-z0-9]', '-', name)}.xr"
    source.write_text(text, encoding="utf-8")
    made = source.with_suffix(".exe")
    vm = execute([xray, "run", source])
    status, log = execute([xray, "build", source, "-o", made])
    native = execute([made]) if status == 0 else (status, log[-400:])
    say(f"program {name}: {'same' if vm == native else 'DIFFERENT'} vm {vm} native {native}")


LOOP = """fn main() {
    var v24 = 1
    var v99 = 0
    while (v99 < 6) {
        v99 += 1
        v24 += -9223372036854775808 * v99 >> 46
    }
    print("v24", v24)
}
main()
"""
shifts()
program("the whole", generate("1:297:0").xray() if hasattr(generate("1:297:0"), "xray") else LOOP)
program("loop", LOOP)
program("shifted", LOOP.replace("-9223372036854775808 * v99", "(v99 << 63)"))
program("other factor", LOOP.replace("-9223372036854775808", "-4611686018427387904"))
program("other amount", LOOP.replace(">> 46", ">> 3"))
program("printed", LOOP.replace("        v24 += -9223372036854775808 * v99 >> 46\n", "        print(-9223372036854775808 * v99, -9223372036854775808 * v99 >> 46)\n"))
for seed in (1, 2, 3, 4):
    status, log = execute([sys.executable, REPO / "tests/diff/fuzz_backend_diff.py", "--xray", xray, "--count", "300", "--seed", str(seed),
                           "--jobs", "8"], 420)
    say(f"--- seed {seed}: {status}")
    say(log[-5000:])
status, log = execute(["ctest", "--test-dir", build, "-R", "^(" + "|".join(re.escape(n) for n in NAMES) + ")$", "-j", "8",
                       "--output-on-failure"], 900)
say(f"--- former failures: {status}")
say(log[-9000:])
