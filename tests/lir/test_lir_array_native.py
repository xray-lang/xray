"""Run the C that the Array fixtures of test_lir_array become."""

import argparse
import json
import re
import sys
from pathlib import Path

sys.path.insert(0, str(Path(__file__).resolve().parents[1] / "lib"))
from xraytest.artifacts import run_attempt
from xraytest.generated_c import PRINT, Image, add_arguments, build_images, execute, work_folder
from lir_array_forward_native_observer import array_forward_observer
from lir_header_edge_native_observer import header_edge_observer, header_edge_paranoid
from lir_slice_native_observer import slice_observer

RANGE = "[Uncaught Panic] E0422: numeric conversion is out of range\n"
UNINITIALIZED = "[Uncaught Panic] E0505: module value read before its initializer ran\n"
DUPLICATE = '[Uncaught Panic] E0434: duplicate key "x" in Map literal (entries at %s and %s)\n'

# The result of each fixture, or the panic that ends it.
ANSWERS = {
    "nullable-array-u8": 231, "nullable-array-i64": -91,
    "scalar-edge-swap": 2011, "scalar-edge-mixed": 2011, "scalar-edge-pod": 2018,
    "scalar-edge-swap-bound": 2011, "scalar-edge-mixed-bound": 2011,
    "slice-callback-direct-i64": 4, "slice-callback-direct-u8": 4,
    "slice-callback-indirect-i64": 4, "slice-callback-indirect-u8": 4,
    "slice-proof-branch-i64": 40, "slice-proof-branch-u8": 40,
    "slice-proof-live-i64": 43, "slice-proof-live-u8": 43,
    "slice-proof-bind-i64": 43, "slice-proof-bind-u8": 43,
    "slice-proof-loop-i64": 43, "slice-proof-loop-u8": 43,
    "slice-proof-held-i64": 43, "slice-proof-held-u8": 43,
    "slice-proof-call-before-i64": 43, "slice-proof-call-before-u8": 43,
    "slice-proof-call-after-i64": 43, "slice-proof-call-after-u8": 43,
    "string-bindings": 14, "string-ref-bindings": 2, "frame-scalar-cells": 73, "tuple-frame-capture": 42,
    "set-i64-local": 1, "set-i64-state": 1,
    "set-formal-cell": 6, "set-formal-ref": 6, "set-formal-state": 6,
    "set-header-copy": 3, "set-header-duplicate": 4, "set-block-cell-loop": 3,
    "slice-boundary-i64": 68, "slice-boundary-u8": 68,
    "slice-state-const-i64": 25, "slice-state-const-u8": 25,
    "slice-state-mutable-i64": 25, "slice-state-mutable-u8": 25,
    "slice-state-initializing-const-i64": 25, "slice-state-initializing-const-u8": 25,
    "slice-state-initializing-mutable-i64": 25, "slice-state-initializing-mutable-u8": 25,
    "slice-state-unready-const-i64": UNINITIALIZED, "slice-state-unready-const-u8": UNINITIALIZED,
    "slice-state-unready-mutable-i64": UNINITIALIZED, "slice-state-unready-mutable-u8": UNINITIALIZED,
    "map-formal-new": 1, "map-formal-closure": 1, "map-formal-write": 1, "map-formal-ref": 1,
    "map-formal-state": 1, "map-formal-construct": 1, "map-formal-initialize": 1,
    "map-literal-explicit": 42, "map-literal-spread": 42, "map-literal-spread-wins": 42, "map-literal-empty": 0,
    "map-literal-duplicate": DUPLICATE % ("map-é.xr:3:12", "map-é.xr:5:16"),
    "map-literal-unknown-duplicate": DUPLICATE % ("3:12", "5:16"),
    "callable-nonentry-frame": 42, "callable-loop-before-frame": 42, "callable-weaken": 42,
    "cell-i64-owned": 42, "cell-map-owned": 42,
    "i64": 1202, "string": 511, "u8": 264, "u64": 8, "large": 1500,
    "state-i64": 1202, "state-string": 511, "state-u8": 264, "state-u64": 8, "state-layout": 9,
    "state-uninitialized-read": UNINITIALIZED, "state-uninitialized-write": UNINITIALIZED,
    "state-uninitialized-ref-write": UNINITIALIZED,
    "return-i64": 13, "return-string": 7, "return-u8": 258, "return-u64": 2,
    "array-spills": 44850, "array-spills-string": 1500, "unsigned-spills-u8": 33586, "unsigned-spills-u64": -45150,
    "phi-i64": 1202, "phi-string": 511, "phi-u8": 262, "phi-u64": 6,
    "repeat-i64": 19, "repeat-string": 10, "repeat-empty-i64": 0, "repeat-empty-string": 0,
    "repeat-negative-i64": RANGE, "repeat-negative-string": RANGE,
}

