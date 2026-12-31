"""Compile the C of small LIR functions that no source program can give so exactly.

They are arithmetic, control flow and fixed values, the same functions before and
after constant propagation, inlining and rebuilding, divisions with a known operand,
the C types of values, and the transfers of owners between blocks. Each one is
compared with an answer that is written here.
"""

from __future__ import annotations

import argparse
import json
import os
import re
import sys
from pathlib import Path

sys.path.insert(0, str(Path(__file__).resolve().parents[1] / "lib"))
from xraytest.artifacts import run_attempt
from xraytest.generated_c import Image, add_arguments, execute, work_folder

MINIMUM, MAXIMUM = -(1 << 63), (1 << 63) - 1

# The entry has the C type of its result, and a second call starts from nothing again.
ENTRY = r"""
_Static_assert(_Generic(&xray_lir_entry, @TYPE@ (*)(void): 1, default: 0), "entry type");
int main(int argc, char **argv) {
    (void)argc;
    (void)argv;
    for (int round = 0; round < 2; ++round) {
        @CALL@
    }
    return 0;
}
"""

FIXED = r"""
_Static_assert(sizeof(@TYPE@) == @SIZE@, "fixed value size");
_Static_assert(_Alignof(@TYPE@) == _Alignof(uint8_t), "byte alignment");
_Static_assert(offsetof(@TYPE@, bytes) == 0, "byte storage offset");
_Static_assert(sizeof(((@TYPE@ *)0)->bytes) == @SIZE@, "byte storage extent");
"""

# Rows of a numerator and the results of / 3, % 97, / -1, % -1 and of the two others.
DIVISION = r"""
int main(int argc, char **argv) {
    (void)argc;
    (void)argv;
    int64_t (*volatile functions[])(int64_t) = {xrl_f2, xrl_f3, xrl_f4, xrl_f5, xrl_f6, xrl_f7};
    static const int64_t rows[][7] = {
        {INT64_MIN, INT64_C(-3074457345618258602), -2, INT64_C(95086309658296657), -79, INT64_MIN, 0},
        {-98, -32, -2, 1, -1, 98, 0}, {-7, -2, -1, 0, -7, 7, 0}, {-1, 0, -1, 0, -1, 1, 0}, {0, 0, 0, 0, 0, 0, 0},
        {1, 0, 1, 0, 1, -1, 0}, {7, 2, 1, 0, 7, -7, 0}, {98, 32, 2, -1, 1, -98, 0},
        {INT64_MAX, INT64_C(3074457345618258602), 1, INT64_C(-95086309658296657), 78, -INT64_MAX, 0}};
    for (size_t row = 0; row < sizeof(rows) / sizeof(*rows); ++row)
        for (size_t i = 0; i < 6; ++i)
            if (functions[i](rows[row][0]) != rows[row][i + 1]) return 2;
    return xray_lir_entry() != 0;
}
"""

# A host installs an observer of fatal failures. It sees the code and the source
# range before the process ends, and nothing of the program runs after it.
OBSERVED = r"""
#include "runtime/native/xnative_execution.h"
static XrtLocationOwner *owner;
static void leaving(void) { fputs("EXIT_CALLBACK", stderr); }
static void observe(void *context, const XrtExecutionFailure *failure) {
    if (!context || *(int64_t *)context != 7919 || !failure || failure->kind != XRT_FAILURE_TYPED_PANIC ||
        failure->detail.panic.code != @CODE@)
        abort();
    const XrtSourceLocation *point = xrt_locations_get(owner, failure->detail.panic.source_id);
    @POINT@
    fputs("POINT_VERIFIED", stdout);
    if (fflush(stdout)) abort();
}
typedef struct Call { int64_t value; XrtModuleState *state; } Call;
static void embedded(void *data) {
    Call *call = data;
    xrt_execution_observe_fatal(observe, &call->value);
    xrl_invoke(&call->value@STATE_ARGUMENT@);
}
int main(int argc, char **argv) {
    (void)argc;
    (void)argv;
    XrtExecutionFailure failure = {0};
    Call call = {.value = 7919};
    if (atexit(leaving) || xrt_locations_create(xrt_standalone_source_map.locations, xrt_standalone_source_map.count,
                                                &owner) != XRT_LOCATION_OK)
        return 2;
    @STATE@
    (void)xrt_run_embedded(owner, &failure, embedded, &call);
    return 3;
}
"""
STATE = r"""XrtModuleLayout *layout = NULL;
    XrtBillingOwner *billing = NULL;
    if (xrt_billing_owner_new(NULL, SIZE_MAX, &billing) ||
        xrt_module_layout_new(billing, &xrl_state_spec, (XrtManagedLease){0}, &layout) ||
        xrt_module_state_new(layout, billing, &call.state))
        return 2;
    xrt_module_layout_drop(&layout);
    xrt_billing_owner_drop(billing);"""

