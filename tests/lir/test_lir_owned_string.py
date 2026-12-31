"""Check who owns each text in generated C, and what happens when memory runs out.

The programs and their output are in the catalogue `string_owners`. Here their C is
looked at, and it runs inside clients that count frames, bytes and literals, that
limit the memory of the execution, or that make one allocation fail.
"""

from __future__ import annotations

import argparse
import json
import os
import re
import sys
from concurrent.futures import ThreadPoolExecutor
from pathlib import Path

sys.path.insert(0, str(Path(__file__).resolve().parents[1] / "lib"))
from xraytest.artifacts import run_attempt
from xraytest.generated_c import Image, add_arguments, execute, work_folder

DIVISION = b"[Uncaught Panic] E0420: division by zero\n"
CHECK = r"""
#define CHECK(c) do { if (!(c)) { fprintf(stderr, "%d: %s\n", __LINE__, #c); abort(); } } while (0)
"""

# ---- Frames and bytes: a call gives everything back before its execution ends. ----

FRAMES = r"""
#include "runtime/native/xnative_execution.h"
#include "runtime/native/xnative_values.h"
#include "xray_native_values.h"
#include "xray_native_state.h"
static unsigned entered;
static unsigned left;
static unsigned active_frames;
static unsigned peak_frames;
static unsigned f64_created;
static void record_entry(void) {
    ++entered;
    if (++active_frames > peak_frames) peak_frames = active_frames;
}
static XrtManagedStatus observed_enter(XrtManagedRoot *root, size_t slots, XrtManagedFrame **output) {
    XrtManagedStatus status = xrt_managed_frame_enter(root, slots, output);
    if (status == XRT_MANAGED_OK) record_entry();
    return status;
}
static XrtManagedStatus observed_payload(XrtManagedRoot *root, const XrtManagedFrameSpec *spec,
                                         XrtManagedFrame **output, void **payload) {
    XrtManagedStatus status = xrt_managed_frame_enter_payload(root, spec, output, payload);
    if (status == XRT_MANAGED_OK) {
        void *actual = NULL;
        size_t bytes = 0;
        CHECK(*output && xrt_managed_frame_payload(*output, &actual, &bytes) == XRT_MANAGED_OK && actual == *payload);
        record_entry();
    }
    return status;
}
static XrtManagedStatus observed_locations(XrtManagedRoot *root, const XrtManagedFrameSpec *spec,
                                           XrtManagedFrameLocations *output) {
    XrtManagedStatus status = xrt_managed_frame_enter_locations(root, spec, output);
    if (status == XRT_MANAGED_OK) {
        void *actual = NULL;
        size_t bytes = 0;
        CHECK(output->frame && xrt_managed_frame_payload(output->frame, &actual, &bytes) == XRT_MANAGED_OK &&
              actual == output->payload);
        record_entry();
    }
    return status;
}
static XrtManagedStatus observed_leave(XrtManagedRoot *root, XrtManagedFrame *frame) {
    XrtManagedStatus status = xrt_managed_frame_leave(root, frame);
    if (status == XRT_MANAGED_OK) {
        CHECK(active_frames);
        --active_frames;
        ++left;
    }
    return status;
}
/* An interpolation is billed for the text of each float. print(-0.0) formats it without one. */
static XrtManagedHeader *observed_f64(XrtExec *exec, uint64_t bits, uint32_t source) {
    XrtBillingOwner *billing = NULL;
    CHECK(xrt_native_values_prepare(xrt_value_root_active(), &billing) == XRT_MANAGED_OK);
    XrtBillingStats before = xrt_billing_owner_stats(billing);
    XrtManagedHeader *header = xrt_native_string_f64_create(exec, bits, source);
    XrtBillingStats after = xrt_billing_owner_stats(billing);
    CHECK(header && ((const XrtStringBacking *)header)->length && bits != UINT64_C(0x8000000000000000) &&
          after.bytes > before.bytes && after.blocks > before.blocks);
    ++f64_created;
    return header;
}
#define xrt_managed_frame_enter(root, slots, out) observed_enter((root), (slots), (out))
#define xrt_managed_frame_enter_payload(root, spec, out, payload) observed_payload((root), (spec), (out), (payload))
#define xrt_managed_frame_enter_locations(root, spec, out) observed_locations((root), (spec), (out))
#define xrt_managed_frame_leave(root, frame) observed_leave((root), (frame))
#define xrt_native_string_f64_create(exec, bits, source) observed_f64((exec), (bits), (source))
"""
# INVOKE, FRAME_COUNT and FLOAT_TEXTS differ per program.
FRAMES_CLIENT = r"""
#undef xrt_managed_frame_enter
#undef xrt_managed_frame_enter_payload
#undef xrt_managed_frame_enter_locations
#undef xrt_managed_frame_leave
#undef xrt_native_string_f64_create
/* A guarded managed result slot must outlive the root: the runner reads it after the root returns. */
typedef struct Observation {
    XrtValueRoot values;
    XrtModuleState *state;
    XrtManagedHeader *result;
    unsigned visits;
} Observation;
static void observe(void *data) {
    Observation *o = data;
    const XrtBackingTypes *types = NULL;
    XrtBillingOwner *billing = NULL;
    CHECK(xrt_value_root_active() == &o->values && !active_frames && entered == left &&
          xrt_native_values_backings(&o->values, &types) == XRT_MANAGED_OK && types &&
          xrt_native_values_prepare(&o->values, &billing) == XRT_MANAGED_OK);
    (void)xrt_native_managed_root(0);
    XrtBillingStats baseline = xrt_billing_owner_stats(billing);
    /* String literals stay in the execution's literal table until it drains. */
    XrtBillingStats literals = xrt_native_values_literal_stats(&o->values);
    unsigned before = left;
    peak_frames = 0;
    INVOKE
    xrt_module_state_drop(&o->state);
    XrtBillingStats after = xrt_billing_owner_stats(billing);
    XrtBillingStats kept = xrt_native_values_literal_stats(&o->values);
    CHECK(!active_frames && entered == left && after.bytes - kept.bytes == baseline.bytes - literals.bytes &&
          after.blocks - kept.blocks == baseline.blocks - literals.blocks);
    CHECK(left - before >= FRAME_COUNT && peak_frames >= FRAME_COUNT);
    ++o->visits;
    CHECK(f64_created == FLOAT_TEXTS * o->visits);
}
int main(int argc, char **argv) {
    (void)argc;
    (void)argv;
    Observation o = {0};
    XrtLocationOwner *locations = NULL;
    XrtExecutionFailure failure = {0};
    (void)&observed_enter;
    (void)&observed_payload;
    (void)&observed_locations;
    (void)&observed_leave;
    (void)&observed_f64;
    CHECK(xrt_locations_create(xrt_standalone_source_map.locations, xrt_standalone_source_map.count, &locations) ==
          XRT_LOCATION_OK);
    for (unsigned run = 0; run < 2; ++run) {
        XrtBillingOwner *billing = NULL;
        CHECK(xrt_billing_owner_new(NULL, SIZE_MAX, &billing) == XRT_MANAGED_OK);
        XrtBillingStats control = xrt_billing_owner_stats(billing);
        NEW_STATE
        CHECK(xrt_run_embedded_owned(locations, &failure, observe, &o, &o.values) == XRT_EXECUTION_COMPLETED);
        CHECK(o.visits == run + 1 && xrt_value_root_empty(&o.values) && !o.state);
        XrtBillingStats retired = xrt_billing_owner_stats(billing);
        CHECK(retired.bytes == control.bytes && retired.blocks == control.blocks);
        xrt_billing_owner_drop(billing);
    }
    xrt_locations_release(locations);
    return 0;
}
"""
NEW_STATE = r"""XrtModuleLayout *layout = NULL;
        CHECK(xrt_module_layout_new(billing, &xrl_state_spec, (XrtManagedLease){0}, &layout) == XRT_MANAGED_OK);
        CHECK(xrt_module_state_new(layout, billing, &o.state) == XRT_MANAGED_OK);
        xrt_module_layout_drop(&layout);"""
