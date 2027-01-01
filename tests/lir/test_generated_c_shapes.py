"""Check the C that the compiler writes for Array, Map and String programs.

What the programs print is the business of run_programs.py. Here is what their
output cannot show: which owners a function moves, which checks of an index stay in
a loop, and which runtime calls the generated code no longer needs.
"""

from __future__ import annotations

import argparse
import os
import re
import sys
from concurrent.futures import ThreadPoolExecutor
from pathlib import Path

sys.path.insert(0, str(Path(__file__).resolve().parents[1] / "lib"))
from xraytest import proc
from xraytest.artifacts import attempt_folder, run_attempt

FIXTURES = Path("tests/fixtures/lir_cli/array_lower")
PROGRAMS = ("array_local_branches", "array_local_return", "array_local_update", "array_move_lengths",
            "array_move_parameter", "array_repeated_affine_fallback", "array_stationary_edges",
            "byte_repeat_field", "callable_string_binding", "class_local_ref_yield", "class_state_ref",
            "class_state_ref_caller_yield", "collection_local_return", "element_update",
            "element_update_carried", "held_bounds", "held_entry_unshare", "map_display", "map_edit_lifetime",
            "map_local_forwarding", "map_local_read", "map_stationary_reads", "module_compact_arrays",
            "panic_array_move_parameter_bounds", "panic_array_repeated_affine_bounds",
            "panic_byte_repeat_field_range", "panic_class_state_ref_bounds", "panic_map_stationary_cleanup",
            "panic_region_get", "panic_region_set", "plain_bounds", "push_capacity", "region_one",
            "region_scalar_phi", "region_set", "region_two", "region_zero", "string_append_assignment",
            "string_append_carried_literal", "string_append_grouping", "string_append_invariant",
            "string_append_loop", "string_append_values")


NAMED = Path("tests/fixtures/named_arguments")


def without_places(text: str) -> str:
    """The C without its table of source places, which holds paths, offsets and columns."""
    return re.sub(r'^ *\{ "[^"]*", \d+, UINT32_C\(.*\},?\n', "", text, flags=re.MULTILINE)


def source_places(text: str) -> None:
    """Instructions of one source place share its row."""
    table = text.partition("static const XrtSourceLocation xrl_locations[] = {\n")[2].partition("};")[0]
    rows = table.splitlines()
    assert len(set(rows)) == len(rows), "a source place is there twice"
    assert not rows or f"{{ xrl_locations, UINT32_C({len(rows)}), " in text, "the program names another number of rows"


def local_retirement(body):
    # A fatal instruction cannot jump to cleanup. Every owner must
    # still be moved or dropped along the ordinary control flow.
    assert "xrl_pending" not in body
    owners = re.findall(r"XrtManagedHeader \*(xrl_owner\d+) = NULL;", body)
    moves = re.findall(r"xrt_managed_home_take\(&(xrl_owner\d+)\)", body)
    clears = re.findall(r"xrt_managed_home_clear\(&(xrl_owner\d+)\)", body)
    assert owners and set(moves + clears) == set(owners)
    return owners, moves, clears