# Any argument makes the client report what still runs after a failed write, and a
# second one leaves data in the buffer of the C library before the program prints.
WRITER = r"""
static void leaving(void) { fputs("EXIT_CALLBACK", stderr); }
int main(int argc, char **argv) {
    (void)argv;
    static char buffer[128];
    if (argc > 1 && atexit(leaving)) return 2;
    if (argc > 2 && (setvbuf(stdout, buffer, _IOFBF, sizeof(buffer)) || fputs("buffered", stdout) == EOF)) return 2;
    (void)xray_lir_entry();
    if (argc > 1) fputs("AFTER_ENTRY", stderr);
    return 0;
}
"""

# Moves of whole records with two nullable owners, between the blocks of one
# function and out of it into the frame of its caller.
STRINGS = r"""
#include "runtime/native/xnative_string_backing.h"
static XrtBackingTypes strings;
static XrtManagedStatus strings_init(XrtBillingOwner *billing) { return xrt_backing_types_init(billing, &strings); }
static void strings_drop(void) { xrt_backing_types_drop(&strings); }
static XrtManagedHeader *string_make(int identifier) {
    char byte = (char)('a' + identifier % 26);
    XrtManagedHeader *made = NULL;
    return xrt_string_backing_create(&strings, &byte, 1, 0, &made) == XRT_MANAGED_OK ? made : NULL;
}
static bool string_matches(const XrtManagedHeader *header, int identifier) {
    const XrtStringBacking *string = (const XrtStringBacking *)header;
    return string && string->length == 1 && string->runes == 1 && string->capacity == 2 &&
        string->bytes[0] == (char)('a' + identifier % 26) && !string->bytes[1];
}
"""
MANAGED = r"""
#define CHECK(c) do { if (!(c)) { fprintf(stderr, "%d: %s\n", __LINE__, #c); abort(); } } while (0)
#define OK(c) CHECK((c) == XRT_MANAGED_OK)
typedef XrlValue_@TYPE@ Value;
typedef XrlValue_@PODTYPE@ PodValue;
static PodValue pod_input = {5};
static PodValue pod_loop = {0};
static PodValue pod_exit = {37};
static int64_t pod_expected;
typedef struct Node { XrtManagedHeader header; int identifier; } Node;
static int64_t phi_left;
static int64_t phi_right;
static size_t scalar_publications;
static size_t retirements;
typedef struct Scalars { int64_t left, right; } Scalars;
static void publish_scalars(void *context) {
    Scalars *values = context;
    phi_left = values->right; phi_right = values->left; ++scalar_publications;
}
static void retired(XrtManagedHeader *node, void *context) { (void)node; (void)context; ++retirements; }
/* A made owner lands in its home field, the way generated code publishes. */
static XrtManagedHeader *make_node(XrtManagedHeader **home, XrtManagedOps *ops, int id) {
    XrtManagedHeader *node = NULL;
    if (REAL_STRINGS) node = string_make(id);
    else {
        XrtManagedPending pending = {0};
        OK(xrt_managed_prepare(ops, sizeof(Node), &pending));
        ((Node *)pending.value)->identifier = id;
        OK(xrt_managed_commit(&pending, &node));
    }
    CHECK(node);
    xrt_managed_home_store(home, node);
    return node;
}
static Value *at(void *payload, size_t offset) { return (void *)((unsigned char *)payload + offset); }
static void fill(Value *value, XrtManagedOps *ops, int id) {
    (void)make_node(&value->f0.payload, ops, id);
    (void)make_node(&value->f2.payload, ops, id + 1);
    value->f0.tag = value->f2.tag = 1; value->f1 = id;
}
static void check_empty(const Value *value) {
    CHECK(!value->f0.tag && !value->f0.payload && !value->f1 && !value->f2.tag && !value->f2.payload);
}
/* The verified plan hands every edge and return empty targets and owned
 * sources: moves leave their sources empty, copies retain, and nothing is
 * allocated or released on the way. */
int main(int argc, char **argv) {
    (void)argc; (void)argv;
    XrtBillingOwner *billing = NULL; XrtRuntimeTypePlan *plan = NULL; XrtManagedOps *ops = NULL;
    XrtManagedRoot *root = NULL; XrtManagedFrame *caller = NULL; void *caller_payload = NULL;
    OK(xrt_billing_owner_new(NULL, SIZE_MAX, &billing));
    XrtBillingStats baseline = xrt_billing_owner_stats(billing);
    if (REAL_STRINGS) OK(strings_init(billing));
    XrtRuntimeTypeSpec spec = {.fixed_size=sizeof(Node), .alignment=_Alignof(Node),
        .capacity_offset=SIZE_MAX, .drop_payload=retired};
    OK(xrt_runtime_type_plan_new(billing, &spec, &plan)); OK(xrt_managed_ops_bind(billing, plan, &ops));
    OK(xrt_managed_root_new(billing, &root));
    OK(xrt_managed_frame_enter_payload(root, &xrl_frame_1, &caller, &caller_payload));
    Value *landing_value = at(caller_payload, COPY0_OFFSET);
    XrlLanding_1 landing = {caller, COPY0_FIRST, landing_value};
    for (unsigned iteration = 0; iteration < 2; ++iteration) {
        pod_input.f0 = pod_expected = 5 + iteration; pod_loop.f0 = 0; pod_exit.f0 = 37;
        XrtManagedFrame *callee = NULL; void *payload = NULL;
        OK(xrt_managed_frame_enter_payload(root, &xrl_frame_1, &callee, &payload));
        Value *copy0 = at(payload, COPY0_OFFSET), *copy1 = at(payload, COPY1_OFFSET);
        fill(copy0, ops, 1 + (int)iteration * 10);
        fill(copy1, ops, 3 + (int)iteration * 10);
        OK(xrl_edge_1_1_1(callee, payload, NULL, &pod_loop, &pod_input)); CHECK(pod_loop.f0 == pod_expected);
        Value *left = at(payload, LOOP0_OFFSET), *right = at(payload, LOOP1_OFFSET);
        int64_t left_score = left->f1, right_score = right->f1;
        XrtManagedHeader *left_owner = left->f0.payload, *right_owner = right->f0.payload;
        CHECK(left_owner && right_owner && left_owner != right_owner);
        OK(xrl_edge_1_2_1(callee, payload, NULL, &pod_loop, &pod_loop)); CHECK(left->f1 == right_score && right->f1 == left_score);
        CHECK(left->f0.payload == right_owner && right->f0.payload == left_owner);
        OK(xrl_edge_1_2_1(callee, payload, NULL, &pod_loop, &pod_loop)); CHECK(left->f1 == left_score && right->f1 == right_score);
        CHECK(left->f0.payload == left_owner && right->f0.payload == right_owner);
        if (!iteration) {
            /* An empty nullable leaf moves as an empty leaf. */
            xrt_managed_home_clear(&right->f2.payload); right->f2.tag = 0;
            OK(xrl_edge_1_2_1(callee, payload, NULL, &pod_loop, &pod_loop)); CHECK(!left->f2.tag && !left->f2.payload);
            OK(xrl_edge_1_2_1(callee, payload, NULL, &pod_loop, &pod_loop)); CHECK(!right->f2.tag && !right->f2.payload);
        }
        phi_left = 10; phi_right = 20; scalar_publications = 0;
        Scalars scalars = {phi_left, phi_right}; XrtPlacePublication scalar_hook = {publish_scalars, &scalars};
        Value *exit0 = at(payload, EXIT0_OFFSET), *exit1 = at(payload, EXIT1_OFFSET);
        check_empty(exit0); check_empty(exit1);
        Value expected_left = *left, expected_right = *right;
        size_t retired_before = retirements;
        OK(xrl_edge_1_2_2(callee, payload, &scalar_hook, &pod_exit, &pod_loop));
        CHECK(phi_left == 20 && phi_right == 10 && scalar_publications == 1 && pod_exit.f0 == pod_expected);
        CHECK(!memcmp(exit0, &expected_left, sizeof(Value)) && !memcmp(exit1, &expected_right, sizeof(Value)));
        check_empty(left); check_empty(right);
        CHECK(retirements == retired_before);
        xrt_managed_home_clear(&exit1->f0.payload); xrt_managed_home_clear(&exit1->f2.payload);
        /* The caller's landing is empty before each call. */
        if (iteration) { xrt_managed_home_clear(&landing_value->f0.payload); xrt_managed_home_clear(&landing_value->f2.payload); }
        *landing_value = (Value){0};
        Value result = *exit0;
        retired_before = retirements;
        xrt_billing_owner_fail_after(billing, 0);
        OK(xrl_return_1_3_2(root, callee, payload, landing));
        xrt_billing_owner_fail_after(billing, SIZE_MAX);
        CHECK(!memcmp(landing_value, &result, sizeof(Value)));
        if (REAL_STRINGS) {
            CHECK(string_matches(landing_value->f0.payload, (int)landing_value->f1));
            if (landing_value->f2.payload)
                CHECK(string_matches(landing_value->f2.payload, (int)landing_value->f1 + 1));
        } else CHECK(retirements == retired_before);
    }
    if (REAL_STRINGS) {
        strings_drop();
        CHECK(string_matches(landing_value->f0.payload, (int)landing_value->f1));
    }
    OK(xrt_managed_frame_leave(root, caller)); OK(xrt_managed_root_destroy(&root));
    xrt_managed_ops_drop(ops); xrt_runtime_type_plan_drop(plan);
    XrtBillingStats after = xrt_billing_owner_stats(billing);
    CHECK(after.bytes == baseline.bytes && after.blocks == baseline.blocks); xrt_billing_owner_drop(billing);
    return 0;
}
"""