CELL_TEXT = r"""CHECK(!o->result);
    xrl_invoke(&o->result);
    const XrtStringBacking *value = (const XrtStringBacking *)o->result;
    CHECK(value && value->length == 7 && !memcmp(value->bytes, "cell\0\303\251", 7));
    XrtManagedHeader *owned = o->result;
    o->result = NULL;
    xrt_managed_drop(owned);"""

# ---- A text result that a client takes over. ----

TAKEN = r"""
#include "xray_native_runtime.h"
static void consume(void *context) {
    static const unsigned char expected[] = EXPECTED;
    XrtManagedHeader *made = xray_lir_entry();
    XrtManagedHeader *kept = made;
    (void)context;
    CHECK(kept && atomic_load(&kept->references) == REFERENCES && xrt_managed_retain(kept));
    xrt_managed_drop(made);
    const XrtStringBacking *value = (const XrtStringBacking *)kept;
    CHECK(value->length == sizeof(expected) - 1 && !memcmp(value->bytes, expected, sizeof(expected) - 1));
    xrt_managed_drop(kept);
}
int main(int argc, char **argv) {
    static const XrtSourceMap map = {NULL, 0, NULL, 0};
    (void)argc;
    (void)argv;
    for (unsigned run = 0; run < 2; ++run) xrt_run_standalone(&map, consume, NULL, 0, NULL);
    return 0;
}
"""

# ---- Literals: made once per call that uses them, and lent to an append. ----

LITERALS = r"""
static unsigned made_literals;
static unsigned empty_literals;
static unsigned suffix_literals;
static unsigned runtime_appends;
static XrtManagedHeader *suffix_literal;
static XrtManagedHeader *observe_keep(const XrtLiteralSet *set, uint32_t ordinal, const char *bytes, size_t length,
                                      uint32_t source) {
    CHECK(!length);
    ++made_literals;
    ++empty_literals;
    return xrt_native_literal_keep(set, ordinal, bytes, length, source);
}
static XrtManagedHeader *observe_borrow(const XrtLiteralSet *set, uint32_t ordinal, const char *bytes, size_t length,
                                        uint32_t source) {
    CHECK(length == 3 && !memcmp(bytes, "\303\251\0", 3));
    ++made_literals;
    ++suffix_literals;
    suffix_literal = xrt_native_literal_borrow(set, ordinal, bytes, length, source);
    return suffix_literal;
}
/* A held append copies the literal inline. Only an append that must copy or grow calls the runtime. */
static XrtManagedHeader *observe_append(XrtExec *exec, XrtManagedHeader **owner, const XrtStringBacking *suffix,
                                        uint32_t source) {
    CHECK(suffix_literal && suffix == (const XrtStringBacking *)suffix_literal);
    ++runtime_appends;
    return xrt_native_string_append_owned(exec, owner, suffix, source);
}
#define xrt_native_literal_keep(set, ordinal, bytes, length, source) observe_keep((set), (ordinal), (bytes), (length), (source))
#define xrt_native_literal_borrow(set, ordinal, bytes, length, source) observe_borrow((set), (ordinal), (bytes), (length), (source))
#define xrt_native_string_append_owned observe_append
"""
LITERALS_CLIENT = r"""
#undef xrt_native_string_append_owned
#undef xrt_native_literal_keep
#undef xrt_native_literal_borrow
int main(int argc, char **argv) {
    (void)argc;
    (void)argv;
    for (unsigned run = 1; run < 3; ++run) {
        runtime_appends = 0;
        CHECK(!xray_lir_entry() && made_literals == 5 * run && empty_literals == 3 * run && suffix_literals == 2 * run &&
              runtime_appends >= 2);
    }
    return 0;
}
"""

# ---- A limit on the bytes of the execution. ----