STATE_LAYOUT = r"""
int main(int argc, char **argv) {
    (void)argc;
    (void)argv;
    const XrtModuleLayoutSpec *spec = &xrl_state_spec;
    const XrtValueImage *image = spec->values;
    if (!image || !image->types || !spec->slots || spec->slot_count != 1 || spec->module_count != 1)
        return 1;
    const XrtModuleSlotSpec *slot = &spec->slots[0];
    if (!slot->type || slot->type > image->type_count || slot->module || slot->offset ||
        slot->flags != XRT_MODULE_SLOT_MUTABLE || slot->size != sizeof(XrtManagedHeader *) ||
        slot->alignment != _Alignof(XrtManagedHeader *) || spec->payload_size != slot->size ||
        spec->payload_alignment != slot->alignment) return 1;
    const XrtValueImageType *type = &image->types[slot->type - 1];
    if (type->kind != XRT_VALUE_ARRAY_I64 || type->size != slot->size || type->alignment != slot->alignment ||
        type->owned_count != 1 || !image->owned_offsets || type->first_owned >= image->owned_count ||
        image->owned_offsets[type->first_owned] != 0) return 1;
    printf("%" PRId64 "\n", xray_lir_entry());
    return 0;
}
"""

# An Array that the entry returns: its first item, counted as a number, plus its length.
RETURNED = r"""
typedef struct Probe { XrtManagedHeader *array; int64_t value; } Probe;
static void probe(void *context) {
    Probe *p = context;
    XrtArrayItem item = {0};
    xrt_native_array_get(p->array, %s, 0, &item, 0);
    if (xrt_exec_current()->status != XRT_STATUS_OK) return;
    p->value = (int64_t)item.value.%s + (int64_t)((const XrtArrayBacking *)p->array)->length;
}
int main(int argc, char **argv) {
    (void)argc;
    (void)argv;
    Probe p = {xray_lir_entry(), 0};
    XrtSourceMap map = {NULL, 0, NULL, 0};
    xrt_run_standalone(&map, probe, &p, 0, NULL);
    printf("%%" PRId64 "\n", p.value);
    xrt_managed_drop(p.array);
    return 0;
}
"""


def client(name: str) -> str:
    if name == "state-layout":
        return STATE_LAYOUT
    if not name.startswith("return-"):
        return PRINT
    item = name.removeprefix("return-")
    return RETURNED % ("XRT_BACKING_ARRAY_" + item.upper(), "string->runes" if item == "string" else item)


def check_text(name: str, text: str) -> None:
    assert "({" not in text, name
    if name in ("i64", "u8", "u64", "phi-i64", "phi-u8", "phi-u64"):
        reads = re.findall(r"const size_t extent = array && array->length <= array->capacity && "
                           r"array->length <= INT64_MAX \? array->length : 0;\s+if "
                           r"\(\(uint64_t\)index < extent\) \{(.*?)\n    \} else \{", text, re.DOTALL)
        # The element base comes from the inline xrt_array_elements; nothing
        # else in an admitted read calls into the runtime.
        assert reads and all("xrt_array_elements(array)" in body and
                             "xrt_" not in body.replace("xrt_array_elements(", "") for body in reads), name
    if name in ("string", "phi-string"):
        assert "xrt_native_array_string_read_copy(" in text, name
    if name == "array-spills-string":
        assert text.count("xrt_native_array_string_read_copy(") == 300
        assert "XrtArrayItem item" not in text
    if name.startswith("map-literal-"):
        assert "xrt_native_map_literal_create(" in text
        assert "static const XrtMapLiteral xrl_map_literal_2" in text
        assert "xrl_map_literal_1" not in text
        assert not re.search(r"\b(?:XrtMap|XrtString)\b", text)
    if name == "large":
        assert ", 300}, UINT32_C(" in text and "(int64_t[]){" in text