POD = r"""
typedef XrlValue_@TYPE@ Value;
int main(int argc, char **argv) {
    (void)argc;
    (void)argv;
    Value left = {11}, right = {22};
    xrl_edge_1_1_1(&left, &left, &right, &right);
    xrl_edge_1_2_1(&left, &right, &right, &left);
    if (left.f0 != 22 || right.f0 != 11) return 1;
    xrl_edge_1_2_2(&left, &left, &right, &right);
    return left.f0 != 22 || right.f0 != 11;
}
"""


def filled(template: str, **values) -> str:
    return re.sub(r"@([A-Z_]+)@", lambda match: str(values[match.group(1)]), template)


def entry(kind: str, expected: str | None) -> str:
    call = "xray_lir_entry();" if expected is None else f"if (xray_lir_entry() != {expected}) return 1;"
    return filled(ENTRY, TYPE=kind, CALL=call)


def integer(value: int) -> str:
    return "INT64_MIN" if value == MINIMUM else f"INT64_C({value})"


def write(driver: Path, folder: Path, *names) -> bytes:
    """Let a driver write FOLDER/NAME.c for each name. It prints what its VM prints."""
    folder.mkdir()
    done = execute([driver, folder, *names], folder)
    assert (done.returncode, done.stderr) == (0, b""), done
    return done.stdout