LIMITED = r"""
#include "runtime/native/xnative_execution.h"
#include "runtime/native/xnative_values.h"
#include "xray_native_values.h"
static size_t constructions;
static void constructed(void) {
    if (++constructions == 1) {
        fputs("constructed\n", stderr);
        CHECK(!fflush(stderr));
    }
}
static XrtManagedHeader *watched_create(const char *bytes, size_t length, uint32_t source) {
    XrtManagedHeader *made = xrt_native_string_create(bytes, length, source);
    constructed();
    return made;
}
static XrtManagedHeader *watched_concat(XrtExec *exec, const XrtManagedHeader *left, const XrtManagedHeader *right,
                                        uint32_t source) {
    XrtManagedHeader *made = xrt_native_string_concat_create(exec, left, right, source);
    constructed();
    return made;
}
#define xrt_native_string_create watched_create
#define xrt_native_string_concat_create watched_concat
"""
LIMITED_CLIENT = r"""
#undef xrt_native_string_create
#undef xrt_native_string_concat_create
typedef struct Run {
    int64_t result;
    unsigned returned;
} Run;
static void run_limited(void *context) {
    Run *run = context;
    XrtExecutionFrameBoundary before = xrt_execution_frame_boundary(xrt_value_root_active());
    run->result = INT64_C(7919);
    xrl_invoke(&run->result);
    /* Successful callees retire their own frames before the execution drains. */
    CHECK(xrt_execution_frame_boundary(xrt_value_root_active()).frame == before.frame);
    CHECK(xrt_exec_current()->status == XRT_STATUS_OK);
    ++run->returned;
}
int main(int argc, char **argv) {
    XrtLocationOwner *locations = NULL;
    XrtValueRoot owner = {0};
    XrtExecutionFailure failure = {0};
    Run call = {0};
    (void)&watched_create;
    (void)&watched_concat;
    CHECK(argc == 2);
    CHECK(xrt_locations_create(xrt_standalone_source_map.locations, xrt_standalone_source_map.count, &locations) ==
          XRT_LOCATION_OK);
    uint64_t limit = strtoull(argv[1], NULL, 10);
    owner.byte_limit = limit;
    CHECK(xrt_run_embedded_owned(locations, &failure, run_limited, &call, &owner) == XRT_EXECUTION_COMPLETED);
    CHECK(call.returned == 1 && !failure.kind && xrt_value_root_empty(&owner) && owner.byte_limit == limit);
    xrt_locations_release(locations);
    return 0;
}
"""

# ---- The first runtime append copies the shared text, the second one grows the only owner. ----

HELD = r"""
#include "runtime/native/xnative_execution.h"
#include "runtime/native/xnative_values.h"
#include "xray_native_values.h"
#include "runtime/native/xnative_string_backing_ops.h"
static unsigned step;
static unsigned reject;
static unsigned cleaned;
static bool fatal_probe;
static int32_t refs;
static XrtManagedHeader *watch;
static XrtManagedHeader *reject_append(XrtExec *exec, XrtManagedHeader **owner, const XrtStringBacking *suffix,
                                       uint32_t source) {
    if (++step != reject) return xrt_native_string_append_owned(exec, owner, suffix, source);
    XrtBillingOwner *billing = NULL;
    CHECK(xrt_native_values_prepare(xrt_value_root_active(), &billing) == XRT_MANAGED_OK);
    watch = *owner;
    refs = atomic_load(&watch->references);
    const XrtStringBacking *before = (const XrtStringBacking *)watch;
    size_t length = before->length;
    CHECK(step == 1 ? refs == 2 && length == 7 : refs == 1 && length + 1 == before->capacity);
    const XrtBackingTypes *types = NULL;
    CHECK(xrt_native_values_backings(xrt_value_root_active(), &types) == XRT_MANAGED_OK);
    XrtBillingStats charged = xrt_billing_owner_stats(billing);
    xrt_billing_owner_fail_after(billing, 0);
    XrtManagedHeader *made = NULL;
    CHECK(xrt_string_backing_append_owned(types, owner, suffix, &made) == XRT_MANAGED_OOM);
    CHECK(!made && exec->status == XRT_STATUS_OK && *owner == watch && atomic_load(&watch->references) == refs &&
          xrt_billing_owner_stats(billing).blocks == charged.blocks &&
          xrt_billing_owner_stats(billing).bytes == charged.bytes && before->length == length &&
          before->runes == length && !before->bytes[length] && !memcmp(before->bytes, "seed200", 7) &&
          xrt_managed_retain(watch));
    for (size_t i = 7; i < length; ++i) CHECK(before->bytes[i] == '!');
    /* A fatal child takes the original path with its exact reference count.
     * A successful retry keeps a witness across the end of the frame. */
    if (fatal_probe) xrt_managed_drop(watch);
    xrt_billing_owner_fail_after(billing, fatal_probe ? 0 : SIZE_MAX);
    return xrt_native_string_append_owned(exec, owner, suffix, source);
}
#define xrt_native_string_append_owned reject_append
"""
HELD_CLIENT = r"""
#undef xrt_native_string_append_owned
static void run_held(void *context) {
    int64_t *result = (int64_t *)context;
    xrl_invoke(result);
    /* Both the held owner and its saved snapshot have retired before the execution drains. */
    CHECK(!fatal_probe && *result != 7919 && watch && step >= reject && atomic_load(&watch->references) == 1);
    xrt_managed_drop(watch);
    watch = NULL;
    ++cleaned;
}
int main(int argc, char **argv) {
    XrtLocationOwner *locations = NULL;
    XrtValueRoot owner = {0};
    XrtExecutionFailure failure = {0};
    int64_t result = 7919;
    CHECK(argc == 2 || argc == 3);
    CHECK(xrt_locations_create(xrt_standalone_source_map.locations, xrt_standalone_source_map.count, &locations) ==
          XRT_LOCATION_OK);
    fatal_probe = argc == 3;
    reject = (unsigned)strtoul(argv[1], NULL, 10);
    CHECK(reject == 1 || reject == 2);
    CHECK(xrt_run_embedded_owned(locations, &failure, run_held, &result, &owner) == XRT_EXECUTION_COMPLETED &&
          xrt_value_root_empty(&owner) && !failure.kind && cleaned == 1 && !fatal_probe);
    xrt_execution_failure_drop(&failure);
    xrt_locations_release(locations);
    return 0;
}
"""