def check(name: str, text: str) -> None:
    if name == "callable_string_binding":
        # Every call names the capturing function and returns its String directly.
        target, = re.findall(r"static XrtManagedHeader \* (xrl_f\d+)\(XrtPlace p0\);", text)
        assert len(re.findall(r"xrt_managed_home_store\([^\n]*, " + target + r"\(v\d+\)\);", text)) == 3
        assert "XrlEnv" not in text and "xrt_native_environment" not in text
    if name in ("array_move_parameter", "panic_array_move_parameter_bounds"):
        transfers = 2 if name == "array_move_parameter" else 1
        # Each moved Array leaves its caller home once and enters the callee as an argument.
        moved = re.findall(r"XrtManagedHeader \*(xrl_moved\d+) = xrt_managed_home_take\(", text)
        assert len(moved) == transfers, name
        assert all(re.search(r"xrl_f\d+(?:_s)?\([^;]*\b" + owner + r"\b", text) for owner in moved), name
    if name == "array_local_branches":
        bodies = re.findall(r"^static int64_t xrl_f\d+(?:_s)?\([^\n]*\bp0[^\n]*\) \{\n(.*?)^}",
                            text, re.MULTILINE | re.DOTALL)
        assert len(bodies) == 2
        for body in bodies:
            assert not any(token in body for token in ("xrl_frame", "xrl_payload", "xrl_root", "xrl_edge_"))
            owners, moves, clears = local_retirement(body)
            if "xrl_old" in body:
                assert len(clears) == len(set(clears)) == 3 and set(moves).isdisjoint(clears)
            else:
                assert not moves and len(owners) == 2 and sorted(clears) == sorted(owners * 2)
        selected, = (body for body in bodies if "xrl_old" in body)
        # A multi-owner edge snapshots both sources before the first publication.
        assert re.search(r"(?:XrtManagedHeader \* v\d+ = xrt_managed_home_take\(&xrl_owner\d+\);\s+){2}"
                         r"XrtManagedHeader \*xrl_old0 = xrl_owner\d+;", selected)
        count, = (body for body in bodies if "xrt_managed_home_take(&p0)" in body)
        assert "xrt_fatal_index(" in count and "xrl_hn" in count
    if name == "collection_local_return":
        # Exact direct returns of a String, a Map and a Set. Their caller
        # keeps all three alive while computing the sum of the lengths.
        functions = re.findall(r"^static (?:XrtManagedHeader \*|XrlValue_\d+) (xrl_f\d+)\([^\n]*\) \{\n(.*?)^}",
                               text, re.MULTILINE | re.DOTALL)
        assert len(functions) == 3 and "XrlLanding_" not in text
        caller, = re.findall(r"^static int64_t xrl_f\d+\(XrlValue_\d+ p0, int64_t p1\) \{\n(.*?)^}",
                             text, re.MULTILINE | re.DOTALL)
        assert all(not any(token in body for token in ("xrl_frame", "xrl_payload", "xrl_root"))
                   for body in [caller] + [body for _, body in functions])
        for fn, body in functions:
            assert re.search(r"xrl_returned = xrt_managed_home_take\(&xrl_owner\d+\);", body)
            assert body.count("return xrl_returned;") == 1 and "return NULL;" not in body
            owners, moves, clears = local_retirement(body)
            assert len(moves) == 1 and sorted(moves + clears) == sorted(owners)
            assert re.search(r"xrt_managed_home_store\(&xrl_owner\d+, " + fn + r"\(", caller)
        owners, moves, clears = local_retirement(caller)
        assert len(owners) == 3 and not moves and clears == owners
    if name == "array_local_return":
        # Both callers consume one returned owner. The saved array
        # must remain live while the other caller builds its own result.
        (fn, body), = re.findall(r"^static XrtManagedHeader \* (xrl_f\d+)\(int64_t p0\) \{\n(.*?)^}",
                                 text, re.MULTILINE | re.DOTALL)
        assert not re.search(r"xrl_f\d+_s\b|XrlLanding_|xrl_return_", text)
        assert not any(token in body for token in ("xrl_frame", "xrl_root", "xrl_payload"))
        assert re.search(r"xrl_returned = xrt_managed_home_take\(&xrl_owner\d+\);", body)
        assert body.count("return xrl_returned;") == 1
        assert len(re.findall(r"xrt_managed_home_store\(&xrl_owner\d+, " + fn + r"\(", text)) == 2
        caller, = re.findall(r"^static void xrl_f\d+\(int64_t p0\) \{\n(.*?)^}", text,
                             re.MULTILINE | re.DOTALL)
        saved, = re.findall(r"xrt_managed_home_store\(&(xrl_owner\d+), " + fn + r"\(", caller)
        call, = re.finditer(r" = xrl_f\d+\(p0\);", caller)
        assert caller.index(fn + "(") < call.start() < caller.index("xrt_managed_home_clear(&" + saved + ")")
        assert re.search(r"xrl_he\d+\[\(size_t\)v\d+\]", caller[call.end():])
    if name == "array_local_update":
        body, = re.findall(r"^static int64_t xrl_f\d+(?:_s)?\([^\n]*\bp0,[^\n]*\bp1\) \{\n(.*?)^}",
                           text, re.MULTILINE | re.DOTALL)
        assert re.findall(r"xrt_managed_home_take\(&p(\d+)\)", body) == ["0", "1"]
        assert not any(token in body for token in ("xrl_frame", "xrl_payload", "xrl_root", "(XrtPlace)"))
        assert re.findall(r"xrt_native_array_held_update_owner\(&xrl_owner\d+, [^\n]+?XRT_ARRAY_UPDATE_(\w+)",
                          body) == ["SET", "PUSH"]
        owners, moves, clears = local_retirement(body)
        assert len(owners) == 2 and not moves and clears == owners
    if name == "array_move_lengths":
        bodies = re.findall(r"^static int64_t xrl_f\d+(?:_s)?\([^\n]*\bp0,[^\n]*\bp1\) \{\n(.*?)^}", text,
                            re.MULTILINE | re.DOTALL)
        assert len(bodies) == 2
        for body in bodies:
            assert re.findall(r"xrt_managed_home_take\(&p(\d+)\)", body) == ["0", "1"]
        read, = (body for body in bodies if "xrl_owner" in body)
        assert not any(token in read for token in ("xrl_frame", "xrl_payload", "xrl_root", "xrl_pending"))
        assert sorted(re.findall(r"xrt_managed_home_clear\(&xrl_owner(\d+)\)", read)) == ["0", "1"]
        change, = (body for body in bodies if "xrt_native_array_held_update_owner(" in body)
        assert "xrl_pending" not in change and change.count("if (!xrl_frame)") == 1
        entered, = re.finditer(r"xrl_enter_(?:payload|locations)\(", change)
        assert entered.start() < change.index("xrt_managed_home_take(&p0)")
        assert "xrt_managed_drop(p" not in change and "xrt_managed_home_clear(&p" not in change
        assert change.count("xrt_managed_frame_leave(") == 1
        assert change.index("xrt_managed_home_take(&p1)") < change.index("xrt_managed_frame_leave(")
        assert "xrt_fatal_index(" in change and "xrt_fatal_managed(" in change
    if name == "class_local_ref_yield":
        assert "xrt_managed_frame_park(" in text and "xrt_managed_frame_resume(" in text
        assert "xrt_managed_frame_discard(&frame->owned)" in text
        # The callback gets the address of the object's place in this frame.
        assert re.search(r"->s\d+\(\w+\.environment, \(\(void \*\)\(\(unsigned char \*\)xrl_payload \+ \d+\)\)\)", text)
        frames = re.findall(r"typedef struct \{ uint32_t pc;([^{}]*)\} XrlTaskFrame\d+;", text)
        assert frames and all("XrtPlace" not in fields for fields in frames)
    if name in ("class_state_ref", "class_state_ref_caller_yield", "panic_class_state_ref_bounds"):
        # The callee gets the address of the object's place in the module.
        assert re.search(r"\bvoid \* p\d+\b", text), name
        assert "XrtPlace p" not in text and "xrl_array_binding" not in text, name
    if name == "module_compact_arrays":
        assert ".external=&xrl_array_binding" in text
        for kind in ("BOOL", "RUNE"):
            for operation in ("SET", "PUSH"):
                assert re.search(r"xrt_native_array_update_place\(\w+, XRT_BACKING_ARRAY_" + kind +
                                 r", [^\n]*XRT_ARRAY_UPDATE_" + operation, text), (kind, operation)
    if name in ("byte_repeat_field", "panic_byte_repeat_field_range"):
        assert "XRT_ARRAY_UPDATE_REPEAT_BYTES" in text
    if name.startswith(("push_capacity", "array_stationary_edges", "region_", "panic_region_",
                        "array_repeated_affine", "panic_array_repeated_affine", "element_update")):
        # Local i64 Arrays are held: element access goes through C locals,
        # with no region window, capacity window, pointwise local update
        # or composed kernel beside it.
        assert "xrl_he" in text, name
        for retired in ("xrl_ar_spec_", "xrl_ap_spec_", "xrt_array_i64_try_update_local(",
                        "xrt_native_array_push_local_i64(", "xrt_array_i64_region_repeat_affine(",
                        "XRT_ARRAY_I64_REGION_RECONSTRUCT(", "xrt_array_i64_pair_store("):
            assert retired not in text, (name, retired)
    if name == "held_bounds":
        # forward and shared check no index; growing checks only the read
        # after its loop; unproven checks its six other accesses.
        checks = [body.count("xrt_fatal_index(") for body in re.findall(
            r"^static [^\n]* xrl_f\d+(?:_s)?\([^\n]*\) \{\n(.*?)^}", text, re.MULTILINE | re.DOTALL)
            if "xrl_he" in body]
        assert sorted(checks) == [0, 0, 1, 6], checks
        # Every held chain here stays in one owner home, so its views share
        # one set of locals and no edge copies a view.
        assert "xrl_te" not in text
    if name == "plain_bounds":
        # scan, indexed and reread read their Array parameter with no
        # check, scan and reread with a call between its length and a
        # read; unproven keeps the check on both of its reads.
        checks = [body.count("xrt_native_array_get(") for body in re.findall(
            r"^(?:static|XRL_STEP_BODY) [^\n]* xrl_\w+\([^\n]*\) \{\n(.*?)^}", text,
            re.MULTILINE | re.DOTALL) if "const XrtArrayBacking *array" in body]
        assert sorted(checks) == [0, 0, 0, 2], checks
        # Each loop's test, a length read and a comparison, is repeated
        # at its back edge, so the loop tests at its bottom instead of
        # jumping back to a test at its top.
        tests = [re.findall(r"^    if \((v\d+ <=? v\d+)\) \{$", body, re.MULTILINE) for body in re.findall(
            r"^static [^\n]* xrl_f\d+\([^\n]*\) \{\n(.*?)^}", text, re.MULTILINE | re.DOTALL)]
        loops = [test for found in tests for test in found]
        assert len(loops) == 10 and all(found.count(test) == 2 for found in tests for test in found), tests
    if name == "held_entry_unshare":
        # Per function: entry checks, writes that keep a runtime update,
        # and the branches the entry check evaluates. The loops that write
        # on every iteration, the zero-trip one included, make the owner
        # unshared on entry and store without a test; the conditional
        # write and the loop with a break keep the test at their write.
        # The two-level nest decides its check on entry to the outer loop
        # and the three-level nest on entry to the outermost, while the
        # bound that grows with the outer loop keeps it on the inner loop.
        def entry_branches(body):
            checks = [path for path in re.findall(r"^xrl_cold\d+: ;\n(.*?)^    goto ", body, re.MULTILINE | re.DOTALL)
                      if "XRT_ARRAY_UPDATE_UNSHARE" in path]
            return max((len(re.findall(r"^    if \((?!!xrl_hu)[^\n]*\) \{$", path, re.MULTILINE)) for path in checks),
                       default=0)
        held_bodies = [body for body in re.findall(r"^static [^\n]* xrl_f\d+(?:_s)?\([^\n]*\) \{\n(.*?)^}", text,
                                                  re.MULTILINE | re.DOTALL) if "xrl_he" in body]
        shapes = sorted((body.count("XRT_ARRAY_UPDATE_UNSHARE"), body.count("XRT_ARRAY_UPDATE_SET"), entry_branches(body))
                        for body in held_bodies)
        assert shapes == [(0, 1, 0), (0, 1, 0), (1, 0, 1), (1, 0, 1), (1, 0, 1), (1, 0, 2), (1, 0, 3)], shapes
        # The shapes C compilers need to interchange a nest: each check
        # rejoins its entering edge, which then starts the counter of the
        # entered loop from the literal itself; that loop's latch adds to
        # the counter directly, as no edge copies it on the way; and every
        # branch tests its comparison rather than a stored bool.
        for body in held_bodies:
            assert not re.search(r"^    if \(!?v\d+\) \{$", body, re.MULTILINE), body
            if "XRT_ARRAY_UPDATE_UNSHARE" not in body:
                continue
            rejoin = re.search(r"^xrl_warm(\d+): ;\n    v(\d+) = \(int64_t\)UINT64_C\(0\);\n        goto bb\d+;$",
                               body, re.MULTILINE)
            assert rejoin, body
            check = re.search(r"^xrl_cold" + rejoin.group(1) + r": ;\n(.*?)^    goto xrl_warm" + rejoin.group(1) + ";$",
                              body, re.MULTILINE | re.DOTALL)
            assert check and "XRT_ARRAY_UPDATE_UNSHARE" in check.group(1), body
            assert "(uint64_t)v" + rejoin.group(2) + " + " in body, body
        # No runtime path sits inside a loop's hot path: each is reached
        # by a jump to the code after the function's blocks.
        for body in re.findall(r"^static [^\n]* xrl_f\d+(?:_s)?\([^\n]*\) \{\n(.*?)^}", text,
                               re.MULTILINE | re.DOTALL):
            hot = body.split("\nxrl_cold", 1)[0]
            assert "xrt_native_array_held_update_owner(" not in hot, hot
    # The held receiver is already a unique owner field. Only an
    # actual dynamic binding still goes through the Place write guard.
    if name.startswith("string_append_"):
        assert "xrt_native_string_append_window(" not in text, name
        held, dynamic = {
            "string_append_assignment": (4, 0), "string_append_grouping": (6, 0),
            "string_append_invariant": (12, 0), "string_append_carried_literal": (7, 0),
            "string_append_loop": (3, 0), "string_append_values": (6, 1),
        }[name]
        assert text.count("xrt_native_string_append_place(") == dynamic
        if dynamic:
            assert text.count("xrt_native_string_append_place((XrtPlace){.external=") == dynamic
        if name in ("string_append_carried_literal", "string_append_grouping",
                    "string_append_invariant", "string_append_loop"):
            assert "xrl_frame" not in text and "xrl_payload" not in text
            assert text.count("XrtManagedHeader **xrl_left = &xrl_owner") == held
        assert text.count("xrt_native_string_append_owned(") == held
        assert text.count("xrt_managed_home_store(xrl_left, xrt_native_string_append_owned(") == held
        for body in re.findall(r"^static [^\n]* xrl_f\d+(?:_s)?\([^\n]*\) \{\n(.*?)^}", text,
                               re.MULTILINE | re.DOTALL):
            assert "xrt_native_string_append_owned(" not in body.split("\nxrl_cold", 1)[0]
    if name == "string_append_assignment":
        assert text.count("xrt_native_string_concat_create(") == 1
    if name == "string_append_grouping":
        assert "xrt_native_string_concat_create(" not in text
    if name == "string_append_carried_literal":
        # The two-byte literals passed to the calls expanded into main's
        # loop append their constant bytes. A suffix that is a parameter,
        # chosen between literals or computed is read once per entry into
        # the loop of grow, either and joined; main's calls outside its
        # loop stay calls.
        literals = dict(re.findall(r"static const unsigned char xrl_literal(\d+)\[\] = \{([^}]*)\};",
                                   text))
        constant = re.findall(r"memcpy\(xrl_he\d+ \+ xrl_hn\d+, xrl_literal(\d+), 2\);", text)
        assert sorted(literals[ordinal] for ordinal in constant) == ["0x61,0x62,0", "0x61,0x62,0", "0xcf,0x80,0"]
        assert text.count("xrt_string_bytes_put(") == 3
    if name in ("map_local_forwarding", "panic_map_stationary_cleanup", "map_edit_lifetime"):
        assert "xrt_managed_frame_try_forward(" not in text
        assert "xrt_place_copy_replace(" in text
        # The stationary Map keeps one home: no edge moves or copies an owner.
        assert not re.search(r"xrl_(?:move|copy)_\d+ = ", text)
        updates = re.findall(r"xrt_native_map_update_place\(\(XrtPlace\)\{\.frame=xrl_frame, \.slot=(\d+),",
                             text)
        assert len(updates) == (2 if name == "map_edit_lifetime" else 1) and len(set(updates)) == 1
    if name == "map_stationary_reads":
        readers = [body for body in re.findall(
            r"^static int64_t xrl_f\d+(?:_s)?\([^\n]*\) \{\n(.*?)^}", text, re.MULTILINE | re.DOTALL
        ) if "xrt_map_lookup_i64(" in body]
        # The selection between simultaneously live Maps still moves.
        # All other readers stay in the same local across the backedge.
        assert len(readers) == 4 and "xrl_edge_" not in text
        assert sum("xrt_managed_home_take(&xrl_owner" in body for body in readers) == 1
        for body in readers:
            assert "xrl_frame" not in body and "xrl_payload" not in body
            assert body.count("xrt_map_lookup_i64(") == 1
            assert body.index("431, UINT32_C(") < body.index("xrl_mm0 = true;")
    if name == "map_display":
        assert "xrt_managed_home_store(&xrl_owner0, xrt_native_map_project(p0, XRT_MAP_DISPLAY," in text
        assert "xrl_returned = xrt_managed_home_take(&xrl_owner0);" in text
    if name == "map_local_read":
        bodies = re.findall(r"^static [^\n]* xrl_f\d+(?:_s)?\([^\n]*\) \{\n(.*?)^}", text,
                            re.MULTILINE | re.DOTALL)
        readers = [body for body in bodies if "xrt_native_hash_index(" in body]
        scalar, = [body for body in readers if "xrt_map_lookup_i64(" not in body]
        indexed, = [body for body in readers if "xrt_map_lookup_i64(" in body]
        # A Map of another value kind is read through its row and names
        # the read that a missing key stops.
        assert len(re.findall(r"xrt_native_hash_index\(xrl_owner\d+, [^\n]*, UINT32_C\(\d+\)\);", scalar)) == 2
        found = [re.search(r"^    (\w+) " + value + ";$", scalar, re.MULTILINE).group(1)
                 for value in re.findall(r"memcpy\(&(v\d+), xrl_found,", scalar)]
        assert found == ["_Bool", "double"], found
        assert indexed.count("xrt_native_hash_index(") == 1
        assert indexed.count("xrt_map_lookup_i64(") == 2 and "431, UINT32_C(" in indexed
        assert re.findall(r"xrt_native_map_project\(xrl_owner\d+, XRT_MAP_(\w+),", indexed) == ["KEYS", "VALUES"]
        for body in (scalar, indexed):
            assert not any(token in body for token in ("xrl_frame", "xrl_payload", "xrl_root"))
            owners, moves, clears = local_retirement(body)
            assert not moves and len(clears) == len(owners) + (body == scalar)