def check_plain(name: str, text: str) -> None:
    """Scalar code needs no runtime and is portable C."""
    assert all(fragment not in text for fragment in ("({", "xrt_", "switch", "xray_native_runtime.h")), name
    assert "#include <stdint.h>" in text and "xray_lir_entry(void)" in text, name


class Cases:
    def __init__(self, args, work: Path):
        self.args, self.work = args, work
        self.image = Image(args, work, "scalars", private=True)
        self.printed: dict[str, bytes] = {}
        self.panics: dict[str, bytes] = {}

    def scalars(self) -> None:
        answers = {"arithmetic": 17, "extremes": -1, "overflow": MAXIMUM - 1, "fib": 2178309, "swap": 1234,
                   "self": 1212, "same-true": 1234, "same-false": 3412, "unused": 42, "nullable-f32-none": 0}
        clients = {name: entry("int64_t", integer(value)) for name, value in answers.items()}
        clients.update({"unit": entry("void", None), "bool": entry("_Bool", "1"), "divrem": DIVISION})
        folder = self.work / "scalar"
        write(self.args.driver, folder, *clients)
        for name, client in clients.items():
            text = (folder / f"{name}.c").read_text(encoding="ascii")
            check_plain(name, text)
            self.add(f"scalar-{name}", text, client)
        body = re.search(r"static int64_t xrl_f1\(int64_t p0\) \{(.*?)\n\}",
                         (folder / "fib.c").read_text(encoding="ascii"), re.S)
        assert body and body.group(1).count("xrl_f1(") == 2
        unused = (folder / "unused.c").read_text(encoding="ascii")
        assert not re.search(r"\b(?:double|float|main)\b", unused)

    def add(self, name: str, text: str, client: str, output: bytes = b"") -> None:
        self.image.add(name, text, client)
        self.printed[name] = output

    def passes(self) -> None:
        """The same functions with and without the passes that rewrite them."""
        effects = b"1\n2\n3\n"
        loop = b"0\n10\n1\n11\n2\n12\n3\n"
        cases = {
            "sccp": ({"fold": 42, "true": 42, "false": 43, "unknown-true": 42, "unknown-false": 43, "loop": 190,
                      "wrap": MINIMUM, "effects": effects}, ("-before", "-after"), effects * 2),
            "inline": ({"twice": 31, "growth": 440, "later": 47, "nested": 12, "mutual": 6, "oversized": 41,
                        "effects": effects, "loop": loop}, ("-before", "-after"), effects * 2 + loop * 2),
            "rebuild": ({"fib": b"2178309\n", "true": 42, "false": 43, "loop": 190, "unit": None}, ("",),
                        b"2178309\n"),
        }
        for driver, (answers, orders, printed) in cases.items():
            folder = self.work / driver
            assert write(getattr(self.args, driver), folder, *answers) == printed, driver
            for name, answer in answers.items():
                prints = isinstance(answer, bytes)
                for order in orders:
                    text = (folder / f"{name}{order}.c").read_text(encoding="ascii")
                    if not prints:
                        check_plain(name, text)
                    kind = "void" if driver == "rebuild" and (prints or answer is None) else "int64_t"
                    client = (entry(kind, integer(answer)) if isinstance(answer, int) else
                              filled(ENTRY, TYPE=kind, CALL="(void)xray_lir_entry();"))
                    self.add(f"{driver}-{name}{order}", text, client, answer * 2 if prints else b"")

    def fixed_values(self) -> None:
        """Arrays and records of a fixed size are plain C values."""
        answers = {"fixed-1": 12, "fixed-11": 32, "fixed-16": 42, "fixed-17": 44, "fixed-256": 10, "fixed-state": 12,
                   "fixed-window-state": 5, "fixed-window-record": 2 + 13,
                   "fixed-record-values": (2 + 13) * 100 + (3 + 17)}
        aggregates = ("fixed-return", "fixed-state-return")
        early = "E0505: module value read before its initializer ran"
        state, read, write_back = (45, 6, 45, 12, "fixed-state.xr"), (37, 4, 37, 12, "fixed-get.xr"), \
            (53, 8, 53, 15, "fixed-set.xr")
        index = "E0430: array index out of range: "
        panics = {"fixed-unpublished": (early, state), "fixed-window-unpublished": (early, state),
                  "fixed-window-record-bounds": (index + "1 (length 1)", read),
                  "fixed-negative": (index + "-1 (length 11)", read), "fixed-bounds": (index + "11 (length 11)", read),
                  "fixed-record-negative": (index + "-1 (length 2)", read),
                  "fixed-record-bounds": (index + "2 (length 2)", write_back)}
        folder = self.work / "fixed"
        write(self.args.driver, folder, *answers, *aggregates, *panics)
        for name in (*answers, *aggregates, *panics):
            text = (folder / f"{name}.c").read_text(encoding="ascii")
            assert "({" not in text and "XrtArray" not in text, name
            layout, kind = "", None
            if not name.startswith(("fixed-record-", "fixed-window-record")):
                size = name.removeprefix("fixed-")
                size = int(size) if size.isdigit() else 11 if name in ("fixed-negative", "fixed-bounds") else 17
                kind, = re.findall(r"typedef struct (\w+) \{\s*uint8_t bytes\[%d\];\s*\} \1;" % size, text)
                layout = filled(FIXED, TYPE=kind, SIZE=size)
            if name in answers:
                self.add(name, text, layout + entry("int64_t", integer(answers[name])))
            elif name in aggregates:
                call = (f"{kind} value = xray_lir_entry();\n        for (uint32_t i = 0; i < 17; ++i)\n"
                        "            if (value.bytes[i] != (uint8_t)(i + 3)) return 1;")
                self.add(name, text, layout + filled(ENTRY, TYPE=kind, CALL=call))
            else:
                message, point = panics[name]
                fatal = "xrt_fatal_typed(" if point is state else "xrt_fatal_index("
                assert len(re.findall(rf"(?m)^(?:.*\) )?\s*{re.escape(fatal)}", text)) == 1, name
                self.panic(name, text, message, point, layout)

    def panic(self, name: str, text: str, message: str, point: tuple | None, layout: str = "") -> None:
        if point:
            path = json.dumps(point[4])
            check = (f"if (!point || point->line != {point[0]} || point->column != {point[1]} ||\n"
                     f"        point->end_line != {point[2]} || point->end_column != {point[3]} ||\n"
                     f"        point->path_length != sizeof({path}) - 1 || "
                     f"memcmp(point->path, {path}, point->path_length))\n        abort();")
        else:
            check = "if (point || failure->detail.panic.source_id != 0) abort();"
        stateful = "xrt_run_standalone_state(" in text
        self.image.add(name, text, layout + filled(
            OBSERVED, CODE=int(message[1:5]), POINT=check, STATE=STATE if stateful else "",
            STATE_ARGUMENT=", call->state" if stateful else ""))
        self.panics[name] = f"[Uncaught Panic] {message}\n".encode("ascii")

    def divisions(self) -> None:
        """A division whose operands are constants, copies or owned by the module."""
        answers = {1: (-17, 0), 2: (1, 0), 3: (2, 5), 4: (5, 2), 6: (5, 2)}
        names = [(kind, rem, f"division-{kind}-{rem}") for kind in (0, 1, 2, 3, 4, 6, 7) for rem in (0, 1)]
        folder = self.work / "division"
        write(self.args.driver, folder, *(name for _, _, name in names))
        for kind, rem, name in names:
            text = (folder / f"{name}.c").read_text(encoding="ascii")
            if kind in answers:
                self.add(name, text, entry("int64_t", integer(answers[kind][rem])))
            else:
                self.panic(name, text, f"E0{420 + rem}: {('division', 'modulo')[rem]} by zero",
                           (7, 3, 8, 9, "arithmetic-owned.xr") if kind == 7 else None)

    def outputs(self) -> None:
        """Entries of every C type that print or keep a module state."""
        entries = {"output-unknown": ("int64_t", "0"), "output-point": ("int64_t", "0"), "output-range": ("int64_t", "0"),
                   "typed-i64-min": ("int64_t", "INT64_MIN"), "typed-u64": ("uint64_t", "UINT64_MAX"),
                   "typed-bool": ("_Bool", "1"), "typed-unit": ("void", None), "typed-root-call": ("int64_t", "9"),
                   "state-ref-even": ("int64_t", "3322"), "state-ref-odd": ("int64_t", "3311")}
        folder = self.work / "output"
        write(self.args.driver, folder, *entries)
        for name, (kind, answer) in entries.items():
            text = (folder / f"{name}.c").read_text(encoding="ascii")
            assert text.count("const XrtSourceMap xrt_standalone_source_map =") == 1, name
            assert text.count("xrt_run_standalone(") + text.count("xrt_run_standalone_state(") == 1, name
            assert "({" not in text and "switch" not in text and '#include "xray_native_runtime.h"' in text, name
            state = name.startswith("state-")
            assert ("xrt_run_standalone_state(" in text and "xrt_module_" in text) == state, name
            self.add(name, text, entry(kind, answer), b"" if state else b"5\n5\n")
            if not state:
                self.image.add(name + "-write", text, WRITER)
        root = (folder / "typed-root-call.c").read_text(encoding="ascii")
        body = re.search(r"static int64_t xrl_f1\(void\) \{(.*?)\n\}", root, re.S)
        # The function calls itself, not the entry, which would start another execution.
        assert body and body.group(1).count("xrl_f1(") == 1 and "xrt_exec_leave" not in root
        assert "xray_lir_entry" not in body.group(1) and "xrt_" not in body.group(1)

    def value_types(self) -> None:
        path = self.work / "value-types.c"
        done = execute([self.args.value_types, path], self.work)
        assert (done.returncode, done.stderr) == (0, b""), done
        self.add("value-types", path.read_text(encoding="ascii"), "")

    def transfers(self) -> None:
        for kind in ("managed", "pod"):
            path = self.work / f"transfers-{kind}.c"
            done = execute([self.args.value_transfers, kind, path], self.work)
            assert (done.returncode, done.stderr) == (0, b""), done
            facts = json.loads(Path(f"{path}.json").read_text(encoding="ascii"))
            text = path.read_text(encoding="ascii")
            if kind == "pod":
                self.add("transfers-pod", text, filled(POD, TYPE=facts["type"]))
                continue
            homes = "".join(f"#define {prefix}{number}_{key.upper()} ((size_t)UINT64_C({home[key]}))\n"
                            for prefix, group in (("COPY", "copies"), ("LOOP", "loop"), ("EXIT", "exit"))
                            for number, home in enumerate(facts[group]) for key in ("offset", "first"))
            for strings in (0, 1):
                self.add(f"transfers-{('nodes', 'strings')[strings]}", text,
                         f"#define REAL_STRINGS {strings}\n{homes}{STRINGS}"
                         + filled(MANAGED, TYPE=facts["type"], PODTYPE=facts["pod_type"]))

    def check_panics(self) -> None:
        for name, message in self.panics.items():
            self.image.expect(name, status=1, stdout=b"POINT_VERIFIED", stderr=message)

    def check_failed_writes(self) -> None:
        """A failed write ends the program with its place, and with nothing after it."""
        path = b'odd"\\\xc3\xa9\\x0a.xr'
        places = {"output-unknown": b"unknown source", "output-point": path + b":4:3-4:3",
                  "output-range": path + b":4:3-5:8", "typed-unit": b"typed-root.xr:2:1-2:1"}
        closed = self.work / "read-only"
        closed.write_bytes(b"")
        error = rb"win32" if os.name == "nt" else rb"errno"
        runs = [(name, place, ("report",), b"write") for name, place in places.items()]
        runs.append(("output-point", places["output-point"], ("report", "buffered"), b"flush"))
        for name, place, arguments, action in runs:
            with closed.open("rb") as stream:
                failed = self.image.run(name + "-write", *arguments, stdout=stream)
            expected = rb"xray: output " + action + rb" failed at " + re.escape(place) + rb" \[" + error + rb"=[1-9][0-9]*\]\n"
            assert failed.returncode == 74 and re.fullmatch(expected, failed.stderr), (name, failed)
        # The other end of the pipe closes before the start, so there is nothing to race with.
        for arguments in (("report",), ("report", "buffered")):
            read_end, write_end = os.pipe()
            os.close(read_end)
            with os.fdopen(write_end, "wb", buffering=0) as stream:
                failed = self.image.run("output-point-write", *arguments, stdout=stream)
            assert (failed.returncode, failed.stderr) == (74, b""), failed