# ---- Module state: a limit on its bytes (mode 0) or a failed allocation (mode 1). ----

STATE = r"""
#include "runtime/native/xnative_execution.h"
#include "runtime/native/xnative_values.h"
"""
STATE_CLIENT = r"""
typedef struct StateRun {
    XrtModuleState *state;
    int64_t result;
    unsigned returned;
} StateRun;
static volatile unsigned scalar_mode = SCALAR_MODE;
static void run_state(void *context) {
    StateRun *call = context;
    XrtExecutionFrameBoundary before = xrt_execution_frame_boundary(xrt_value_root_active());
    call->result = INT64_C(7919);
    xrl_invoke(&call->result, call->state);
    CHECK(xrt_execution_frame_boundary(xrt_value_root_active()).frame == before.frame);
    CHECK(xrt_exec_current()->status == XRT_STATUS_OK);
    if (scalar_mode) CHECK(xrt_native_values_prepared(xrt_value_root_active()));
    ++call->returned;
}
int main(int argc, char **argv) {
    XrtLocationOwner *locations = NULL;
    XrtValueRoot owner = {0};
    XrtExecutionFailure failure = {0};
    StateRun call = {0};
    XrtModuleLayout *layout = NULL;
    XrtBillingOwner *billing = NULL;
    CHECK(argc == 3);
    CHECK(xrt_locations_create(xrt_standalone_source_map.locations, xrt_standalone_source_map.count, &locations) ==
          XRT_LOCATION_OK);
    unsigned mode = (unsigned)strtoul(argv[1], NULL, 10), point = (unsigned)strtoul(argv[2], NULL, 10);
    CHECK(mode <= 1 && (mode || point < 17));
    owner.byte_limit = mode ? 0 : UINT64_C(1) << point;
    XrtManagedStatus status = xrt_native_values_prepare(&owner, &billing);
    bool kept_billing = status == XRT_MANAGED_OK;
    if (kept_billing) CHECK(xrt_billing_owner_retain(billing));
    if (status == XRT_MANAGED_OK) status = xrt_module_layout_new(billing, &xrl_state_spec, (XrtManagedLease){0}, &layout);
    if (status == XRT_MANAGED_OK) status = xrt_module_state_new(layout, billing, &call.state);
    if (status == XRT_MANAGED_OK) {
        xrt_native_values_use_state(&owner, call.state, xrl_state_spec.values);
        if (mode) xrt_billing_owner_fail_after(billing, point);
        CHECK(xrt_run_embedded_owned(locations, &failure, run_state, &call, &owner) == XRT_EXECUTION_COMPLETED);
        CHECK(call.returned == 1 && xrt_value_root_empty(&owner) && !failure.kind);
    } else {
        CHECK(!mode && status == XRT_MANAGED_LIMIT);
        fputs("setup-limit", stderr);
    }
    xrt_module_state_drop(&call.state);
    xrt_module_layout_drop(&layout);
    xrt_value_root_drain(&owner);
    CHECK(xrt_value_root_empty(&owner));
    if (kept_billing) {
        CHECK(xrt_billing_owner_stats(billing).blocks == 1);
        xrt_billing_owner_drop(billing);
    }
    xrt_locations_release(locations);
    return 0;
}
"""

# ---- A callee that owns two arguments, stopped between the two transfers. ----

ADOPTED = r"""
#include "runtime/native/xnative_execution.h"
#include "xray_native_values.h"
typedef struct Adoption {
    XrtManagedHeader **p0;
    XrtManagedHeader **p1;
    XrtManagedHeader *watch0;
    XrtManagedHeader *watch1;
} Adoption;
static unsigned adopt_mode;
static unsigned adopt_verified;
static Adoption *adopting;
static void verify_adoption(XrtManagedStatus failure) {
    const Adoption *state = adopting;
    /* Neither the transferred owners nor the still-local parameters have been unwound.
     * At the bounds check only the local copy still owns b. */
    CHECK(state && adopt_mode < 3 && failure == (adopt_mode == 2 ? XRT_MANAGED_BOUNDS : XRT_MANAGED_OOM) &&
          *state->p0 == (adopt_mode == 0 ? state->watch0 : NULL) && *state->p1 == (adopt_mode < 2 ? state->watch1 : NULL) &&
          atomic_load(&state->watch0->references) == 2 && atomic_load(&state->watch1->references) == 2);
    CHECK(fputc('V', stderr) != EOF && !fflush(stderr));
}
#define xrt_fatal_index(exec, site, index, length) do { \
    const XrtSourceLocation *at = xrt_execution_location(site); \
    CHECK(at && at->line == 9 && at->column == 5 && at->end_line == 9 && at->end_column == 5 && \
          (index) == INT64_MAX && (length) == 2); \
    verify_adoption(XRT_MANAGED_BOUNDS); \
    xrt_fatal_index((exec), (site), (index), (length)); \
} while (0)
#define xrt_fatal_managed(exec, status, site) do { \
    verify_adoption(status); \
    xrt_fatal_managed((exec), (status), (site)); \
} while (0)
"""
ADOPTED_CLIENT = r"""
#undef xrt_fatal_index
#undef xrt_fatal_managed
int main(int argc, char **argv) {
    XrtLocationOwner *locations = NULL;
    int64_t result = 0;
    XrtExecutionFailure failure = {0};
    CHECK(argc == 2);
    adopt_mode = (unsigned)strtoul(argv[1], NULL, 10);
    CHECK(xrt_locations_create(xrt_standalone_source_map.locations, xrt_standalone_source_map.count, &locations) ==
          XRT_LOCATION_OK);
    CHECK(xrt_run_embedded(locations, &failure, xrl_invoke, &result) == XRT_EXECUTION_COMPLETED && adopt_mode == 3 &&
          adopt_verified == 1);
    xrt_locations_release(locations);
    return 0;
}
"""

# ---- A failed write ends the process where the owners still live. ----