def nested_errors(depth: int, points: int) -> str:
    """DEPTH nested owners, with POINTS calls that may throw below each of them."""
    lines = ["enum Failure { Zero }", "fn divisor(n: i64) throws(Failure) -> i64 {",
             "if (n == 0) { throw Failure.Zero }", "return n", "}",
             "fn nested(n: i64) throws(Failure) -> i64 {", "var sum = 0"]
    for level in range(depth):
        lines += [f"if (n > {level}) {{", f'const owner{level} = "layer{level}=${{n}}"']
        lines += [f"sum += 1000 / divisor(n - {level * points + point + 1})" for point in range(points)]
    for level in reversed(range(depth)):
        lines += [f"sum += len(owner{level})", "}"]
    return "\n".join([*lines, "return sum", "}", "print(try! nested(257))"]) + "\n"


def main() -> int:
    parser = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    parser.add_argument("--binary", type=Path, required=True)
    parser.add_argument("--root", type=Path, required=True)
    parser.add_argument("--output", type=Path, required=True)
    args = parser.parse_args()
    root, binary = args.root.resolve(), args.binary.resolve()
    args.output.mkdir(parents=True, exist_ok=True)
    work = attempt_folder("c-shapes-", args.output.resolve())
    environment = dict(os.environ, XRAY_STDLIB_PATH=str(root / "stdlib"), NO_COLOR="1")

    def emit(source: Path) -> str:
        generated = work / f"{source.stem}.c"
        proc.run([binary, "build", "-c", source, "-o", generated], cwd=work, env=environment, timeout=30, check=True)
        return generated.read_text(encoding="utf-8")

    def examine(name: str) -> str:
        generated = work / f"{name}.c"
        try:
            text = emit(root / FIXTURES / f"{name}.xr")
            source_places(text)
            check(name, text)
        except (AssertionError, ValueError) as error:
            line = error.__traceback__.tb_next.tb_lineno
            return f"{name}: {type(error).__name__} at line {line}: {error}; see {generated}"
        return ""

    def same_call(named: Path) -> str:
        """An argument that is given by name costs nothing: both spellings give the same C."""
        positional = named.with_name(named.name.replace("_named", "_positional"))
        same = without_places(emit(named)) == without_places(emit(positional))
        return "" if same else f"{named.stem} and {positional.stem} differ; see {work}"

    def shared_cleanup(depth: int) -> str:
        """Every error exit of one depth leaves through the same release of the owners."""
        clears = set()
        for points in (1, 4, 16):
            source = work / f"nested_errors_{depth}_{points}.xr"
            source.write_text(nested_errors(depth, points), encoding="utf-8")
            text = emit(source)
            assert text.count(" / ") == depth * points, source
            clears.add(text.count("xrt_managed_home_clear("))
        return "" if clears == {4 * depth} else f"depth {depth} has {sorted(clears)} releases; see {work}"

    pairs = sorted((root / NAMED).glob("*_named.xr"))
    assert pairs
    with ThreadPoolExecutor(4) as pool:
        failures = [text for text in [*pool.map(examine, PROGRAMS), *pool.map(same_call, pairs),
                                   *pool.map(shared_cleanup, (1, 4, 8))] if text]
    print("\n".join(failures) or f"{len(PROGRAMS)} programs and {len(pairs)} pairs have the expected C",
          file=sys.stderr if failures else sys.stdout)
    return 1 if failures else 0


if __name__ == "__main__":
    raise SystemExit(run_attempt(main))