def refused_function(args, work: Path) -> None:
    """C that uses a value before its definition stops the compiler, which keeps the text."""
    dumps = work / "dumps"
    dumps.mkdir()
    if os.name == "nt":
        import ctypes
        # The driver ends with abort(), which would open a window here.
        ctypes.windll.kernel32.SetErrorMode(0x0001 | 0x0002)
    done = execute([args.faults, "--ice"], work, env=dict(os.environ, XRAY_CGEN_ICE_DIR=str(dumps)))
    assert done.returncode != 0 and b"UNEXPECTED_PUBLICATION" not in done.stdout, done
    assert b"[ICE]" in done.stderr and b"W4_FORWARD_REF" in done.stderr, done
    assert b"int xray_lir_entry(void) {\n    return v9;\n}\n" in [path.read_bytes() for path in dumps.glob("*.c")]


def main() -> None:
    parser = argparse.ArgumentParser(description=__doc__)
    for name in ("driver", "sccp", "inline", "rebuild", "value-types", "value-transfers", "faults"):
        parser.add_argument("--" + name, type=Path, required=True)
    add_arguments(parser)
    args = parser.parse_args()
    work = work_folder(args)
    cases = Cases(args, work)
    for group in (cases.scalars, cases.passes, cases.fixed_values, cases.divisions, cases.outputs, cases.value_types,
                  cases.transfers):
        group()
    cases.image.build()
    cases.image.run_all(cases.printed)
    cases.check_panics()
    cases.check_failed_writes()
    refused_function(args, work)
    print(f"{len(cases.image.programs)} programs give their answers")


if __name__ == "__main__":
    raise SystemExit(run_attempt(main))