FAILED_WRITE = r"""
static void at_end(void) { fputs("EXIT_CALLBACK", stderr); }
int main(int argc, char **argv) {
    (void)argc;
    (void)argv;
    if (atexit(at_end) || xray_lir_entry()) return 2;
    fputs("AFTER_ENTRY", stderr);
    return 0;
}
"""


def function_bodies(text: str) -> list[str]:
    return re.findall(r"^static [^\n]* xrl_f\d+(?:_s)?\([^\n]*\) \{\n(.*?)^}", text, re.MULTILINE | re.DOTALL)


def adopted_program(text: str) -> str:
    """Put the observer at the acquisition and the fault sites, and keep the owner transfers and exits."""
    functions = re.finditer(r"^static int64_t xrl_f\d+\([^\n]*\bp0,[^\n]*\bp1\) \{\n(.*?)^\}", text,
                            re.MULTILINE | re.DOTALL)
    target, = (m for m in functions if "xrt_native_array_held_update_owner(" in m[1])
    body = target[1]
    # The frame of a binding that a call borrows is entered with the places of its slots.
    entry, source = re.search(r"xrl_enter_(payload|locations)\([^;]*UINT32_C\((\d+)\)\);", body).groups()
    assert len(re.findall(r"xrl_enter_\w+\(", body)) == 1
    index, = re.findall(r"if \(\(uint64_t\)(v\d+) >= xrl_hn\d+\)", body)
    assert body.count("xrt_managed_home_take(&p0);") == body.count("xrt_managed_home_take(&p1);") == 1
    assert "xrl_pending" not in body
    body = """
    XrtManagedHeader *watch0 = p0, *watch1 = p1;
    CHECK(p0 && p1 && p0 != p1 && atomic_load(&p0->references) == 1 && atomic_load(&p1->references) == 1 &&
          xrt_managed_retain(p0) && xrt_managed_retain(p1));
    Adoption state = {&p0, &p1, watch0, watch1};
    if (adopt_mode < 3) adopting = &state;
""" + body
    body = body.replace("xrt_managed_home_take(&p0);", f"""xrt_managed_home_take(&p0);
    if (adopt_mode == 1) xrt_fatal_managed(xrt_exec_current(), XRT_MANAGED_OOM, UINT32_C({source}));""")
    body = body.replace(f"if ((uint64_t){index} >=", f"if (adopt_mode == 2) {index} = INT64_MAX;\n    if ((uint64_t){index} >=")
    result, = re.findall(r"^    return v\d+;", body, re.MULTILINE)
    body = body.replace(result, """    CHECK(adopt_mode == 3 && !p0 && !p1 && atomic_load(&watch0->references) == 1 &&
          atomic_load(&watch1->references) == 1);
    xrt_managed_drop(watch0);
    xrt_managed_drop(watch1);
    ++adopt_verified;
""" + result)
    text = text[:target.start(1)] + body + text[target.end(1):]
    enter = f"xrt_managed_frame_enter_{entry}(root, spec, " + ("frame, payload);" if entry == "payload" else "locations);")
    assert text.count(enter) == 1
    return text.replace(enter, f"adopt_mode == 0 && source == UINT32_C({source}) ? XRT_MANAGED_OOM : " + enter)


def check_local_owners(name: str, text: str) -> None:
    """Texts that no call borrows by place need no frame, and a function ends each of its owners."""
    if name != "loop_parameter":
        assert "xrt_native_string_" in text, name
    assert "XrtManagedHeader *xrl_owner" in text, name
    assert not any(word in text for word in ("xrt_managed_frame_enter", "xrl_payload", "xrl_frame")), name
    for body in function_bodies(text):
        if "xrl_pending: ;" not in body:
            continue
        pending = body.split("xrl_pending: ;")[1]
        table = re.search(r"XrtManagedHeader \*xrl_owner\[(\d+)\] = \{0\};", body)
        if table:
            assert pending.count(f"for (size_t i = 0; i < {table[1]}; ++i) if (xrl_owner[i]) "
                                 "xrt_managed_home_clear(&xrl_owner[i]);") == 1, name
        else:
            owners = re.findall(r"XrtManagedHeader \*(xrl_owner\d+) = NULL;", body)
            assert re.findall(r"if \((xrl_owner\d+)\) xrt_managed_home_clear\(&\1\);", pending) == owners, name


def check_parts_over_64(text: str) -> None:
    # The first owned literal is live in everything that follows.
    body, = (body for body in function_bodies(text) if "xrt_native_string_concat_create(" in body)
    assert body.count("if (!xrl_frame) {") == body.count("xrt_native_string_binding_prepare(") == 1
    # A partial text, or a literal read in its place, ends with the concat that reads it.
    assert len(re.findall(r"xrt_native_string_concat_create\(xrl_x, [^;]*xrl_payload \+ (\d+)\)\), [^;]*\);\s+\}\s+"
                          r"xrt_managed_home_clear\([^;]*xrl_payload \+ \1\)\);", text)) == 138


def check_spill_branches(text: str) -> None:
    # The untaken arm acquires nothing, even with this many owners.
    assert "xrl_require_payload" not in text
    assert text.index("if (p0 >") < text.index("xrt_native_literal_keep(")
    assert text.count("xrt_native_literal_keep(") == 101
    assert text.count("XrtManagedHeader *xrl_owner[269] = {0};") == 1
    # A partial text and a literal both end with the concat that reads them. The template
    # reads one named text again and again, so its concats end only the partial text
    # until the last of them ends both.
    ended = [(set(concat[:2]), set(re.findall(r"xrl_owner\[(\d+)\]", concat[2]))) for concat in re.findall(
        r"xrt_native_string_concat_create\(xrl_x, xrl_owner\[(\d+)\], xrl_owner\[(\d+)\], [^;]*\);\s+\}\s+"
        r"((?:xrt_managed_home_clear\(&xrl_owner\[\d+\]\);\s+)*)", text)]
    assert len(ended) == 168
    assert sum(read == cleared for read, cleared in ended) == 100
    named = [(read, cleared) for read, cleared in ended if "0" in read]
    assert all(cleared == read - {"0"} for read, cleared in named[:-1]) and named[-1][0] == named[-1][1]
    for owner in (199, 268):
        assert re.search(rf"\(const XrtStringBacking \*\)xrl_owner\[{owner}\];[^}}]*\}}\s+"
                         rf"xrt_managed_home_clear\(&xrl_owner\[{owner}\]\);", text)