def observe(image: Image, name: str) -> list:
    """The records of an observer. Its last live bytes and blocks are those of an empty owner."""
    result = image.run(name)
    assert result.returncode == 0 and not result.stderr, (name, result)
    rows = [json.loads(line) for line in result.stdout.splitlines()]
    assert rows and all((row["bytes"], row["blocks"]) == (row["controlBytes"], row["controlBlocks"])
                        for row in rows), (name, rows)
    return rows


def check_observers(image: Image, paranoid: bool) -> None:
    for name in ("slice-boundary-i64-owners", "slice-boundary-u8-owners"):
        assert [row["mode"] for row in observe(image, name)] == list(range(7)), name
        for mode in range(1, 7):
            status = 3 if mode <= 4 else 5
            image.expect(name, mode, status=1, stdout=f"checked {mode}\n".encode(), stderr=(
                f"XR_RUN_6002: value operation rejected (status {status}) at unknown source\n").encode())
    rows = observe(image, "header-edge")
    assert [row["mode"] for row in rows] == list(range(4 if paranoid else 3)), rows
    assert all(row["allocationDelta"] == 0 and row["publication"] == (row["mode"] == 1) for row in rows), rows
    fatal = (3, 4, 6)
    rows = observe(image, "array-forward")
    assert [(row["pair"], row["mode"]) for row in rows] == [(pair, mode) for pair in range(2) for mode in range(8)]
    assert all(row["attempts"] == 1 and row["fast"] == (row["mode"] in (0, 1)) and
               row["completed"] == (row["mode"] not in fatal) for row in rows), rows
    for pair in range(2):
        for mode in fatal:
            result = image.run("array-forward", pair, mode)
            # The observer prints the diagnostic that it expects.
            assert result.returncode == 1 and result.stderr == result.stdout, (pair, mode, result)
            assert result.stdout.startswith(b"XR_RUN_6002: value operation rejected (status 5) at "), result


def main() -> None:
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--driver", type=Path, required=True)
    add_arguments(parser)
    args = parser.parse_args()
    work = work_folder(args)
    written = execute([args.driver, work, *ANSWERS], work)
    assert written.returncode == 0, written
    texts = {name: (work / (name + ".c")).read_text(encoding="ascii") for name in ANSWERS}
    image, observers = Image(args, work, "programs"), Image(args, work, "observers", private=True)
    for name, text in texts.items():
        check_text(name, text)
        image.add(name, text, client(name))
    before, after = slice_observer()
    for item in ("i64", "u8"):
        observers.add(f"slice-boundary-{item}-owners", texts["slice-boundary-" + item], after, before=before)
    observers.add("header-edge", texts["phi-i64"], header_edge_observer(texts["phi-i64"]))
    observers.add("array-forward", texts["repeat-i64"], array_forward_observer(texts["repeat-i64"]))
    build_images([image, observers])
    image.run_all({name: f"{answer}\n".encode() for name, answer in ANSWERS.items() if isinstance(answer, int)})
    for name, answer in ANSWERS.items():
        if isinstance(answer, str):
            image.expect(name, status=1, stderr=answer.encode("utf-8"))
    check_observers(observers, header_edge_paranoid(texts["phi-i64"]))
    print(f"{len(ANSWERS)} Array programs and three observers of their owners passed")


if __name__ == "__main__":
    raise SystemExit(run_attempt(main))