def check_frame_growth(text: str) -> None:
    """A private owner lives in a C variable, a binding that a call borrows in a frame."""
    workers = re.findall(r"^static int64_t xrl_f\d+\(int64_t p0, XrtModuleState \* p1\) \{\n(.*?)^}", text,
                         re.MULTILINE | re.DOTALL)
    private, = (body for body in workers if re.search(r"xrl_literal\d+, 5,", body))
    assert not any(word in private for word in ("xrl_frame", "xrl_payload", "xrl_root", "xrl_pending"))
    call = re.search(r"= xrl_f\d+\(p0, p1\);", private)
    read, clear = "(const XrtStringBacking *)xrl_owner0", "xrt_managed_home_clear(&xrl_owner0);"
    assert private.index("xrt_managed_home_store(&xrl_owner0, xrl_kept);") < call.start() < private.index(read)
    assert private.count(clear) == 1 and private.index(read) < private.index(clear)
    bound, = (body for body in workers if "xrt_native_literal_keep(" in body and "XrtPlace v" in body and
              re.search(r"xrl_literal\d+, 3,", body))
    assert bound.index("xrt_managed_frame_enter_payload(") < bound.index("xrt_native_literal_keep(")
    assert re.search(r"= \(XrtPlace\)\{\.frame=xrl_frame, \.slot=\d+,", bound)


def check_loop_parameter(text: str) -> None:
    assert text.count("xrt_native_literal_keep(") == 1
    assert re.search(r"xrl_f\d+\(xrl_owner0\);\s+xrt_managed_home_clear\(&xrl_owner0\);", text)


def check_literal_cache(text: str) -> None:
    # The initializer owns one more reference to the literal of the execution. The append suffix only
    # borrows it, through a local that the first call to reach the runtime append fills.
    assert text.count("xrt_native_literal_keep(") == text.count("xrt_native_literal_borrow(") == 1
    assert "xrt_place_copy_replace(" not in text


def check_values(text: str) -> None:
    """Edges and returns move owners in plain C, without a call or a hook."""
    for word in ("xrl_publish_", "xrt_place_edge_transfer(", "locations->busy", "pending.value", "xrl_edge_",
                 "xrl_return_", "xrl_move_", "XrlLanding_"):
        assert word not in text, word
    assert len(re.findall(r"XrtManagedHeader \*xrl_returned = xrt_managed_home_take\(&xrl_owner\d+\);\s+"
                          r"(?:if \(!xrl_returned\) abort\(\);\s+)?return xrl_returned;", text)) == 7
    # Every transfer on the four loop edges snapshots its source, publishes the owner,
    # and then retires the displaced reference.
    assert len(re.findall(r"XrtManagedHeader \* (v\d+) = xrt_managed_home_take\(&xrl_owner\d+\);\s+"
                          r"(?:int64_t v\d+ = v\d+;\s+)*XrtManagedHeader \*xrl_old0 = (xrl_owner\d+);\s+"
                          r"\2 = \1;\s+(?:v\d+ = v\d+;\s+)*if \(xrl_old0\) xrt_managed_drop\(xrl_old0\);", text)) == 4


def check_held_append(text: str) -> None:
    assert "xrt_managed_frame_enter" not in text and "xrt_native_string_append_place(" not in text
    assert text.count("xrt_managed_home_store(xrl_left, xrt_native_string_append_owned(") == 1


def check_state_consumed(text: str) -> None:
    """The callee adopts neither parameter before its frame and the setup of its text succeed."""
    receiver, = re.findall(r"^static int64_t xrl_f\d+(?:_s)?\([^\n]*XrtManagedHeader \* p0, XrtManagedHeader \* p1, "
                           r"XrtModuleState \* p2\) \{\n(.*?)^}", text, re.MULTILINE | re.DOTALL)
    setup = receiver[:receiver.index("xrt_managed_home_take(&p0)")]
    assert re.search(r"xrt_managed_frame_enter_payload\([^\n]+\);\s+"
                     r"if \(status != XRT_MANAGED_OK\) xrt_fatal_managed\([^\n]+\);\s+"
                     r"xrt_native_string_binding_prepare\([^\n]+\);", setup)
    assert re.findall(r"xrt_managed_home_take\(&p(\d+)\);", receiver) == ["0", "1"]
    assert "xrl_pending" not in receiver and "xrt_managed_drop(p" not in receiver
    assert "xrt_managed_home_clear(&p" not in receiver and "xrt_managed_frame_leave(" in receiver
    assert "xrt_managed_drop(owner); xrt_managed_drop(p1);" not in text


def check_joins(plain: str, borrowed: str) -> None:
    """Only the arm that needs an owner acquires it, and the code after the join does so for itself."""
    assert "xrl_frame" not in plain and "xrt_native_string_append_place(" not in plain
    assert plain.count("XrtManagedHeader *xrl_owner") == 2
    assert plain.index("if (p0 >") < plain.index("xrt_managed_home_store(&xrl_owner0, xrl_kept)")
    assert plain.count("xrt_native_string_append_owned(") == 1
    worker, = re.findall(r"^static int64_t xrl_f\d+\(int64_t p0\) \{\n(.*?)^}", borrowed, re.MULTILINE | re.DOTALL)
    assert worker.count("if (!xrl_frame) {") == 2
    assert worker.index("if (p0 >") < worker.index("if (!xrl_frame) {")


# The frames that a call has at once, and the texts of floats that it makes.
FRAME_PROGRAMS = {"string_owning_parameter": (0, 0), "loop_replaces": (0, 0), "loop_reads": (0, 0),
                  "loop_parameter": (0, 0), "frame_branches": (0, 0), "frame_returns": (0, 0), "frame_growth": (80, 0),
                  "f64_text": (0, 4)}
STATE_PROGRAMS = ("state_scalar", "state_text", "state_panic", "state_consumed")
LOCAL_OWNERS = ("spill_branches", "lengths", "literal_edges", "loop_reads", "loop_branches", "loop_temporary",
                "loop_parameter", "loop_replaces", "phi", "sequential", "literal_cache", "append_snapshots",
                "literal_chunks", "string_owning_parameter", "hello", "join")
SHAPES = {"string_parts_over_64": check_parts_over_64, "spill_branches": check_spill_branches,
          "frame_growth": check_frame_growth, "loop_parameter": check_loop_parameter,
          "literal_cache": check_literal_cache, "values": check_values, "held_append": check_held_append,
          "state_consumed": check_state_consumed}


class Programs:
    """Source programs of the catalogues, with their C and the output that they state."""

    def __init__(self, args, work: Path):
        self.args, self.work = args, work
        self.sources: dict[str, Path] = {}
        self.text: dict[str, str] = {}

    def emit(self, name: str, source: str, *options) -> None:
        self.sources[name] = self.args.source_root / source
        output = self.work / f"{name}.c"
        done = execute([self.args.source_driver, self.sources[name], output, *options], self.work)
        assert (done.returncode, done.stdout, done.stderr) == (0, b"", b""), (name, done)
        self.text[name] = output.read_text(encoding="ascii")

    def emit_all(self, rows) -> None:
        with ThreadPoolExecutor(2) as pool:
            list(pool.map(lambda row: self.emit(*row), rows))

    def output(self, name: str) -> bytes:
        source = self.sources[name]
        spec = json.loads((source.parent / "cases.json").read_text(encoding="utf-8"))[source.stem]
        return spec.get("stdout", "").encode("utf-8")


def add_frames(image: Image, name: str, text: str, frames: int, floats: int, result: str | None) -> None:
    stateful = "xrt_run_standalone_state(" in text
    invoke = result or "int64_t result = 99;\n    xrl_invoke(&result%s);\n    CHECK(!result);" % (
        ", o->state" if stateful else "")
    client = FRAMES_CLIENT.replace("INVOKE", invoke).replace("NEW_STATE", NEW_STATE if stateful else "")
    # A comparison with no frames at all would always hold, which compilers report.
    client = client.replace("CHECK(left - before >= FRAME_COUNT && peak_frames >= FRAME_COUNT);",
                            f"CHECK(left - before >= {frames}u && peak_frames >= {frames}u);" if frames else "(void)before;")
    image.add("frames-" + name, text, client.replace("FLOAT_TEXTS", str(floats)), before=FRAMES)


def refused(program: str, error: bytes, status: int) -> bool:
    """Whether the program ended because the runtime refused memory, at a place in its source."""
    prefix = f"XR_RUN_6002: value operation rejected (status {status}) at ".encode()
    if not error.startswith(b"XR_RUN_6002:"):
        return False
    place = rb"(?:unknown source|[^\r\n]*[\\/]" + program.encode() + rb"\.xr:\d+:\d+-\d+:\d+)\n"
    assert error.startswith(prefix) and re.fullmatch(place, error[len(prefix):]), (program, error)
    return True


def check_limited(image: Image, name: str, output: bytes, panic: bool) -> None:
    """The program ends well with enough memory, and is refused with less, also after its first text."""
    refusals = late = successes = 0
    for limit in [1 << n for n in range(17)] + [0]:
        run = image.run("limited-" + name, limit)
        started = run.stderr.startswith(b"constructed\n")
        error = run.stderr.removeprefix(b"constructed\n")
        if refused(name, error, 8):
            assert limit and run.returncode == 1 and output.startswith(run.stdout), run
            refusals += 1
            late += started
        else:
            assert (run.returncode, run.stdout, error) == (int(panic), output, DIVISION if panic else b""), (limit, run)
            successes += 1
    assert refusals and successes and (panic or late), (name, refusals, successes, late)


def check_state(image: Image, name: str, output: bytes, panic: bool, scalar: bool) -> None:
    every = os.environ.get("XRAY_EVERY_ALLOCATION") == "1"
    for mode, points in ((0, range(17)), (1, range(200) if every else [*range(16), *range(16, 200, 4)])):
        refusals = 0
        for point in points:
            run = image.run(name, mode, point)
            if run.stderr == b"setup-limit":
                assert (mode, run.returncode, run.stdout) == (0, 0, b""), run
            elif refused(name, run.stderr, 3 if mode else 8):
                assert run.returncode == 1 and output.startswith(run.stdout), run
            else:
                assert (run.returncode, run.stdout, run.stderr) == (int(panic), output, DIVISION if panic else b""), run
                break
            refusals += 1
        else:
            raise AssertionError(f"{name}: no point of mode {mode} succeeds")
        # Integers in the state need no allocation while the program runs.
        assert bool(refusals) != (mode == 1 and scalar), (name, mode, refusals)


def main() -> None:
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--source-driver", type=Path, required=True)
    parser.add_argument("--result-driver", type=Path, required=True)
    parser.add_argument("--faults", type=Path, required=True)
    add_arguments(parser)
    args = parser.parse_args()
    work = work_folder(args)
    programs = Programs(args, work)
    owners = "tests/fixtures/lir_cli/string_owners"
    named = sorted({*LOCAL_OWNERS, *FRAME_PROGRAMS, *SHAPES, *STATE_PROGRAMS, "live_at_panic", "join_after_arm",
                    "join_after_borrowing_arm"} - {"hello", "string_owning_parameter", "string_parts_over_64", "f64_text"})
    programs.emit_all([(name, f"{owners}/{name}.xr") for name in named] + [
        ("hello", "demos/01-basics/hello.xr"),
        ("string_owning_parameter", "tests/diff/cases/semantics/string_owning_parameter.xr"),
        ("string_parts_over_64", "tests/diff/cases/limits/string_parts_over_64.xr"),
        ("f64_text", "tests/fixtures/lir_cli/number_conversions/f64_text.xr"),
        ("array_move_lengths", "tests/fixtures/lir_cli/array_lower/array_move_lengths.xr", "--optimize")])
    text = programs.text
    for name, generated in text.items():
        for word in ("({", "XrtString *", "xrt_string_drop(", "xrt_string_append_cursor", "xrt_string_retain("):
            assert word not in generated, (name, word)
    for name in LOCAL_OWNERS:
        check_local_owners(name, text[name])
    for name, check in SHAPES.items():
        check(text[name])
    check_joins(text["join_after_arm"], text["join_after_borrowing_arm"])
    for name in STATE_PROGRAMS:
        assert re.search(r"static const XrtValueImage xrl_value_image\s*=", text[name])
        assert re.search(r"static const XrtModuleLayoutSpec xrl_state_spec\s*=\s*\{\s*&xrl_value_image,", text[name])
        assert "XrtModuleTypeSpec" not in text[name]
        if name == "state_scalar":
            assert "xrt_native_managed_root(" not in text[name] and "xrt_managed_frame_enter" not in text[name]
        else:
            assert "xrt_module_external_owner(" in text[name] and "xrt_place_copy_replace(" in text[name]

    built = {}
    for name, command in {
            "owned": [args.result_driver, work / "owned.c"],
            "cell-text": [args.result_driver, "--frame-cell-result", work / "cell-text.c"],
            "cell-alias": [args.result_driver, "--frame-cell-alias", work / "cell-alias.c"],
            "escaped": [args.faults, "--managed-string", work / "escaped.c"],
            "mixed-state": [args.faults, "--managed-state", work / "mixed-state.c"]}.items():
        # The fault driver also says what it checked on its own.
        done = execute(command, work)
        assert (done.returncode, done.stderr) == (0, b""), (name, done)
        built[name] = (work / f"{name}.c").read_text(encoding="ascii")
    done = execute([args.result_driver, "--constant-branch", work], work)
    assert (done.returncode, done.stdout, done.stderr) == (0, b"", b""), done

    image = Image(args, work, "programs", shared=CHECK, private=True)
    for name, (frames, floats) in FRAME_PROGRAMS.items():
        add_frames(image, name, text[name], frames, floats, None)
    add_frames(image, "cell-text", built["cell-text"], 1, 0, CELL_TEXT)
    add_frames(image, "cell-alias", built["cell-alias"], 1, 0,
               "int64_t result = 99;\n    xrl_invoke(&result);\n    CHECK(result == 5);")
    image.add("literals", text["literal_cache"], LITERALS_CLIENT, before='#include "xray_native_values.h"\n' + LITERALS)
    taken = {"owned": (built["owned"], r'"\303\251\000" "73"', 1),
             "escaped": (built["escaped"], r'"A\000\303\251A\000\303\251"', 1),
             "branch": ((work / "raw.c").read_text(encoding="ascii"), '"kept"', None),
             "constant-branch": ((work / "sccp.c").read_text(encoding="ascii"), '"kept"', None)}
    for name, (generated, expected, references) in taken.items():
        client = TAKEN.replace("EXPECTED", expected)
        # A literal belongs to the execution as well.
        client = client.replace("atomic_load(&kept->references) == REFERENCES && ",
                                f"atomic_load(&kept->references) == {references} && " if references else "")
        image.add("taken-" + name, generated, client)
    image.add("mixed-state", built["mixed-state"],
              "int main(int argc, char **argv) {\n    (void)argc;\n    (void)argv;\n    return xray_lir_entry() != 3311;\n}\n")
    for name in ("values", "live_at_panic"):
        image.add("limited-" + name, text[name], LIMITED_CLIENT, before=LIMITED)
    image.add("held_append", text["held_append"], HELD_CLIENT, before=HELD)
    for name in STATE_PROGRAMS:
        image.add(name, text[name], STATE_CLIENT.replace("SCALAR_MODE", str(int(name == "state_scalar"))), before=STATE)
    image.add("adopted", adopted_program(text["array_move_lengths"]), ADOPTED_CLIENT, before=ADOPTED)
    image.add("failed-write", text["frame_growth"], FAILED_WRITE)
    image.build()

    twice = {"frames-" + name: programs.output(name) * 2 for name in FRAME_PROGRAMS}
    image.run_all({**twice, "frames-cell-text": b"", "frames-cell-alias": b"", "literals": programs.output("literal_cache") * 2,
                   **{"taken-" + name: b"" for name in taken}, "mixed-state": b""})
    for step in (1, 2):
        image.expect("held_append", step, stdout=programs.output("held_append"))
        failed = image.run("held_append", step, "fatal")
        assert failed.returncode == 1 and not failed.stdout and refused("held_append", failed.stderr, 3), failed
    with ThreadPoolExecutor(2) as pool:
        for check in [pool.submit(check_limited, image, "values", programs.output("values"), False),
                      pool.submit(check_limited, image, "live_at_panic", programs.output("live_at_panic"), True),
                      *(pool.submit(check_state, image, name, programs.output(name), name == "state_panic",
                                    name == "state_scalar") for name in STATE_PROGRAMS)]:
            check.result()
    source = programs.sources["array_move_lengths"]
    refusal = f"VXR_RUN_6002: value operation rejected (status 3) at {source}:7:4-7:10\n".encode()
    for mode in (0, 1):
        image.expect("adopted", mode, status=1, stdout=b"7\n", stderr=refusal)
    image.expect("adopted", 2, status=1, stdout=b"7\n", stderr=(
        b"V[Uncaught Panic] E0430: array index out of range: 9223372036854775807 (length 2)\n"))
    image.expect("adopted", 3, stdout=b"7\n3\n")
    (work / "closed").write_bytes(b"")
    with (work / "closed").open("rb") as closed:
        failed = image.run("failed-write", stdout=closed)
    assert failed.returncode == 74 and b"xray: output write failed at " in failed.stderr, failed
    assert b"AFTER_ENTRY" not in failed.stderr and b"EXIT_CALLBACK" not in failed.stderr, failed
    print(f"{len(image.programs)} programs give back what they own")


if __name__ == "__main__":
    raise SystemExit(run_attempt(main))
