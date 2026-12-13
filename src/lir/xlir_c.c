/*
 * xray - Lightweight typed scripting with native concurrency
 * https://www.xray-lang.org
 *
 * Copyright (c) 2026 Xinglei Xu <xingleixu@gmail.com>
 * Licensed under the MIT License
 *
 * xlir_c.c - Direct scalar C calls and parallel SSA edge copies
 *
 * KEY CONCEPT:
 *   Wrapping arithmetic widens to unsigned before operations. Signed
 *   reconstruction uses only representable conversions. I64 division guards
 *   possible zero through the located runtime panic boundary, then selects
 *   the wrapping MIN/-1 result before evaluating signed C operators.
 *   No interpreter frame is emitted.
 */
#include "xlir_c.h"
#include "xlir_verify.h"
#include "xlir_internal.h"
#include "xlir_cfg.h"
#include "xlir_builtin_admission.h"
#include "xlir_state.h"
#include "xlir_state_projection.h"
#include "xlir_pod.h"
#include "shared/xnative_declaration.h"
#include "shared/xerror_codes.h"
#include "xlir_value_layout.h"
#include "xlir_value_homes.h"
#include "xlir_value_image.h"
#include "xray_native_window.h"
#include "xray_native_task.h"
#include "xi_cgen_verify_output.h"
#include "../base/xchecks.h"
#include <inttypes.h>
#include <stdarg.h>
#include <stdio.h>
#include <string.h>
#include "xlir_loop_reads.h"
#include "xlir_held_facts.h"

_Static_assert(XR_LIR_TASK_OWNER_MAX == UINT8_MAX + 1u,
    "LIR local Task owners fit the encoded slot width");
_Static_assert(XRT_TASK_LOCAL_OWNER_MAX == UINT8_MAX + 1u,
    "Native local Task owners fit the encoded slot width");

typedef struct LirCConstructedType {
    XrLirTypeView shape;
    XrLirTypeLayout layout;
    bool step_callable, string_map_callable, status_callable, step_error_checked, step_payload_error, step_tuple_checked, step_owned_tuple;
    uint32_t pod_index;
    char name[32];
} LirCConstructedType;

enum { LIR_C_FUNCTION_VISITED = 1u, LIR_C_FUNCTION_STRING_BINDING = 2u, LIR_C_TASK_WORKER = 4u,
    LIR_C_TASK_BODY = 8u, LIR_C_TASK_FORWARD = 16u, LIR_C_STEP_WORKER = 32u, LIR_C_TASK_CALLER = 64u, LIR_C_CHANNEL_WAIT = 128u,
    LIR_C_CALLED_FROM_ROOT = 256u, LIR_C_NONROOT_USE = 512u, LIR_C_GUARDED_SEND = 1024u, LIR_C_GUARDED_SLEEP = 2048u,
    LIR_C_COMPACT_STEP = 4096u, LIR_C_COMPACT_READY_LEAF = 8192u, LIR_C_GUARDED_AWAIT = 16384u,
    LIR_C_TIMEOUT_ROOT_STEP = 32768u, LIR_C_TASK_SPLIT = 65536u,
    LIR_C_DIRECT_RESULT_TARGET = 131072u, LIR_C_DIRECT_RESULT_PENDING = 262144u,
    LIR_C_PIPE_CALL_TARGET = 524288u, LIR_C_EAGER_RESULT_FRAME = 1048576u,
    LIR_C_SCALAR_REF_SCANNED = 2097152u, LIR_C_SCALAR_REF_LEAF = 4194304u, LIR_C_PENDING = 8388608u,
    LIR_C_LOCAL_OWNER_SLOTS = 16777216u, LIR_C_LANDING_REQUIRED = 33554432u,
    LIR_C_OWNER_RETURN = 67108864u, LIR_C_UNIT_FIELD_TARGET = 134217728u };

/* What a literal is used as; one literal can be both. */
enum { C_LITERAL_BYTES = 1, C_LITERAL_ERROR_METADATA = 2 };
typedef struct LirC {
    const XrLirCRequest *request;
    const XrLirFunction *test_actions;
    uint32_t test_action_count;
    XrLirTestDeadlines test_deadlines;
    const XrLirFunction *json_host_reader;
    const char *export_symbol;
    XrLirCDiagnostic *diagnostic;
    XrLirCStatus status;
    char *text;
    size_t length, capacity;
    uint32_t *closure;
    uint32_t closure_count;
    uint32_t *seen;
    uint8_t *fixed_divisors, *used_literals, *used_map_literals, *callable_used;
    uint32_t task_pc, task_owner_slots;
    struct LirCTaskLive {
        uint32_t birth, last, scope_drop, next_drop;
        uint8_t cell_use;
        bool spilled, parked_aggregate;
    } *task_live;
    uint8_t *task_spills;
    size_t task_row_bytes;
    /* Leaf waits of this task body detach its managed frame instead of
     * leaving it, so every owner stays in place across the suspension. */
    bool task_parks_frame, task_parks_aggregates, resolver, connector, tls_handshakes, pipe_transfers;
    bool track_live_values, task_services;
    bool tasks, channels, atomics, explicit_checkpoint, guarded_await, task_arrays, task_timeouts, iterators;
    /* The entry reaches go(main) or a foreign function that must run on the
     * main thread, so its root stays on the entry thread. */
    bool root_pinned;
    bool literal_set; /* some String literal is kept through the execution's literal table */
    /* Some error reporter names a value image type in its metadata, so the
     * module emits its value image. */
    bool error_metadata;
    uint32_t *literal_locals; /* literal ordinal - 1 -> function whose local for it is declared */
    LirCConstructedType *constructed_types;
    bool step_callables, compact_steps, task_splits, direct_step_results, status_callables, step_staged_results;
    bool unit_step_callers, guarded_i64_step_callers;
    uint32_t constructed_count, pod_count;
    XrLirFunction function;
    XrLirFunctionView view;
    uint32_t block, instruction, scratch;
    XrLirLoopReads loop_reads; /* the function being emitted */
    XrLirHeldFacts held_facts; /* the function being emitted */
    /* Value -> a cached String literal used only as the constant suffix of
     * held appends, created only where a runtime append needs its String. */
    uint8_t *deferred_literals;
    uint32_t *held_slots;      /* held value -> the value whose view locals it uses */
    char *cold;                /* out-of-line paths, placed after the function's blocks */
    size_t cold_length, cold_capacity;
    uint32_t cold_count;       /* labels of out-of-line paths in the function */
    /* Block parameter -> the value its uses name instead, zero for one with
     * its own local; comparisons written as their branch's test. */
    uint32_t *aliases;
    uint8_t *fused;
    /* Owned String -> held in its own C local instead of a Frame slot,
     * because nothing between its definition and release can fail or
     * suspend. */
    uint8_t *owner_local;
    size_t local_owner_count; /* dense C array when nonzero */
    uint32_t string_clear_until; /* last release already emitted in this block */
    bool release_ladder;
    XrLirSource source;
    uint32_t location_count, location_cursor;
    bool runtime, runtime_header, f64, f32, f32_arithmetic, f32_narrow;
    bool sum_projection;
    bool state, arrays, views, displays, tuple_displays, json_displays, maps, sets, i64_refs;
    bool string_values, inline_values, callables, guarded_predicate, cells, binding_forwarding;
    bool recovery_sets; /* the module has a panic handler */
    /* The failure status a drive or a step call jumped to on a failure,
     * whose FAIL_BR places the label; 0 when none is pending. */
    uint32_t driven_failure;
    /* The failure status of the step call being emitted, whose leaves take
     * its failure edge; 0 elsewhere. */
    uint32_t leave_edge;
    /* The current State operation's status and whether its failure branch
     * must emit a target for a jump past the result load. */
    uint32_t state_status;
    bool state_jumped, held_jumped, pending_return;
    bool host_path_pair, host_text_result, host_directory, json_host_result;
    XrLirStateLayout state_layout;
    XrtBillingOwner *value_billing;
    XrLirValueLayouts *value_layouts;
    XrLirOwnershipPlan *ownership;
    XrLirValueHomes **value_homes;
    XrLirValueImage *value_image;
    XrLirStateProjection *state_projection;
    const XrLirValueHomes *homes;
    struct LirCValueTypes *value_types;
    const XrLirHomeEvent **callable_events;
    size_t callable_scope_event;
    const XrLirHomeEvent **cell_events;
    size_t cell_operation_cursor, cell_scope_cursor;
    _Atomic(XrCompileResourceStatus) value_allocation_failure;
    size_t home_edge_block_start;
    /* The next home edge record a selected edge is looked up from. */
    size_t home_edge_cursor;
    size_t string_event_cursor, set_event_cursor;
    size_t array_copy_event_cursor, map_copy_event_cursor, set_copy_event_cursor;
    size_t view_call_cursor, view_event_cursor, landing_call_cursor;
    /* Only a complete, unconditional Array NEW establishes this block fact. */
    uint32_t array_frame_block;
    bool frame_ready; /* all paths to this point have an active frame */
    size_t binding_forward_cursor, array_take_cursor;
    const XrLirHomeEvent *binding_forward_pending;
    /* One-based operand of the call being emitted that its callee runs in
     * this call's result landing, zero otherwise. */
    uint32_t landing_argument;
    /* Text offset where the generated value home helpers are spliced in. */
    size_t value_helper_at;
    bool frame_payload_helper, frame_locations_helper, frame_require_payload_helper;
    /* Text span of a standalone value image, removed when no code names it. */
    size_t value_image_begin, value_image_end;
} LirC;
static void c_values_emit_types(LirC *);
enum { LIR_C_VALUE_DROP = 1u, LIR_C_VALUE_COPY = 2u, LIR_C_VALUE_HOME = 4u, LIR_C_VALUE_REPLACE_SPEC = 8u };
static bool c_value_helper_use(LirC *, uint32_t type, uint8_t uses);
static void c_value_drop_home(LirC *, uint32_t type, const char *payload, size_t offset);
static void c_value_copy_open(LirC *, uint32_t type);
static void c_value_copy_close(LirC *, uint32_t source);
static void c_value_helpers_splice(LirC *);
static void c_value_image_prune(LirC *);
static void c_values_function(LirC *);
static void c_values_declarations(LirC *);
static bool c_values_declare(LirC *, uint32_t);
static bool c_values_instruction(LirC *, const XrLirInstructionView *, uint32_t);
static void c_values_helpers(LirC *);
static void c_values_landing_types(LirC *);
static bool c_values_signature(LirC *, bool);
static bool c_values_status(LirC *, uint32_t);
static void c_values_status_entry(LirC *);
static void c_values_root(LirC *);
static void c_values_json_host_result(LirC *);
static void c_root_unpin(LirC *);
static bool c_values_edge(LirC *, const XrLirEdgeView *, uint32_t, uint32_t, uint32_t);
static void c_values_ensure(LirC *, uint32_t);
static void c_values_ensure_receiving(LirC *, uint32_t, bool);
static void c_runtime_open(LirC *c);
static void c_runtime_close(LirC *c);
static void c_frame_owner(LirC *, size_t);
static void c_frame_owner_clear(LirC *, const char *, size_t);
static void c_frame_home_store(LirC *, size_t);
static void c_frame_home_replace(LirC *, size_t);
static void c_nullable_home_open(LirC *);
static void c_nullable_home_close(LirC *, uint32_t);
static void c_checked_managed_frame(LirC *);
static void c_values_leave(LirC *, uint32_t);
static void c_local_owners(LirC *, bool);
static void c_values_replace_arguments(LirC *, uint32_t);
static void c_edge(LirC *, const XrLirEdgeView *, uint32_t, uint32_t, uint32_t);
static uint32_t c_failure_status(const LirC *);
static void c_leave_pending(LirC *c, const char *indent);
static void c_managed_leave(LirC *, const char *, uint32_t);
static const char *c_exec(LirC *);
static void c_values_literal_keeper(LirC *, const XrLirInstructionView *, uint32_t);
static void c_held_instruction(LirC *, const XrLirInstructionView *, uint32_t);
static void c_values_call_landing(LirC *, uint32_t, uint32_t);
static void c_values_replace_begin(LirC *, uint32_t, uint32_t);
static void c_values_replace_end(LirC *, uint32_t);
static bool c_values_owned_type(LirC *, XrLirType);
static void c_cell_scope_release(LirC *);
static void c_cell_events_prepare(LirC *);
static void c_cell_instruction(LirC *, const XrLirInstructionView *, uint32_t);
static void c_collection_binding_copy(LirC *, uint32_t, uint32_t, uint32_t);
static bool c_binding_forward_begin(LirC *, const XrLirInstructionView *);
static bool c_binding_forward_drop(LirC *, const XrLirInstructionView *);

static void c_error(LirC *c, XrLirCStatus status, const char *message) {
    if (c->status != XR_LIR_C_OK)
        return;
    c->status = status;
    if (c->diagnostic) {
        *c->diagnostic = (XrLirCDiagnostic) {.status = status,
            .function = c->function.id, .block = c->block, .instruction = c->instruction,
            .source = c->source};
        snprintf(c->diagnostic->message, sizeof(c->diagnostic->message), "%s", message);
    }
}
static bool c_resource(LirC *c, XrCompileResourceStatus status) {
    if (status == XR_COMPILE_RESOURCE_OK)
        return c->status == XR_LIR_C_OK;
    XrLirCStatus mapped;
    switch (status) {
        case XR_COMPILE_RESOURCE_OUT_OF_MEMORY: mapped = XR_LIR_C_OUT_OF_MEMORY; break;
        case XR_COMPILE_RESOURCE_MEMORY_LIMIT: mapped = XR_LIR_C_MEMORY_LIMIT; break;
        case XR_COMPILE_RESOURCE_OVERFLOW: mapped = XR_LIR_C_OVERFLOW; break;
        case XR_COMPILE_RESOURCE_CANCELLED: mapped = XR_LIR_C_CANCELLED; break;
        case XR_COMPILE_RESOURCE_DEADLINE: mapped = XR_LIR_C_DEADLINE; break;
        case XR_COMPILE_RESOURCE_CLOCK_FAILURE: mapped = XR_LIR_C_CLOCK_FAILURE; break;
        default: mapped = XR_LIR_C_BAD_ARGUMENT; break;
    }
    c_error(c, mapped, "C emission resource operation failed");
    return false;
}
static bool c_request_poll(LirC *c) {
    if (c->status != XR_LIR_C_OK)
        return false;
    return !c->request->control ||
        c_resource(c, xr_compile_request_control_poll(c->request->control));
}
static void c_bytes(LirC *c, const char *bytes, size_t length) {
    if (c->status != XR_LIR_C_OK)
        return;
    if (length > SIZE_MAX - c->length - 1) {
        c_error(c, XR_LIR_C_OVERFLOW, "C text exceeds machine capacity");
        return;
    }
    size_t required = c->length + length + 1;
    if (required > c->capacity) {
        size_t grown = c->capacity ? c->capacity : 1024;
        while (grown < required && grown <= SIZE_MAX / 2)
            grown *= 2;
        if (grown < required)
            grown = required;
        void *memory = c->text;
        if (!c_resource(c, xr_compile_resources_resize(c->request->resources, &memory, grown)))
            return;
        c->text = memory;
        c->capacity = grown;
    }
    XR_DCHECK(c->capacity >= required, "owned text contains the appended bytes and terminator");
    memcpy(c->text + c->length, bytes, length);
    c->length += length;
    c->text[c->length] = '\0';
}
static void c_text(LirC *c, const char *text) {
    c_bytes(c, text, strlen(text));
}
static void c_format(LirC *c, const char *format, ...) XR_PRINTF_FMT(2, 3);
static void c_format(LirC *c, const char *format, ...) {
    if (c->status != XR_LIR_C_OK)
        return;
    char buffer[256];
    va_list arguments;
    va_start(arguments, format);
    int length = vsnprintf(buffer, sizeof(buffer), format, arguments);
    va_end(arguments);
    if (length < 0 || (size_t) length >= sizeof(buffer)) {
        c_error(c, XR_LIR_C_BUDGET, "C formatting capacity exceeded");
        return;
    }
    c_bytes(c, buffer, (size_t) length);
}
static bool c_managed_leaf(XrLirType type) {
    return xr_lir_channel_endpoint(type) || xr_lir_failure_snapshot(type) || xr_lir_atomic_handle(type) ||
        xr_lir_iterator_handle(type) || type == XR_LIR_STRING || type == XR_LIR_ARRAY || xr_lir_map_element(type) ||
        type == XR_LIR_SET_I64;
}
static const char *c_builtin_type(XrLirType type) {
    if (xr_lir_channel_endpoint(type) || xr_lir_failure_snapshot(type) || xr_lir_atomic_handle(type) ||
        xr_lir_iterator_handle(type)) return "XrtManagedHeader *";
    if (xr_lir_task_handle(type)) return "XrtTaskHandle";
    if (type == XR_LIR_TASK_GROUP) return "XrtTaskScope *";
    if (type == XR_LIR_I64_CELL) return "int64_t *";
    if (type == XR_LIR_I64_REF) return "XrlI64Ref";
    if (type == XR_LIR_FUNCTION_SCOPE) return "uint32_t";
    if (type == XR_LIR_RUNE) return "uint64_t";
    if (type == XR_LIR_ARRAY || xr_lir_map_element(type) || type == XR_LIR_SET_I64) return "XrtManagedHeader *";
    if (type == XR_LIR_STRING_CELL || type == XR_LIR_STRING_REF ||
        type == XR_LIR_ARRAY_CELL || type == XR_LIR_ARRAY_REF ||
        type == XR_LIR_MAP_STRING_I64_CELL || type == XR_LIR_MAP_JSON_CELL || type == XR_LIR_MAP_STRING_I64_REF ||
        type == XR_LIR_SET_I64_CELL || type == XR_LIR_SET_I64_REF) return "XrtPlace";
    static const char *const types[] = {NULL, "void", "_Bool", "int8_t", "int16_t",
        "int32_t", "int64_t", "uint8_t", "uint16_t", "uint32_t", "uint64_t",
        "float", "double", "void *", NULL, "XrtManagedHeader *", NULL,
        "XrtModuleState *", "XrtModuleRef *", NULL, NULL, NULL, NULL, NULL, NULL, NULL, NULL,
        NULL, NULL, NULL};
    return (unsigned) type < sizeof(types) / sizeof(types[0]) ? types[type] : NULL;
}
static unsigned c_width(XrLirType type) {
    XR_DCHECK(type >= XR_LIR_I8 && type <= XR_LIR_U64, "integer has a fixed width");
    unsigned ordinal = type <= XR_LIR_I64 ? (unsigned) (type - XR_LIR_I8)
        : (unsigned) (type - XR_LIR_U8);
    return 8u << ordinal;
}
static uint64_t c_mask(XrLirType type) {
    unsigned width = c_width(type);
    return width == 64 ? UINT64_MAX : (UINT64_C(1) << width) - 1;
}
/* Whether the failure edge ending BLOCK can be taken: a division may fault,
 * a call only when its callee may fail. */
static bool c_failure_live(const LirC *c, const XrLirBlockData *block) {
    if (block->instruction_count < 3) return true;
    const XrLirInstructionView *point = &block->instructions[block->instruction_count - 3].view;
    if (point->op != XR_LIR_CALL || !point->callee) return true;
    return c->request->module->functions[point->callee - 1].may_fail;
}
/* Whether BLOCK, the handler of an INVOKE's error edge, opens by reading the
 * status that edge delivers. */
static bool c_status_handler(const LirC *c, uint32_t block) {
    const XrLirBlockData *data = &c->request->module->functions[c->function.id - 1].blocks[block - 1];
    return data->instruction_count && data->instructions[0].view.op == XR_LIR_FAIL_STATUS;
}
/* Whether a live failure edge reaches the failure landing LANDING. */
static bool c_landing_live(const LirC *c, uint32_t landing) {
    const XrLirFunctionData *f = &c->request->module->functions[c->function.id - 1];
    for (uint32_t b = 0; b < f->block_count; ++b) {
        const XrLirBlockData *block = &f->blocks[b];
        if (!block->instruction_count) continue;
        const XrLirInstructionView *term = &block->instructions[block->instruction_count - 1].view;
        if (term->op == XR_LIR_FAIL_BR && term->edges[1].target == landing && c_failure_live(c, block)) return true;
        if (term->op == XR_LIR_PANIC_ERROR && term->edge_count && term->edges[0].target == landing) return true;
    }
    return false;
}
static void c_function_name(LirC *c, uint32_t id) {
    if (id == c->request->entry.id && c->export_symbol)
        c_text(c, c->export_symbol);
    else if (id == c->request->entry.id && !c->runtime)
        c_text(c, "xray_lir_entry");
    else
        c_format(c, "xrl_f%" PRIu32, id);
}
/* A member of this function's landing chain: its owner is the caller's
 * result landing, never a slot of this function's own Frame. */
static bool c_landing(const LirC *c, uint32_t id) {
    return c->homes && id && id <= c->homes->value_count && c->homes->values[id].landing;
}
static bool c_landing_formal(const LirC *c, uint32_t parameter) {
    return c->homes && c->homes->landing_parameter == parameter + 1;
}
static void c_local_owner_name(LirC *c, size_t slot) {
    XR_CHECK(!c->local_owner_count || slot < c->local_owner_count, "a local owner belongs to its array");
    c_format(c, c->local_owner_count ? "xrl_owner[%zu]" : "xrl_owner%zu", slot);
}
static void c_value(LirC *c, uint32_t id) {
    XR_DCHECK(id && id <= c->view.value_count, "operand belongs to this function");
    if (c->aliases && c->aliases[id]) id = c->aliases[id];
    if (c->owner_local && c->owner_local[id]) {
        c_format(c, "v%" PRIu32, id);
        return;
    }
    if (c_landing(c, id)) {
        c_format(c, "(*(XrlValue_%" PRIu32 " *)(void *)xrl_result.destination)", c->homes->values[id].type);
        return;
    }
    for (uint32_t p = 0; p < c->view.parameter_count; ++p) {
        if (c->view.parameters[p] == id) {
            c_format(c, "p%" PRIu32, p);
            return;
        }
    }
    if (c->homes && c->homes->values[id].literal_borrow) {
        uint32_t origin = c->homes->values[id].stationary_owner;
        const XrLirInstructionView *literal =
            xr_lir_internal_value_definition(&c->request->module->functions[c->function.id - 1], origin ? origin : id);
        XR_CHECK(literal && literal->op == XR_LIR_STRING_LITERAL, "a borrowed literal names its definition");
        c_format(c, "xrl_lit%" PRIu64, literal->bits);
    } else if (c->homes && (c->homes->values[id].owner_count || c->homes->values[id].view_workspace ||
        c->homes->values[id].value_home)) {
        const XrLirValueHome *home = &c->homes->values[id];
        if (c->seen[c->function.id - 1] & LIR_C_LOCAL_OWNER_SLOTS) {
            c_local_owner_name(c, home->first_owner);
            return;
        }
        /* Project only the consumed home; rebuilding every address at each
         * acquisition point makes generated code quadratic in owned values. */
        c_format(c, "(*(XrlValue_%" PRIu32 " *)((unsigned char *)xrl_payload + %zu))", home->type, home->offset);
    } else if (c->homes && c->homes->bindings && c->homes->bindings[id].kind == XR_LIR_HOME_BINDING_LOCAL)
        c_format(c, "(XrtPlace){.frame=xrl_frame, .slot=%zu, .nulls=XRT_PLACE_NONNULL}", c->homes->bindings[id].first_owner);
    else if (c->homes && c->homes->bindings && c->homes->bindings[id].kind == XR_LIR_HOME_BINDING_LANDING)
        c_text(c, "(XrtPlace){.frame=xrl_result.frame, .slot=xrl_result.first_owner, .nulls=XRT_PLACE_NONNULL}");
    else c_format(c, "v%" PRIu32, id);
}
static XrLirType c_value_type(LirC *c, uint32_t id) {
    XrLirType type = XR_LIR_TYPE_INVALID;
    XrLirValue value = {c->request->module, c->function.id, id};
    XrLirStatus status = xr_lir_value_type(c->request->module, value, &type);
    XR_CHECK(status == XR_LIR_OK, "validated C operand has a type");
    return type;
}
/* MSVC accepts at most 64-byte alignment on by-value parameters. Use the
 * same pointer ABI on every host and snapshot the argument at function entry. */
static bool c_indirect_parameter(const LirC *c, XrLirType type) {
    return type >= XR_LIR_TYPE_COUNT && type - XR_LIR_TYPE_COUNT < c->constructed_count &&
        c->constructed_types[type - XR_LIR_TYPE_COUNT].layout.alignment > 64;
}
static void c_call_argument(LirC *c, XrLirType formal, uint32_t actual) {
    if (c_indirect_parameter(c, formal)) c_text(c, "&");
    if (formal != XR_LIR_I64_REF || c_value_type(c,actual) == XR_LIR_I64_REF) {
        c_value(c,actual); return;
    }
    if (c_value_type(c,actual) == XR_LIR_STATE_REF) {
        c_format(c,"(XrlI64Ref){(int64_t *)xrl_access%" PRIu32 ".payload, xrl_access%" PRIu32
            ".reference}",actual,actual);
    } else {
        c_text(c,"(XrlI64Ref){.address="); c_value(c,actual); c_text(c,"}");
    }
}
/* Each consumed argument leaves the caller's slot before the call, so the
 * callee's adopted owner is the only record of that reference. */
static void c_consumed_arguments_begin(LirC *c, const XrLirFunctionView *callee, const XrLirInstructionView *v) {
    if (!callee->consumed_parameter_count) return;
    c_text(c, "    {\n");
    for (uint32_t k = 0; k < callee->consumed_parameter_count && c->status == XR_LIR_C_OK; ++k) {
        uint32_t a = callee->consumed_parameters[k];
        if (a + 1 == c->landing_argument) continue;
        const XrLirValueHome *home = c->homes ? &c->homes->values[v->operands[a]] : NULL;
        if (!home || home->owner_count != 1 || home->parameter) {
            c_error(c, XR_LIR_C_INVALID_LIR, "consumed argument has no single owner home");
            return;
        }
        c_format(c, "    XrtManagedHeader *xrl_moved%" PRIu32 " = xrt_managed_home_take(", a);
        c_frame_owner(c, home->first_owner); c_text(c, ");\n");
    }
}
static void c_consumed_argument(LirC *c, const XrLirFunctionView *callee, const XrLirInstructionView *v, uint32_t a) {
    if (xr_lir_function_consumes(callee, a)) c_format(c, "xrl_moved%" PRIu32, a);
    else c_call_argument(c, callee->parameter_types[a], v->operands[a]);
}
static void c_consumed_arguments_end(LirC *c, const XrLirFunctionView *callee) {
    if (callee->consumed_parameter_count) c_text(c, "    }\n");
}
static bool c_slice_type(const LirC *c, XrLirType type) {
    return type >= XR_LIR_TYPE_COUNT && type - XR_LIR_TYPE_COUNT < c->constructed_count &&
        c->constructed_types[type - XR_LIR_TYPE_COUNT].shape.kind == XR_LIR_TYPE_SLICE;
}
static bool c_located(const XrLirSource *source) {
    return source->path && source->path_length && source->line && source->column;
}
static bool c_scalar(LirC *, XrLirType);
static void c_visit(LirC *, uint32_t);
static bool c_cell_type(const LirC *c, XrLirType type, XrLirCellType *cell) {
    return xr_lir_cell_value_type(c->request->module,type,cell);
}
static bool c_cell_point(LirC *c, const XrLirInstructionView *v) {
    if (v->op == XR_LIR_CELL_NEW || v->op == XR_LIR_FUNCTION_BIND || v->op == XR_LIR_FUNCTION_SCOPE_LEAVE)
        return v->result && c_cell_type(c,v->type,NULL);
    return (v->op == XR_LIR_CELL_READ || v->op == XR_LIR_CELL_WRITE || v->op == XR_LIR_MAP_BORROW ||
        v->op == XR_LIR_VALUE_RETAIN || v->op == XR_LIR_VALUE_DROP) && v->operand_count &&
        c_cell_type(c,c_value_type(c,v->operands[0]),NULL);
}
#include "xlir_c_fixed.inc.c"
#include "xlir_c_scalar_forms.inc.c"
static void c_parameter(LirC *c, uint32_t p) {
    XrLirType type = c->view.parameter_types[p];
    if (c_indirect_parameter(c, type))
        c_format(c, "const %s *arg%" PRIu32, c_type(c, type), p);
    else
        c_format(c, "%s p%" PRIu32, c_type(c, type), p);
}
static void c_status_leave(LirC *c, const char *indent);
#include "xlir_c_nullable.inc.c"
static bool c_task_step(const LirC *c, uint32_t id);
/* A step called directly that left with a failure passes it on. */
static void c_child_failed(LirC *c) {
    c_text(c, "      if (child.failed) {\n");
    c_leave_pending(c, "        ");
    c_text(c, "      }\n");
}
/* Leaves with the failure of task result RESULT, if it has one. GUARD, when
 * present, rules out the results that cannot fail without a call. */
static void c_result_check(LirC *c, const char *indent, const char *guard, const char *result, uint32_t site) {
    if (guard)
        c_format(c, "%sif ((%s) && xrt_native_task_result_status(%s, %" PRIu32 ")) {\n", indent, guard, result, site);
    else c_format(c, "%sif (xrt_native_task_result_status(%s, %" PRIu32 ")) {\n", indent, result, site);
    char inner[32];
    snprintf(inner, sizeof(inner), "%s    ", indent);
    c_leave_pending(c, inner);
    c_format(c, "%s}\n", indent);
}
/* Leaves with the failure the execution holds after a status-form call. */
static void c_status_leave(LirC *c, const char *indent) {
    c_format(c, "%sif (%s->status != XRT_STATUS_OK) {\n", indent, c_exec(c));
    char inner[32];
    snprintf(inner, sizeof(inner), "%s    ", indent);
    c_leave_pending(c, inner);
    c_format(c, "%s}\n", indent);
}
/* Complete a failed managed operation before any success publication. */
static void c_managed_leave(LirC *c, const char *status, uint32_t source) {
    c_format(c, " { (void)xrt_fail_managed(%s, %s, ", c_exec(c), status);
    if (source) c_format(c, "UINT32_C(%" PRIu32 ")", source);
    else c_text(c, "0");
    c_text(c, ");\n");
    c_leave_pending(c, "        ");
    c_text(c, "    }\n");
}
/* Leaves with a cancellation that is due at this checkpoint. */
static void c_checkpoint(LirC *c, const char *indent, uint32_t site) {
    c_format(c, "%sif (xrt_native_task_checkpoint_status(%" PRIu32 ")) {\n", indent, site);
    char inner[32];
    snprintf(inner, sizeof(inner), "%s    ", indent);
    c_leave_pending(c, inner);
    c_format(c, "%s}\n", indent);
}
static bool c_recovery_function(const LirC *c);
static bool c_task_boundary(const LirC *c, const XrLirInstructionView *v);
/* The value type table is defined with the value helpers below. */
static const XrtValuePlanSpec *c_value_type_spec(const LirC *c, uint32_t type);
#include "xlir_c_callable.inc.c"
static bool c_export_type(XrLirType type) {
    return (type >= XR_LIR_UNIT && type <= XR_LIR_U64) || type == XR_LIR_F64;
}
static bool c_scalar(LirC *c, XrLirType type) {
    if (c->export_symbol && !c_export_type(type)) {
        c_error(c, XR_LIR_C_UNSUPPORTED, "scalar export requires ordinary scalar values");
        return false;
    }
    XrLirTypeView shape = {0};
    XrLirCellType cell;
    if (c_cell_type(c,type,&cell)) {
        c->runtime = c->cells = true;
        c->maps |= cell.payload == XR_LIR_MAP_STRING_I64;
        return true;
    }
    if (type == XR_LIR_FUNCTION_SCOPE || c_callable_type(c,type,NULL)) {
        c->callables = true;
        return true;
    }
    if (type == XR_LIR_VIEW_FRAME || type == XR_LIR_VIEW_CELL ||
        type == XR_LIR_SLICE_I64 ||
        (type >= XR_LIR_TYPE_COUNT && xr_lir_type_view(c->request->module, type, &shape) == XR_LIR_OK &&
            (shape.kind == XR_LIR_TYPE_CALLABLE || shape.kind == XR_LIR_TYPE_CELL))) {
        char message[128];
        snprintf(message, sizeof(message), "value type %" PRIu32 " has no bound target C execution interface", type);
        c_error(c, XR_LIR_C_UNSUPPORTED, message);
        return false;
    }
    if (!c_type(c, type))
        c_error(c, XR_LIR_C_UNSUPPORTED, "C backend requires integer, bool, unit, f64 transport or data pointer types");
    c->f64 |= type == XR_LIR_F64;
    c->f32 |= type == XR_LIR_F32;
    c->string_values |= type == XR_LIR_STRING || type == XR_LIR_STRING_CELL || type == XR_LIR_STRING_REF;
    c->state |= type == XR_LIR_STATE || type == XR_LIR_STATE_REF;
    c->arrays |= type == XR_LIR_ARRAY || type == XR_LIR_ARRAY_CELL || type == XR_LIR_ARRAY_REF;
    c->maps |= xr_lir_map_value_type(c->request->module,type) || type == XR_LIR_MAP_STRING_I64_CELL || type == XR_LIR_MAP_STRING_I64_REF;
    c->sets |= type == XR_LIR_SET_I64 || type == XR_LIR_SET_I64_CELL || type == XR_LIR_SET_I64_REF;
    c->views |= c_slice_type(c, type);
    c->i64_refs |= type == XR_LIR_I64_REF;
    c->runtime |= c->string_values || c->state || c->arrays || c->views || c->maps || c->sets || c->i64_refs;
    return c->status == XR_LIR_C_OK;
}
static bool c_runtime_call(LirC *c, const XrLirInstructionView *v) {
    if (v->op != XR_LIR_CALL)
        return false;
    XrLirFunction callee = {c->request->module, v->callee};
    XrLirFunctionView view;
    xr_lir_function_view(c->request->module, callee, &view);
    return view.kind == XR_LIR_FUNCTION_EXTERNAL &&
        view.extern_kind != XR_LIR_EXTERN_STDLIB_MATH_LERP;
}
/* One runtime entry per registered external kind. Every entry also receives
 * the trailing source-location id the call emitter appends; a kind without an
 * entry must fail the emission instead of borrowing another entry's name. */
static const char *c_external_name(XrLirExternKind kind) {
    switch (kind) {
    case XR_LIR_EXTERN_ASSERT_CONDITION: return "xrt_assert_check";
    default: {
        const char *host_name = xr_lir_host_external(kind).name;
        return host_name ? host_name : xr_lir_math_external(kind).name;
    }
    }
}
static bool c_display_point(LirC *, const XrLirInstructionView *);
static bool c_string_binding_point(LirC *c, const XrLirInstructionView *v) {
    uint32_t role = xr_lir_string_role(c->request->module, v);
    if (role > XR_LIR_STRING_OP_APPEND_OWNED && role < XR_LIR_STRING_OP_END) return true;
    if (v->op == XR_LIR_CELL_NEW) return v->type == XR_LIR_STRING_CELL;
    if (v->op == XR_LIR_STRING_CELL_DROP) return true;
    return (v->op == XR_LIR_CELL_READ || v->op == XR_LIR_CELL_WRITE ||
        v->op == XR_LIR_STATE_READ || v->op == XR_LIR_STATE_WRITE) && v->operand_count &&
        xr_lir_string_binding(c->request->module,
            (XrLirValue){c->request->module, c->function.id, v->operands[0]});
}
static bool c_status_result_point(LirC *c, XrLirType type) {
    /* Status calls and returns reserve source IDs before value homes exist. */
    const XrLirModule *module = c->request->module;
    XrLirTypeView shape;
    if (type < XR_LIR_TYPE_COUNT || xr_lir_type_view(module, type, &shape) != XR_LIR_OK)
        return c_values_owned_type(c, type);
    if (shape.kind == XR_LIR_TYPE_TUPLE) {
        const XrLirRecordField *fields = NULL;
        uint32_t count = 0;
        if (xr_lir_aggregate_fields(module, type, &fields, &count) == XR_LIR_OK)
            for (uint32_t i = 0; i < count; ++i)
                if (fields[i].type == XR_LIR_ARRAY) return true;
    }
    return shape.kind == XR_LIR_TYPE_RECORD || shape.kind == XR_LIR_TYPE_JSON_SCALAR_MAP ||
        xr_lir_record_map_element(module, type) ||
        (shape.kind == XR_LIR_TYPE_NULLABLE && xr_lir_invoke_nominal_payload_type(module, shape.element)) ||
        xr_lir_json_scalar_type(module, type) || xr_lir_invoke_owned_sum_type(module, type) ||
        c_values_owned_type(c, type);
}
static bool c_string_point(LirC *c, const XrLirInstructionView *v) {
    if (c_string_binding_point(c, v) || c_display_point(c, v) || xr_lir_string_role(c->request->module, v) ||
        xr_lir_range_point(c->request->module, v)) return true;
    if (xr_lir_typed_invoke(v->op)) return c_status_result_point(c, v->type);
    if ((v->op == XR_LIR_RET || v->op == XR_LIR_RETURN_ERROR) && c->view.error &&
        c_status_result_point(c, c->view.result))
        return true;
    if (v->op == XR_LIR_BR && v->edges[0].argument_count &&
        c_value_type(c, v->edges[0].arguments[0]) == XR_LIR_STRING)
        return true;
    if (v->op == XR_LIR_STRING_LITERAL || v->op == XR_LIR_STRING_I64 || v->op == XR_LIR_STRING_F64 ||
        v->op == XR_LIR_STRING_RUNE || v->op == XR_LIR_STRING_CONCAT ||
        v->op == XR_LIR_STRING_SLICE || v->op == XR_LIR_STRING_REPLACE ||
        v->op == XR_LIR_STRING_RETAIN ||
        v->op == XR_LIR_PRINT || v->op == XR_LIR_STRING_LEN || v->op == XR_LIR_STRING_BYTE_LEN ||
        v->op == XR_LIR_I64_TRY_PARSE || v->op == XR_LIR_F64_TRY_PARSE || v->op == XR_LIR_BOOL_TRY_PARSE ||
        v->op == XR_LIR_STRING_EQUAL || v->op == XR_LIR_STRING_INDEX_OF || v->op == XR_LIR_STRING_TEST ||
        v->op == XR_LIR_STRING_ORDER ||
        v->op == XR_LIR_STRING_LAST_INDEX_OF || v->op == XR_LIR_UNICODE_PROPERTY_ID ||
        v->op == XR_LIR_ASSERT_CONDITION ||
        v->op == XR_LIR_HOST_PATH_BOOL || v->op == XR_LIR_HOST_STRING_QUERY || v->op == XR_LIR_NET_UDP_PEER_HOST ||
        v->op == XR_LIR_STRING_DROP) return true;
    return (v->op == XR_LIR_CELL_NEW && v->type == XR_LIR_STRING_CELL) ||
        (v->op == XR_LIR_CELL_READ && v->type == XR_LIR_STRING) ||
        (v->op == XR_LIR_CELL_WRITE && c_value_type(c, v->operands[0]) == XR_LIR_STRING_CELL);
}
static uint32_t c_block_group(const LirC *c, const XrLirFunctionData *f, uint32_t b) {
    (void)f;
    return xr_lir_internal_block_group(c->request->module, c->function.id, b);
}

static uint32_t c_current_group(const LirC *c) {
    return c_block_group(c, &c->request->module->functions[c->function.id - 1], c->block - 1);
}

static const char *c_execution_flags(const LirC *c) {
    return c->track_live_values ? "XRT_EXECUTION_TRACK_LIVE_VALUES" : "0";
}

static const char *c_task_runtime(const LirC *c) {
    return c->tasks || c->task_services || c->channels || c->atomics || c->connector ||
        c->host_text_result || c->host_directory || c->test_deadlines.count ?
        "xrt_task_runtime()" : "NULL";
}

static void c_array_require(LirC *c, uint32_t source);
static void c_binding_require(LirC *c, uint32_t source);
#include "xlir_c_state.inc.c"
#include "xlir_c_array.inc.c"
static void c_integer(LirC *c, const XrLirInstructionView *v);
#include "xlir_c_array_held.inc.c"
#include "xlir_c_map.inc.c"
#include "xlir_c_set.inc.c"
#include "xlir_c_record.inc.c"
static bool c_sum_point(const XrLirInstructionView *);
static bool c_sum_location_point(LirC *, const XrLirInstructionView *);
static void c_sum_instruction(LirC *, const XrLirInstructionView *, uint32_t);
static bool c_owner_locals(LirC *);
static bool c_strict_utf8_function(const LirC *c, uint32_t id) {
    return c->request->module->functions[id - 1].strict_utf8;
}
static void c_owned_source(LirC *c, uint32_t source) {
    if (!source && c_strict_utf8_function(c, c->function.id)) c_text(c, "xrl_call_source");
    else c_format(c, "UINT32_C(%" PRIu32 ")", source);
}
#include "xlir_c_view.inc.c"
#include "xlir_c_display.inc.c"
#include "xlir_c_string_library.inc.c"
static void c_visit(LirC *c, uint32_t id) {
    XR_DCHECK(id && id <= xr_lir_function_count(c->request->module), "valid callee");
    if (!(c->seen[id - 1] & LIR_C_FUNCTION_VISITED)) {
        XR_DCHECK(c->closure_count < xr_lir_function_count(c->request->module),
                  "each closure function enters the queue once");
        c->seen[id - 1] |= LIR_C_FUNCTION_VISITED;
        c->closure[c->closure_count++] = id;
    }
}
static bool c_has_division(LirC *c) {
    for (uint32_t b = 0; b < c->view.block_count && c->status == XR_LIR_C_OK; ++b) {
        XrLirBlock block;
        XrLirBlockView view;
        xr_lir_block_at(c->request->module, c->function, b, &block);
        xr_lir_block_view(c->request->module, block, &view);
        c->block = block.id;
        if (!c_request_poll(c))
            return false;
        for (uint32_t i = 0; i < view.instruction_count && c->status == XR_LIR_C_OK; ++i) {
            XrLirInstructionView v;
            xr_lir_instruction_view(c->request->module, block, i, &v);
            if (v.op == XR_LIR_DIV || v.op == XR_LIR_REM)
                return true;
        }
    }
    return false;
}
/* SSA verification already supplies unique definitions and dominance. Facts
 * are local to this function and never inferred through aliases or edges. */
static void c_prepare_divisors(LirC *c) {
    c->block = c->instruction = 0;
    c->source = (XrLirSource) {0};
    xr_compile_resources_free(c->fixed_divisors);
    c->fixed_divisors = NULL;
    if (!c_has_division(c) || c->status != XR_LIR_C_OK)
        return;
    void *facts = NULL;
    if (!c_resource(c, xr_compile_resources_calloc(c->request->resources,
                                                  (size_t)c->view.value_count + 1, 1, &facts)))
        return;
    c->fixed_divisors = facts;
    for (uint32_t b = 0; b < c->view.block_count && c->status == XR_LIR_C_OK; ++b) {
        XrLirBlock block;
        XrLirBlockView view;
        xr_lir_block_at(c->request->module, c->function, b, &block);
        xr_lir_block_view(c->request->module, block, &view);
        c->block = block.id;
        if (!c_request_poll(c))
            return;
        for (uint32_t i = 0; i < view.instruction_count && c->status == XR_LIR_C_OK; ++i) {
            XrLirInstructionView v;
            xr_lir_instruction_view(c->request->module, block, i, &v);
            if (v.op == XR_LIR_CONST && v.type == XR_LIR_I64 && v.bits)
                c->fixed_divisors[v.result] = 1;
        }
    }
}
static bool c_arithmetic_point(const LirC *c, const XrLirInstructionView *v) {
    return v->op == XR_LIR_ARITHMETIC_PANIC || v->op == XR_LIR_FTOI ||
        v->op == XR_LIR_RUNE_FROM_I64 || v->op == XR_LIR_RUNE_IS_WHITESPACE ||
        v->op == XR_LIR_RUNE_IS_LETTER ||
        v->op == XR_LIR_RUNE_IS_NUMBER ||
        v->op == XR_LIR_RUNE_IS_ALPHANUMERIC ||
        ((v->op == XR_LIR_DIV || v->op == XR_LIR_REM) &&
        c->fixed_divisors && !c->fixed_divisors[v->operands[1]]);
}
/* A linked scalar leaf has no execution owner to receive a guest fault.
 * Close the admissible instruction set before ordinary C admission. */
static bool c_export_instruction(XrLirOp op) {
    switch (op) {
        case XR_LIR_CONST: case XR_LIR_ADD: case XR_LIR_SUB: case XR_LIR_MUL:
        case XR_LIR_NEG: case XR_LIR_BIT_AND: case XR_LIR_BIT_OR: case XR_LIR_BIT_XOR:
        case XR_LIR_SHL: case XR_LIR_SHR: case XR_LIR_ICMP: case XR_LIR_INTCAST:
        case XR_LIR_FADD: case XR_LIR_FSUB: case XR_LIR_FMUL: case XR_LIR_FNEG:
        case XR_LIR_FCMP: case XR_LIR_ITOF:
        case XR_LIR_CALL: case XR_LIR_BR: case XR_LIR_CONDBR: case XR_LIR_RET:
        /* A live failure edge needs the runtime, which the closure refuses. */
        case XR_LIR_FAIL_STATUS: case XR_LIR_FAIL_BR: case XR_LIR_FAIL_RETURN: case XR_LIR_FAIL_DOUBLE:
            return true;
        default:
            return false;
    }
}
static void c_path(LirC *, const XrLirSource *);
static const char *c_task_owner_kind(XrLirType type) {
    if (type == XR_LIR_ARRAY) return "XRT_TASK_ARRAY_I64";
    return type == XR_LIR_STRING ? "XRT_TASK_STRING" : NULL;
}
static const char *c_step_owner_kind(const LirC *c, XrLirType type, XrLirType element) {
    if (xr_lir_class_storage(c->request->module, type) == XR_NATIVE_DECLARATION_NET_CONN_STORAGE)
        return "XRT_TASK_NET_SOCKET";
    if (xr_lir_nullable_array_element(c->request->module, type) == XR_LIR_U8)
        return "XRT_TASK_NULLABLE_ARRAY_U8";
    if (xr_lir_capture_result_type(c->request->module, type)) return "XRT_TASK_NULLABLE_CAPTURE";
    if (xr_lir_exec_result_optional(c->request->module, type)) return "XRT_TASK_NULLABLE_EXEC_RESULT";
    if (type == XR_LIR_ARRAY && element == XR_LIR_STRING) return "XRT_TASK_ARRAY_STRING";
    return c_task_owner_kind(type);
}

/* A result is installed only after the receive (and any consuming await)
 * has succeeded. Class results also validate the previous backing. */
static void c_task_nullable_receive(LirC *c, uint32_t value, const char *receive, const char *result,
    bool borrowed, bool class_result, uint32_t site) {
    c_nullable_home_open(c);
    c_format(c, "%s(%s, %s", receive, result, borrowed ? "true" : "false");
    if (class_result) {
        c_format(c, ", &xrl_value_image, %u, *", c->homes->values[value].type);
        c_frame_owner(c, c->homes->values[value].first_owner);
    }
    c_format(c, ", %u);\n", site);
}
#include "../xir/xxir_prelude_identity.h"
static bool c_test_deadline_guard(const LirC *c, const XrLirInstructionView *v) {
    if (!xr_lir_test_deadlines_include(c->test_deadlines, c->function.id) ||
        (v->op != XR_LIR_TASK_BEGIN_CANCEL_UNWIND && v->op != XR_LIR_TASK_RAISE_CANCEL)) return false;
    const XrLirFunctionData *body = &c->request->module->functions[c->function.id - 1];
    return !body->test_deadline_guarded || xr_lir_test_deadline_guard(v->op, v->bits);
}

#include "xlir_c_tasks.inc.c"
static void c_admit_instruction(LirC *c, const XrLirInstructionView *v) {
    if (xr_lir_test_deadline_guard(v->op, v->bits) && !c_test_deadline_guard(c, v)) {
        c_error(c, XR_LIR_C_UNSUPPORTED, "automatic deadline guard requires its selected test action");
        return;
    }
    if (!c_request_poll(c))
        return;
    if (v->op == XR_LIR_GUARDED_CLASS_SLOT_READ && v->type != XR_LIR_I64)
        c->seen[c->function.id - 1] |= LIR_C_EAGER_RESULT_FRAME;
    if (v->callee && v->callee <= c->request->module->function_count) {
        bool root_call = c->function.id == c->request->entry.id && (v->op == XR_LIR_CALL ||
            (v->op == XR_LIR_INVOKE && c->request->module->functions[v->callee - 1].initializer_module));
        c->seen[v->callee - 1] |= root_call ? LIR_C_CALLED_FROM_ROOT : LIR_C_NONROOT_USE;
        if (v->op != XR_LIR_CALL) c->seen[v->callee - 1] |= LIR_C_LANDING_REQUIRED;
    }
    if (xr_lir_instruction_needs_main(c->request->module, v)) c->root_pinned = true;
    /* These synchronous operations also use task storage or cancellation.
     * They do not by themselves turn the function into a task step. */
    switch (v->op) {
    case XR_LIR_HOST_ONCE_GATE:
    case XR_LIR_HOST_OPTIONAL_STRING_QUERY: case XR_LIR_HOST_STRING_QUERY:
    case XR_LIR_HOST_PATH_BOOL: case XR_LIR_HOST_PATH_CLASS: case XR_LIR_HOST_CHDIR: case XR_LIR_HOST_CHMOD:
    case XR_LIR_HOST_ENVIRONMENT_EDIT: case XR_LIR_HOST_ENVIRONMENT_SNAPSHOT:
    case XR_LIR_HOST_PROCESS_SPAWN: case XR_LIR_HOST_EXEC_SHELL_SPAWN: case XR_LIR_HOST_PROCESS_TRY_WAIT:
    case XR_LIR_HOST_PROCESS_SIGNAL: case XR_LIR_HOST_PIPE_OPEN: case XR_LIR_HOST_PIPE_CLOSE:
    case XR_LIR_HOST_PIPE_CLEANUP_CLOSE: case XR_LIR_HOST_PIPE_CLEANUP_FINISH:
        c->task_services = true;
        break;
    default: break;
    }
    if (c->export_symbol && !c_export_instruction(v->op)) {
        c_error(c, XR_LIR_C_UNSUPPORTED, "scalar export requires a runtime-free call closure");
        return;
    }
    if (v->op == XR_LIR_SCOPE_BEGIN || v->op == XR_LIR_SCOPE_JOIN) {
        const XrLirModule *m = c->request->module;
        const XrLirFunctionData *f = &m->functions[c->function.id - 1];
        uint32_t role = f->blocks[c->block - 1].cleanup->frontier;
        uint32_t registering = m->functions[role - 1].cleanup_registration;
        /* The join owns every body failure until the member drain ends.
         * Only its verified landing can run the enclosing cleanups. */
        bool guarded = v->op == XR_LIR_SCOPE_BEGIN ? v->bits == XR_LIR_SCOPE_CHECKED || f->recovered :
            f->recovered && (xr_lir_await_landed(v) || xr_lir_await_error(v));
        if ((f->blocks[registering - 1].cleanup->frontier && !guarded) || f->cleanup_owner) {
            c_error(c, XR_LIR_C_UNSUPPORTED, "native task scope with outer cleanup obligations");
            return;
        }
    }
    if (v->op == XR_LIR_SCOPED_GO && !xr_lir_task_mixed_parameters(c->request->module, v->operand_count - 1,
        c->request->module->functions[v->callee - 1].parameter_types)) {
        for (uint32_t a = 1; a < v->operand_count; ++a) {
            if (c_value_type(c, v->operands[a]) == XR_LIR_I64 ||
                (v->operand_count == 2 && xr_lir_channel_endpoint(c_value_type(c,v->operands[a])))) continue;
            c_error(c, XR_LIR_C_UNSUPPORTED, "native scope member requires scalar arguments");
            return;
        }
    }
    c_scalar(c, v->type);
    if (c_cell_point(c,v)) {
        c->runtime = c->cells = true;
        if (c_located(&v->source)) {
            if (c->location_count == UINT32_MAX) c_error(c,XR_LIR_C_OVERFLOW,"C source inventory overflows");
            else ++c->location_count;
        }
        return;
    }
    if (v->op == XR_LIR_RET && v->operand_count && c_callable_type(c,c->view.result,NULL)) {
        XrLirCallableValueFact returned;
        if (!c_callable_fact(c,v->operands[0],&returned)) return;
        if (returned.transport != XR_LIR_CALLABLE_TRANSPORT_OWNED && returned.transport != XR_LIR_CALLABLE_TRANSPORT_BORROW) {
            c_error(c,XR_LIR_C_UNSUPPORTED,"Frame environment cannot escape its native activation"); return;
        }
    }
    if (v->op == XR_LIR_FUNCTION_REF) {
        for (uint32_t p = 0; p < v->operand_count; ++p) {
            XrLirType capture = c_value_type(c,v->operands[p]);
            if (capture == XR_LIR_STRING_CELL || capture == XR_LIR_STRING_REF) {
                c_error(c,XR_LIR_C_UNSUPPORTED,"String binding captures require an independent lifetime contract"); return;
            }
        }
    }
    if (c_callable_point(c,v)) {
        if (c_located(&v->source)) {
            if (c->location_count == UINT32_MAX) c_error(c,XR_LIR_C_OVERFLOW,"C source inventory overflows");
            else ++c->location_count;
        }
        (void)c_callable_admit(c,v); return;
    }
    if (c_callable_type(c,v->type,NULL) && v->op != XR_LIR_CALL && v->op != XR_LIR_STATE_READ &&
        v->op != XR_LIR_SUM_GET) {
        c_error(c,XR_LIR_C_UNSUPPORTED,"callable result requires owned environment transport"); return;
    }
    uint32_t string_role = xr_lir_string_role(c->request->module, v);
    if (string_role && (string_role < XR_LIR_STRING_OP_APPEND_OWNED || string_role >= XR_LIR_STRING_OP_END)) {
        c_error(c, XR_LIR_C_UNSUPPORTED, "String operation has no target execution binding");
        return;
    }
    if (v->op == XR_LIR_FUNCTION_REF || v->op == XR_LIR_CALL_INDIRECT || v->op == XR_LIR_FUNCTION_WEAKEN ||
        v->op == XR_LIR_FUNCTION_SCOPE_ENTER || v->op == XR_LIR_FUNCTION_SCOPE_LEAVE || v->op == XR_LIR_FUNCTION_BIND ||
        ((v->op == XR_LIR_CELL_NEW || v->op == XR_LIR_CELL_READ || v->op == XR_LIR_CELL_WRITE) &&
            !c_array_point(c, v) && !c_map_point(c, v) && !c_set_point(c,v) && !c_string_binding_point(c, v) &&
            !c_class_ref_point(c, v))) {
        c_error(c, XR_LIR_C_UNSUPPORTED, "value operation has no bound target C execution interface"); return;
    }
    if (c_string_point(c, v) || c_state_point(v) || c_array_point(c, v) || c_map_point(c, v) || c_set_point(c,v) || c_record_point(v) || c_view_point(c, v) ||
        c_nullable_managed_point(c, v) || c_class_ref_point(c, v) ||
        (v->op == XR_LIR_FIXED_ARRAY_GET || v->op == XR_LIR_FIXED_ARRAY_UPDATE || v->op == XR_LIR_NULLABLE_UNWRAP)) {
        c->runtime = true;
        if (c_located(&v->source)) {
            if (c->location_count == UINT32_MAX)
                c_error(c, XR_LIR_C_UNSUPPORTED, "source map cannot represent another nonzero ID");
            else ++c->location_count;
        }
    }
    if (c_display_point(c, v)) {
        c->displays = true;
        XrLirType type = c_value_type(c, v->operands[0]);
        c->tuple_displays |= xr_lir_tuple_display_type(c->request->module, type);
        c->json_displays |= xr_lir_json_scalar_type(c->request->module, type);
        return;
    }
    if (xr_lir_range_point(c->request->module, v)) return;
    if (c_record_point(v)) {
        if (v->op == XR_LIR_CLASS_I64_REF_CALL) {
            c_visit(c, v->callee);
            if (v->type == XR_LIR_UNIT) c->seen[v->callee - 1] |= LIR_C_UNIT_FIELD_TARGET;
        }
        c->host_directory |= v->op == XR_LIR_HOST_DIRECTORY || v->op == XR_LIR_HOST_DIRECTORY_CLEANUP_CLOSE ||
            v->op == XR_LIR_HOST_DIRECTORY_CLEANUP_POLL ||
            (v->op >= XR_LIR_HOST_DIRECTORY_FRAME && v->op <= XR_LIR_HOST_DIRECTORY_FAIL);
        return;
    }
    if (c_sum_point(v)) {
        /* A tag check can call the managed failure helper even for a
         * scalar-only union whose projection needs no source location. */
        c->sum_projection |= v->op == XR_LIR_SUM_GET || v->op == XR_LIR_SUM_TAKE;
        if (c_sum_location_point(c, v)) {
            c->runtime = true;
            if (c_located(&v->source)) {
                if (c->location_count == UINT32_MAX)
                    c_error(c, XR_LIR_C_OVERFLOW, "source location count exceeds 32 bits");
                else
                    ++c->location_count;
            }
        }
        return;
    }
    if (c_map_point(c, v)) {
        c->maps = true;
        if (v->op == XR_LIR_MAP_LITERAL_NEW) (void)c_map_literal_admit(c, v);
        return;
    }
    if (c_set_point(c,v)) {c->sets=true;return;}
    if (string_role) return;
    if (c_view_point(c, v)) return;
    if (c_class_ref_point(c, v)) return;
    switch (v->op) {
        case XR_LIR_MODULE_BEGIN: case XR_LIR_MODULE_READY:
        case XR_LIR_STATE_CONSTRUCT: case XR_LIR_STATE_PUBLISH:
        case XR_LIR_STATE_INITIALIZE: case XR_LIR_STATE_REFERENCE:
        case XR_LIR_STATE_READ: case XR_LIR_STATE_WRITE: case XR_LIR_STATE_GROUP_INITIALIZE:
            c->state = true;
            break;
        case XR_LIR_CELL_NEW: case XR_LIR_CELL_READ: case XR_LIR_CELL_WRITE:
        case XR_LIR_STRING_I64: case XR_LIR_STRING_F64: case XR_LIR_STRING_RUNE: case XR_LIR_STRING_CONCAT: case XR_LIR_STRING_SLICE:
        case XR_LIR_STRING_REPLACE:
        case XR_LIR_HOST_STRING_QUERY:
        case XR_LIR_STRING_RETAIN:
        case XR_LIR_STRING_DROP: case XR_LIR_STRING_CELL_DROP: case XR_LIR_PRINT:
        case XR_LIR_STRING_LEN: case XR_LIR_STRING_BYTE_LEN: case XR_LIR_STRING_EQUAL:
        case XR_LIR_STRING_INDEX_OF: case XR_LIR_STRING_LAST_INDEX_OF: case XR_LIR_STRING_TEST:
        case XR_LIR_UNICODE_PROPERTY_ID:
        case XR_LIR_STRING_ORDER:
        case XR_LIR_I64_TRY_PARSE: case XR_LIR_F64_TRY_PARSE: case XR_LIR_BOOL_TRY_PARSE:
        case XR_LIR_ASSERT_CONDITION:
        case XR_LIR_CHECKED_EMPTY_ARRAY: case XR_LIR_CHECKED_ARRAY_PUSH: case XR_LIR_MANAGED_FAILURE:
        case XR_LIR_ARRAY_RETAIN: case XR_LIR_ARRAY_DROP: case XR_LIR_ARRAY_CELL_DROP:
        case XR_LIR_ARRAY_BORROW: case XR_LIR_ARRAY_REF_READ: case XR_LIR_ARRAY_REF_WRITE:
        case XR_LIR_ARRAY_HOLD: case XR_LIR_ARRAY_UNHOLD: case XR_LIR_ARRAY_HELD_GET:
        case XR_LIR_ARRAY_HELD_SET: case XR_LIR_ARRAY_HELD_PUSH: case XR_LIR_ARRAY_HELD_LEN:
        case XR_LIR_ARRAY_HELD_DROP:
        case XR_LIR_MAP_DROP: case XR_LIR_MAP_CELL_DROP:
            break;
        case XR_LIR_PARAMETER_ADOPT:
            if (!xr_lir_consumable_type(v->type)) c_error(c, XR_LIR_C_UNSUPPORTED, "adopted formal has no owner home");
            break;
        case XR_LIR_STRING_HELD_DROP:
        case XR_LIR_STRING_HOLD: case XR_LIR_STRING_UNHOLD: case XR_LIR_STRING_HELD_APPEND: case XR_LIR_STRING_HELD_LEN:
            break;
        case XR_LIR_HOST_PATH_BOOL:
            c->host_path_pair |= v->operand_count == 2;
            break;
        case XR_LIR_CALL_INTRINSIC: {
            XrLirArrayIntrinsic shape = {0};
            if (!c_array_intrinsic(c, v, &shape))
                c_error(c, XR_LIR_C_UNSUPPORTED, "intrinsic has no native implementation");
            break;
        }
        case XR_LIR_STRING_LITERAL:
            c->used_literals[v->bits - 1] |= C_LITERAL_BYTES;
            c->literal_set = true;
            break;
        case XR_LIR_NULLABLE_NONE: case XR_LIR_NULLABLE_SOME:
        case XR_LIR_NULLABLE_IS_SOME: case XR_LIR_NULLABLE_UNWRAP:
        case XR_LIR_CHECKED_NULLABLE_I64_UNWRAP: case XR_LIR_HOST_IDENTITY_QUERY: case XR_LIR_HOST_PROCESS_TRY_WAIT:
        case XR_LIR_FIXED_ARRAY_NEW: case XR_LIR_FIXED_ARRAY_GET:
        case XR_LIR_FIXED_ARRAY_UPDATE:
        case XR_LIR_CLASS_IS:
        case XR_LIR_CONST: case XR_LIR_ADD: case XR_LIR_SUB: case XR_LIR_MUL:
        case XR_LIR_BIT_AND: case XR_LIR_BIT_OR: case XR_LIR_BIT_XOR:
        case XR_LIR_SHL: case XR_LIR_SHR:
        case XR_LIR_NEG: case XR_LIR_ICMP: case XR_LIR_INTCAST:
        case XR_LIR_BR: case XR_LIR_CONDBR: case XR_LIR_RET:
        case XR_LIR_RETURN_ERROR:
            break;
        case XR_LIR_FAIL_STATUS: {
            /* Only a point that writes its status can precede the edge. */
            const XrLirBlockData *block = &c->request->module->functions[c->function.id - 1].blocks[c->block - 1];
            const XrLirInstructionView *prior = c->instruction > 1 ? &block->instructions[c->instruction - 2].view : NULL;
            XrLirOp point = prior ? prior->op : XR_LIR_INVOKE;
            if (point != XR_LIR_DIV && point != XR_LIR_REM && point != XR_LIR_CALL && point != XR_LIR_INVOKE &&
                point != XR_LIR_CALL_INDIRECT && !xr_lir_internal_status_instruction(c->request->module,
                    &c->request->module->functions[c->function.id - 1], prior))
                c_error(c, XR_LIR_C_UNSUPPORTED, "failure edge after an operation without a C status");
            if (c_failure_live(c, block)) c->runtime = true;
            break;
        }
        case XR_LIR_FAIL_BR:
            if (c_failure_live(c, &c->request->module->functions[c->function.id - 1].blocks[c->block - 1]))
                c->runtime = true;
            break;
        case XR_LIR_FAIL_RETURN:
            if (c_landing_live(c, c->block)) c->runtime = true;
            break;
        case XR_LIR_FAIL_DOUBLE:
            if (v->bits) {
                c->runtime = true;
                c->error_metadata = true;
                c->used_literals[v->bits - 1] |= C_LITERAL_ERROR_METADATA;
            }
            break;
        case XR_LIR_RECOVERY_SET:
            c->runtime=true;
            c->recovery_sets=true;
            break;
        case XR_LIR_REPLACED_ERROR_LEAVE: case XR_LIR_UNWIND_BEGIN: case XR_LIR_UNWIND_END:
            c->runtime=true;
            break;
        case XR_LIR_PANIC_TAKE:
            /* Only a bound panic materializes a snapshot. */
            if (v->result && c_located(&v->source)) {
                if (c->location_count == UINT32_MAX) c_error(c, XR_LIR_C_OVERFLOW, "panic source map overflow");
                else ++c->location_count;
            }
            c->runtime=true;
            c->inline_values=true;
            break;
        case XR_LIR_PANIC_ERROR: case XR_LIR_UNCAUGHT_ERROR: case XR_LIR_REPLACED_ERROR_ENTER:
            c->runtime=true;
            c->error_metadata=true;
            c->used_literals[v->bits-1]|=C_LITERAL_ERROR_METADATA;
            if (v->op==XR_LIR_PANIC_ERROR) {
                if (c->location_count==UINT32_MAX)
                    c_error(c,XR_LIR_C_OVERFLOW,"C source inventory overflows");
                else ++c->location_count;
            }
            break;
        case XR_LIR_RUNE_ORDINAL:
            break;
        case XR_LIR_RUNE_IS_LETTER:
        case XR_LIR_RUNE_IS_NUMBER:
        case XR_LIR_RUNE_IS_ALPHANUMERIC:
        case XR_LIR_RUNE_IS_WHITESPACE:
        case XR_LIR_RUNE_FROM_I64:
            c->runtime = true;
            if (c_located(&v->source)) {
                if (c->location_count == UINT32_MAX)
                    c_error(c, XR_LIR_C_OVERFLOW, "source location count exceeds 32 bits");
                else
                    ++c->location_count;
            }
            break;
        case XR_LIR_HOST_PROCESS_EXIT:
            c->runtime = true;
            break;
        case XR_LIR_UNICODE_HAS_PROPERTY:
            c->runtime_header = true;
            break;
        case XR_LIR_ARITHMETIC_PANIC:
            c->runtime = true;
            if (c->location_count == UINT32_MAX)
                c_error(c, XR_LIR_C_OVERFLOW, "source location count exceeds 32 bits");
            else
                ++c->location_count;
            break;
        case XR_LIR_DIV: case XR_LIR_REM:
            if (v->type != XR_LIR_I64)
                c_error(c, XR_LIR_C_UNSUPPORTED, "division requires i64 operands");
            else if (c_arithmetic_point(c, v)) {
                c->runtime = true;
                if (c_located(&v->source)) {
                    if (c->location_count == UINT32_MAX)
                        c_error(c, XR_LIR_C_OVERFLOW, "source location count exceeds 32 bits");
                    else
                        ++c->location_count;
                }
            }
            break;
        case XR_LIR_FNEG:
            if (v->type == XR_LIR_F32)
                c->f32_arithmetic = true;
            else if (v->type != XR_LIR_F64)
                c_error(c, XR_LIR_C_UNSUPPORTED, "floating negation requires f32 or f64");
            break;
        case XR_LIR_FCAST:
            if (v->type == c_value_type(c, v->operands[0]))
                c_error(c, XR_LIR_C_UNSUPPORTED, "operation has no admitted portable C implementation");
            else if (v->type == XR_LIR_F32)
                c->f32_narrow = true;
            break;
        case XR_LIR_ITOF:
            /* Every verified integer fits the exponent range of either target. */
            break;
        case XR_LIR_FTOI:
            if (v->type != XR_LIR_I64 || c_value_type(c, v->operands[0]) != XR_LIR_F64) {
                c_error(c, XR_LIR_C_UNSUPPORTED, "numeric conversion requires signed64 and binary64");
                break;
            }
            c->runtime_header = true;
            c->runtime = true;
            if (c_located(&v->source)) {
                if (c->location_count == UINT32_MAX)
                    c_error(c, XR_LIR_C_OVERFLOW, "source location count exceeds 32 bits");
                else ++c->location_count;
            }
            break;
        case XR_LIR_FADD: case XR_LIR_FSUB: case XR_LIR_FMUL: case XR_LIR_FDIV:
        case XR_LIR_FCMP:
            if (v->type == XR_LIR_F32)
                c->f32_arithmetic = true;
            if (!c->export_symbol)
                c->runtime = true;
            break;
        case XR_LIR_HOST_ONCE_GATE:
            c->channels = true;
            c->runtime = c->atomics = true;
            if (c_located(&v->source)) ++c->location_count;
            break;
        case XR_LIR_ATOMIC_NEW: case XR_LIR_ATOMIC_LOAD: case XR_LIR_ATOMIC_STORE:
        case XR_LIR_ATOMIC_TOGGLE: case XR_LIR_ATOMIC_COMPARE_EXCHANGE:
        case XR_LIR_ATOMIC_FETCH_ADD: case XR_LIR_ATOMIC_FETCH_SUB: case XR_LIR_ATOMIC_SWAP:
            c->runtime = c->atomics = true;
            if (c_located(&v->source)) {
                if (c->location_count == UINT32_MAX) c_error(c, XR_LIR_C_OVERFLOW, "atomic source map overflow");
                else ++c->location_count;
            }
            break;
        case XR_LIR_CHECKED_TASK_AGGREGATE:
            c->runtime = c->tasks = c->task_arrays = true;
            if (c_located(&v->source)) {
                if (c->location_count == UINT32_MAX) c_error(c, XR_LIR_C_OVERFLOW, "aggregate source map overflow");
                else ++c->location_count;
            }
            break;
        case XR_LIR_PARALLEL_RANGE: case XR_LIR_PARALLEL_MAP: case XR_LIR_PARALLEL_REDUCE:
        case XR_LIR_PARALLEL_MAP_INTO:
        case XR_LIR_PARALLEL_PLAN_RANGE: case XR_LIR_PARALLEL_PLAN_LIMIT: case XR_LIR_PARALLEL_PLAN_REDUCE:
        case XR_LIR_PARALLEL_PLAN_MAP: case XR_LIR_PARALLEL_PLAN_MAP_INTO:
            c->runtime = c->tasks = true;
            c->arrays |= v->op == XR_LIR_PARALLEL_MAP || v->op == XR_LIR_PARALLEL_PLAN_MAP ||
                xr_lir_parallel_map_into(v->op);
            if (v->op == XR_LIR_PARALLEL_MAP) {
                XrLirArrayShape array;
                XrLirType callable = c_value_type(c, v->operands[3]);
                if (xr_lir_array_shape_view(c->request->module,
                    (XrLirValue){c->request->module, c->function.id, v->result}, &array) == XR_LIR_OK &&
                    array.element == XR_LIR_STRING) {
                    if (callable < XR_LIR_TYPE_COUNT || callable - XR_LIR_TYPE_COUNT >= c->constructed_count) {
                        c_error(c, XR_LIR_C_INVALID_LIR, "parallel String map lost its callable type");
                        return;
                    }
                    c->constructed_types[callable - XR_LIR_TYPE_COUNT].string_map_callable = true;
                }
            }
            if (c_located(&v->source)) {
                if (c->location_count == UINT32_MAX) c_error(c, XR_LIR_C_OVERFLOW, "parallel source map overflow");
                else ++c->location_count;
            }
            break;
        case XR_LIR_CHECKED_CHANNEL_NEW: case XR_LIR_CHECKED_CHANNEL_FIELD: case XR_LIR_CHANNEL_NEW: case XR_LIR_CHANNEL_TRY_SEND: case XR_LIR_CHANNEL_TRY_RECV:
        case XR_LIR_CHANNEL_CAPACITY: case XR_LIR_CHANNEL_IS_CLOSED: case XR_LIR_CHANNEL_CLOSE:
        case XR_LIR_CHANNEL_PRODUCE: case XR_LIR_CHANNEL_MERGE:
            c->runtime = c->channels = true;
            if (c_located(&v->source)) {
                if (c->location_count == UINT32_MAX) c_error(c, XR_LIR_C_OVERFLOW, "channel source map overflow");
                else ++c->location_count;
            }
            break;
        case XR_LIR_MEM_FENCE:
            c->runtime = true;
            break;
        case XR_LIR_BUFFER_ALLOC: case XR_LIR_BUFFER_LENGTH: case XR_LIR_BUFFER_BORROW_PTR: case XR_LIR_BUFFER_RESIZE:
        case XR_LIR_BUFFER_PTR_READONLY: case XR_LIR_BUFFER_PTR_OFFSET:
        case XR_LIR_BUFFER_PTR_LOAD: case XR_LIR_BUFFER_PTR_STORE:
        case XR_LIR_BUFFER_PTR_COPY: case XR_LIR_BUFFER_PTR_MOVE:
            c->runtime = c->arrays = true;
            if (c_located(&v->source)) ++c->location_count;
            break;
        case XR_LIR_NET_UDP_PEER_HOST: case XR_LIR_NET_UDP_PEER_PORT:
        case XR_LIR_NET_SOCKET_FD: case XR_LIR_NET_SOCKET_ERRNO:
        case XR_LIR_NET_CONN_CODE: case XR_LIR_NET_CONN_CLOSE: case XR_LIR_NET_CONN_IS_TLS:
        case XR_LIR_NET_LISTEN: case XR_LIR_NET_UDP_BIND: case XR_LIR_NET_UDP_MULTICAST_BIND:
        case XR_LIR_NET_LISTENER_PORT: case XR_LIR_NET_LISTENER_CODE:
        case XR_LIR_NET_LISTENER_CLOSE:
        case XR_LIR_NET_ACCEPT_DEADLINE: case XR_LIR_NET_CONN_SET_DEADLINE: case XR_LIR_NET_CONN_SHUTDOWN:
            c->connector = c->runtime = c->arrays = true;
            if (c_located(&v->source)) ++c->location_count;
            break;
        case XR_LIR_NET_TLS_SERVER_CONTEXT: case XR_LIR_NET_TLS_PROTOCOL:
#ifdef XR_PRODUCT_NET_TLS
            c->connector = c->runtime = c->arrays = c->tls_handshakes = true;
            if (c_located(&v->source)) ++c->location_count;
            break;
#else
            c_error(c, XR_LIR_C_UNSUPPORTED, "TLS protocol provider linkage");
            return;
#endif
        case XR_LIR_CHANNEL_SEND_TIMEOUT: case XR_LIR_CHANNEL_RECV_TIMEOUT:
        case XR_LIR_SLEEP_GUARD: case XR_LIR_SLEEP_RAISE: case XR_LIR_SCOPE_DRAIN_SLEEP: case XR_LIR_SCOPE_RAISE_DRAINED:
        case XR_LIR_CHECKED_PROCESS_WAIT:
        case XR_LIR_CHANNEL_SEND_GUARD: case XR_LIR_CHANNEL_RECV_DISCARD_GUARD:
        case XR_LIR_CHECKED_STRING_RECV: case XR_LIR_CHANNEL_SEND_RAISE:
        case XR_LIR_NET_RESOLVE: case XR_LIR_NET_CONNECT: case XR_LIR_NET_ACCEPT:
        case XR_LIR_NET_TLS_HANDSHAKE: case XR_LIR_NET_TLS_READ_OWNED: case XR_LIR_NET_TCP_READ_OWNED:
        case XR_LIR_NET_STREAM_READ_OWNED: case XR_LIR_NET_WRITE: case XR_LIR_NET_UDP_SEND: case XR_LIR_NET_READ_INTO:
        case XR_LIR_HOST_ONCE_ACQUIRE:
        case XR_LIR_HOST_PIPE_READ: case XR_LIR_HOST_PIPE_WRITE: case XR_LIR_CHECKED_PIPE_READ:
        case XR_LIR_SLEEP: case XR_LIR_TASK_YIELD: case XR_LIR_CHANNEL_SELECT: case XR_LIR_CHANNEL_SEND: case XR_LIR_CHANNEL_RECV: case XR_LIR_CHANNEL_RECV_OR:
        case XR_LIR_SCOPE_BEGIN: case XR_LIR_SCOPED_GO: case XR_LIR_SCOPE_JOIN:
        case XR_LIR_SCOPE_JOIN_CHECK: case XR_LIR_SCOPE_FINISH_OK:
        case XR_LIR_SCOPE_OPEN_FAILED: case XR_LIR_SCOPE_RAISE_OPEN:
        case XR_LIR_SCOPE_OPEN_STATUS:
        case XR_LIR_SCOPE_SUBMIT_FAILED: case XR_LIR_SCOPE_DRAIN_SUBMIT:
        case XR_LIR_SCOPE_DRAIN_PENDING: case XR_LIR_SCOPE_CAPTURE_DRAINED:
        case XR_LIR_SCOPE_CAPTURE_OPEN: case XR_LIR_SCOPE_PROPAGATE_PENDING:
        case XR_LIR_SCOPE_WATCH_UNIT: case XR_LIR_SCOPE_AWAIT_UNIT:
        case XR_LIR_SCOPE_WATCH_RESULT: case XR_LIR_SCOPE_AWAIT_RESULT:
        case XR_LIR_TASK_AWAIT_DISCARD_GUARD: case XR_LIR_TASK_GUARDED_I64: case XR_LIR_TASK_AWAIT_RAISE: case XR_LIR_TASK_TIMEOUT_UNIT: case XR_LIR_TASK_TIMEOUT_I64: case XR_LIR_TASK_TIMEOUT_ERROR:
        case XR_LIR_PANIC_INFO_CODE: case XR_LIR_PANIC_INFO_MESSAGE: case XR_LIR_PANIC_INFO_REPLACED_ERROR:
        case XR_LIR_ERROR_IS: case XR_LIR_ERROR_NARROW:
        case XR_LIR_TASK_ERROR_EXACT:
        case XR_LIR_TASK_LOCAL_LOOKUP: case XR_LIR_TASK_LOCAL_PUSH: case XR_LIR_TASK_LOCAL_POP:
        case XR_LIR_CONTEXT_CAPTURE: case XR_LIR_CONTEXT_SPREAD:
        case XR_LIR_TASK_WAIT_RESULT: case XR_LIR_TASK_POLL: case XR_LIR_GO: case XR_LIR_TASK_AWAIT: case XR_LIR_TASK_TRACK: case XR_LIR_TASK_CANCEL: case XR_LIR_TASK_CHECK_CANCELLED: case XR_LIR_TASK_BEGIN_CANCEL_UNWIND: case XR_LIR_TASK_RAISE_CANCEL: case XR_LIR_TASK_RELEASE: case XR_LIR_TASK_UNWIND_RELEASE: case XR_LIR_TASK_IS_MAIN:
        case XR_LIR_THREAD_JOIN: case XR_LIR_THREAD_DONE:
            if (v->op == XR_LIR_ERROR_IS || v->op == XR_LIR_ERROR_NARROW) {
                c->error_metadata = true;
                c->used_literals[(uint32_t)v->bits - 1] |= C_LITERAL_ERROR_METADATA;
            }
            if (xr_lir_task_timeout(v->op)) c->task_timeouts = true;
            if (v->op == XR_LIR_TASK_CHECK_CANCELLED || v->op == XR_LIR_TASK_BEGIN_CANCEL_UNWIND)
                c->explicit_checkpoint = true;
            if (v->op == XR_LIR_CHANNEL_SELECT) {
                c->channels = true;
                c->seen[c->function.id - 1] |= LIR_C_TASK_BODY;
            }
            if (v->op == XR_LIR_NET_RESOLVE) {
                c->resolver = c->arrays = true;
                c->seen[c->function.id - 1] |= LIR_C_TASK_BODY;
            }
            if (v->op == XR_LIR_NET_CONNECT || v->op == XR_LIR_NET_ACCEPT ||
                v->op == XR_LIR_NET_TCP_READ_OWNED || v->op == XR_LIR_NET_STREAM_READ_OWNED ||
                v->op == XR_LIR_NET_WRITE || v->op == XR_LIR_NET_UDP_SEND || v->op == XR_LIR_NET_READ_INTO) {
                c->connector = c->arrays = true;
                c->seen[c->function.id - 1] |= LIR_C_TASK_BODY;
            }
#ifdef XR_PRODUCT_NET_TLS
            if (v->op == XR_LIR_NET_STREAM_READ_OWNED ||
                (v->op == XR_LIR_NET_READ_INTO && v->bits == XR_NATIVE_CALLABLE_NET_READ_INTO) ||
                (v->op == XR_LIR_NET_WRITE && v->bits == XR_NATIVE_CALLABLE_NET_STREAM_WRITE))
                c->tls_handshakes = true;
#endif
            if (v->op == XR_LIR_NET_TLS_HANDSHAKE || v->op == XR_LIR_NET_TLS_READ_OWNED) {
#ifndef XR_PRODUCT_NET_TLS
                c_error(c, XR_LIR_C_UNSUPPORTED, v->op == XR_LIR_NET_TLS_HANDSHAKE ?
                    "TLS handshake provider linkage" : "TLS read provider linkage");
                return;
#else
                c->tls_handshakes = c->arrays = true;
                c->seen[c->function.id - 1] |= LIR_C_TASK_BODY;
#endif
            }
            if (v->op == XR_LIR_HOST_ONCE_ACQUIRE) {
                c->channels = true;
                c->seen[c->function.id - 1] |= LIR_C_TASK_BODY;
            }
            if (v->op == XR_LIR_HOST_PIPE_READ || v->op == XR_LIR_HOST_PIPE_WRITE ||
                v->op == XR_LIR_CHECKED_PIPE_READ) {
                c->pipe_transfers = c->arrays = true;
                c->seen[c->function.id - 1] |= LIR_C_TASK_BODY;
            }
            if (v->op == XR_LIR_SLEEP_GUARD) c->seen[c->function.id - 1] |= LIR_C_GUARDED_SLEEP;
            if (v->op == XR_LIR_CHECKED_PROCESS_WAIT)
                c->seen[c->function.id - 1] |= LIR_C_GUARDED_SLEEP | LIR_C_TASK_BODY;
            if (v->op == XR_LIR_TASK_AWAIT_DISCARD_GUARD) {
                c->seen[c->function.id - 1] |= LIR_C_GUARDED_AWAIT;
                c->guarded_await = true;
            }
            if (xr_lir_channel_wait_guard(v->op) || v->op == XR_LIR_CHECKED_STRING_RECV)
                c->seen[c->function.id - 1] |= LIR_C_GUARDED_SEND;
            if (c_channel_wait(v->op)) {
                c->channels = true;
                c->seen[c->function.id - 1] |= LIR_C_CHANNEL_WAIT | LIR_C_TASK_BODY;
            }
            c->runtime = true;
            c->tasks |= !c_test_deadline_guard(c, v);
            if (v->op == XR_LIR_GO || v->op == XR_LIR_SCOPED_GO) {
                c_visit(c, v->callee);
                c->seen[v->callee - 1] |= (v->bits & XR_LIR_GO_MAY_SUSPEND) ? LIR_C_STEP_WORKER : LIR_C_TASK_WORKER;
            }
            if (v->op == XR_LIR_TASK_WAIT_RESULT || v->op == XR_LIR_TASK_AWAIT || v->op == XR_LIR_TASK_AWAIT_DISCARD_GUARD ||
                xr_lir_task_timeout(v->op) || v->op == XR_LIR_SCOPE_JOIN || v->op == XR_LIR_SCOPE_AWAIT_UNIT ||
                v->op == XR_LIR_SCOPE_AWAIT_RESULT ||
                v->op == XR_LIR_SLEEP || v->op == XR_LIR_SLEEP_GUARD || v->op == XR_LIR_TASK_YIELD)
                c->seen[c->function.id - 1] |= LIR_C_TASK_BODY;
            if (c_located(&v->source)) {
                if (c->location_count == UINT32_MAX) c_error(c, XR_LIR_C_UNSUPPORTED, "task source map overflow");
                else ++c->location_count;
            }
            break;
        case XR_LIR_STRING_RUNES: case XR_LIR_GENERATOR_NEW: case XR_LIR_GENERATOR_YIELD:
        case XR_LIR_ITERATOR_HAS_NEXT: case XR_LIR_ITERATOR_NEXT: case XR_LIR_ITERATOR_NTH: case XR_LIR_ITERATOR_CLOSE:
            /* A generator body is a step function its Iterator drives; each
             * yield is a continuation boundary of that body. */
            c->runtime = c->iterators = true;
            if (v->op == XR_LIR_GENERATOR_NEW) {
                c_visit(c, v->callee);
                c->seen[v->callee - 1] |= LIR_C_STEP_WORKER;
            }
            if (v->op == XR_LIR_GENERATOR_YIELD) c->seen[c->function.id - 1] |= LIR_C_TASK_BODY;
            if (c_located(&v->source)) {
                if (c->location_count == UINT32_MAX) c_error(c, XR_LIR_C_OVERFLOW, "iterator source map overflow");
                else ++c->location_count;
            }
            break;
        case XR_LIR_CHECKED_PIPE_CALL: case XR_LIR_CHECKED_EXEC_SPAWN:
            c->seen[v->callee - 1] |= LIR_C_PIPE_CALL_TARGET;
            c->seen[c->function.id - 1] |= LIR_C_EAGER_RESULT_FRAME;
            /* Both direct guards preserve one precisely located call edge. */
            /* fall through */
        case XR_LIR_CHECKED_DIRECT_CALL:
            c_visit(c, v->callee);
            c->runtime = true;
            if (c_located(&v->source)) {
                if (c->location_count == UINT32_MAX)
                    c_error(c, XR_LIR_C_OVERFLOW, "checked direct call source map overflow");
                else ++c->location_count;
            }
            break;
        case XR_LIR_CHECKED_CAPTURE_NEW: case XR_LIR_CHECKED_CAPTURE_BYTE:
        case XR_LIR_CHECKED_CAPTURE_PUSH: case XR_LIR_CHECKED_CAPTURE_EMPTY:
            c->runtime = c->arrays = true;
            if (c_located(&v->source)) ++c->location_count;
            break;
        case XR_LIR_CALL: case XR_LIR_INVOKE:
            c_visit(c, v->callee);
            if (c_runtime_call(c, v) && c_located(&v->source)) {
                if (c->location_count == UINT32_MAX)
                    c_error(c, XR_LIR_C_UNSUPPORTED, "source map cannot represent another nonzero ID");
                else
                    ++c->location_count;
            }
            break;
        default:
            c_error(c, XR_LIR_C_UNSUPPORTED, "operation has no admitted portable C implementation");
            break;
    }
}
/* A physical failure can also arise in a backend Frame, even when no
 * guest operation can panic. Close these additional sites over direct
 * calls so a pure scalar call tree still needs no runtime reads. */
static bool c_pending_call(const LirC *c, uint32_t id) {
    return c->runtime && (c->seen[id - 1] & LIR_C_PENDING) != 0;
}
static void c_pending_calls(LirC *c) {
    if (!c->runtime) return;
    const XrLirModule *m = c->request->module;
    for (uint32_t n = 0; n < c->closure_count; ++n) {
        uint32_t id = c->closure[n];
        const XrLirFunctionData *f = &m->functions[id - 1];
        const XrLirValueHomes *homes = c->value_homes ? c->value_homes[id - 1] : NULL;
        if (f->may_fail || (homes && (homes->owned_frame_needed || homes->landing_parameter)) ||
            xr_lir_external_query_status(f->extern_kind) ||
            f->extern_kind == XR_LIR_EXTERN_ASSERT_CONDITION)
            c->seen[id - 1] |= LIR_C_PENDING;
    }
    bool changed;
    do {
        changed = false;
        for (uint32_t n = c->closure_count; n && c_request_poll(c); --n) {
            uint32_t id = c->closure[n - 1];
            if (c_pending_call(c, id)) continue;
            const XrLirFunctionData *f = &m->functions[id - 1];
            for (uint32_t b = 0; b < f->block_count && !c_pending_call(c, id); ++b)
                for (uint32_t i = 0; i < f->blocks[b].instruction_count; ++i) {
                    const XrLirInstructionView *v = &f->blocks[b].instructions[i].view;
                    /* A fast body has no recovery landings. A host can
                     * still run it with a physical resource limit. */
                    if (v->op == XR_LIR_CALL_INDIRECT || v->op == XR_LIR_INVOKE_INDIRECT ||
                        v->op == XR_LIR_STRING_LITERAL || v->op == XR_LIR_PRINT ||
                        xr_lir_internal_status_instruction(m, f, v) ||
                        ((v->op == XR_LIR_CALL || v->op == XR_LIR_INVOKE) && c_pending_call(c, v->callee))) {
                        c->seen[id - 1] |= LIR_C_PENDING;
                        changed = true;
                        break;
                    }
                }
        }
    } while (changed && c->status == XR_LIR_C_OK);
}
static void c_admit(LirC *c) {
    uint32_t count = xr_lir_function_count(c->request->module);
    if ((uint64_t) count * sizeof(uint32_t) > SIZE_MAX) {
        c_error(c, XR_LIR_C_OVERFLOW, "C function closure exceeds machine capacity");
        return;
    }
    void *queue = NULL, *seen = NULL;
    if (!c_resource(c, xr_compile_resources_alloc(c->request->resources,
                                                  (size_t) count * sizeof(uint32_t), &queue)))
        return;
    c->closure = queue;
    if (!c_resource(c, xr_compile_resources_calloc(c->request->resources, count, sizeof(*c->seen), &seen)))
        return;
    c->seen = seen;
    c_visit(c, c->request->entry.id);
    if (c->json_host_reader) c_visit(c, c->json_host_reader->id);
    for (uint32_t i = 0; i < c->test_action_count; ++i)
        c_visit(c, c->test_actions[i].id);
    for (uint32_t cursor = 0; cursor < c->closure_count && c->status == XR_LIR_C_OK; ++cursor) {
        c->block = c->instruction = 0;
        c->source = (XrLirSource) {0};
        c->function = (XrLirFunction) {c->request->module, c->closure[cursor]};
        xr_lir_function_view(c->request->module, c->function, &c->view);
        if (c->export_symbol && (c->view.kind != XR_LIR_FUNCTION_DEFINITION ||
                c->view.error || c->view.cleanup_owner)) {
            c_error(c, XR_LIR_C_UNSUPPORTED, "scalar export requires a runtime-free call closure");
            return;
        }
        for (uint32_t p = 0; p < c->view.callable_parameter_count; ++p) {
            XrLirCallableParameter contract = c->view.callable_parameters[p].contract;
            if (contract.mode != XR_PARAM_READ)
                c_error(c, XR_LIR_C_UNSUPPORTED, "owned callable invocation parameters require lifetime transport");
        }
        if (!c_request_poll(c))
            return;
        c_view_admit_signature(c);
        c_array_admit_shapes(c);
        if (!lir_definition_cell_captures(c->request->module,c->function,&c->view)) {
            c_error(c,XR_LIR_C_UNSUPPORTED,"Cell values require a verified capture formal; Cell result and host ABI remain closed");
            return;
        }
        if (c->view.kind == XR_LIR_FUNCTION_EXTERNAL) {
            if (c->view.extern_kind == XR_LIR_EXTERN_STDLIB_MATH_LERP) {
#if !defined(XR_LIR_C_HAS_STDLIB_MATH)
                c_error(c, XR_LIR_C_UNSUPPORTED, "Math archive is unavailable for this build");
#endif
                continue;
            }
            if (c->view.extern_kind == XR_LIR_EXTERN_RUNTIME_LIVE_BYTES ||
                c->view.extern_kind == XR_LIR_EXTERN_RUNTIME_LIVE_OBJECTS)
                c->track_live_values = true;
            c->runtime = true;
            continue;
        }
        if (c->view.result == XR_LIR_I64_CELL) {
            c_error(c,XR_LIR_C_UNSUPPORTED,"borrowed callable or Cell cannot leave its activation without owned transport");
            return;
        }
        c_scalar(c, c->view.result);
        if (c->view.error) c_scalar(c,c->view.error);
        for (uint32_t p = 0; p < c->view.parameter_count && c->status == XR_LIR_C_OK; ++p)
            c_scalar(c, c->view.parameter_types[p]);
        if (c->view.value_count >= UINT32_C(8388607))
            c_error(c, XR_LIR_C_UNSUPPORTED, "C temporary index exceeds the W4 limit");
        if (c->status == XR_LIR_C_OK)
            c_prepare_divisors(c);
        for (uint32_t b = 0; b < c->view.block_count && c->status == XR_LIR_C_OK; ++b) {
            XrLirBlock block;
            XrLirBlockView view;
            xr_lir_block_at(c->request->module, c->function, b, &block);
            xr_lir_block_view(c->request->module, block, &view);
            c->block = block.id;
            if (!c_request_poll(c))
                return;
            for (uint32_t p = 0; p < view.parameter_count && c->status == XR_LIR_C_OK; ++p)
                c_scalar(c, c_value_type(c, view.parameters[p]));
            for (uint32_t i = 0; i < view.instruction_count && c->status == XR_LIR_C_OK; ++i) {
                XrLirInstructionView v;
                xr_lir_instruction_view(c->request->module, block, i, &v);
                c->instruction = i + 1;
                c->source = v.source;
                c_admit_instruction(c, &v);
            }
        }
    }

}
static void c_path(LirC *c, const XrLirSource *source) {
    c_text(c, "\"");
    for (size_t n = 0; n < source->path_length && c->status == XR_LIR_C_OK; ++n) {
        unsigned char byte = (unsigned char) source->path[n];
        if (byte == '"' || byte == '\\')
            c_format(c, "\\%c", byte);
        else if (byte < 32 || byte >= 127)
            c_format(c, "\\%03o", (unsigned) byte);
        else
            c_bytes(c, source->path + n, 1);
    }
    c_text(c, "\"");
}
/* A failure landing releases the owners alive at its failure point and
 * leaves. The landings of successive points in one block differ only in the
 * owners defined between them, so their texts share long tails: a release
 * clears a fixed frame slot and the leave is the same for every landing of
 * the function. Each tail is placed once, as a release ladder, and a landing
 * runs its own new releases and then jumps to the rung where its tail
 * already stands. Only identical text is shared, so a rung behaves the same
 * whichever landing enters it. A tail too short to be worth a jump is
 * repeated instead. */
typedef struct LirCRung {
    uint32_t child, sibling, next;
    uint32_t head, share, stop, exit;
    size_t at, length, tail;
    bool emitted, referenced, placed, entry;
} LirCRung;
enum { C_LADDER_MIN_TAIL = 48 };

static bool c_landing_release(XrLirOp op) {
    return op == XR_LIR_STRING_DROP || op == XR_LIR_SET_DROP || op == XR_LIR_MAP_DROP || op == XR_LIR_VALUE_DROP;
}
/* Whether block B, emitted with one mark per instruction, is a landing whose
 * text may share its tail: releases and then FAIL_RETURN. */
static bool c_ladder_block(LirC *c, XrLirBlock block, const XrLirBlockView *view) {
    if (!view->instruction_count) return false;
    for (uint32_t i = 0; i < view->instruction_count; ++i) {
        XrLirInstructionView v;
        xr_lir_instruction_view(c->request->module, block, i, &v);
        if (i + 1 == view->instruction_count ? v.op != XR_LIR_FAIL_RETURN : !c_landing_release(v.op)) return false;
    }
    return true;
}
static uint32_t c_ladder_count(LirC *c, uint32_t b) {
    XrLirBlock block;
    XrLirBlockView view;
    xr_lir_block_at(c->request->module, c->function, b, &block);
    xr_lir_block_view(c->request->module, block, &view);
    return view.instruction_count;
}
static uint32_t c_ladder_rung(LirC *c, LirCRung *rungs, uint32_t *count, uint32_t parent, size_t at, size_t length) {
    for (uint32_t r = rungs[parent].child; r; r = rungs[r].sibling)
        if (rungs[r].length == length && !memcmp(c->text + rungs[r].at, c->text + at, length)) return r;
    uint32_t r = (*count)++;
    rungs[r] = (LirCRung){.sibling = rungs[parent].child, .next = parent, .at = at, .length = length,
        .tail = length + rungs[parent].tail};
    rungs[parent].child = r;
    return r;
}
static void c_ladder_copy(char *copy, size_t *at, const char *bytes, size_t length) {
    memcpy(copy + *at, bytes, length);
    *at += length;
}
static void c_ladder_label(char *copy, size_t *at, const char *format, uint32_t rung) {
    int written = snprintf(copy + *at, 32, format, rung);
    XR_DCHECK(written > 0 && written < 32, "a ladder label fits its reserved bytes");
    *at += (size_t)written;
}
#include "xlir_c_layout.inc.c"
static void c_locations(LirC *c) {
    if (!c->runtime)
        return;
    uint32_t id = 0;
    if (c->location_count)
        c_text(c, "static const XrtSourceLocation xrl_locations[] = {\n");
    for (uint32_t n = 0; n < c->closure_count && c->status == XR_LIR_C_OK; ++n) {
        c->function = (XrLirFunction) {c->request->module, c->closure[n]};
        xr_lir_function_view(c->request->module, c->function, &c->view);
        if (!c_request_poll(c))
            return;
        c_prepare_divisors(c);
        for (uint32_t b = 0; b < c->view.block_count && c->status == XR_LIR_C_OK; ++b) {
            XrLirBlock block;
            XrLirBlockView view;
            xr_lir_block_at(c->request->module, c->function, b, &block);
            xr_lir_block_view(c->request->module, block, &view);
            c->block = block.id;
            if (!c_request_poll(c))
                return;
            for (uint32_t i = 0; i < view.instruction_count && c->status == XR_LIR_C_OK; ++i) {
                XrLirInstructionView v;
                xr_lir_instruction_view(c->request->module, block, i, &v);
                if ((!xr_lir_atomic_op(v.op) && v.op != XR_LIR_HOST_ONCE_GATE && (v.op < XR_LIR_CHANNEL_NEW || v.op > XR_LIR_CHANNEL_CLOSE) && !xr_lir_channel_stream(v.op) && !xr_lir_checked_managed(v.op) && !c_task_points(v.op) && !xr_lir_generator_op(v.op) && !c_task_call_site(c, &v) && !c_runtime_call(c, &v) && !c_string_point(c, &v) && !c_cell_point(c,&v) && !c_callable_point(c,&v) && !c_state_point(&v) && !c_array_point(c, &v) && !c_map_point(c, &v) && !c_set_point(c,&v) && !c_record_point(&v) && !c_view_point(c, &v) &&
                     !c_nullable_managed_point(c, &v) && !c_class_ref_point(c, &v) &&
                     !c_arithmetic_point(c, &v) && !c_sum_location_point(c, &v) && !xr_lir_buffer_pointer_op(v.op) &&
                     v.op != XR_LIR_FIXED_ARRAY_GET && v.op != XR_LIR_FIXED_ARRAY_UPDATE && v.op != XR_LIR_NULLABLE_UNWRAP &&
                     v.op != XR_LIR_PANIC_ERROR && !(v.op == XR_LIR_PANIC_TAKE && v.result) && !xr_lir_parallel_op(v.op)) || !c_located(&v.source))
                    continue;
                ++id;
                c_text(c, "    { ");
                c_path(c, &v.source);
                c_format(c, ", %zu, UINT32_C(%" PRIu32 "), UINT32_C(%" PRIu32
                    "), UINT32_C(%" PRIu32 "), UINT32_C(%" PRIu32 ") },\n",
                    v.source.path_length, v.source.line, v.source.column,
                    v.source.end_line, v.source.end_column);
            }
        }
    }
    if (c->location_count)
        c_text(c, "};\n");
    (void) id;
    XR_DCHECK(c->status != XR_LIR_C_OK || id == c->location_count,
              "static source locations match admitted calls");
}
#include "xlir_c_source_map.inc.c"

static void c_compact_parameters(LirC *c, bool declare) {
    for (uint32_t p = 0; p < c->view.parameter_count; ++p)
        c_format(c, declare ? ", int64_t p%" PRIu32 : ", p%" PRIu32, p);
}

static void c_compact_signature(LirC *c, bool definition) {
    uint32_t id = c->function.id;
    c_format(c, "static int64_t xrl_compact%" PRIu32
        "(void *saved, const XrtTaskResult *resumed, XrlColdStep *out", id);
    c_compact_parameters(c, true);
    if (definition) {
        c_text(c, ") {\n    XrtTaskResult dependency = {0};\n    if (saved) dependency = *resumed;\n");
        return;
    }
    c_text(c, ");\n");
    const XrLirFunctionData *f = &c->request->module->functions[id - 1];
    if (c_compact_ready_leaf(c, id)) {
        c_format(c, "static inline int64_t xrl_fresh%" PRIu32 "(XrlColdStep *out", id);
        c_compact_parameters(c, true);
        c_text(c, ") {\n");
        c_compact_leaf_emit(c, f, f->entry, C_COMPACT_LEAF_BLOCKS, 1);
        c_format(c, "    return xrl_compact%" PRIu32 "(NULL, NULL, out", id);
        c_compact_parameters(c, false);
        c_text(c, ");\n}\n");
    }
    LirCRecursiveRange range = {0};
    bool shortcut = c_recursive_range(f, id, &range);
    if (shortcut) {
        c_format(c, "static int64_t xrl_recursive_range%" PRIu32 "(int64_t p0", id);
        for (uint32_t p = 1; p < c->view.parameter_count; ++p)
            c_format(c, ", int64_t p%" PRIu32, p);
        c_text(c, ") {\n");
        c_range_body(c, f, id, range);
    }
    c_format(c, "static XrtTaskStep xrl_f%" PRIu32
        "(void *saved, XrtTaskResult dependency, const int64_t *args) {\n", id);
    if (shortcut) {
        c_format(c, "    if (!saved && args && args[%u] >= INT64_C(%" PRIu64 ") &&\n"
            "        (args[%u] < INT64_C(%" PRIu64 ") || args[%u] >= INT64_C(%" PRIu64 ")))\n"
            "        return (XrtTaskStep){.result={.kind=XRT_TASK_VALUE,.value=xrl_recursive_range%" PRIu32 "(args[0]",
            range.countdown, range.upper, range.trigger, range.upper - range.max_step, range.trigger, range.upper, id);
        for (uint32_t p = 1; p < c->view.parameter_count; ++p)
            c_format(c, ", args[%" PRIu32 "]", p);
        c_text(c, ")}};\n");
    }
    c_format(c, "    XrlColdStep cold; cold.slow = false;\n    int64_t value = xrl_compact%" PRIu32 "(saved, &dependency, &cold", id);
    for (uint32_t p = 0; p < c->view.parameter_count; ++p)
        c_format(c, ", args ? args[%" PRIu32 "] : 0", p);
    c_text(c, ");\n    if (cold.slow) return cold.step;\n"
        "    return (XrtTaskStep){.result={.kind=XRT_TASK_VALUE,.value=value}};\n}\n");
}

/* A definition that may fail and has the plain direct-call signature takes
 * the execution context and leaves a failure in its status. Its other entry,
 * under the usual name and signature, fetches the context once. Its caller
 * observes the same status before consuming the result. */
static bool c_status_signature(LirC *c, uint32_t id) {
    const XrLirFunctionData *f = &c->request->module->functions[id - 1];
    if (!c->runtime || f->kind != XR_LIR_FUNCTION_DEFINITION || !f->may_fail || c_compact_task(c, id) ||
        c_task_step(c, id))
        return false;
    XrLirFunctionView view;
    xr_lir_function_view(c->request->module, (XrLirFunction){c->request->module, id}, &view);
    return !view.error && !c_values_owned_type(c, view.result) && !c_slice_type(c, view.result);
}
/* A definition with a business error whose success value fits the return
 * register takes the same context: its body returns the value and leaves an
 * error as status 1 with the error in the caller's slot. Its usual entry
 * keeps the status-byte signature that function values, tasks and callers
 * without the context use. */
static bool c_error_twin(LirC *c, uint32_t id) {
    const XrLirFunctionData *f = &c->request->module->functions[id - 1];
    if (!c->runtime || f->kind != XR_LIR_FUNCTION_DEFINITION || c_compact_task(c, id) || c_task_step(c, id) ||
        c_strict_utf8_function(c, id))
        return false;
    XrLirFunctionView view;
    xr_lir_function_view(c->request->module, (XrLirFunction){c->request->module, id}, &view);
    return view.error && !c_status_result_point(c, view.result) && !c_slice_type(c, view.result);
}
/* Whether the body takes the execution context as its first parameter. */
static bool c_value_paranoid(void);
static bool c_recovery_function(const LirC *c) {
    const XrLirFunctionData *f = &c->request->module->functions[c->function.id - 1];
    for (uint32_t b = 0; b < f->block_count; ++b)
        for (uint32_t i = 0; i < f->blocks[b].instruction_count; ++i)
            if (f->blocks[b].instructions[i].view.op == XR_LIR_RECOVERY_SET) return true;
    return false;
}
static const char *c_exec(LirC *c);
/* A definition that returns an owned value into its caller's landing and
 * may fail where a panic handler can be active takes the context too: its
 * body leaves a failure there and returns, 1 with a business error. Its
 * usual entry preserves that status for its caller. */
static bool c_values_status(LirC *c, uint32_t id) {
    const XrLirFunctionData *f = &c->request->module->functions[id - 1];
    if (!c->runtime || f->kind != XR_LIR_FUNCTION_DEFINITION || !f->may_fail || !f->recovered ||
        c_compact_task(c, id) || c_task_step(c, id)) return false;
    return c_values_owned_type(c, f->result) || c_slice_type(c, f->result);
}
static bool c_exec_form(LirC *c, uint32_t id) {
    return c_status_signature(c, id) || c_error_twin(c, id) || c_values_status(c, id);
}
/* A call from an activation without the context, such as a task step, to a
 * status signature: with a failure edge it reads the running context. */
static bool c_step_status_call(LirC *c, const XrLirInstructionView *v) {
    return v->op == XR_LIR_CALL && !c_exec_form(c, c->function.id) && c_status_signature(c, v->callee) &&
        !c_task_call_site(c, v);
}
/* Leaves with the business error already in the caller's slot. */
static void c_error_return(LirC *c) {
    if (!c_error_twin(c, c->function.id)) { c_text(c, "    return UINT8_C(1);\n"); return; }
    c_text(c, "    xrl_exec->status = XRT_STATUS_ERROR;\n");
    if (c->view.result == XR_LIR_UNIT) c_text(c, "    return;\n");
    else c_format(c, "    { %s xrl_zero; memset(&xrl_zero, 0, sizeof(xrl_zero)); return xrl_zero; }\n",
        c_type(c, c->view.result));
}
static void c_parameters(LirC *c) {
    for (uint32_t p = 0; p < c->view.parameter_count && c->status == XR_LIR_C_OK; ++p) {
        if (p)
            c_text(c, ", ");
        c_parameter(c, p);
    }
}
static void c_signature(LirC *c, bool definition) {
    if (c_compact_task(c, c->function.id)) {
        c_compact_signature(c, definition);
        return;
    }
    if (c_task_step(c, c->function.id)) {
        uint32_t count = xr_lir_worker_arguments(c->view.parameter_count, c->view.parameter_types);
        bool state = count != c->view.parameter_count;
        bool mixed = (c->view.generator && c_generator_string_parameters(count, c->view.parameter_types)) ||
            xr_lir_task_mixed_parameters(c->request->module, count, c->view.parameter_types);
        bool typed = c_step_struct_arguments(c, c->function.id);
        char typed_arguments[64];
        if (typed) {
            if (!definition) {
                c_text(c, "typedef struct {");
                for (uint32_t p = 0; p < count; ++p)
                    c_format(c, " %s p%" PRIu32 ";", c_type(c,c->view.parameter_types[p]), p);
                if (c_direct_step_result_target(c, c->function.id))
                    c_text(c, " XrlDirectStepResult *result_out; XrlDirectStepResult ***result_pending;");
                c_format(c, " } XrlStepArgs%" PRIu32 ";\n", c->function.id);
            }
            snprintf(typed_arguments, sizeof(typed_arguments), ", const XrlStepArgs%" PRIu32 " *args", c->function.id);
        }
        if (!definition && c_typed_pair_step(c,c->function.id))
            c_format(c,"static XrtTaskStep xrl_start_pair%u(void *context);\n",c->function.id);
        bool split = (c->seen[c->function.id - 1] & LIR_C_TASK_SPLIT) != 0;
        bool body = split || (c->callable_used && c->callable_used[c->function.id - 1]);
        bool endpoint = !typed && !mixed && count == 1 && xr_lir_channel_endpoint(c->view.parameter_types[0]);
        const char *arguments = typed ? typed_arguments : mixed ? ", const XrtTaskArgument *args" :
            endpoint ? ", XrtManagedHeader *p0" : count ? ", const int64_t *args" : "";
        if (body && !definition) {
            c_task_step_entries(c, arguments, endpoint ? ", p0" : count || typed ? ", args" : "", state ? count : UINT32_MAX);
            return;
        }
        c_format(c, "%s XrtTaskStep %s%" PRIu32 "(void *saved, XrtTaskResult dependency%s",
            body ? (split ? "XRL_STEP_BODY" : c_callable_step_body(c)) : "static", body ? "xrl_step_body" : "xrl_f",
            c->function.id, arguments);
        if (state) c_format(c, ", XrtModuleState *p%u", count);
        c_text(c, definition ? ") {\n" : ");\n");
        if (definition) {
            c_text(c, "    (void)saved; (void)dependency;\n");
            for (uint32_t p = 0; p < count; ++p) {
                if (typed) {
                    const char *type = c_type(c,c->view.parameter_types[p]);
                    c_format(c,"    %s p%" PRIu32 " = args ? args->p%" PRIu32 " : (%s){0}; (void)p%" PRIu32 ";\n",
                        type, p, p, type, p);
                    continue;
                }
                if (xr_lir_task_handle(c->view.parameter_types[p])) {
                    c_format(c, "    XrtTaskHandle p%" PRIu32 " = args ? args[%" PRIu32 "].as.task : NULL; (void)p%" PRIu32 ";\n",
                        p, p, p);
                    continue;
                }
                XrLirType type = c->view.parameter_types[p];
                bool owner = xr_lir_channel_endpoint(type) || type == XR_LIR_STRING || xr_lir_task_atomic_argument(type) ||
                    xr_lir_task_class_argument(c->request->module,type);
                if (owner && !mixed) continue; /* sole endpoint already has a typed parameter */
                c_format(c, "    %s p%" PRIu32 " = args ? args[%" PRIu32 "]%s : %s; (void)p%" PRIu32 ";\n",
                    owner ? "XrtManagedHeader *" : "int64_t", p, p,
                    mixed ? (owner ? ".as.managed" : ".as.scalar") : "", owner ? "NULL" : "0", p);
            }
        }
        return;
    }
    if (c_values_signature(c, definition)) return;
    XR_DCHECK(c_type(c, c->view.result) != NULL, "function result passed scalar admission");
    if (c_exec_form(c, c->function.id)) {
        c_format(c, "static %s xrl_f%" PRIu32 "_s(XrtExec *xrl_exec%s", c_type(c, c->view.result), c->function.id,
            c->view.parameter_count ? ", " : "");
        c_parameters(c);
        if (c->view.error) c_format(c, ", %s *xrl_error", c_type(c, c->view.error));
        c_text(c, definition ? ") {\n" : ");\n");
        if (definition) return;
    }
    if (c->runtime || c->function.id != c->request->entry.id)
        c_text(c, "static ");
    c_format(c, "%s ", c->view.error ? "uint8_t" : c_type(c, c->view.result));
    c_function_name(c, c->function.id);
    c_text(c, "(");
    if (!c->view.parameter_count && !c->view.error)
        c_text(c, "void");
    c_parameters(c);
    if (c->view.error) {
        if (c->view.parameter_count) c_text(c,", ");
        if (c->view.result!=XR_LIR_UNIT)
            c_format(c,"%s *xrl_success, ",c_type(c,c->view.result));
        c_format(c,"%s *xrl_error",c_type(c,c->view.error));
    }
    c_text(c, definition ? ") {\n" : ");\n");
}
/* The usual entry of a function with a business error and the context: the
 * status-byte signature, leaving panic and fatal statuses pending. */
static void c_error_entry(LirC *c) {
    bool unit = c->view.result == XR_LIR_UNIT;
    c_text(c, "static uint8_t ");
    c_function_name(c, c->function.id);
    c_text(c, "(");
    c_parameters(c);
    if (c->view.parameter_count) c_text(c, ", ");
    if (!unit) c_format(c, "%s *xrl_success, ", c_type(c, c->view.result));
    c_format(c, "%s *xrl_error) {\n    XrtExec *xrl_exec = xrt_exec_boundary();\n    ", c_type(c, c->view.error));
    if (!unit) c_format(c, "%s xrl_result = ", c_type(c, c->view.result));
    c_format(c, "xrl_f%" PRIu32 "_s(xrl_exec", c->function.id);
    for (uint32_t p = 0; p < c->view.parameter_count; ++p)
        c_format(c, ", %s%" PRIu32, c_indirect_parameter(c, c->view.parameter_types[p]) ? "arg" : "p", p);
    c_text(c, ", xrl_error);\n"
        "    if (xrl_exec->status == XRT_STATUS_ERROR) { xrl_exec->status = XRT_STATUS_OK; return UINT8_C(1); }\n"
        "    if (xrl_exec->status != XRT_STATUS_OK) return UINT8_C(1);\n");
    if (!unit) c_text(c, "    *xrl_success = xrl_result;\n");
    c_text(c, "    return UINT8_C(0);\n}\n\n");
}
/* The usual entry of a function with a status signature. */
static void c_status_entry(LirC *c) {
    if (c->view.error) { c_error_entry(c); return; }
    if (c->runtime || c->function.id != c->request->entry.id)
        c_text(c, "static ");
    bool unit = c->view.result == XR_LIR_UNIT;
    c_format(c, "%s ", c_type(c, c->view.result));
    c_function_name(c, c->function.id);
    c_text(c, "(");
    if (!c->view.parameter_count) c_text(c, "void");
    c_parameters(c);
    c_text(c, ") {\n    XrtExec *xrl_exec = xrt_exec_boundary();\n    ");
    if (!unit) c_format(c, "%s xrl_result = ", c_type(c, c->view.result));
    c_format(c, "xrl_f%" PRIu32 "_s(xrl_exec", c->function.id);
    for (uint32_t p = 0; p < c->view.parameter_count; ++p)
        c_format(c, ", %s%" PRIu32, c_indirect_parameter(c, c->view.parameter_types[p]) ? "arg" : "p", p);
    c_text(c, ");\n");
    if (!unit) c_text(c, "    return xrl_result;\n");
    c_text(c, "}\n\n");
}
/* Only the status is live on this return. A byte-returning INVOKE must
 * select its failure edge without publishing a success value. */
static void c_pending_return(LirC *c) {
    if (c_compact_task(c, c->function.id))
        c_text(c, "    out->step = (XrtTaskStep){.failed=true}; out->slow = true; return 0;\n");
    else if (c_task_step(c, c->function.id))
        c_text(c, "    return (XrtTaskStep){.failed=true};\n");
    else if (c->view.error && !c_error_twin(c, c->function.id)) c_text(c, "    return UINT8_C(1);\n");
    else if (c->seen[c->function.id - 1] & LIR_C_OWNER_RETURN) c_text(c, "    return NULL;\n");
    else if (c->view.result == XR_LIR_UNIT || c_values_owned_type(c, c->view.result) ||
        c_slice_type(c, c->view.result)) c_text(c, "    return;\n");
    else if (!c->runtime) c_text(c, "    return 0;\n");
    else c_format(c, "    { %s xrl_zero; memset(&xrl_zero, 0, sizeof(xrl_zero)); return xrl_zero; }\n",
        c_type(c, c->view.result));
}
/* A Map index that repeats unchanged across its loop keeps its first result
 * until an edge enters the loop again. */
/* A cached literal whose only uses are the suffix of held appends, the key
 * of kept Map reads and drops is created only where its String is read: by
 * a runtime append or by the first read of an entry into the loop. */
static bool c_deferred_literals(LirC *c) {
    xr_compile_resources_free(c->deferred_literals); c->deferred_literals = NULL;
    if (!c->homes || !c->homes->values || c->homes->value_count != c->view.value_count) return true;
    void *storage = NULL;
    XrCompileResourceStatus status = xr_compile_resources_calloc(c->request->resources,
        (size_t)c->view.value_count + 1, 1, &storage);
    c->deferred_literals = storage;
    if (!c_resource(c, status)) return false;
    uint8_t *deferred = storage;
    for (int pass = 0; pass < 2; ++pass)
        for (uint32_t b = 0; b < c->view.block_count; ++b) {
            XrLirBlock block; XrLirBlockView view;
            xr_lir_block_at(c->request->module, c->function, b, &block);
            xr_lir_block_view(c->request->module, block, &view);
            for (uint32_t i = 0; i < view.instruction_count; ++i) {
                XrLirInstructionView v;
                xr_lir_instruction_view(c->request->module, block, i, &v);
                if (!pass) {
                    if (v.op == XR_LIR_STRING_LITERAL && v.result && v.result <= c->view.value_count &&
                        c->homes->values[v.result].literal_borrow) deferred[v.result] = 1;
                    continue;
                }
                uint32_t read = xr_lir_loop_read(&c->loop_reads, block.id, i);
                bool kept_key = read && c->loop_reads.kind[read - 1] == XR_LIR_LOOP_READ_MAP_INDEX;
                for (uint32_t a = 0; a < v.operand_count; ++a)
                    if (v.operands[a] <= c->view.value_count && deferred[v.operands[a]] &&
                        !(v.op == XR_LIR_STRING_HELD_APPEND && a == 1) && !(kept_key && a == 1) &&
                        !(v.op == XR_LIR_ASSERT_CONDITION && a == 1) && v.op != XR_LIR_STRING_DROP)
                        deferred[v.operands[a]] = 0;
                for (uint32_t e = 0; e < v.edge_count; ++e)
                    for (uint32_t a = 0; a < v.edges[e].argument_count; ++a)
                        if (v.edges[e].arguments[a] <= c->view.value_count) deferred[v.edges[e].arguments[a]] = 0;
            }
        }
    c->deferred_literals = deferred;
    return true;
}
static void c_loop_reads_declarations(LirC *c) {
    for (uint32_t r = 0; r < c->loop_reads.count && c_request_poll(c); ++r)
        if (c->loop_reads.kind[r] == XR_LIR_LOOP_READ_APPEND_SUFFIX)
            c_format(c, "    bool xrl_mm%" PRIu32 " = false; const unsigned char *xrl_sb%" PRIu32 " = NULL; size_t xrl_sn%"
                PRIu32 " = 0, xrl_sr%" PRIu32 " = 0; uint64_t xrl_sw%" PRIu32 "[2] = {0, 0}; (void)xrl_mm%" PRIu32
                "; (void)xrl_sb%" PRIu32 "; (void)xrl_sn%" PRIu32 "; (void)xrl_sr%" PRIu32 "; (void)xrl_sw%" PRIu32 ";\n",
                r, r, r, r, r, r, r, r, r, r);
        else
            c_format(c, "    bool xrl_mm%" PRIu32 " = false; int64_t xrl_mv%" PRIu32 " = 0; (void)xrl_mm%" PRIu32
                "; (void)xrl_mv%" PRIu32 ";\n", r, r, r, r);
}
static void c_loop_reads_edge(LirC *c, uint32_t target) {
    for (uint32_t r = 0; r < c->loop_reads.count && c_request_poll(c); ++r)
        if (xr_lir_loop_read_entry(&c->loop_reads, r, c->block, target))
            c_format(c, "    xrl_mm%" PRIu32 " = false;\n", r);
}
/* A function that makes String literals names the literal set once, so the
 * set stays used even where every literal is deferred to a path not taken,
 * and declares one local per borrowed literal, empty until this call first
 * borrows it. */
static void c_literal_set_declaration(LirC *c) {
    if (!c->literal_set) return;
    bool named = false;
    for (uint32_t b = 0; b < c->view.block_count && c_request_poll(c); ++b) {
        XrLirBlock block; XrLirBlockView view;
        xr_lir_block_at(c->request->module, c->function, b, &block);
        xr_lir_block_view(c->request->module, block, &view);
        for (uint32_t i = 0; i < view.instruction_count; ++i) {
            XrLirInstructionView v;
            xr_lir_instruction_view(c->request->module, block, i, &v);
            if (v.op != XR_LIR_STRING_LITERAL) continue;
            if (!named) c_text(c, "    (void)&xrl_literal_set;\n");
            named = true;
            if (!c->homes || !c->homes->values[v.result].literal_borrow || c->literal_locals[v.bits - 1] == c->function.id)
                continue;
            c->literal_locals[v.bits - 1] = c->function.id;
            c_format(c, "    XrtManagedHeader *xrl_lit%" PRIu64 " = NULL;\n    (void)&xrl_lit%" PRIu64 ";\n", v.bits, v.bits);
        }
    }
}
static void c_declarations(LirC *c) {
    c_values_declarations(c);
    c_callable_declarations(c);
    c_held_declarations(c);
    c_loop_reads_declarations(c);
    c_literal_set_declaration(c);
    for (uint32_t id = 1; id <= c->view.value_count && c->status == XR_LIR_C_OK; ++id) {
        if (!c_request_poll(c))
            return;
        bool parameter = false;
        for (uint32_t p = 0; p < c->view.parameter_count && c->status == XR_LIR_C_OK; ++p)
            parameter |= c->view.parameters[p] == id;
        if (!parameter) {
            if (c->owner_local && c->owner_local[id]) {
                c_format(c, "    XrtManagedHeader *v%" PRIu32 " = NULL;\n    (void)&v%" PRIu32 ";\n", id, id);
                continue;
            }
            if (c_aliased(c, id) || c_fused(c, id) || c_values_declare(c, id)) continue;
            bool module_array = c->homes && c->homes->values[id].module_array_slot;
            c_format(c, "    %s v%" PRIu32 "%s;\n",
                c_type(c, c_value_type(c, id)), id,
                module_array ? " = NULL" : "");
            c_format(c, "    (void)&v%" PRIu32 ";\n", id);
        }
        if (c_value_type(c, id) == XR_LIR_STATE_REF) {
            c_format(c, "    XrtModuleAccess xrl_access%" PRIu32 "%s;\n", id,
                c_state_stable_reference(c, id) ? " = {0}" : "");
            c_format(c, "    (void)&xrl_access%" PRIu32 ";\n", id);
        }
    }
    /* Unsigned expression storage is shared only across sequential instructions. */
    c->scratch = c->view.value_count + 1;
    XR_DCHECK(c->scratch < UINT32_C(8388608), "expression storage remains visible to W4");
    c_format(c, "    uint64_t v%" PRIu32 ";\n", c->scratch);
    c_format(c, "    (void)&v%" PRIu32 ";\n", c->scratch);
    for (uint32_t p = 0; p < c->view.parameter_count && c->status == XR_LIR_C_OK; ++p)
        if (!c_landing_formal(c, p)) c_format(c, "    (void)p%" PRIu32 ";\n", p);
    if (c_exec_form(c, c->function.id)) c_text(c, "    (void)xrl_exec;\n");
    /* Panic handlers move the recovery count relative to the count at entry. */
    /* A task step resumed inside a try body reads the count of that body and
     * takes the count at entry back from it. */
    if (c_recovery_function(c))
        c_format(c, "    %suint32_t xrl_recovery = %s->recovery;\n", c->task_live ? "" : "const ", c_exec(c));
    /* A revalidating compiler makes code that runs only outside every
     * recovery boundary check that it does, in programs with a handler. */
    if (c_value_paranoid() && c->recovery_sets && c->view.fast) c_text(c, "    xrt_exec_check_outside();\n");
    if (c->view.error && !c_task_step(c,c->function.id)) {
        if (c->view.result!=XR_LIR_UNIT && !c_values_owned_type(c,c->view.result) &&
            !c_error_twin(c, c->function.id))
            c_text(c,"    (void)xrl_success;\n");
        c_text(c,"    (void)xrl_error;\n");
    }
}
/* The scratch holds the result's bits masked to its width. A signed result
 * takes those bits unchanged: copying them through an unsigned value of the
 * same width is defined for every value and reads as a plain move, so the C
 * compiler can still vectorize the arithmetic around it. */
static void c_reconstruct(LirC *c, XrLirType type, uint32_t result) {
    if (type == XR_LIR_I64) {
        c_format(c, "    memcpy(&v%" PRIu32 ", &v%" PRIu32 ", sizeof(v%" PRIu32 "));\n", result, c->scratch, result);
    } else if (type >= XR_LIR_I8 && type <= XR_LIR_I32) {
        unsigned width = type == XR_LIR_I8 ? 8u : type == XR_LIR_I16 ? 16u : 32u;
        c_format(c, "    { uint%u_t xrl_narrow = (uint%u_t)v%" PRIu32 "; memcpy(&v%" PRIu32 ", &xrl_narrow, sizeof(v%"
            PRIu32 ")); }\n", width, width, c->scratch, result, result);
    } else {
        c_format(c, "    v%" PRIu32 " = (%s)v%" PRIu32 ";\n", result, c_type(c, type), c->scratch);
    }
}
static const char *c_integer_binary_operator(XrLirOp op) {
    switch (op) {
    case XR_LIR_ADD: return " + ";
    case XR_LIR_SUB: return " - ";
    case XR_LIR_MUL: return " * ";
    case XR_LIR_BIT_AND: return " & ";
    case XR_LIR_BIT_OR: return " | ";
    case XR_LIR_BIT_XOR: return " ^ ";
    default: return NULL;
    }
}

static void c_integer(LirC *c, const XrLirInstructionView *v) {
    if (v->type == XR_LIR_I1 || v->op == XR_LIR_CONST) {
        c_format(c, "    v%" PRIu32 " = ", v->result);
        c_integer_literal(c, v->type, v->bits);
        c_text(c, ";\n");
        return;
    }
    c_format(c, "    v%" PRIu32 " = (", c->scratch);
    if (v->op == XR_LIR_NEG)
        c_text(c, "UINT64_C(0) - ");
    c_text(c, "(uint64_t)");
    c_value(c, v->operands[0]);
    if (v->operand_count == 2) {
        c_text(c, c_integer_binary_operator(v->op));
        c_text(c, "(uint64_t)");
        c_value(c, v->operands[1]);
    }
    c_format(c, ") & UINT64_C(%" PRIu64 ");\n", c_mask(v->type));
    c_reconstruct(c, v->type, v->result);
}
static void c_shift(LirC *c, const XrLirInstructionView *v) {
    c_text(c, "    { uint64_t xrl_bits = (uint64_t)");
    c_value(c, v->operands[0]);
    c_text(c, ", xrl_amount = (uint64_t)");
    c_value(c, v->operands[1]);
    c_text(c, " & UINT64_C(63);\n");
    c_format(c, "        v%" PRIu32 " = (", c->scratch);
    if (v->op == XR_LIR_SHL)
        c_text(c, "xrl_bits << xrl_amount");
    else if (v->type <= XR_LIR_I64)
        c_text(c, "xrl_bits >> 63 ? ~(~xrl_bits >> xrl_amount) : xrl_bits >> xrl_amount");
    else
        c_text(c, "xrl_bits >> xrl_amount");
    c_format(c, ") & UINT64_C(%" PRIu64 "); }\n", c_mask(v->type));
    c_reconstruct(c, v->type, v->result);
}

static void c_fneg(LirC *c, const XrLirInstructionView *v) {
    c_format(c, "    v%" PRIu32 " = %s-", v->result, v->type == XR_LIR_F32 ? "xrl_canonical_f32(" : "");
    c_value(c, v->operands[0]);
    c_text(c, v->type == XR_LIR_F32 ? ");\n" : ";\n");
}
static void c_float_operation(LirC *c, const XrLirInstructionView *v) {
    const char *symbol = NULL;
    if (v->op == XR_LIR_FCMP) {
        switch (v->predicate) {
            case XR_LIR_EQ: symbol = " == "; break;
            case XR_LIR_NE: symbol = " != "; break;
            case XR_LIR_LT: symbol = " < "; break;
            case XR_LIR_LE: symbol = " <= "; break;
            case XR_LIR_GT: symbol = " > "; break;
            case XR_LIR_GE: symbol = " >= "; break;
            default: c_error(c, XR_LIR_C_INVALID_LIR, "invalid floating predicate"); return;
        }
    } else {
        symbol = v->op == XR_LIR_FADD ? " + " : v->op == XR_LIR_FSUB ? " - " :
            v->op == XR_LIR_FMUL ? " * " : " / ";
    }
    c_format(c, "    v%" PRIu32 " = %s", v->result, v->type == XR_LIR_F32 ? "xrl_canonical_f32(" : "");
    c_value(c, v->operands[0]);
    c_text(c, symbol);
    c_value(c, v->operands[1]);
    c_text(c, v->type == XR_LIR_F32 ? ");\n" : ";\n");
}
static void c_float_conversion(LirC *c, const XrLirInstructionView *v) {
    if (v->op == XR_LIR_FCAST && v->type == XR_LIR_F32) {
        c_format(c, "    v%" PRIu32 " = xrl_narrow_f32(", v->result);
        c_value(c, v->operands[0]);
        c_text(c, ");\n");
    } else if (v->op == XR_LIR_ITOF || v->op == XR_LIR_FCAST) {
        /* Cast directly to the requested precision. A binary64 intermediate
         * would lose sticky bits for large integers next to an f32 midpoint. */
        c_format(c, "    v%" PRIu32 " = (%s)", v->result, v->type == XR_LIR_F32 ? "float" : "double");
        c_value(c, v->operands[0]);
        c_text(c, ";\n");
    } else {
        uint32_t source = c_located(&v->source) ? ++c->location_cursor : 0;
        uint32_t status = c_failure_status(c);
        c_text(c, "    { uint64_t xrl_bits;\n        memcpy(&xrl_bits, &");
        c_value(c, v->operands[0]); c_text(c, ", sizeof(xrl_bits));\n        ");
        if (status) c_format(c, "v%" PRIu32 " = ", status);
        else c_text(c, "if (");
        c_format(c, "xrt_f64_to_i64(%s, xrl_bits, UINT32_C(%" PRIu32 "), &", c_exec(c), source);
        c_value(c, v->result);
        if (status) c_text(c, ");\n");
        else {
            c_text(c, ") != XRT_STATUS_OK) {\n");
            c_leave_pending(c, "            ");
            c_text(c, "        }\n");
        }
        c_text(c, "    }\n");
    }
}
static void c_task_copy_result(LirC *c, uint32_t target, const char *kind, uint32_t site) {
    c_format(c, "    { XrtManagedHeader *xrl_result = xrt_native_task_copy_managed(dependency, %s, %u);\n",
        kind, site);
    c_status_leave(c, "      ");
    c_frame_home_store(c, c->homes->values[target].first_owner);
    c_text(c, "xrl_result); }\n");
}
/* A typed edge forwards its existing owners before the awaited result enters
 * its destination. The task still owns the observed owner on this edge. */
static void c_awaited_owner(LirC *c, const XrLirBlockView *target, uint32_t selected, uint32_t source) {
    const XrLirBlockData *block = &c->request->module->functions[c->function.id - 1].blocks[c->block - 1];
    const XrLirInstructionView *term = &block->instructions[c->instruction - 1].view;
    /* Only the value edge receives the awaited owner; the error edge receives E. */
    if (term->op != XR_LIR_TASK_AWAIT || selected != 1 || !c_task_owner_kind(term->type)) return;
    c->array_frame_block = 0;
    c_values_ensure(c, source);
    c_task_copy_result(c, target->parameters[0], c_task_owner_kind(term->type), source);
}

static void c_edge(LirC *c, const XrLirEdgeView *edge, uint32_t selected,
    uint32_t source, uint32_t offset) {
    bool local = (c->seen[c->function.id - 1] & LIR_C_LOCAL_OWNER_SLOTS) != 0;
    if (!local && c_values_edge(c, edge, selected, source, offset)) return;
    XrLirBlock target = {c->request->module, c->function.id, edge->target};
    XrLirBlockView block;
    xr_lir_block_view(c->request->module, target, &block);
    XR_DCHECK(block.parameter_count == edge->argument_count + offset, "validated edge matches its target");
    for (uint32_t a = 0; a < edge->argument_count; ++a)
        if (!local && c_managed_leaf(c_value_type(c, edge->arguments[a])) &&
            !xr_lir_home_stationary_edge(c->homes, edge->arguments[a], block.parameters[a + offset])) {
            c_error(c, XR_LIR_C_INVALID_LIR, "owned edge lost its common transfer");
            return;
        }
    c_text(c, "    {\n");
    bool scoped = c_held_entry_scope(c, edge->target);
    for (uint32_t a = 0; a < edge->argument_count && c->status == XR_LIR_C_OK; ++a) {
        if (xr_lir_home_stationary_edge(c->homes, edge->arguments[a], block.parameters[a + offset]) ||
            c_aliased(c, block.parameters[a + offset])) continue;
        uint64_t temp = (uint64_t) c->scratch + 1 + a;
        if (temp >= UINT32_C(8388608)) {
            c_error(c, XR_LIR_C_UNSUPPORTED, "C edge temporary index exceeds the W4 limit");
            return;
        }
        c_format(c, "        %s v%" PRIu64 " = ", c_type(c, c_value_type(c, edge->arguments[a])), temp);
        if (local && c->homes->values[edge->arguments[a]].owner_count) {
            c_text(c, "xrt_managed_home_take(&"); c_value(c, edge->arguments[a]); c_text(c, ")");
        } else c_value(c, edge->arguments[a]);
        c_text(c, ";\n");
        if (c_value_type(c, edge->arguments[a]) == XR_LIR_STATE_REF)
            c_format(c, "        XrtModuleAccess xrl_edge_access%" PRIu32
                " = xrl_access%" PRIu32 ";\n", a, edge->arguments[a]);
    }
    for (uint32_t a = 0; a < edge->argument_count && c->status == XR_LIR_C_OK; ++a) {
        if (xr_lir_home_stationary_edge(c->homes, edge->arguments[a], block.parameters[a + offset]) ||
            c_aliased(c, block.parameters[a + offset])) continue;
        if (local && c->homes->values[edge->arguments[a]].owner_count) {
            uint32_t target_id = block.parameters[a + offset];
            c_format(c, "        XrtManagedHeader *xrl_old%u = ", a);
            c_value(c, target_id); c_text(c, ";\n        "); c_value(c, target_id);
            c_format(c, " = v%" PRIu32 ";\n", c->scratch + 1 + a);
        } else c_format(c, "        v%" PRIu32 " = v%" PRIu32 ";\n", block.parameters[a + offset],
                 c->scratch + 1 + a);
        if (c_value_type(c, edge->arguments[a]) == XR_LIR_STATE_REF)
            c_format(c, "        xrl_access%" PRIu32 " = xrl_edge_access%" PRIu32 ";\n",
                block.parameters[a + offset], a);
    }
    if (local) {
        for (uint32_t a = 0; a < edge->argument_count && c_request_poll(c); ++a) {
            uint32_t id = block.parameters[a + offset];
            if (!c->homes->values[id].owner_count || xr_lir_home_stationary_edge(c->homes, edge->arguments[a], id) ||
                c_aliased(c, id)) continue;
            c_format(c, "        if (xrl_old%u) xrt_managed_drop(xrl_old%u);\n", a, a);
        }
    }
    c_held_edge(c, edge, &block, offset);
    if (scoped) c_text(c, "    }\n");
    c_loop_reads_edge(c, edge->target);
    c_held_entry(c, edge, &block, offset);
    if (offset) c_awaited_owner(c, &block, selected, source);
    c_format(c, "        goto bb%" PRIu32 ";\n    }\n", edge->target);
}
static void c_conditional(LirC *c, const XrLirInstructionView *v) {
    const XrLirFunctionData *function = &c->request->module->functions[c->function.id - 1];
    const XrLirBlockData *failure = &function->blocks[v->edges[1].target - 1];
    bool arithmetic = function->has_cleanups &&
        failure->instructions[failure->instruction_count - 1].view.op == XR_LIR_ARITHMETIC_PANIC;
    if (arithmetic) {
        /* Preserve the guest branch when a host compiler can see a caller's
         * constant zero and the failure target's nonreturning reporter. */
        c_text(c, "    { volatile _Bool xrl_arithmetic_guard = ");
        c_condition(c, v->operands[0], false);
        c_text(c, ";\n");
    }
    c_text(c, "    if (");
    if (arithmetic) c_text(c, "xrl_arithmetic_guard");
    else c_condition(c, v->operands[0], false);
    c_text(c, ") {\n");
    c_edge(c, &v->edges[0], 1, 0, 0);
    c_text(c, "    } else {\n");
    c_edge(c, &v->edges[1], 2, 0, 0);
    c_text(c, arithmetic ? "    } }\n" : "    }\n");
}

/* The execution context: the parameter of a status signature, else fetched. */
static const char *c_exec(LirC *c) {
    return c_exec_form(c, c->function.id) ? "xrl_exec" : "xrt_exec_current()";
}
/* The status value of the failure edge after the current instruction, or 0.
 * The failure point writes it; FAIL_STATUS itself emits nothing. */
static uint32_t c_failure_status(const LirC *c) {
    const XrLirBlockData *block = &c->request->module->functions[c->function.id - 1].blocks[c->block - 1];
    if (c->instruction >= block->instruction_count) return 0;
    const XrLirInstructionView *next = &block->instructions[c->instruction].view;
    return next->op == XR_LIR_FAIL_STATUS ? next->result : 0;
}
static void c_failure_branch(LirC *c, const XrLirInstructionView *v) {
    XrLirBlockView failure;
    const XrLirModule *module = c->request->module;
    xr_lir_block_view(module, (XrLirBlock){module, c->function.id, v->edges[1].target}, &failure);
    /* Edges are emitted in their order: home transfers are read in sequence. */
    c_text(c, "    if (");
    c_value(c, v->operands[0]);
    c_text(c, " == 0) {\n");
    c_edge(c, &v->edges[0], 1, 0, 0);
    c_text(c, "    } else {\n");
    /* An absent optional or an uninitialized State slot has no payload.
     * Jump straight to the failure transfer so no C path can reach a
     * success use without defining it. */
    const XrLirBlockData *block = &module->functions[c->function.id - 1].blocks[c->block - 1];
    if (c->instruction >= 3 && block->instructions[c->instruction - 3].view.op == XR_LIR_NULLABLE_UNWRAP)
        c_format(c, "xrl_unwrap_failed%" PRIu32 ": ;\n", v->operands[0]);
    if (c->held_jumped) {
        c_format(c, "xrl_held_failed%" PRIu32 ": ;\n", v->operands[0]);
        c->held_jumped = false;
    }
    if (c->state_jumped) {
        c_format(c, "xrl_state_failed%" PRIu32 ": ;\n", v->operands[0]);
        c->state_jumped = false;
    }
    /* A failed drive or step skips result construction. Its jump must
     * reach only the failure transfer, even when C cannot see the binding
     * that the runtime updated before the jump. */
    if (c->driven_failure) {
        XR_CHECK(c->driven_failure == v->operands[0], "a drive jumps to its own failure transfer");
        c_format(c, "xrl_driven_failure%" PRIu32 ": ;\n"
            "      v%" PRIu32 " = xrt_exec_current()->status;\n", c->driven_failure, c->driven_failure);
        c->driven_failure = 0;
    }
    c_format(c, "      v%" PRIu32 " = ", failure.parameters[0]);
    c_value(c, v->operands[0]);
    c_text(c, ";\n");
    c_edge(c, &v->edges[1], 2, 0, 1);
    c_text(c, "    }\n");
}

static void c_division(LirC *c, const XrLirInstructionView *v) {
    bool guarded = c_arithmetic_point(c, v);
    uint32_t status = c_failure_status(c);
    /* A divisor proven nonzero here never fails. */
    if (!guarded && status) c_format(c, "    v%" PRIu32 " = 0;\n", status);
    if (guarded) {
        uint32_t source = c_located(&v->source) ? ++c->location_cursor : 0;
        /* One volatile read keeps host constant propagation from diagnosing
         * guest code after a known panic as unreachable. The check and the
         * operation share the same captured value. */
        c_text(c, "    { volatile int64_t xrl_guard = ");
        c_value(c, v->operands[1]);
        c_text(c, ";\n    int64_t xrl_divisor = xrl_guard;\n");
        if (status)
            /* The failure edge after the division reads the recorded status;
             * the context is fetched only on the failing path. */
            c_format(c, "    v%" PRIu32 " = 0;\n    if (xrl_divisor == INT64_C(0)) { v%" PRIu32
                " = (uint8_t)xrt_fail_arithmetic(%s, UINT32_C(%u), UINT32_C(%" PRIu32 ")); "
                "xrl_divisor = INT64_C(1); }\n", status, status, c_exec(c), v->op == XR_LIR_DIV ? 420u : 421u, source);
        else {
            c_format(c, "    if (xrl_divisor == INT64_C(0)) { "
                "(void)xrt_fail_arithmetic(%s, UINT32_C(%u), UINT32_C(%" PRIu32 "));\n",
                c_exec(c), v->op == XR_LIR_DIV ? 420u : 421u, source);
            c_leave_pending(c, "        ");
            c_text(c, "    }\n");
        }
    }
    /* Select the wrapping pair before C can evaluate signed overflow. */
    c_format(c, "    v%" PRIu32 " = ", v->result);
    c_value(c, v->operands[0]);
    c_text(c, " == INT64_MIN && ");
    if (guarded)
        c_text(c, "xrl_divisor");
    else
        c_value(c, v->operands[1]);
    c_text(c, " == -INT64_C(1) ? ");
    c_text(c, v->op == XR_LIR_DIV ? "INT64_MIN" : "INT64_C(0)");
    c_text(c, " : ");
    c_value(c, v->operands[0]);
    c_text(c, v->op == XR_LIR_DIV ? " / " : " % ");
    if (guarded)
        c_text(c, "xrl_divisor");
    else
        c_value(c, v->operands[1]);
    c_text(c, guarded ? "; }\n" : ";\n");
}
static void c_invoke(LirC *c,const XrLirInstructionView *v,uint32_t source) {
    bool indirect = v->op == XR_LIR_INVOKE_INDIRECT;
    XrLirFunctionView callee = {0};
    XrLirCallableType signature = {0};
    if (indirect) {
        XR_CHECK(c_callable_type(c, c_value_type(c, v->operands[0]), &signature) && signature.throws,
            "verified indirect Invoke has its exact throwing signature");
        callee.result = signature.result;
        callee.error = signature.error_type;
    } else xr_lir_function_view(c->request->module,(XrLirFunction){c->request->module,v->callee},&callee);
    XrLirBlockView normal,failure;
    xr_lir_block_view(c->request->module,(XrLirBlock){c->request->module,c->function.id,v->edges[0].target},&normal);
    xr_lir_block_view(c->request->module,(XrLirBlock){c->request->module,c->function.id,v->edges[1].target},&failure);
    bool owned=c_values_owned_type(c,callee.result);
    /* An error whose owners its tag selects lands in its value home, which
     * is empty until the callee moves the thrown bytes in. */
    bool error_home=c->homes && c->homes->values[failure.parameters[0]].value_home;
    if (owned || error_home) c_values_ensure(c,source);
    if (!indirect && (c->seen[v->callee - 1] & LIR_C_TIMEOUT_ROOT_STEP) &&
        c_timeout_root_invoke(c,c->function.id,v->callee)) {
        c_text(c,"    "); c_value(c,failure.parameters[0]);
        c_format(c," = (%s){0};\n",c_type(c,callee.error));
        c_text(c,"    { volatile int64_t xrl_status = xrt_native_task_drive_step("); c_fresh_step_call(c,v->callee);
        if (v->operand_count) { c_text(c,", "); c_value(c,v->operands[0]); }
        c_format(c,"), %u).value;\n",source);
        if (c->view.recovered && c_status_handler(c, v->edges[1].target))
            c_text(c, "        if (xrt_exec_current()->status != XRT_STATUS_OK) xrl_status = 1;\n");
        else c_root_driven(c,"        ");
        c_text(c,"        if (xrl_status == 0) {\n");
        c_edge(c,&v->edges[0],1,source,0);
        c_text(c,"        }\n");
        c_edge(c,&v->edges[1],2,source,1);
        c_text(c,"    }\n");
        return;
    }
    /* A caller holding the context calls the body that returns its value and
     * reads the status: an error takes the error edge and is cleared there.
     * A panic or a fatal failure takes the same edge when its handler opens
     * with a status read, and otherwise still leaves through the context. */
    bool dispatch = c->view.recovered && c_status_handler(c, v->edges[1].target);
    if (!indirect && c_error_twin(c, v->callee) && (c_exec_form(c, c->function.id) || dispatch) &&
        !c_task_call_site(c, v)) {
        const char *exec = c_exec(c);
        if (!error_home)
            c_format(c,"    v%" PRIu32 " = (%s){0};\n",failure.parameters[0],c_type(c,callee.error));
        c_text(c, "    ");
        if (callee.result != XR_LIR_UNIT) c_format(c, "v%" PRIu32 " = ", normal.parameters[0]);
        c_format(c, "xrl_f%" PRIu32 "_s(%s", v->callee, exec);
        for (uint32_t a = 0; a < v->operand_count; ++a) {
            c_text(c, ", ");
            c_call_argument(c, callee.parameter_types[a], v->operands[a]);
        }
        c_text(c, ", &");
        c_value(c, failure.parameters[0]);
        c_format(c, ");\n    if (%s->status == XRT_STATUS_OK) {\n", exec);
        c_edge(c, &v->edges[0], 1, source, xr_lir_edge_parameter_offset(v, 0));
        if (c_status_handler(c, v->edges[1].target))
            c_format(c, "    }\n    if (%s->status == XRT_STATUS_ERROR) %s->status = XRT_STATUS_OK;\n", exec, exec);
        else {
            c_text(c, "    }\n    if (xrl_exec->status != XRT_STATUS_ERROR) {\n");
            c_leave_pending(c, "        ");
            c_text(c, "    }\n    xrl_exec->status = XRT_STATUS_OK;\n");
        }
        c_edge(c, &v->edges[1], 2, source, xr_lir_edge_parameter_offset(v, 1));
        return;
    }
    /* The callee writes one output. Initialize the private receivers because
     * C compilers cannot correlate the volatile status with those writes. */
    if (callee.result != XR_LIR_UNIT && !owned)
        c_format(c,"    v%" PRIu32 " = (%s){0};\n",normal.parameters[0],c_type(c,callee.result));
    if (!error_home)
        c_format(c,"    v%" PRIu32 " = (%s){0};\n",failure.parameters[0],c_type(c,callee.error));
    /* Like a guarded division, keep both verified guest continuations
     * visible even when MSVC inlines a call with a constant argument. */
    c_text(c,"    { volatile uint8_t xrl_status = ");
    if (indirect) {
        c_callable_entry(c, v->operands[0], false);
        if (owned) c_callable_landing(c, normal.parameters[0]);
        c_text(c, ", ");
    } else {
        /* A landing callee with the context leaves its failure there for the
         * handler that reads the status. */
        if (owned && c_values_status(c, v->callee) && (c_exec_form(c, c->function.id) || dispatch) &&
            c_status_handler(c, v->edges[1].target))
            c_format(c, "xrl_f%" PRIu32 "_s(%s, ", v->callee, c_exec(c));
        else {
            c_function_name(c,v->callee);
            c_text(c,"(");
        }
        if (owned) {
            c_values_call_landing(c,v->callee,normal.parameters[0]);
            c_text(c,", ");
        }
    }
    for (uint32_t a = indirect; a < v->operand_count; ++a) {
        XrLirType type = indirect ? signature.parameters[a - 1].type : callee.parameter_types[a];
        c_call_argument(c, type, v->operands[a]);
        c_text(c,", ");
    }
    if (callee.result != XR_LIR_UNIT && !owned) c_format(c,"&v%" PRIu32 ", ",normal.parameters[0]);
    c_text(c,"&");
    c_value(c,failure.parameters[0]);
    if (!indirect && c_strict_utf8_function(c, v->callee)) c_format(c, ", UINT32_C(%" PRIu32 ")", source);
    c_text(c, ");\n");
    if (c->runtime && !dispatch) c_status_leave(c, "        ");
    if (!v->edges[0].argument_count) {
        c_format(c, "        if (xrl_status == UINT8_C(0)) goto bb%" PRIu32 ";\n"
            "        goto bb%" PRIu32 ";\n    }\n",
            v->edges[0].target, v->edges[1].target);
        return;
    }
    c_text(c, "        if (xrl_status == UINT8_C(0)) {\n");
    c_edge(c, &v->edges[0], 1, source, xr_lir_edge_parameter_offset(v, 0));
    c_text(c, "        }\n");
    c_edge(c, &v->edges[1], 2, source, xr_lir_edge_parameter_offset(v, 1));
    c_text(c, "    }\n");
}

static const char *c_channel_element(XrLirType type) {
    switch (type) {
    case XR_LIR_I64: return "XRT_VALUE_I64";
    case XR_LIR_STRING: return "XRT_VALUE_STRING";
    case XR_LIR_ARRAY: return "XRT_VALUE_ARRAY_U8";
    default: return NULL;
    }
}

static void c_checked_channel(LirC *c, const XrLirInstructionView *v) {
    uint32_t source = c_located(&v->source) ? ++c->location_cursor : 0;
    const XrLirModule *module = c->request->module;
    XrLirBlockView normal, failure;
    xr_lir_block_view(module, (XrLirBlock){module,c->function.id,v->edges[0].target}, &normal);
    xr_lir_block_view(module, (XrLirBlock){module,c->function.id,v->edges[1].target}, &failure);
    const XrLirValueHome *home = c->homes ? &c->homes->values[normal.parameters[0]] : NULL;
    bool field = v->op == XR_LIR_CHECKED_CHANNEL_FIELD;
    if (!home || home->owner_count != (field ? 1u : 2u) || home->first_owner == SIZE_MAX) {
        c_error(c, XR_LIR_C_INVALID_LIR, "checked Channel operation requires its endpoint homes");
        return;
    }
    c_checked_managed_frame(c);
    if (field) {
        c_text(c, "        xrl_checked_status = xrt_inline_value_replace(");
        c_values_replace_arguments(c, normal.parameters[0]);
        c_text(c, "&");
        c_value(c, v->operands[0]);
        c_format(c, ".f%" PRIu64 ");\n", v->bits);
    } else {
        const char *element = c_channel_element(xr_lir_channel_pair_element(module, v->type));
        if (!element) { c_error(c, XR_LIR_C_INVALID_LIR, "missing Channel payload for checked construction"); return; }
        c_text(c, "      { XrtManagedHeader *xrl_sender = NULL, *xrl_receiver = NULL;\n"
            "        xrl_checked_status = xrt_native_channel_new_checked(");
        c_value(c, v->operands[0]);
        c_format(c, ", %s, UINT32_C(%" PRIu32 "), &xrl_sender, &xrl_receiver);\n", element, source);
        c_frame_home_store(c, home->first_owner);
        c_text(c, "xrl_sender);\n");
        c_frame_home_store(c, home->first_owner + 1);
        c_text(c, "xrl_receiver); }\n");
    }
    c_text(c, "      if (xrl_checked_status == XRT_MANAGED_OK) {\n");
    c_edge(c, &v->edges[0], 1, source, 1);
    c_format(c, "      } else { v%u = (uint64_t)xrl_checked_status;\n", failure.parameters[0]);
    c_edge(c, &v->edges[1], 2, source, 1);
    c_text(c, "      }\n    }\n");
}

/* A Class Array mutator builds its replacement in its own pending backing,
 * so its checked form needs only a status, never a frame. */
static void c_checked_status_open(LirC *c) {
    c_text(c, "    { XrtManagedStatus xrl_checked_status;\n");
}

static void c_class_array_push_status(LirC *c, const XrLirInstructionView *v) {
    uint32_t source = c_located(&v->source) ? ++c->location_cursor : 0;
    c_checked_status_open(c);
    c_class_array_field(c, v, source);
    c_text(c, "        ");
    c_value(c, v->result);
    c_format(c, " = xrt_native_managed_call_status(xrl_checked_status, UINT32_C(%" PRIu32 "));\n    }\n", source);
}

static void c_checked_nullable_i64_unwrap(LirC *c, const XrLirInstructionView *v) {
    uint32_t source = c_located(&v->source) ? ++c->location_cursor : 0;
    const XrLirModule *module = c->request->module;
    XrLirBlockView normal, failure;
    xr_lir_block_view(module, (XrLirBlock){module, c->function.id, v->edges[0].target}, &normal);
    xr_lir_block_view(module, (XrLirBlock){module, c->function.id, v->edges[1].target}, &failure);
    c_text(c, "    if (");
    c_value(c, v->operands[0]);
    c_format(c, ".tag) {\n      v%u = ", normal.parameters[0]);
    c_value(c, v->operands[0]);
    c_text(c, ".payload;\n");
    c_edge(c, &v->edges[0], 1, source, 1);
    c_format(c, "    } else { v%u = 1;\n", failure.parameters[0]);
    c_edge(c, &v->edges[1], 2, source, 1);
    c_text(c, "    }\n");
}

static void c_checked_direct_call(LirC *c, const XrLirInstructionView *v) {
    uint32_t source = c_located(&v->source) ? ++c->location_cursor : 0;
    const XrLirModule *module = c->request->module;
    XrLirBlockView failure;
    xr_lir_block_view(module, (XrLirBlock){module, c->function.id, v->edges[1].target}, &failure);
    c_text(c, "    { uint64_t xrl_fault = ");
    c_function_name(c, v->callee);
    c_text(c, "(");
    c_value(c, v->operands[0]);
    c_text(c, ");\n      if (!xrl_fault) {\n");
    c_edge(c, &v->edges[0], 1, source, 0);
    c_format(c, "      } else { v%u = xrl_fault;\n", failure.parameters[0]);
    c_edge(c, &v->edges[1], 2, source, 1);
    c_text(c, "      }\n    }\n");
}

static void c_pipe_call_target(LirC *c) {
    uint32_t target = c->function.id;
    bool spawn = c->view.parameter_count == 3;
    bool endpoints = c->view.parameter_count == 2;
    c_format(c, "typedef struct { XrlLanding_%u result; uint32_t source;", target);
    if (spawn) c_text(c, " XrtManagedHeader *command; int64_t stdout_token, stderr_token;");
    if (endpoints) c_text(c, " int64_t read, write;");
    c_format(c, " } XrlPipeCall_%u;\n"
        "static void xrl_pipe_call_%u(void *context) {\n"
        "    const XrlPipeCall_%u *call = context;\n    ", target, target, target);
    c_function_name(c, target);
    c_text(c, "(call->result");
    if (spawn) c_text(c, ", call->command, call->stdout_token, call->stderr_token");
    if (endpoints) c_text(c, ", call->read, call->write");
    if (c_strict_utf8_function(c, target)) c_text(c, ", call->source");
    c_text(c, ");\n}\n");
}

static void c_checked_pipe_call(LirC *c, const XrLirInstructionView *v) {
    uint32_t source = c_located(&v->source) ? ++c->location_cursor : 0;
    const XrLirModule *module = c->request->module;
    XrLirBlockView normal, failure;
    xr_lir_block_view(module, (XrLirBlock){module, c->function.id, v->edges[0].target}, &normal);
    xr_lir_block_view(module, (XrLirBlock){module, c->function.id, v->edges[1].target}, &failure);
    c_format(c, "    { XrlPipeCall_%u call = {", v->callee);
    c_values_call_landing(c, v->callee, normal.parameters[0]);
    c_format(c, ", UINT32_C(%u)", source);
    for (uint32_t a = 0; a < v->operand_count; ++a) {
        c_text(c, ", ");
        c_value(c, v->operands[a]);
    }
    c_format(c, "};\n      if (xrt_native_pipe_call_checked(xrl_pipe_call_%u, &call, UINT32_C(%u))) {\n",
        v->callee, source);
    c_edge(c, &v->edges[0], 1, source, 1);
    c_format(c, "      } else { v%u = UINT64_C(1);\n", failure.parameters[0]);
    c_status_leave(c, "        ");
    c_edge(c, &v->edges[1], 2, source, 1);
    c_text(c, "      }\n    }\n");
}

static void c_checked_capture_new(LirC *c, const XrLirInstructionView *v) {
    uint32_t source = c_located(&v->source) ? ++c->location_cursor : 0;
    const XrLirModule *module = c->request->module;
    XrLirBlockView normal, failure;
    xr_lir_block_view(module, (XrLirBlock){module, c->function.id, v->edges[0].target}, &normal);
    xr_lir_block_view(module, (XrLirBlock){module, c->function.id, v->edges[1].target}, &failure);
    const XrLirValueHome *home = &c->homes->values[normal.parameters[0]];
    XrLirType payload;
    XR_CHECK(xr_lir_class_payload(module, v->type, &payload) && home->owner_count == 1 &&
        home->first_owner < c->homes->frame.slot_count, "capture creation has a verified row and owner");
    c_checked_managed_frame(c);
    c_format(c, "      { const %s capture = {", c_type(c, payload));
    for (uint32_t a = 0; a < v->operand_count; ++a) {
        if (a) c_text(c, ", ");
        c_value(c, v->operands[a]);
    }
    c_format(c, "};\n        XrtManagedHeader *xrl_made = xrt_native_capture_class_create_checked("
        "&xrl_value_image, UINT32_C(%u), &capture, UINT32_C(%u));\n"
        "        if (xrl_made) {\n", home->type, source);
    c_frame_home_store(c, home->first_owner);
    c_text(c, "xrl_made);\n");
    c_edge(c, &v->edges[0], 1, source, 1);
    c_format(c, "        }\n      } else xrt_native_pipe_managed_pending(xrl_checked_status, UINT32_C(%u));\n"
        "      v%u = UINT64_C(1);\n", source, failure.parameters[0]);
    c_status_leave(c, "      ");
    c_edge(c, &v->edges[1], 2, source, 1);
    c_text(c, "    }\n");
}

static void c_checked_capture_byte(LirC *c, const XrLirInstructionView *v) {
    uint32_t source = c_located(&v->source) ? ++c->location_cursor : 0;
    const XrLirModule *module = c->request->module;
    XrLirBlockView normal, failure;
    xr_lir_block_view(module, (XrLirBlock){module, c->function.id, v->edges[0].target}, &normal);
    xr_lir_block_view(module, (XrLirBlock){module, c->function.id, v->edges[1].target}, &failure);
    c_text(c, "    { XrtManagedStatus lookup = xrt_native_capture_byte_get(");
    c_value(c, v->operands[0]);
    c_text(c, ", ");
    c_value(c, v->operands[1]);
    c_text(c, ", &");
    c_value(c, normal.parameters[0]);
    c_text(c, ");\n      if (lookup == XRT_MANAGED_OK) {\n");
    c_edge(c, &v->edges[0], 1, source, 1);
    c_format(c, "      } else { xrt_native_pipe_managed_pending(lookup, UINT32_C(%u));\n"
        "        v%u = UINT64_C(1);\n", source, failure.parameters[0]);
    c_edge(c, &v->edges[1], 2, source, 1);
    c_text(c, "      }\n    }\n");
}

static void c_checked_capture_empty(LirC *c, const XrLirInstructionView *v) {
    uint32_t source = c_located(&v->source) ? ++c->location_cursor : 0;
    const XrLirModule *module = c->request->module;
    XrLirBlockView normal, failure;
    xr_lir_block_view(module, (XrLirBlock){module, c->function.id, v->edges[0].target}, &normal);
    xr_lir_block_view(module, (XrLirBlock){module, c->function.id, v->edges[1].target}, &failure);
    const XrLirValueHome *home = &c->homes->values[normal.parameters[0]];
    if (!c->homes->owned_frame_needed || home->owner_count != 1 || home->first_owner >= c->homes->frame.slot_count) {
        c_error(c, XR_LIR_C_INVALID_LIR, "capture buffer requires its verified byte Array receiving home");
        return;
    }
    c_checked_managed_frame(c);
    c_text(c, "      { XrtManagedHeader *xrl_made = NULL;\n"
        "        xrl_checked_status = xrt_native_array_empty_checked(XRT_BACKING_ARRAY_U8, &xrl_made);\n");
    c_frame_home_store(c, home->first_owner);
    c_text(c, "xrl_made); }\n      if (xrl_checked_status == XRT_MANAGED_OK) {\n");
    c_edge(c, &v->edges[0], 1, source, 1);
    c_format(c, "      } else xrt_native_pipe_managed_pending(xrl_checked_status, UINT32_C(%u));\n"
        "      v%u = UINT64_C(1);\n", source, failure.parameters[0]);
    c_edge(c, &v->edges[1], 2, source, 1);
    c_text(c, "    }\n");
}

static void c_checked_capture_push(LirC *c, const XrLirInstructionView *v) {
    uint32_t source = c_located(&v->source) ? ++c->location_cursor : 0;
    const XrLirModule *module = c->request->module;
    XrLirBlockView failure;
    xr_lir_block_view(module, (XrLirBlock){module, c->function.id, v->edges[1].target}, &failure);
    const XrLirHomeBinding *binding = &c->homes->bindings[v->operands[0]];
    if (binding->kind != XR_LIR_HOME_BINDING_LOCAL) {
        c_error(c, XR_LIR_C_INVALID_LIR, "capture append lost its exact local binding");
        return;
    }
    c_text(c, "    { XrtManagedStatus mutation = xrt_native_array_update_place_checked(");
    c_value(c, v->operands[0]);
    c_text(c, ", XRT_BACKING_ARRAY_U8, &(XrtArrayUpdate){XRT_ARRAY_UPDATE_PUSH, 0, ");
    c_array_item(c, XR_LIR_U8, v->operands[1]);
    c_text(c, "});\n      if (mutation == XRT_MANAGED_OK) {\n");
    c_edge(c, &v->edges[0], 1, source, 0);
    c_format(c, "      } else { xrt_native_pipe_managed_pending(mutation, UINT32_C(%u));\n"
        "        v%u = UINT64_C(1);\n", source, failure.parameters[0]);
    c_edge(c, &v->edges[1], 2, source, 1);
    c_text(c, "      }\n    }\n");
}

static void c_checked_class_array_edit(LirC *c, const XrLirInstructionView *v) {
    bool shift = v->op == XR_LIR_CHECKED_CLASS_ARRAY_SHIFT_I64;
    uint32_t source = c_located(&v->source) ? ++c->location_cursor : 0;
    const XrLirModule *module = c->request->module;
    XrLirBlockView normal, failure;
    xr_lir_block_view(module, (XrLirBlock){module, c->function.id, v->edges[0].target}, &normal);
    xr_lir_block_view(module, (XrLirBlock){module, c->function.id, v->edges[1].target}, &failure);
    if (shift) c_text(c, "    { XrtArrayI64Shift xrl_shift = {0};\n");
    c_checked_status_open(c);
    if (shift) {
        const XrLirValueHome *object = &c->homes->values[v->operands[0]];
        c_text(c, "        xrl_checked_status = xrt_native_class_array_field_shift_i64_checked(&(XrtNativeClassField){");
        c_value(c, v->operands[0]);
        c_format(c, ", &xrl_value_image, UINT32_C(%" PRIu32 "), UINT32_C(%" PRIu64
            ")}, &xrl_shift, UINT32_C(%" PRIu32 "));\n", object->type, v->bits, source);
        c_text(c, "      if (xrl_checked_status == XRT_MANAGED_OK && !xrl_shift.cancelled) {\n        ");
        c_value(c, normal.parameters[0]);
        c_text(c, ".tag = xrl_shift.present;\n        ");
        c_value(c, normal.parameters[0]);
        c_text(c, ".payload = xrl_shift.value;\n");
    } else {
        c_class_array_field(c, v, source);
        c_text(c, "      if (xrl_checked_status == XRT_MANAGED_OK) {\n");
    }
    c_edge(c, &v->edges[0], 1, source, shift);
    c_format(c, "      } else { v%u = %s(uint64_t)xrl_checked_status;\n", failure.parameters[0],
        shift ? "xrl_shift.cancelled ? XRT_ARRAY_I64_SHIFT_CANCELLED : " : "");
    c_edge(c, &v->edges[1], 2, source, 1);
    c_text(c, "      }\n    }\n");
    if (shift) c_text(c, "    }\n");
}

static void c_checked_task_aggregate(LirC *c, const XrLirInstructionView *v) {
    uint32_t source = c_located(&v->source) ? ++c->location_cursor : 0;
    const XrLirModule *module = c->request->module;
    XrLirBlockView normal, failure;
    xr_lir_block_view(module, (XrLirBlock){module,c->function.id,v->edges[0].target}, &normal);
    xr_lir_block_view(module, (XrLirBlock){module,c->function.id,v->edges[1].target}, &failure);
    const char *item = v->type == XR_LIR_TASK_UNIT ? "XRT_VALUE_ARRAY_TASK_UNIT" :
        v->type == XR_LIR_TASK_STRING ? "XRT_VALUE_ARRAY_TASK_STRING" : "XRT_VALUE_ARRAY_TASK_I64";
    c_format(c, "    { XrtTaskHandle xrl_aggregate_task = 0;\n"
        "      XrtManagedStatus xrl_aggregate_status = xrt_native_task_array_aggregate_checked(%s, %s, ",
        item, v->bits == XR_LIR_ARRAY_OP_TASK_FIRST ? "true" : "false");
    if (v->operand_count) {
        c_text(c, "(const XrtTaskHandle[]){");
        for (uint32_t i = 0; i < v->operand_count; ++i) {
            if (i) c_text(c, ", ");
            c_value(c, v->operands[i]);
        }
        c_text(c, "}");
    } else c_text(c, "NULL");
    c_format(c, ", %u, %u, &xrl_aggregate_task);\n"
        "      if (xrl_aggregate_status == XRT_MANAGED_OK) { v%u = xrl_aggregate_task;\n",
        v->operand_count, source, normal.parameters[0]);
    c_edge(c, &v->edges[0], 1, source, 1);
    c_format(c, "      } else { v%u = (uint64_t)xrl_aggregate_status;\n", failure.parameters[0]);
    c_edge(c, &v->edges[1], 2, source, 1);
    c_text(c, "      }\n    }\n");
}

static void c_channel_instruction(LirC *c, const XrLirInstructionView *v) {
    uint32_t source = c_located(&v->source) ? ++c->location_cursor : 0;
    uint32_t group = v->op == XR_LIR_CHANNEL_CLOSE ? c_current_group(c) : 0;
    if (group) {
        c_format(c,"    if (!xrt_native_scope_close(v%u, ",group);
        c_value(c,v->operands[0]);
        c_format(c,", %u)) goto xrl_scope_abort%u;\n",source,group);
        return;
    }
    if (v->op == XR_LIR_CHANNEL_NEW) {
        const XrLirValueHome *home = c->homes ? &c->homes->values[v->result] : NULL;
        if (!home || home->owner_count != 2 || home->first_owner == SIZE_MAX) {
            c_error(c, XR_LIR_C_INVALID_LIR, "channel construction requires two managed endpoint homes");
            return;
        }
        const char *element = c_channel_element(xr_lir_channel_pair_element(c->request->module, v->type));
        if (!element) { c_error(c, XR_LIR_C_INVALID_LIR, "missing Channel payload for construction"); return; }
        c_values_ensure(c, source);
        c_text(c, "    { XrtManagedHeader *xrl_sender = NULL, *xrl_receiver = NULL;\n"
            "    xrt_native_channel_new(");
        c_value(c, v->operands[0]);
        c_format(c, ", %s, &xrl_sender, &xrl_receiver, %" PRIu32 ");\n", element, source);
        c_frame_home_store(c, home->first_owner);
        c_text(c, "xrl_sender);\n");
        c_frame_home_store(c, home->first_owner + 1);
        c_text(c, "xrl_receiver); }\n");
        uint32_t status = c_failure_status(c);
        if (status) c_format(c, "    v%" PRIu32 " = xrt_exec_current()->status;\n", status);
        else c_status_leave(c, "    ");
        return;
    } else if (v->op == XR_LIR_CHANNEL_TRY_RECV || v->op == XR_LIR_CHANNEL_TRY_SEND) {
        bool send = v->op == XR_LIR_CHANNEL_TRY_SEND;
        XrLirType element = xr_lir_channel_element(c_value_type(c, v->operands[0]), send);
        if (!element) { c_error(c, XR_LIR_C_INVALID_LIR, "missing Channel payload for operation"); return; }
        const char *family = element == XR_LIR_ARRAY ? "array_u8" : element == XR_LIR_STRING ? "string" : "i64";
        if (element != XR_LIR_I64 && !send) c_values_ensure(c, source);
        c_text(c, "    ");
        c_value(c, v->result);
        c_format(c, " = (%s){0};\n    ", c_type(c, v->type));
        c_value(c, v->result);
        c_format(c, ".tag = (uint8_t)xrt_native_channel_%s_try_%s(", family, send ? "send" : "recv");
    } else {
        c_text(c, "    ");
        if (v->result) c_format(c, "v%" PRIu32 " = ", v->result);
        c_format(c, "xrt_native_channel_%s(", v->op == XR_LIR_CHANNEL_CLOSE ? "close" :
            v->op == XR_LIR_CHANNEL_CAPACITY ? "capacity" : "is_closed");
    }
    c_value(c, v->operands[0]);
    if (v->op == XR_LIR_CHANNEL_TRY_SEND) { c_text(c, ", "); c_value(c, v->operands[1]); }
    if (v->op == XR_LIR_CHANNEL_TRY_RECV) {
        c_text(c, ", &");
        c_value(c, v->result);
        c_text(c, ".payload.variant0.f0");
    }
    c_format(c, ", %" PRIu32 ");\n", source);
    uint32_t status = c_failure_status(c);
    if (status) c_format(c, "    v%" PRIu32 " = xrt_exec_current()->status;\n", status);
    else c_status_leave(c, "    ");
}

/* The runtime starts the stream's pumps and stores its receiver in the
 * result's home; the sources stay borrowed. */
static void c_channel_stream(LirC *c, const XrLirInstructionView *v) {
    uint32_t source = c_located(&v->source) ? ++c->location_cursor : 0;
    const XrLirValueHome *home = c->homes ? &c->homes->values[v->result] : NULL;
    if (!home || home->owner_count != 1 || home->first_owner == SIZE_MAX) {
        c_error(c, XR_LIR_C_INVALID_LIR, "a stream requires one managed receiver home");
        return;
    }
    c_values_ensure(c, source);
    c_runtime_open(c);
    if (v->op == XR_LIR_CHANNEL_PRODUCE) {
        c_text(c, "      XrtManagedHeader *xrl_receiver = xrt_native_channel_produce_i64(");
        c_value(c, v->operands[0]);
        c_text(c, ", ");
        c_value(c, v->operands[1]);
        c_format(c, ", UINT32_C(%" PRIu32 "));\n", source);
    } else {
        c_text(c, "      XrtManagedHeader *const xrl_sources[] = {");
        for (uint32_t a = 0; a < v->operand_count; ++a) {
            if (a) c_text(c, ", ");
            c_value(c, v->operands[a]);
        }
        c_format(c, "};\n      XrtManagedHeader *xrl_receiver = xrt_native_channel_merge_i64(xrl_sources, UINT32_C(%" PRIu32
            "), UINT32_C(%" PRIu32 "));\n", v->operand_count, source);
    }
    c_text(c, "      if (xrl_x->status == XRT_STATUS_OK) ");
    c_frame_home_store(c, home->first_owner);
    c_text(c, "xrl_receiver);\n");
    c_runtime_close(c);
}

static void c_atomic_f64_instruction(LirC *c, const XrLirInstructionView *v, uint32_t source) {
    bool create = v->op == XR_LIR_ATOMIC_NEW, compare = v->op == XR_LIR_ATOMIC_COMPARE_EXCHANGE;
    bool read = v->op == XR_LIR_ATOMIC_LOAD, store = v->op == XR_LIR_ATOMIC_STORE;
    if (create) c_values_ensure(c,source);
    c_text(c,"    { ");
    if (!read) {
        c_text(c,"uint64_t input; memcpy(&input, &");
        c_value(c,v->operands[create ? 0 : 1]);
        c_text(c,", sizeof(input)); ");
    }
    if (create) {
        c_format(c,"XrtManagedHeader *cell = xrt_native_atomic_f64_new(input, %u);\n",source);
        c->leave_edge = c_failure_status(c);
        c_status_leave(c, "      ");
        c_frame_home_store(c,c->homes->values[v->result].first_owner);
        c_text(c, "cell); }\n");
        return;
    }
    if (compare) {
        c_text(c,"uint64_t desired; memcpy(&desired, &");
        c_value(c,v->operands[2]);
        c_text(c,", sizeof(desired)); bool ok = xrt_native_atomic_compare_exchange(");
        c_value(c,v->operands[0]);
        c_format(c,", XRT_VALUE_ATOMIC_F64, &input, desired, %u, %u); ",(uint32_t)v->bits,source);
        c_format(c,"memcpy(&v%u.f0, &input, sizeof(input)); v%u.f1 = ok; }\n",v->result,v->result);
        return;
    }
    if (v->op == XR_LIR_ATOMIC_FETCH_ADD || v->op == XR_LIR_ATOMIC_FETCH_SUB) {
        c_text(c,"uint64_t observed = xrt_native_atomic_f64_load(");
        c_value(c,v->operands[0]);
        c_format(c,", 0, %u); while (!xrt_native_atomic_f64_attempt(",source);
        c_value(c,v->operands[0]);
        c_format(c,", &observed, input, %s, %u, %u)) {\n",v->op == XR_LIR_ATOMIC_FETCH_SUB ? "true" : "false",
            (uint32_t)v->bits,source);
        c->leave_edge = c_failure_status(c);
        c_status_leave(c, "      ");
        c_text(c, "    } ");
        if (v->result) c_format(c,"memcpy(&v%u, &observed, sizeof(observed)); ",v->result);
        c_text(c,"}\n");
        return;
    }
    if (v->result) c_text(c,"uint64_t observed = ");
    const char *name = read ? "load" : store ? "store" : "swap";
    c_format(c,"xrt_native_atomic_f64_%s(",name);
    c_value(c,v->operands[0]);
    if (!read) c_text(c,", input");
    c_format(c,", %u, %u); ",(uint32_t)v->bits,source);
    if (v->result) c_format(c,"memcpy(&v%u, &observed, sizeof(observed)); ",v->result);
    c_text(c,"}\n");
}

static void c_atomic_instruction(LirC *c, const XrLirInstructionView *v) {
    uint32_t source = c_located(&v->source) ? ++c->location_cursor : 0;
    XrLirType handle = v->op == XR_LIR_ATOMIC_NEW ? v->type : c_value_type(c, v->operands[0]);
    if (handle == XR_LIR_ATOMIC_F64) { c_atomic_f64_instruction(c,v,source); return; }
    bool flag = handle == XR_LIR_ATOMIC_BOOL;
    const char *element = flag ? "bool" : "i64";
    if (v->op == XR_LIR_ATOMIC_COMPARE_EXCHANGE) {
        c_text(c, "    { uint64_t observed = (uint64_t)");
        c_value(c, v->operands[1]);
        c_text(c, "; bool success = xrt_native_atomic_compare_exchange(");
        c_value(c, v->operands[0]);
        c_format(c, ", XRT_VALUE_ATOMIC_%s, &observed, (uint64_t)", flag ? "BOOL" : "I64");
        c_value(c, v->operands[2]);
        c_format(c, ", %u, %u); ", (uint32_t)v->bits, source);
        if (flag) c_format(c, "v%u.f0 = observed != 0; ", v->result);
        else c_format(c, "memcpy(&v%u.f0, &observed, sizeof(observed)); ", v->result);
        c_format(c, "v%u.f1 = success; }\n", v->result);
        return;
    }
    if (v->op == XR_LIR_ATOMIC_NEW) {
        c_values_ensure(c, source);
        c_format(c, "    { XrtManagedHeader *cell = xrt_native_atomic_%s_new(", element);
    } else if (v->op == XR_LIR_ATOMIC_LOAD) {
        c_format(c, "    v%u = xrt_native_atomic_%s_load(", v->result, element);
    } else if (v->op == XR_LIR_ATOMIC_STORE) {
        c_format(c, "    xrt_native_atomic_%s_store(", element);
    } else {
        if (v->result) c_format(c, "    v%u = ", v->result);
        else c_text(c, "    (void)");
        c_text(c, !flag ? "xrt_native_atomic_i64_rmw(" :
            v->op == XR_LIR_ATOMIC_TOGGLE ? "xrt_native_atomic_bool_toggle(" : "xrt_native_atomic_bool_swap(");
    }
    c_value(c, v->operands[0]);
    if (v->operand_count == 2) {
        c_text(c, ", ");
        c_value(c, v->operands[1]);
    }
    if (!flag && v->op >= XR_LIR_ATOMIC_FETCH_ADD)
        c_text(c, v->op == XR_LIR_ATOMIC_FETCH_ADD ? ", XRT_ATOMIC_I64_ADD" :
            v->op == XR_LIR_ATOMIC_FETCH_SUB ? ", XRT_ATOMIC_I64_SUB" : ", XRT_ATOMIC_I64_EXCHANGE");
    if (v->op != XR_LIR_ATOMIC_NEW) c_format(c, ", %u", (uint32_t)v->bits);
    c_format(c, ", %u);\n", source);
    if (v->op == XR_LIR_ATOMIC_NEW) {
        c->leave_edge = c_failure_status(c);
        c_status_leave(c, "      ");
        c_frame_home_store(c, c->homes->values[v->result].first_owner);
        c_text(c, "cell); }\n");
    }
}

/* The arguments of a direct call into a step body, in its scheduler ABI. */
static void c_step_call_arguments(LirC *c, const XrLirInstructionView *v, bool separate_result) {
    if (!v->operand_count && !separate_result) return;
    c_text(c, ", ");
    const XrLirFunctionData *callee = &c->request->module->functions[v->callee - 1];
    XrLirInstructionView user = *v;
    user.operand_count = xr_lir_worker_arguments(callee->parameter_count, callee->parameter_types);
    if (c_step_struct_arguments(c, v->callee)) {
        c_format(c, "&(XrlStepArgs%" PRIu32 "){", v->callee);
        for (uint32_t p = 0; p < user.operand_count; ++p) {
            if (p) c_text(c, ", ");
            c_value(c, v->operands[p]);
        }
        if (separate_result) {
            if (user.operand_count) c_text(c, ", ");
            c_text(c, ".result_out=&xrl_immediate, .result_pending=&xrl_pending");
        }
        c_text(c, "}");
    } else if (xr_lir_task_mixed_parameters(c->request->module, user.operand_count, callee->parameter_types))
        c_task_mixed_arguments(c, &user, callee->parameter_types);
    else if (user.operand_count == 1 && xr_lir_channel_endpoint(c_value_type(c, v->operands[0])))
        c_value(c, v->operands[0]);
    else if (user.operand_count) c_task_arguments(c, &user);
    if (user.operand_count != v->operand_count) {
        if (user.operand_count || separate_result) c_text(c, ", ");
        c_value(c, v->operands[user.operand_count]);
    }
}

/* A new caller owns no captures until the last fallible acquisition has
 * succeeded. Keep the old frame available to roll back an unpublished call. */
static void c_adopt_step_caller(LirC *c) {
    c_format(c, "        XrlTaskFrame%u *previous = frame; (void)previous;\n        frame = next;\n", c->function.id);
}

/* Link the existing caller chain before spilling any live captures. */
static void c_spill_step_caller(LirC *c, uint32_t site) {
    c_text(c, "        void *next = NULL;\n");
    c_format(c, "        child = xrt_native_task_spill_caller(child, sizeof(*frame), %s%" PRIu32
        ", xrl_task_drop%" PRIu32 ", &next, %" PRIu32 ");\n",
        c_step_resume_symbol(c), c->function.id, c->function.id, site);
    c_child_failed(c);
    c_adopt_step_caller(c);
}

static void c_unit_step_call(LirC *c, const XrLirInstructionView *v, uint32_t site) {
    XrLirType type = c_value_type(c, v->operands[0]);
    bool guarded = xr_lir_guarded_call(v->op);
    ++c->task_pc;
    c_text(c, "    { XrtFunction xrl_unit = ");
    c_value(c, v->operands[0]);
    c_text(c, ";\n      const XrlFnEntry *xrl_target = xrl_unit.entry;\n");
    c_format(c, "      if (xrl_target->s%" PRIu32 ") { ", type);
    if (guarded) {
        if (v->result) {
            c_format(c, "dependency = (XrtTaskResult){.kind=XRT_TASK_VALUE,.value=xrt_native_guarded_i64_call(xrl_target->s%"
                PRIu32 ", xrl_unit.environment, ", type);
            c_value(c, v->operands[2]);
        } else c_format(c, "if (xrt_native_guarded_unit_call(xrl_target->s%" PRIu32 ", xrl_unit.environment", type);
        c_guarded_unit_release(c, v, site);
        if (v->result) {
            /* The value call records a failure in the execution context. */
            c_text(c, ")};\n");
            c_status_leave(c, "        ");
            c_text(c, "      ");
        } else {
            c_text(c, ")) {\n");
            c_leave_pending(c, "        ");
            c_text(c, "      } ");
        }
    } else c_format(c, "xrl_target->s%" PRIu32 "(xrl_unit.environment); ", type);
    c_format(c, "goto xrl_ready%" PRIu32 "; }\n", c->task_pc);
    if (v->result) {
        c_format(c, "      XrlFirstI64Call xrl_call = {xrl_target->k%" PRIu32 ", xrl_unit.environment, ", type);
        c_value(c, v->operands[2]);
        c_text(c, "};\n      void *next = NULL;\n      XrtTaskStep child = xrt_native_guarded_i64_start_caller(xrl_first_i64_call");
    } else {
        c_format(c, "      XrlFirstUnitCall xrl_call = {xrl_target->k%" PRIu32 ", xrl_unit.environment};\n"
            "      void *next = NULL;\n", type);
        c_text(c, guarded ? "      XrtTaskStep child = xrt_native_guarded_unit_start_caller(xrl_first_unit_call"
            : "      XrtTaskStep child = xrt_native_task_start_caller(xrl_first_unit_call");
    }
    c_format(c, ", &xrl_call, sizeof(*frame), %s%" PRIu32 ", xrl_task_drop%" PRIu32
        ", &next", c_step_resume_symbol(c), c->function.id, c->function.id);
    if (guarded) c_guarded_unit_release(c, v, site);
    else c_format(c, ", %" PRIu32, site);
    c_text(c, ");\n");
    c_child_failed(c);
    c_text(c, "      if (child.wait_for) {\n");
    c_adopt_step_caller(c);
    c_task_save_values(c, site, "previous");
    c_text(c, c_compact_task(c, c->function.id) ? "        out->step = child;\n        out->slow = true;\n        return 0;\n"
        : "        return child;\n");
    c_text(c, "      }\n      dependency = child.result;\n    }\n");
    c_result_check(c, "    ", "dependency.kind != XRT_TASK_VALUE || dependency.failure", "dependency", site);
    c_format(c, "    goto xrl_ready%" PRIu32 ";\n", c->task_pc);
    c_task_restore(c, site);
    c_format(c, "xrl_ready%" PRIu32 ": ;\n", c->task_pc);
    if (v->result) c_format(c, "    v%" PRIu32 " = dependency.value;\n", v->result);
}

/* A typed direct call into a step body. A pending child spills this caller as
 * an ordinary step call does. The finished result either rebuilds the
 * fieldless error for the error edge or publishes the value on the success edge. */
static void c_task_invoke(LirC *c, const XrLirInstructionView *v) {
    bool dispatch = c->view.recovered && c_status_handler(c, v->edges[1].target);
    uint32_t site = c_located(&v->source) ? ++c->location_cursor : 0;
    XrLirBlockView normal;
    xr_lir_block_view(c->request->module, (XrLirBlock){c->request->module, c->function.id, v->edges[0].target}, &normal);
    const char *result = c->task_live ? "dependency" : "xrl_invoked";
    const bool nullable_bytes = xr_lir_nullable_array_element(c->request->module, v->type) == XR_LIR_U8;
    if (nullable_bytes) c_values_ensure(c, site);
    if (c->task_live) {
        ++c->task_pc;
        if (nullable_bytes) c_format(c, "    bool xrl_borrowed_invoke%" PRIu32 " = false;\n", c->task_pc);
        c_text(c, "    { XrtTaskStep child = "); c_fresh_step_call(c, v->callee);
        c_step_call_arguments(c, v, false);
        c_text(c, ");\n");
        if (dispatch) c_format(c, "      if (child.failed) goto xrl_ready%" PRIu32 ";\n", c->task_pc);
        else c_child_failed(c);
        c_text(c, "      if (child.wait_for) {\n");
        c_spill_step_caller(c, site);
        c_task_save_values(c, site, "previous");
        c_text(c, "        return child;\n      }\n      dependency = child.result;\n    }\n");
        if (dispatch) c_format(c, "    (void)xrt_native_task_result_status(dependency, %" PRIu32 ");\n", site);
        else if (!nullable_bytes)
            c_result_check(c, "    ", "dependency.kind != XRT_TASK_ERROR && "
                "(dependency.kind != XRT_TASK_VALUE || dependency.failure)", "dependency", site);
        c_format(c, "    goto xrl_ready%" PRIu32 ";\n", c->task_pc);
        c_task_restore_as(c, site, dispatch);
        if (nullable_bytes) {
            c->array_frame_block = 0;
            c_values_ensure(c, site);
            c_format(c, "    xrl_borrowed_invoke%" PRIu32 " = true;\n", c->task_pc);
        }
        c_format(c, "xrl_ready%" PRIu32 ": ;\n", c->task_pc);
    } else {
        c_text(c, "    { XrtTaskResult xrl_invoked = xrt_native_task_drive_step("); c_fresh_step_call(c, v->callee);
        c_step_call_arguments(c, v, false);
        c_format(c, "), %" PRIu32 ");\n", site);
        if (!dispatch) c_root_driven(c, "      ");
    }
    uint32_t produced = xr_lir_edge_parameter_offset(v, 0);
    if (nullable_bytes) {
        /* Only the successful result carries a managed byte array. */
        c_text(c, "    if (");
        if (dispatch) c_format(c, "%s->status == XRT_STATUS_OK && ", c_exec(c));
        c_format(c, "(%s.kind != XRT_TASK_ERROR || %s.failure)) {\n", result, result);
        c_format(c, "    XrtManagedHeader *xrl_made = xrt_native_task_receive_nullable_bytes(%s, ", result);
        if (c->task_live) c_format(c, "xrl_borrowed_invoke%" PRIu32, c->task_pc);
        else c_text(c, "false");
        c_format(c, ", %u);\n", site);
        if (dispatch) c_format(c, "    if (%s->status == XRT_STATUS_OK) {\n", c_exec(c));
        else c_status_leave(c, "    ");
        c_value(c, normal.parameters[0]);
        c_text(c, ".tag = xrl_made != NULL;\n");
        c_frame_home_replace(c, c->homes->values[normal.parameters[0]].first_owner);
        c_text(c, "xrl_made);\n");
    } else {
        c_task_error_edge(c, &v->edges[1], result, site);
        if (produced) {
            c_text(c, "    ");
            c_value(c, normal.parameters[0]);
            c_format(c, " = (%s)%s.value;\n", c_type(c, c_value_type(c, normal.parameters[0])), result);
        }
    }
    c_edge(c, &v->edges[0], 1, site, produced);
    if (nullable_bytes) {
        if (dispatch) c_text(c, "    }\n");
        c_text(c, "    }\n");
        c_task_error_edge(c, &v->edges[1], result, site);
    }
    if (!c->task_live) c_text(c, "    }\n");
}

static void c_direct_class_step_return(LirC *c, uint32_t value) {
    bool nullable = xr_lir_optional_class_reference(c->request->module, c->view.result);
    c_text(c, "    { ");
    c_text(c, c_type(c, c->view.result)); c_text(c, " result = ");
    c_value(c, value); c_text(c, ";\n");
    c_text(c, nullable ? "      XrtManagedHeader *owner = result.payload; bool present = result.tag != 0;\n" :
        "      XrtManagedHeader *owner = result; bool present = true;\n");
    c_text(c, "      if (!xrl_result_out || xrl_result_out->owner || present != (owner != NULL))");
    c_managed_leave(c, "XRT_MANAGED_ARGUMENT", 0);
    c_text(c,
        "      if (xrl_result_out->landing) {\n"
        "          XrtManagedStatus status = xrt_inline_value_replace(xrl_result_out->landing->home, "
        "xrl_result_out->landing->spec, &result);\n"
        "          if (status != XRT_MANAGED_OK)");
    c_managed_leave(c, "status", 0);
    c_text(c,
        "      } else if (!xrl_result_out->discard && owner) {\n"
        "          if (!xrt_managed_retain(owner))");
    c_managed_leave(c, "XRT_MANAGED_REFCOUNT", 0);
    c_text(c,
        "          xrl_result_out->owner = owner;\n"
        "      }\n"
        "      xrl_result_out->present = present; xrl_result_out->ready = true;\n");
    c_values_leave(c, 0);
    c_text(c, "      return (XrtTaskStep){.result={.kind=XRT_TASK_VALUE}}; }\n");
}

/* An immediate completed value goes directly to the caller's real home.
 * When the caller parks, its typed union has space and alignment for every
 * owned value it can receive. Its frame then protects a complete staged copy. */
static void c_step_staged_return(LirC *c, uint32_t value) {
    const XrLirValueHome *home = &c->homes->values[value];
    if (!c_value_helper_use(c, home->type, LIR_C_VALUE_DROP)) return;
    c_format(c, "    { %s incoming = ", c_type(c, c->view.result));
    c_value(c,value);
    c_text(c, ";\n      if (!xrl_result_out || xrl_result_out->staged_drop)");
    c_managed_leave(c, "XRT_MANAGED_ARGUMENT", 0);
    c_text(c,
        "      if (xrl_result_out->landing) {\n"
        "        XrtManagedStatus status = xrt_inline_value_replace(xrl_result_out->landing->home, xrl_result_out->landing->spec, &incoming);\n"
        "        if (status != XRT_MANAGED_OK)");
    c_managed_leave(c, "status", 0);
    c_text(c,
        "      } else if (!xrl_result_out->discard) {\n"
        "        if (!xrl_result_out->staged)");
    c_managed_leave(c, "XRT_MANAGED_ARGUMENT", 0);
    c_value_copy_open(c, home->type);
    c_text(c, "&incoming, xrl_result_out->staged");
    c_value_copy_close(c, 0);
    c_format(c,"        xrl_result_out->staged_drop = xrl_drop_%u;\n", home->type);
    c_text(c,"      }\n      xrl_result_out->ready = true;\n");
    c_values_leave(c,0);
    c_text(c, "      return (XrtTaskStep){.result={.kind=XRT_TASK_VALUE}}; }\n");
}

static void c_direct_step_result_receive(LirC *c, uint32_t value, const char *slot, uint32_t source) {
    c_format(c, "        if (!%s.ready)", slot);
    c_managed_leave(c, "XRT_MANAGED_ARGUMENT", source);
    if (!value) return;
    if (c_step_staged_value(c, c_value_type(c, value))) {
        const XrLirValueHome *home = &c->homes->values[value];
        if (!c_value_helper_use(c, home->type, LIR_C_VALUE_DROP)) return;
        c_format(c,"        if (!%s.landing) {\n",slot);
        c_format(c, "          if (!%s.staged || %s.staged_drop != xrl_drop_%u)", slot, slot, home->type);
        c_managed_leave(c, "XRT_MANAGED_ARGUMENT", source);
        c_text(c, "          XrtManagedStatus status = xrt_inline_value_replace(");
        c_values_replace_arguments(c, value);
        c_format(c,"%s.staged);\n          %s.staged_drop(%s.staged); %s.staged_drop = NULL;\n",slot,slot,slot,slot);
        c_text(c, "          if (status != XRT_MANAGED_OK)");
        c_managed_leave(c, "status", source);
        c_text(c, "    }\n");
        return;
    }
    if (c_direct_class_result(c->request->module, c_value_type(c, value))) {
        /* Immediate calls write to the caller's real home. A parked result
         * holds one owner until its caller has restored its activation. */
        c_format(c, "    if (!%s.landing) { ", slot);
        c_text(c, c_type(c, c_value_type(c, value)));
        if (xr_lir_optional_class_reference(c->request->module, c_value_type(c, value)))
            c_format(c, " incoming = {.tag=%s.present,.payload=%s.owner};\n", slot, slot);
        else c_format(c, " incoming = %s.owner;\n", slot);
        c_text(c, "      XrtManagedStatus status = xrt_inline_value_replace(");
        c_values_replace_arguments(c, value);
        c_text(c, "&incoming);\n");
        c_format(c, "      XrtManagedHeader *owner = %s.owner; %s.owner = NULL; xrt_managed_drop(owner);\n", slot, slot);
        c_text(c, "      if (status != XRT_MANAGED_OK)");
        c_managed_leave(c, "status", source);
        c_text(c, "    }\n");
        return;
    }
    if (c_step_i64_pair(c->request->module,c_value_type(c,value))) {
        c_text(c,"        "); c_value(c,value); c_format(c,".f0 = %s.value;\n        ",slot);
        c_value(c,value); c_format(c,".f1 = %s.second;\n",slot);
        return;
    }
    bool tuple = c_direct_step_tuple(c->request->module, c_value_type(c, value));
    const char *prefix = tuple ? ".f0" : "";
    c_text(c, "        "); c_value(c, value);
    c_format(c, "%s.payload = %s.value;\n        ", prefix, slot);
    c_value(c, value); c_format(c, "%s.tag = %s.present;\n", prefix, slot);
    if (tuple) {
        c_text(c, "        "); c_value(c, value);
        c_format(c, ".f1 = %s.ok;\n", slot);
    }
}

/* The scheduler carries the nominal variant ordinal. Only a direct caller
 * supplies this result slot, which owns the payload until the error edge
 * restores its typed home or a cancelled continuation drops its frame. */
static void c_direct_error_payload(LirC *c, XrLirType type, bool returning, const char *slot) {
    const XrLirTypeData *data = &c->request->module->types[type - XR_LIR_TYPE_COUNT];
    for (uint32_t v = 0; v < data->variant_count && c_request_poll(c); ++v) {
        const XrLirSumVariant *variant = &data->variants[v];
        if (!variant->field_count) continue;
        c_format(c, "        case %u: ", v);
        if (data->fields[variant->field_begin].type == XR_LIR_STRING) {
            c_format(c, returning ? "owner = incoming.payload.variant%u.f%u;" :
                "incoming.payload.variant%u.f%u = owner;", v, variant->field_begin);
        } else {
            uint32_t variants = xr_lir_internal_enum_tag_count(c->request->module,data->fields[variant->field_begin].type);
            if (!variants) {
                c_error(c, XR_LIR_C_INVALID_LIR, "direct error payload has no nominal ordinal");
                return;
            }
            if (variants > 1) {
                if (returning) c_format(c,"xrl_result_out->second = incoming.payload.variant%u.f%u.tag;",v,variant->field_begin);
                else {
                    unsigned bits = variants <= 256 ? 8 : variants <= 65536 ? 16 : 32;
                    c_format(c, "if ((uint64_t)%s.second >= %u)", slot, variants);
                    c_managed_leave(c, "XRT_MANAGED_ARGUMENT", 0);
                    c_format(c, "incoming.payload.variant%u.f%u.tag = (uint%u_t)%s.second;",
                        v, variant->field_begin, bits, slot);
                }
            }
        }
        c_text(c, " break;\n");
    }
}

static void c_direct_error_return(LirC *c, uint32_t value) {
    const XrLirType type = c->view.error;
    c_format(c, "    { %s incoming = ", c_type(c, type));
    c_value(c, value);
    const XrLirTypeData *data = &c->request->module->types[type - XR_LIR_TYPE_COUNT];
    c_text(c, data->variant_count > 1 ? "; uint32_t ordinal = incoming.tag;\n" : "; uint32_t ordinal = 0;\n");
    c_text(c, "      if (!xrl_result_out || xrl_result_out->owner)");
    c_managed_leave(c, "XRT_MANAGED_ARGUMENT", 0);
    c_text(c,
        "      XrtManagedHeader *owner = NULL;\n      switch (ordinal) {\n");
    c_direct_error_payload(c, type, true, NULL);
    c_text(c, "        default: break;\n      }\n"
        "      if (owner && !xrt_managed_retain(owner))");
    c_managed_leave(c, "XRT_MANAGED_REFCOUNT", 0);
    c_text(c,
        "      xrl_result_out->owner = owner; xrl_result_out->ready = true;\n");
    c_values_leave(c, 0);
    c_text(c, "      return (XrtTaskStep){.result={.kind=XRT_TASK_ERROR,.value=ordinal}}; }\n");
}

static void c_direct_error_edge(LirC *c, const XrLirInstructionView *v, const char *result,
        const char *slot, uint32_t site) {
    if (!c_direct_payload_error_step(c, v->callee)) {
        c_task_error_edge(c, &v->edges[1], result, site);
        return;
    }
    XrLirBlockView failed;
    xr_lir_block_view(c->request->module, (XrLirBlock){c->request->module, c->function.id, v->edges[1].target}, &failed);
    uint32_t value = failed.parameters[0];
    XrLirType type = c_value_type(c, value);
    const XrLirTypeData *data = &c->request->module->types[type - XR_LIR_TYPE_COUNT];
    bool dispatch = c->view.recovered && c_status_handler(c, v->edges[1].target);
    c_text(c, "    if (");
    if (dispatch) c_format(c, "%s->status != XRT_STATUS_OK || ", c_exec(c));
    c_format(c, "(%s.kind == XRT_TASK_ERROR && !%s.failure)) {\n", result, result);
    /* A failed step never filled the error slot or produced its owner. */
    if (dispatch) c_format(c, "      if (%s->status == XRT_STATUS_OK) {\n", c_exec(c));
    c_format(c, "      if (!%s.ready || (uint64_t)%s.value >= %u)", slot, result, data->variant_count);
    c_managed_leave(c, "XRT_MANAGED_ARGUMENT", site);
    c_format(c, "      %s incoming = {0}; XrtManagedHeader *owner = %s.owner;\n", c_type(c, type), slot);
    if (data->variant_count > 1) {
        unsigned width = data->variant_count <= 256 ? 8 : data->variant_count <= 65536 ? 16 : 32;
        c_format(c, "      incoming.tag = (uint%u_t)%s.value;\n", width, result);
    }
    c_format(c, "      switch (%s.value) {\n", result);
    c_direct_error_payload(c, type, false, slot);
    c_text(c, "        default: break;\n      }\n");
    const XrLirValueHome *home = &c->homes->values[value];
    c_value_drop_home(c, home->type, "xrl_payload", home->offset);
    c_format(c, "      memcpy((unsigned char *)xrl_payload + %zu, &incoming, sizeof(incoming));\n"
        "      %s.owner = NULL;\n", home->offset, slot);
    if (dispatch) c_text(c, "      }\n");
    c_edge(c, &v->edges[1], 2, site, 1);
    c_text(c, "    }\n");
}

static void c_direct_step_result_call_instruction(LirC *c, const XrLirInstructionView *v, uint32_t site) {
    const XrLirModule *module = c->request->module;
    bool invoke = v->op == XR_LIR_INVOKE;
    bool dispatch = invoke && c->view.recovered && c_status_handler(c, v->edges[1].target);
    bool payload_error = invoke && c_direct_payload_error_step(c, v->callee);
    uint32_t produced = invoke ? xr_lir_edge_parameter_offset(v, 0) : 0;
    uint32_t value = v->result;
    if (invoke) {
        XrLirBlockView normal;
        xr_lir_block_view(module, (XrLirBlock){module, c->function.id, v->edges[0].target}, &normal);
        value = produced ? normal.parameters[0] : 0;
        if (payload_error) {
            XrLirBlockView failed;
            xr_lir_block_view(module, (XrLirBlock){module, c->function.id, v->edges[1].target}, &failed);
            if (!failed.parameter_count || c_value_type(c, failed.parameters[0]) != module->functions[v->callee - 1].error) {
                c_error(c, XR_LIR_C_INVALID_LIR, "direct error step lost its nominal receiver");
                return;
            }
            const XrLirValueHome *home = c->homes ? &c->homes->values[failed.parameters[0]] : NULL;
            if (!home || !home->value_home || home->parameter || home->offset == SIZE_MAX) {
                c_error(c, XR_LIR_C_UNSUPPORTED, "direct error step requires a writable typed receiver");
                return;
            }
            c_values_ensure(c, site);
        }
    }
    bool indirect = v->op == XR_LIR_CALL_INDIRECT;
    bool staged = !indirect && c_step_staged_value(c, module->functions[v->callee - 1].result);
    bool managed = indirect || staged || c_direct_class_result(module, module->functions[v->callee - 1].result);
    if (managed && value) {
        const XrLirValueHome *home = &c->homes->values[value];
        if ((staged ? !home->owner_count : home->owner_count != 1) || home->parameter || home->offset == SIZE_MAX) {
            c_error(c, XR_LIR_C_UNSUPPORTED, "direct managed step result needs writable owners");
            return;
        }
        c_values_ensure(c, site);
        c_text(c, "    { XrlDirectStepResult xrl_immediate = {.landing=&(XrlResultHome){");
        c_values_replace_arguments(c, value);
        c_text(c, "}}; ");
    } else c_text(c, managed ? "    { XrlDirectStepResult xrl_immediate = {.discard=true}; " :
        "    { XrlDirectStepResult xrl_immediate = {0}; ");
    bool prepared = !indirect && c->task_live && c_typed_pair_step(c,v->callee);
    c_text(c, "XrlDirectStepResult **xrl_pending = NULL;\n");
    if (prepared) {
        c_format(c, "      XrlStepArgs%u xrl_call = {",v->callee);
        c_value(c,v->operands[0]); c_text(c, ", "); c_value(c,v->operands[1]);
        c_text(c, ", .result_out=&xrl_immediate, .result_pending=&xrl_pending};\n      void *next = NULL;\n");
        c_format(c, "      XrtTaskStep child = xrt_native_task_start_caller(xrl_start_pair%u, &xrl_call, sizeof(*frame), %s%u,"
            " xrl_task_drop%u, &next, %u",v->callee,c_step_resume_symbol(c),
            c->function.id,c->function.id,site);
    } else {
        c_text(c,"      XrtTaskStep child = ");
        if (indirect) c_callable_invocation(c, v, site, true);
        else {
            c_fresh_step_call(c, v->callee);
            c_step_call_arguments(c, v, true);
        }
    }
    c_text(c, ");\n");
    if (c->task_live && !dispatch) c_child_failed(c);
    c_text(c, "      if (child.wait_for) {\n"
        "        if (!xrl_pending) { if (child.drop_frame) child.drop_frame(child.frame);");
    c_managed_leave(c, "XRT_MANAGED_ARGUMENT", site);
    c_text(c, "        }\n");
    if (!c->task_live) {
        c_text(c, "        *xrl_pending = &xrl_immediate;\n      }\n");
        c_format(c, "      %sxrt_native_task_drive_step(child, %" PRIu32 ");\n", invoke ? "XrtTaskResult xrl_outcome = " : "(void)", site);
        if (!dispatch) c_root_driven(c, "      ");
        if (invoke) c_direct_error_edge(c, v, "xrl_outcome", "xrl_immediate", site);
        c_direct_step_result_receive(c, value, "xrl_immediate", site);
        c_text(c, "    }\n");
        if (invoke) c_edge(c, &v->edges[0], 1, site, produced);
        return;
    }
    ++c->task_pc;
    if (prepared) c_adopt_step_caller(c);
    else c_spill_step_caller(c, site);
    c_task_save_values(c, site, "previous");
    if (managed || payload_error) c_format(c, "        frame->step_result = (XrlDirectStepResult){.discard=%s};\n",
        value ? "false" : "true");
    if (staged) c_text(c,"        frame->step_result.staged = &frame->staged_result;\n");
    c_text(c, "        *xrl_pending = &frame->step_result;\n");
    c_text(c, "        return child;\n      }\n");
    if (dispatch) c_format(c, "      if (!child.failed) (void)xrt_native_task_result_status(child.result, %" PRIu32 ");\n", site);
    else c_result_check(c, "      ", NULL, "child.result", site);
    if (invoke) c_direct_error_edge(c, v, "child.result", "xrl_immediate", site);
    c_direct_step_result_receive(c, value, "xrl_immediate", site);
    c_format(c, "    }\n    goto xrl_ready%" PRIu32 ";\n", c->task_pc);
    c_task_restore_as(c, site, dispatch);
    if ((managed && value) || payload_error) {
        c->array_frame_block = 0;
        c_values_ensure(c, site);
    }
    if (invoke) c_direct_error_edge(c, v, "dependency", "frame->step_result", site);
    c_direct_step_result_receive(c, value, "frame->step_result", site);
    c_format(c, "xrl_ready%" PRIu32 ": ;\n", c->task_pc);
    if (invoke) c_edge(c, &v->edges[0], 1, site, produced);
}

static void c_instruction(LirC *c, const XrLirInstructionView *v) {
    c->leave_edge = 0;
    if (!c_request_poll(c))
        return;
    if (v->op == XR_LIR_HOST_ONCE_GATE) {
        uint32_t site = c_located(&v->source) ? ++c->location_cursor : 0;
        c_values_ensure(c, site);
        c_runtime_open(c);
        c_format(c, "    XrtManagedHeader *gate = xrt_native_once_gate_new(%u);\n    if (gate) ", site);
        c_frame_home_store(c, c->homes->values[v->result].first_owner);
        c_text(c, "gate);\n");
        c_runtime_close(c);
        return;
    }
    if (v->op == XR_LIR_PARALLEL_PLAN_LIMIT) {
        uint32_t source = c_located(&v->source) ? ++c->location_cursor : 0;
        c_runtime_open(c);
        c_text(c, "    ");
        c_value(c, v->result);
        c_text(c, " = xrt_native_parallel_workers(");
        c_value(c, v->operands[0]);
        c_format(c, ", UINT32_C(%" PRIu32 "));\n", source);
        c_runtime_close(c);
        return;
    }
    if (xr_lir_parallel_op(v->op)) {
        uint32_t source = c_located(&v->source) ? ++c->location_cursor : 0;
        bool reduce = v->op == XR_LIR_PARALLEL_REDUCE;
        bool into = xr_lir_parallel_map_into(v->op);
        bool plan_into = v->op == XR_LIR_PARALLEL_PLAN_MAP_INTO;
        bool plan_map = v->op == XR_LIR_PARALLEL_PLAN_MAP;
        bool map = v->op == XR_LIR_PARALLEL_MAP || plan_map;
        bool plan_reduce = v->op == XR_LIR_PARALLEL_PLAN_REDUCE;
        bool plan = v->op == XR_LIR_PARALLEL_PLAN_RANGE || plan_reduce || plan_map || plan_into;
        const char *mapper_member = NULL, *mapper_kind = NULL;
        bool string_map = false;
        if (map || into) {
            XrLirArrayShape shape;
            uint32_t array = into ? v->operands[v->operand_count - 1] : v->result;
            if (xr_lir_array_shape_view(c->request->module,
                (XrLirValue){c->request->module, c->function.id, array}, &shape) != XR_LIR_OK ||
                (!xr_lir_array_holdable(shape.element) &&
                    !(v->op == XR_LIR_PARALLEL_MAP && shape.element == XR_LIR_STRING))) {
                c_error(c, XR_LIR_C_INVALID_LIR, "parallel map lost its exact scalar Array");
                return;
            }
            string_map = shape.element == XR_LIR_STRING;
            if (!string_map) {
                mapper_member = c_array_member(shape.element);
                mapper_kind = c_array_kind(shape.element);
            }
        }
        /* A batch retires every lane before returning its pending status. */
        c_runtime_open(c);
        if (map) {
            c_values_ensure(c, source);
            c_frame_home_store(c, c->homes->values[v->result].first_owner);
            if (string_map) c_text(c, "xrt_native_parallel_map_string(");
            else c_format(c, "%s(%s, ",
                plan_map ? "xrt_native_parallel_plan_map_scalar" : "xrt_native_parallel_map_scalar", mapper_kind);
        } else if (into) {
            c_text(c, plan_into ?
                "    xrt_native_parallel_plan_map_into_scalar(&" : "    xrt_native_parallel_map_into_scalar(&");
            c_value(c, v->operands[v->operand_count - 1]);
            c_format(c, ", %s, ", mapper_kind);
        } else if (plan || reduce) {
            c_text(c, "    ");
            c_value(c, v->result);
            if (reduce || plan_reduce)
                c_format(c, " = xrt_native_parallel_%sreduce_%s(", plan_reduce ? "plan_" : "", c_array_member(v->type));
            else c_text(c, " = xrt_native_parallel_plan_i64(");
        } else c_text(c, "    xrt_native_parallel_range(");
        if (plan) {
            uint32_t receiver = v->operands[0];
            c_text(c, "&(XrtNativeClassField){");
            c_value(c, receiver);
            c_format(c, ", &xrl_value_image, UINT32_C(%" PRIu32 "), 2}, 1, 3, ",
                c->homes->values[receiver].type);
        }
        uint32_t first = plan_reduce ? 5 : reduce || plan ? 4 : 3;
        for (uint32_t p = plan ? 1u : 0u; p < first; ++p) {
            c_value(c, v->operands[p]);
            c_text(c, ", ");
        }
        uint32_t callbacks_end = v->operand_count - (into ? 1u : 0u);
        for (uint32_t p = first; p < callbacks_end; ++p) {
            uint32_t callback = v->operands[p];
            if (string_map) {
                c_value(c, callback);
                c_format(c, ", xrl_string_map_lane_%" PRIu32 ", ", c_value_type(c, callback));
                continue;
            }
            if (mapper_member)
                c_format(c, "(%s){.%s = ", plan ? "XrtNativePlanScalarMapper" : "XrtNativeScalarMapper", mapper_member);
            c_text(c, "((const XrlFnEntry *)");
            c_value(c, callback);
            c_format(c, ".entry)->s%" PRIu32 "%s, ", c_value_type(c, callback), mapper_member ? "}" : "");
            c_value(c, callback);
            c_text(c, ".environment, ");
        }
        c_format(c, "UINT32_C(%" PRIu32 ")%s);\n", source, map ? ")" : "");
        c_runtime_close(c);
        return;
    }
    if (xr_lir_atomic_op(v->op)) { c_atomic_instruction(c, v); return; }
    if (xr_lir_checked_channel(v->op)) { c_checked_channel(c, v); return; }
    if (v->op == XR_LIR_CHECKED_TASK_AGGREGATE) { c_checked_task_aggregate(c, v); return; }
    if (v->op == XR_LIR_CHECKED_DIRECT_CALL) { c_checked_direct_call(c, v); return; }
    if (xr_lir_checked_sync_call(v->op)) { c_checked_pipe_call(c, v); return; }
    if (v->op == XR_LIR_CHECKED_CAPTURE_NEW) { c_checked_capture_new(c, v); return; }
    if (v->op == XR_LIR_CHECKED_CAPTURE_BYTE) { c_checked_capture_byte(c, v); return; }
    if (v->op == XR_LIR_CHECKED_CAPTURE_PUSH) { c_checked_capture_push(c, v); return; }
    if (v->op == XR_LIR_CHECKED_CAPTURE_EMPTY) { c_checked_capture_empty(c, v); return; }
    if (v->op == XR_LIR_CHECKED_NULLABLE_I64_UNWRAP) { c_checked_nullable_i64_unwrap(c, v); return; }
    if (v->op == XR_LIR_CLASS_ARRAY_PUSH_STATUS) { c_class_array_push_status(c, v); return; }
    if (v->op == XR_LIR_CHECKED_CLASS_ARRAY_PUSH || v->op == XR_LIR_CHECKED_CLASS_ARRAY_SHIFT_I64) {
        c_checked_class_array_edit(c, v); return;
    }
    if (v->op >= XR_LIR_CHANNEL_NEW && v->op <= XR_LIR_CHANNEL_CLOSE) { c_channel_instruction(c, v); return; }
    if (xr_lir_channel_stream(v->op)) { c_channel_stream(c, v); return; }
    if (c_task_points(v->op)) { c_task_instruction(c, v); return; }
    if (xr_lir_generator_op(v->op)) { c_generator_instruction(c, v); return; }
    if (v->op == XR_LIR_INVOKE && c_task_call_site(c, v) && !c_direct_step_result_call(c, v)) {
        c_task_invoke(c, v);
        return;
    }
    if (c_task_call_site(c, v)) {
        /* A step's call of a step, direct or through a function value, with
         * a failure edge takes it where the call would otherwise leave. */
        if (c->task_live) c->leave_edge = c_failure_status(c);
        bool forward = (c->seen[c->function.id - 1] & LIR_C_TASK_FORWARD) != 0;
        uint32_t site = c_located(&v->source) ? ++c->location_cursor : 0;
        if (c_direct_step_result_call(c, v) ||
            c_indirect_class_step(c, &c->request->module->functions[c->function.id - 1], v)) {
            c_direct_step_result_call_instruction(c, v, site);
            return;
        }
        bool cleanup = v->op == XR_LIR_CALL && c->request->module->functions[v->callee - 1].cleanup_owner != 0;
        const XrLirBlockData *call_block = &c->request->module->functions[c->function.id - 1].blocks[c->block - 1];
        bool parks_sleep_failure = cleanup &&
            call_block->instructions[call_block->instruction_count - 1].view.op == XR_LIR_SLEEP_RAISE;
        const XrLirFunctionData *caller = &c->request->module->functions[c->function.id - 1];
        if (c_unit_step_site(c, caller, v)) {
            if (c->task_live) { c_unit_step_call(c, v, site); return; }
            if (xr_lir_guarded_call(v->op)) {
                c_error(c, XR_LIR_C_INVALID_LIR, "a guarded suspension lost its caller continuation");
                return;
            }
        }
        XrLirType element = v->result ? caller->values[v->result - 1].array_element : XR_LIR_TYPE_INVALID;
        const char *owner_kind = forward ? NULL : c_step_owner_kind(c, v->type, element);
        const bool nullable_bytes = xr_lir_nullable_array_element(c->request->module, v->type) == XR_LIR_U8;
        const bool capture = xr_lir_capture_result_type(c->request->module, v->type);
        const bool exec_result = xr_lir_exec_result_optional(c->request->module, v->type);
        const char *receive = exec_result ? "xrt_native_task_receive_exec_result" :
            capture ? "xrt_native_task_receive_nullable_capture" :
            nullable_bytes ? "xrt_native_task_receive_nullable_bytes" : NULL;
        if (owner_kind) c_values_ensure(c, site);
        bool indirect = v->op == XR_LIR_CALL_INDIRECT;
        if (indirect && receive) {
            c_error(c, XR_LIR_C_UNSUPPORTED, exec_result ? "stored suspending callable with an ExecResult result" :
                capture ? "stored suspending callable with a nullable capture result" :
                "stored suspending callable with a nullable byte Array result");
            return;
        }
        /* A String callback has either an owned synchronous status entry
         * or a task entry with a checked child result. */
        bool string_indirect = indirect && v->type == XR_LIR_STRING;
        uint32_t scalar_status = indirect && !string_indirect ? c_failure_status(c) : 0;
        bool compact = c_compact_task(c, c->function.id);
        bool compact_child = !indirect && compact && v->callee == c->function.id;
        const char *scalar_done = indirect ? "xrl_indirect_done" : "xrl_compact_done";
        if (string_indirect) {
            c_text(c, "    if (((const XrlFnEntry *)"); c_value(c,v->operands[0]);
            c_format(c, ".entry)->%c%" PRIu32 ") {\n        ", c_failure_status(c) ? 'r' : 's',
                c_value_type(c,v->operands[0]));
            c_callable_invocation(c, v, site, false);
            c_format(c, ");\n        goto xrl_string_done%" PRIu32 ";\n    }\n", v->result);
        }
        if ((indirect && !string_indirect) || compact_child) {
            if (c->task_live) ++c->task_pc;
            /* A weaker signature may carry a synchronous body. Its ready
             * thunk has no failure channel, so use the status entry before
             * consulting the step entry of a genuinely suspending body. */
            if (scalar_status) {
                c_text(c, "    if (((const XrlFnEntry *)"); c_value(c, v->operands[0]);
                c_format(c, ".entry)->r%u) {\n        ", c_value_type(c, v->operands[0]));
                if (v->result) { c_value(c, v->result); c_text(c, " = "); }
                c_callable_invocation(c, v, site, false);
                c_format(c, ");\n        goto xrl_callback_done%u;\n    }\n", scalar_status);
            }
            /* A stored callable reports a pending step beside its value. */
            const char *slow = indirect ? "XRL_STEP_SLOW(got, cold)" : "cold.slow";
            c_text(c, indirect ? "    { XrlColdStep cold; XRL_STEP_ARM(cold);\n      XrlStepValue got = " :
                "    { XrlColdStep cold; cold.slow = false;\n      int64_t value = ");
            if (indirect) c_callable_invocation(c, v, site, true);
            else {
                c_format(c, c_compact_ready_leaf(c, v->callee) ? "xrl_fresh%" PRIu32 "(&cold" :
                    "xrl_compact%" PRIu32 "(NULL, NULL, &cold", v->callee);
                for (uint32_t p = 0; p < v->operand_count; ++p) {
                    c_text(c, ", ");
                    c_value(c, v->operands[p]);
                }
            }
            c_text(c, indirect ? ");\n      int64_t value = XRL_STEP_VALUE(got);\n" : ");\n");
            if (!c->task_live) {
                if (forward) c_format(c, "      if (%s) return cold.step;\n"
                    "      return (XrtTaskStep){.result={.kind=XRT_TASK_VALUE, .value=value}};\n", slow);
                else {
                    c_format(c, "      if (%s) {\n        value = xrt_native_task_drive_step(cold.step, %" PRIu32 ").value;\n",
                        slow, site);
                    c_root_driven(c, "        ");
                    c_text(c, "      }\n");
                    if (v->result) c_format(c, "      v%" PRIu32 " = value;\n", v->result);
                    else c_text(c, "      (void)value;\n");
                }
                c_text(c, "    }\n");
                if (scalar_status) c_format(c, "xrl_callback_done%u: ;\n", scalar_status);
                return;
            }
            c_format(c, indirect ? "      if (XRL_STEP_EXPECT(!%s, 1)) { " : "      if (!%s) { ", slow);
            if (v->result) c_format(c,"v%" PRIu32 " = value; ",v->result);
            else c_text(c, "(void)value; ");
            c_format(c, "goto %s%" PRIu32 "; }\n      XrtTaskStep child = cold.step;\n", scalar_done, c->task_pc);
        } else {
            bool driven = !c->task_live && !forward;
            if (c->task_live || cleanup || driven) c_text(c, "    { ");
            if (cleanup) c_text(c, "bool xrl_parent_mask = xrt_native_task_mask_cleanup();\n      ");
            if (c->task_live) {
                ++c->task_pc;
                c_text(c, "XrtTaskStep child = ");
            } else if (forward) {
                c_text(c, "    return ");
            } else {
                c_text(c, "XrtTaskResult xrl_driven = xrt_native_task_drive_step(");
            }
            if (cleanup) c_text(c, "xrt_native_task_end_cleanup_call(");
            if (string_indirect) c_callable_invocation(c, v, site, true);
            else {
                c_fresh_step_call(c, v->callee);
                c_step_call_arguments(c, v, false);
            }
            if (cleanup) c_text(c, "), xrl_parent_mask");
            if (!c->task_live) {
                if (forward) {
                    c_text(c, ");\n");
                    if (cleanup) c_text(c, "    }\n");
                    return;
                }
                /* The drive's result is read once no failure is pending. */
                c_format(c, "), %" PRIu32 ");\n", site);
                c_root_driven(c, "      ");
                if (receive) {
                    c_task_nullable_receive(c, v->result, receive, "xrl_driven", false, capture || exec_result, site);
                    c_status_leave(c, "      ");
                    c_nullable_home_close(c, v->result);
                } else if (owner_kind) {
                    c_frame_home_store(c, c->homes->values[v->result].first_owner);
                    c_format(c, "xrt_native_task_take_managed(xrl_driven, %s, %u));\n", owner_kind, site);
                } else {
                    c_text(c, "    ");
                    if (v->result) c_format(c, "v%" PRIu32 " = ", v->result);
                    else c_text(c, "(void)");
                    c_text(c, "xrl_driven.value;\n");
                }
                c_text(c, "    }\n");
                if (string_indirect) c_format(c, "xrl_string_done%" PRIu32 ": ;\n", v->result);
                return;
            }
            c_text(c, ");\n");
        }
        c_child_failed(c);
        c_text(c, "      if (child.wait_for) {\n");
        c_spill_step_caller(c, site);
        if (parks_sleep_failure) c_text(c, "        frame->sleep_failure = xrl_sleep_failure;\n");
        c_task_save_values(c, site, "previous");
        c_text(c, compact ? "        out->step = child;\n        out->slow = true;\n        return 0;\n" :
            "        return child;\n");
        c_text(c, "      }\n      dependency = child.result;\n    }\n");
        /* A completed direct call normally carries only a value. Avoid passing
         * the full result to the runtime unless it may propagate a failure. */
        if (!nullable_bytes && !receive) {
            char guard[96];
            snprintf(guard, sizeof(guard), "dependency.kind != %s || dependency.failure",
                owner_kind ? owner_kind : "XRT_TASK_VALUE");
            c_result_check(c, "    ", guard, "dependency", site);
        }
        if (receive) {
            c_task_nullable_receive(c, v->result, receive, "dependency", false, capture || exec_result, site);
            c_status_leave(c, "      ");
            c_nullable_home_close(c, v->result);
        } else if (owner_kind) {
            c_frame_home_store(c, c->homes->values[v->result].first_owner);
            c_format(c, "xrt_native_task_take_managed(dependency, %s, %u));\n", owner_kind, site);
        }
        c_format(c, "    goto xrl_ready%" PRIu32 ";\n", c->task_pc);
        c_task_restore(c, site);
        if (parks_sleep_failure) c_text(c, "    xrl_sleep_failure = frame->sleep_failure;\n");
        if (owner_kind) {
            c->array_frame_block = 0;
            c_values_ensure(c, site);
            if (receive) {
                c_task_nullable_receive(c, v->result, receive, "dependency", true, capture || exec_result, site);
                c_status_leave(c, "      ");
                c_nullable_home_close(c, v->result);
            } else {
                c_task_copy_result(c, v->result, owner_kind, site);
            }
        }
        c_format(c, "xrl_ready%" PRIu32 ": ;\n", c->task_pc);
        if (v->result && !owner_kind) c_format(c, "    v%" PRIu32 " = dependency.value;\n", v->result);
        if (string_indirect) c_format(c, "xrl_string_done%" PRIu32 ": ;\n", v->result);
        else if (indirect || compact_child) c_format(c, "%s%" PRIu32 ": ;\n", scalar_done, c->task_pc);
        if (scalar_status) c_format(c, "xrl_callback_done%u: ;\n", scalar_status);
        return;
    }
    /* A step that may fail and returns an owned value reports through its
     * task result, not the out-parameter ABI, yet keeps that return's location. */
    uint32_t step_return = (v->op == XR_LIR_RET || v->op == XR_LIR_RETURN_ERROR) && c_task_step(c, c->function.id) &&
        c_string_point(c, v) && c_located(&v->source) ? ++c->location_cursor : 0;
    if (v->op == XR_LIR_RETURN_ERROR && (c->seen[c->function.id - 1] & LIR_C_TIMEOUT_ROOT_STEP)) {
        c_values_leave(c,0);
        c_text(c,"    return (XrtTaskStep){.result={.kind=XRT_TASK_VALUE,.value=1}};\n");
        return;
    }
    /* A step reports its fieldless business error as an error result whose
     * value is the variant ordinal; its caller or observer rebuilds E. */
    if (v->op == XR_LIR_RETURN_ERROR && c_task_step(c, c->function.id)) {
        if (c_direct_payload_error_step(c, c->function.id)) {
            c_direct_error_return(c, v->operands[0]);
            return;
        }
        uint32_t variants = 0;
        if (!xr_lir_fieldless_error(c->request->module, c->view.error, &variants)) {
            c_error(c, XR_LIR_C_INVALID_LIR, "step error lost its fieldless error");
            return;
        }
        if (variants > 1) {
            c_text(c, "    { int64_t xrl_error_ordinal = (int64_t)");
            c_value(c, v->operands[0]);
            c_text(c, ".tag;\n");
        } else c_text(c, "    { int64_t xrl_error_ordinal = 0;\n");
        c_values_leave(c, 0);
        c_text(c, "      return (XrtTaskStep){.result={.kind=XRT_TASK_ERROR,.value=xrl_error_ordinal}}; }\n");
        return;
    }
    if (v->op == XR_LIR_RET && c_task_step(c, c->function.id)) {
        if (c->seen[c->function.id - 1] & LIR_C_TASK_FORWARD) return;
        if (c_direct_step_result_target(c, c->function.id)) {
            if (c->view.result == XR_LIR_UNIT) {
                c_text(c,"    if (!xrl_result_out)");
                c_managed_leave(c, "XRT_MANAGED_ARGUMENT", 0);
                c_text(c,
                    "    xrl_result_out->ready = true;\n");
                c_values_leave(c,0);
                c_text(c,"    return (XrtTaskStep){.result={.kind=XRT_TASK_VALUE}};\n");
                return;
            }
            if (c_step_staged_value(c, c->view.result)) {
                c_step_staged_return(c, v->operands[0]);
                return;
            }
            if (c_direct_class_result(c->request->module, c->view.result)) {
                c_direct_class_step_return(c, v->operands[0]);
                return;
            }
            if (c_step_i64_pair(c->request->module,c->view.result)) {
                c_text(c,"    { XrlDirectStepResult xrl_returned = {.value=");
                c_value(c,v->operands[0]); c_text(c,".f0, .second="); c_value(c,v->operands[0]);
                c_text(c,".f1, .ready=true};\n");
                c_text(c,"      if (!xrl_result_out)");
                c_managed_leave(c, "XRT_MANAGED_ARGUMENT", 0);
                c_values_leave(c,0);
                c_text(c,
                    "      *xrl_result_out = xrl_returned; return (XrtTaskStep){.result={.kind=XRT_TASK_VALUE}}; }\n");
                return;
            }
            bool tuple = c_direct_step_tuple(c->request->module, c->view.result);
            const char *prefix = tuple ? ".f0" : "";
            c_text(c, "    { XrlDirectStepResult xrl_returned = { .value=");
            c_value(c, v->operands[0]); c_format(c, "%s.payload, .present=", prefix);
            c_value(c, v->operands[0]); c_format(c, "%s.tag", prefix);
            if (tuple) {
                c_text(c, ", .ok="); c_value(c, v->operands[0]); c_text(c, ".f1");
            }
            c_text(c, ", .ready=true};\n");
            c_text(c, "      if (!xrl_result_out)");
            c_managed_leave(c, "XRT_MANAGED_ARGUMENT", 0);
            c_values_leave(c, 0);
            c_text(c,
                "      *xrl_result_out = xrl_returned;\n"
                "      return (XrtTaskStep){.result={.kind=XRT_TASK_VALUE}}; }\n");
            return;
        }
        const XrLirFunctionData *body = &c->request->module->functions[c->function.id - 1];
        const char *owner_kind = c_step_owner_kind(c, c->view.result, body->array_result);
        if (owner_kind) {
            const bool nullable = xr_lir_nullable_array_element(c->request->module, c->view.result) == XR_LIR_U8 ||
                xr_lir_capture_result_type(c->request->module, c->view.result) ||
                xr_lir_exec_result_optional(c->request->module, c->view.result);
            c_text(c, "    { XrtManagedHeader *value = ");
            if (nullable) {
                c_value(c, v->operands[0]);
                c_text(c, ".tag ? ");
            }
            c_value(c, v->operands[0]);
            if (nullable) c_text(c, ".payload : NULL");
            c_format(c, ";\n      if (%s!xrt_managed_retain(value))", nullable ? "value && " : "");
            c_managed_leave(c, "XRT_MANAGED_REFCOUNT", step_return);
            c_values_leave(c, 0);
            c_format(c, "      return (XrtTaskStep){.result={.kind=%s,.managed=value}}; }\n", owner_kind);
            return;
        }
        c_values_leave(c, 0);
        if (c_compact_task(c, c->function.id)) {
            c_text(c, "    return ");
            c_value(c, v->operands[0]);
            c_text(c, ";\n");
            return;
        }
        c_text(c, "    return (XrtTaskStep){.result={.kind=XRT_TASK_VALUE");
        if (v->operand_count) {
            bool wide = c->view.result == XR_LIR_U64;
            c_text(c, wide ? ", .value=xrt_task_scalar_from_u64(" : ", .value=");
            c_value(c, v->operands[0]);
            if (wide) c_text(c, ")");
        }
        c_text(c, "}};\n"); return;
    }
    if (!c_kept_map_read(c, v)) c_held_text_reads(c, v);
    if (c_cell_point(c,v)) {
        uint32_t source = c_located(&v->source) ? ++c->location_cursor : 0;
        c_cell_instruction(c,v,source); return;
    }
    if (c_callable_point(c,v)) {
        uint32_t source = c_located(&v->source) ? ++c->location_cursor : 0;
        if (v->op == XR_LIR_INVOKE_INDIRECT) c_invoke(c,v,source);
        else c_callable_instruction(c,v,source);
        return;
    }
    if ((v->op >= XR_LIR_NULLABLE_NONE && v->op <= XR_LIR_NULLABLE_UNWRAP) ||
        v->op == XR_LIR_HOST_IDENTITY_QUERY || v->op == XR_LIR_HOST_PROCESS_TRY_WAIT) {
        c_nullable_instruction(c, v);
        return;
    }
    if (c_record_point(v)) {
        uint32_t source = c_located(&v->source) ? ++c->location_cursor : 0;
        c_record_instruction(c, v, source);
        if (xr_lir_internal_class_edit_status(v->op)) {
            uint32_t status = c_failure_status(c);
            if (status) c_format(c, "    v%u = %s->status;\n", status, c_exec(c));
            else c_status_leave(c, "    ");
        }
        return;
    }
    if (c_sum_point(v)) {
        uint32_t source = c_sum_location_point(c, v) && c_located(&v->source) ? ++c->location_cursor : 0;
        c_sum_instruction(c, v, source);
        return;
    }
    if (v->op == XR_LIR_FIXED_ARRAY_NEW || v->op == XR_LIR_FIXED_ARRAY_GET || v->op == XR_LIR_FIXED_ARRAY_UPDATE) {
        c_fixed_instruction(c, v);
        return;
    }
    if (c_view_point(c, v)) {
        uint32_t source = c_located(&v->source) ? ++c->location_cursor : 0;
        c->leave_edge = c_failure_status(c);
        c_state_begin(c, c->leave_edge);
        c_view_instruction(c, v, source);
        c_state_end(c);
        return;
    }
    if (c_array_point(c, v) || v->op == XR_LIR_ARRAY_DROP || v->op == XR_LIR_ARRAY_CELL_DROP) {
        uint32_t source = c_array_point(c, v) && c_located(&v->source) ? ++c->location_cursor : 0;
        bool binding = v->op == XR_LIR_ARRAY_REF_READ || v->op == XR_LIR_ARRAY_REF_WRITE ||
            v->op == XR_LIR_CELL_NEW || v->op == XR_LIR_CELL_READ || v->op == XR_LIR_CELL_WRITE;
        if (binding) c_state_begin(c, c_failure_status(c));
        c_array_instruction(c, v, source);
        if (binding) c_state_end(c);
        return;
    }
    if (c_map_point(c, v) || v->op == XR_LIR_MAP_DROP || v->op == XR_LIR_MAP_CELL_DROP) {
        uint32_t source = c_map_point(c, v) && c_located(&v->source) ? ++c->location_cursor : 0;
        c_map_instruction(c, v, source);
        return;
    }
    if (c_set_point(c,v)) {
        uint32_t source=c_located(&v->source)?++c->location_cursor:0;
        c_set_instruction(c,v,source);return;
    }
    if (c_class_ref_point(c, v)) {
        c_class_ref_instruction(c, v, c_located(&v->source) ? ++c->location_cursor : 0);
        return;
    }
    uint32_t value_source = (c_string_point(c, v) || xr_lir_buffer_pointer_op(v->op)) &&
        c_located(&v->source) ? ++c->location_cursor : 0;
    if (c_string_binding_point(c, v)) {
        c_string_binding_instruction(c, v, value_source);
        return;
    }
    if (c_values_instruction(c, v, value_source)) return;
    if (c_state_point(v)) {
        uint32_t source = c_located(&v->source) ? ++c->location_cursor : 0;
        c_state_instruction(c, v, source);
        return;
    }
    if (xr_lir_range_point(c->request->module, v)) {
        c->leave_edge = c_failure_status(c);
        c_text(c, "    if (!xrt_range_valid(");
        for (uint32_t p = 0; p < 3; ++p) {
            if (p) c_text(c, ", ");
            c_value(c, v->operands[p]);
        }
        c_format(c, ", UINT32_C(%" PRIu32 "))) {\n", value_source);
        c_leave_pending(c, "        ");
        c_text(c, "    }\n");
        return;
    }
    if (xr_lir_string_role(c->request->module, v)) {
        c_string_library(c, v, value_source);
        return;
    }
    if (c_display_point(c, v)) {
        c_display_instruction(c, v, value_source);
        return;
    }
    switch (v->op) {
        case XR_LIR_CONST:
            if (v->type == XR_LIR_RUNE)
                c_format(c, "    v%" PRIu32 " = UINT64_C(%" PRIu64 ");\n", v->result, v->bits);
            else if (v->type == XR_LIR_PTR)
                c_format(c, "    v%" PRIu32 " = 0;\n", v->result);
            else if (v->type == XR_LIR_F64 || v->type == XR_LIR_F32) {
                /* Floats reconstruct from their exact bits. Never route them
                 * through the integer mask: f32 is not an integer width. */
                c_format(c, "    v%" PRIu32 " = UINT64_C(%" PRIu64 ");\n", c->scratch, v->bits);
                c_format(c, "    memcpy(&v%" PRIu32 ", &v%" PRIu32 ", sizeof(v%" PRIu32 "));\n",
                         v->result, c->scratch, v->result);
            } else
                c_integer(c, v);
            break;
        case XR_LIR_ADD: case XR_LIR_SUB: case XR_LIR_MUL:
        case XR_LIR_BIT_AND: case XR_LIR_BIT_OR: case XR_LIR_BIT_XOR:
        case XR_LIR_NEG: case XR_LIR_INTCAST:
            c_integer(c, v);
            break;
        case XR_LIR_SHL: case XR_LIR_SHR:
            c_shift(c, v);
            break;
        case XR_LIR_DIV: case XR_LIR_REM:
            c_division(c, v);
            break;
        case XR_LIR_FNEG:
            c_fneg(c, v);
            break;
        case XR_LIR_ITOF: case XR_LIR_FTOI: case XR_LIR_FCAST:
            c_float_conversion(c, v);
            break;
        case XR_LIR_RUNE_ORDINAL:
            c_format(c, "    v%" PRIu32 " = (%s)", v->result,
                v->type == XR_LIR_U32 ? "uint32_t" : "int64_t");
            c_value(c, v->operands[0]);
            c_text(c, ";\n");
            break;
        case XR_LIR_RUNE_IS_LETTER:
        case XR_LIR_RUNE_IS_NUMBER:
        case XR_LIR_RUNE_IS_ALPHANUMERIC:
        case XR_LIR_RUNE_IS_WHITESPACE:
        case XR_LIR_RUNE_FROM_I64: {
            uint32_t location = c_located(&v->source) ? ++c->location_cursor : 0;
            uint32_t status = c_failure_status(c);
            if (status) c_format(c, "    v%" PRIu32 " = ", status);
            else c_text(c, "    if (");
            c_format(c, "%s(%s, ", v->op == XR_LIR_RUNE_IS_LETTER ? "xrt_native_rune_is_letter" :
                v->op == XR_LIR_RUNE_IS_NUMBER ? "xrt_native_rune_is_number" :
                v->op == XR_LIR_RUNE_IS_ALPHANUMERIC ? "xrt_native_rune_is_alphanumeric" :
                v->op == XR_LIR_RUNE_FROM_I64 ?
                "xrt_native_rune_from_i64" : "xrt_native_rune_is_whitespace", c_exec(c));
            c_value(c, v->operands[0]);
            c_format(c, ", UINT32_C(%" PRIu32 "), &", location);
            c_value(c, v->result);
            if (status) c_text(c, ");\n");
            else {
                c_text(c, ") != XRT_STATUS_OK) {\n");
                c_leave_pending(c, "        ");
                c_text(c, "    }\n");
            }
            break;
        }
        case XR_LIR_HOST_PROCESS_EXIT:
            c->leave_edge = c_failure_status(c);
            c_text(c, "    (void)xrt_fail_process_exit(xrt_exec_current(), ");
            c_value(c, v->operands[0]);
            c_text(c, ");\n");
            c_status_leave(c, "    ");
            break;
        case XR_LIR_UNICODE_HAS_PROPERTY:
            c_format(c, "    v%" PRIu32 " = xrt_native_unicode_has_property(", v->result);
            c_value(c, v->operands[0]);
            c_text(c, ", ");
            c_value(c, v->operands[1]);
            c_text(c, ");\n");
            break;
        case XR_LIR_FADD: case XR_LIR_FSUB: case XR_LIR_FMUL: case XR_LIR_FDIV: case XR_LIR_FCMP:
            c_float_operation(c,v);
            break;
        case XR_LIR_ICMP:
            if (c_fused(c, v->result)) break;
            c_format(c, "    v%" PRIu32 " = ", v->result);
            c_value(c, v->operands[0]);
            c_format(c, " %s ", c_predicates[v->predicate]);
            c_value(c, v->operands[1]);
            c_text(c, ";\n");
            break;
        case XR_LIR_CALL: {
            XrLirFunctionView callee;
            xr_lir_function_view(c->request->module, (XrLirFunction){c->request->module, v->callee}, &callee);
            bool masked = callee.cleanup_owner && c->explicit_checkpoint;
            if (masked) c_text(c, "    { bool xrl_parent_mask = xrt_native_task_mask_cleanup();\n");
            c_consumed_arguments_begin(c, &callee, v);
            c_text(c, "    ");
            if (v->result)
                c_format(c, "v%" PRIu32 " = ", v->result);
            const bool math_lerp = callee.kind == XR_LIR_FUNCTION_EXTERNAL &&
                callee.extern_kind == XR_LIR_EXTERN_STDLIB_MATH_LERP;
            const bool runtime = callee.kind == XR_LIR_FUNCTION_EXTERNAL && !math_lerp;
            const bool package = callee.kind == XR_LIR_FUNCTION_EXTERNAL &&
                callee.extern_kind == XR_LIR_EXTERN_PACKAGE_C_I64;
            /* Only a caller holding the context calls the status signature;
             * a task step takes the context where a failure edge follows. */
            const bool step_status = c_step_status_call(c, v) && c_failure_status(c);
            const bool status_call = (c_status_signature(c, v->callee) && c_exec_form(c, c->function.id) &&
                !c_task_call_site(c, v)) || step_status;
            if (package) c_text(c, callee.package_blocks ? "xrt_package_call_blocking_i64" : "xrt_package_call_i64");
            else if (math_lerp) c_text(c, "xray_stdlib_math_lerp");
            else if (runtime) {
                const char *name = c_external_name(callee.extern_kind);
                if (!name) {
                    c_error(c, XR_LIR_C_UNSUPPORTED, "external function kind has no runtime entry");
                    return;
                }
                c_text(c, name);
            } else if (status_call) c_format(c, "xrl_f%" PRIu32 "_s(%s%s", v->callee,
                step_status ? "xrt_exec_current()" : "xrl_exec", v->operand_count ? ", " : "");
            else c_function_name(c, v->callee);
            if (!status_call) c_text(c, "(");
            if (runtime && callee.extern_kind == XR_LIR_EXTERN_ASSERT_CONDITION) c_format(c, "%s, ", c_exec(c));
            if (package) c_format(c, "xrp_call_%" PRIu32 ", ", v->callee);
            for (uint32_t a = 0; a < v->operand_count && c->status == XR_LIR_C_OK; ++a) {
                if (a)
                    c_text(c, ", ");
                if (callee.extern_kind == XR_LIR_EXTERN_ASSERT_CONDITION && a == 1)
                    c_text(c, "(const XrtStringBacking *)");
                c_consumed_argument(c, &callee, v, a);
            }
            if (runtime) {
                uint32_t id = c_located(&v->source) ? ++c->location_cursor : 0;
                c_format(c, "%sUINT32_C(%" PRIu32 ")", v->operand_count ? ", " : "", id);
            }
            c_text(c, ");\n");
            c_consumed_arguments_end(c, &callee);
            if (masked) c_text(c, "    xrt_native_task_restore_cleanup_mask(xrl_parent_mask); }\n");
            if (callee.kind == XR_LIR_FUNCTION_DEFINITION && c_root_driver(c, c->function.id) &&
                c_root_driver(c, v->callee)) c_root_driven(c, "    ");
            else if (!c_failure_status(c) && c_pending_call(c, v->callee)) c_status_leave(c, "    ");
            break;
        }
        case XR_LIR_BR:
            c_edge(c, &v->edges[0], 1, value_source, 0);
            break;
        case XR_LIR_INVOKE:
            c_invoke(c,v,value_source);
            break;
        case XR_LIR_ARITHMETIC_PANIC:
            c_format(c, "    (void)xrt_fail_typed(%s, UINT32_C(%" PRIu64 "), UINT32_C(%" PRIu32 "));\n",
                c_exec(c), v->bits, ++c->location_cursor);
            c_leave_pending(c, "    ");
            break;
        case XR_LIR_REPLACED_ERROR_LEAVE:
            c_text(c,"    xrt_replaced_error_leave();\n");
            break;
        case XR_LIR_RECOVERY_SET:
            c_format(c, "    %s->recovery = xrl_recovery + UINT32_C(%" PRIu64 ");\n", c_exec(c), v->bits);
            break;
        /* The cleanup calls of a landing run only for a status that is not
         * fatal: the pair brackets them. */
        case XR_LIR_UNWIND_BEGIN:
            c_format(c, "    if (xrt_unwind_begin(%s)) {\n", c_exec(c));
            break;
        case XR_LIR_UNWIND_END:
            c_format(c, "    xrt_unwind_end(%s);\n    }\n", c_exec(c));
            break;
        /* The taken PanicInfo is an owner, received in its frame home. The
         * panic is taken first: entering the frame needs a context with no
         * pending failure. */
        case XR_LIR_PANIC_TAKE: {
            uint32_t site = v->result && c_located(&v->source) ? ++c->location_cursor : 0;
            if (!v->result) {
                c_format(c, "    xrt_panic_discard(%s);\n", c_exec(c));
            } else if (c->homes && c->homes->values[v->result].owner_count) {
                c_format(c, "    { XrtManagedHeader *xrl_taken = xrt_panic_take(%s, UINT32_C(%" PRIu32 "));\n", c_exec(c), site);
                c_text(c, "    if (!xrl_taken) {\n");
                c_leave_pending(c, "        ");
                c_text(c, "    }\n");
                c_values_ensure_receiving(c, site, true);
                c_frame_home_store(c, c->homes->values[v->result].first_owner);
                c_text(c, "xrl_taken); }\n");
            } else {
                c_format(c, "    v%" PRIu32 " = xrt_panic_take(%s, UINT32_C(%" PRIu32 "));\n", v->result, c_exec(c), site);
                c_format(c, "    if (!v%" PRIu32 ") {\n", v->result);
                c_leave_pending(c, "        ");
                c_text(c, "    }\n");
            }
            break;
        }
        case XR_LIR_PANIC_ERROR: case XR_LIR_UNCAUGHT_ERROR: case XR_LIR_REPLACED_ERROR_ENTER: {
            /* A landed assertion records its panic and hands the status to
             * its landing's first parameter. */
            if (v->op == XR_LIR_PANIC_ERROR && v->edge_count) {
                XrLirBlockView landing;
                const XrLirModule *module = c->request->module;
                xr_lir_block_view(module, (XrLirBlock){module, c->function.id, v->edges[0].target}, &landing);
                c_format(c, "    v%" PRIu32 " = (uint8_t)xrt_fail_try_assert(%s, &xrl_value_image, xrl_error_metadata%"
                    PRIu64 ", sizeof(xrl_error_metadata%" PRIu64 "), &", landing.parameters[0], c_exec(c), v->bits, v->bits);
                c_value(c, v->operands[0]);
                c_text(c, ", sizeof(");
                c_value(c, v->operands[0]);
                c_format(c, "), UINT32_C(%" PRIu32 "));\n", ++c->location_cursor);
                c_edge(c, &v->edges[0], 1, 0, 1);
                break;
            }
            if (v->op == XR_LIR_REPLACED_ERROR_ENTER) c_text(c, "    xrt_replaced_error_enter(");
            else c_format(c, "    (void)%s(%s, ", v->op == XR_LIR_PANIC_ERROR ?
                "xrt_fail_try_assert" : "xrt_fail_uncaught_error", c_exec(c));
            c_format(c,"&xrl_value_image, xrl_error_metadata%" PRIu64 ", sizeof(xrl_error_metadata%" PRIu64
                "), &",v->bits,v->bits);
            c_value(c,v->operands[0]);
            c_text(c,", sizeof(");
            c_value(c,v->operands[0]);
            c_text(c,")");
            if (v->op==XR_LIR_PANIC_ERROR)
                c_format(c,", UINT32_C(%" PRIu32 ")",++c->location_cursor);
            c_text(c,");\n");
            if (v->op == XR_LIR_REPLACED_ERROR_ENTER) c_status_leave(c, "    ");
            else c_leave_pending(c, "    ");
            break;
        }
        case XR_LIR_RETURN_ERROR:
            c_text(c,"    *xrl_error = ");
            c_value(c,v->operands[0]);
            c_text(c, ";\n");
            c_error_return(c);
            break;
        case XR_LIR_CONDBR:
            c_conditional(c, v);
            break;
        case XR_LIR_RET:
            if (c->view.error && !c_error_twin(c, c->function.id)) {
                if (v->operand_count) {
                    c_text(c,"    *xrl_success = ");
                    c_value(c,v->operands[0]);
                    c_text(c,";\n");
                }
                c_text(c,"    return UINT8_C(0);\n");
                break;
            }
            c_text(c, "    return");
            if (v->operand_count) {
                c_text(c, " ");
                c_value(c, v->operands[0]);
            }
            c_text(c, ";\n");
            break;
        case XR_LIR_FAIL_STATUS: {
            /* A division or runtime operation writes its own status; a call
             * reads the context, which only a callee with the status
             * signature can have set. */
            const XrLirBlockData *block = &c->request->module->functions[c->function.id - 1].blocks[c->block - 1];
            /* A drive may leave a pending status even on fallthrough.
             * Explicit failure jumps go straight to the other edge. */
            if (c->driven_failure && c->driven_failure == v->result) {
                c_format(c, "    v%" PRIu32 " = xrt_exec_current()->status;\n", v->result);
                break;
            }
            /* A business error reaches the handler with a clear status.
             * A task step reads its pending status through its binding. */
            if (c->instruction == 1) {
                if (c->view.recovered || c_exec_form(c, c->function.id))
                    c_format(c, "    v%" PRIu32 " = %s->status;\n", v->result, c_exec(c));
                else c_format(c, "    v%" PRIu32 " = 0;\n", v->result);
                break;
            }
            const XrLirInstructionView *point = &block->instructions[c->instruction - 2].view;
            /* A function value's status entry leaves its failure there. */
            if (point->op == XR_LIR_CALL_INDIRECT) {
                c_format(c, "    v%" PRIu32 " = %s->status;\n", v->result,
                    c_exec_form(c, c->function.id) ? "xrl_exec" : "xrt_exec_current()");
                break;
            }
            if (point->op != XR_LIR_CALL) break;
            if ((c_status_signature(c, point->callee) || c_values_status(c, point->callee)) &&
                c_exec_form(c, c->function.id) && !c_task_call_site(c, point))
                c_format(c, "    v%" PRIu32 " = xrl_exec->status;\n", v->result);
            else if (c_pending_call(c, point->callee))
                c_format(c, "    v%" PRIu32 " = xrt_exec_current()->status;\n", v->result);
            else
                c_format(c, "    v%" PRIu32 " = 0;\n", v->result);
            break;
        }
        case XR_LIR_FAIL_BR:
            c_failure_branch(c, v);
            break;
        /* The verified exit was normal or a business error's propagation,
         * which the cleanup body's failure replaces. */
        case XR_LIR_FAIL_DOUBLE:
            if (v->bits) {
                c_format(c, "    (void)v%" PRIu32 ";\n    v%" PRIu32
                    " = (uint8_t)xrt_fail_replace_error(%s, &xrl_value_image, xrl_error_metadata%" PRIu64
                    ", sizeof(xrl_error_metadata%" PRIu64 "), &", v->operands[1], v->result, c_exec(c), v->bits, v->bits);
                c_value(c, v->operands[0]);
                c_text(c, ", sizeof(");
                c_value(c, v->operands[0]);
                c_text(c, "));\n");
            } else c_format(c, "    v%" PRIu32 " = v%" PRIu32 ";\n", v->result, v->operands[1]);
            break;
        case XR_LIR_FAIL_RETURN:
            /* A first step can fail before it parks. Return that failure to
             * the calling step so its recovery edge runs, just as on resume. */
            if (c_task_step(c, c->function.id) || c_compact_task(c, c->function.id))
                c_leave_pending(c, "    ");
            else {
                c_values_leave(c, 0);
                c_pending_return(c);
            }
            break;
        default:
            XR_CHECK(false, "C instruction passed admission");
    }
}
/* A root whose entry reaches nothing bound to the main thread may continue
 * on any worker once it first waits. */
static void c_root_unpin(LirC *c) {
    if (c->tasks && !c->root_pinned) c_text(c, "    xrt_native_task_root_unpin();\n");
}
static void c_standalone_root(LirC *c, XrLirType result) {
    if (c_managed_leaf(result)) { c_values_root(c); return; }
    const char *type = c_type(c, result);
    XR_DCHECK(type != NULL && c->runtime, "a bound root keeps its admitted result type");
    c->function = c->request->entry;
    c->block = c->instruction = 0;
    c->source = (XrLirSource) {0};
    if (c->state) {
        c_state_root(c, result);
        return;
    }
    c_text(c, "static void xrl_invoke(void *context) {\n");
    c_root_unpin(c);
    if (result == XR_LIR_UNIT)
        c_text(c, "    (void)context;\n    ");
    else
        c_format(c, "    %s xrl_result = ", type);
    if (c_task_step(c, c->request->entry.id)) {
        c_text(c, "xrt_native_task_drive_step("); c_fresh_step_call(c, c->request->entry.id);
        c_text(c, "), 0).value;\n");
    } else {
        c_function_name(c, c->request->entry.id);
        c_text(c, "();\n");
    }
    if (result != XR_LIR_UNIT)
        c_format(c, "    if (xrt_exec_current()->status == XRT_STATUS_OK) *(%s *)context = xrl_result;\n", type);
    c_text(c, "}\n\n");
    c_format(c, "%s xray_lir_entry(void) {\n", type);
    const char *runner = c->host_text_result ? "xrt_run_standalone_receiving_temp" : "xrt_run_standalone";
    if (result == XR_LIR_UNIT) {
        c_format(c, "    %s(&xrt_standalone_source_map, xrl_invoke, NULL, %s, %s);\n", runner, c_execution_flags(c), c_task_runtime(c));
    } else {
        c_format(c, "    %s result;\n", type);
        c_format(c, "    %s(&xrt_standalone_source_map, xrl_invoke, &result, %s, %s);\n", runner, c_execution_flags(c), c_task_runtime(c));
        c_text(c, "    return result;\n");
    }
    c_text(c, "}\n\n");
}

static void c_hosted_entry(LirC *c, XrLirType result) {
    bool has_result = result != XR_LIR_UNIT;
    bool managed_result = c_managed_leaf(result);
    const char *type = managed_result ? "XrtManagedHeader *" : c_type(c, result);
    c_text(c, "\ntypedef struct XrlHostedEntry {\n"
        "    XrtHostLoop loop;\n"
        "    XrtSynchronousRoot run_host;\n"
        "    void *context;\n");
    if (has_result) c_format(c, "    %s result;\n", type);
    c_text(c, "} XrlHostedEntry;\n\n");
    c_text(c, c->state ? "static void xrl_hosted_invoke(void *context, XrtModuleState *state) {\n" :
        "static void xrl_hosted_invoke(void *context) {\n");
    c_text(c, "    XrlHostedEntry *host = context;\n");
    c_format(c, "    xrl_invoke(%s%s);\n", has_result ? "&host->result" : "NULL", c->state ? ", state" : "");
    c_text(c, "    if (xrt_exec_current()->status != XRT_STATUS_OK) return;\n"
        "    if (xrt_main_install(&host->loop) != XRT_STATUS_OK) return;\n"
        "    host->run_host(host->context);\n"
        "    (void)xrt_main_uninstall();\n"
        "}\n\n");
    c_format(c, "%s xray_lir_entry_hosted(const XrtHostLoop *loop, XrtSynchronousRoot run_host, void *context) {\n", type);
    c_text(c, "    if (!loop || !loop->post || !loop->quit || !run_host) abort();\n"
        "    XrlHostedEntry host = {.loop=*loop, .run_host=run_host, .context=context};\n");
    const char *runner = c->state ?
        (c->host_text_result ? "xrt_run_standalone_state_receiving_temp" : "xrt_run_standalone_state") :
        (c->host_text_result ? "xrt_run_standalone_receiving_temp" : "xrt_run_standalone");
    /* The host's loop outlives the run, so the run starts inside a recovery
     * boundary and a panic comes back to the host. */
    c_format(c, "    %s(&xrt_standalone_source_map, xrl_hosted_invoke, &host%s, %s | XRT_EXECUTION_HOST_BOUNDARY, xrt_task_runtime());\n",
        runner, c->state ? ", &xrl_state_spec" : "", c_execution_flags(c));
    if (has_result) c_text(c, "    return host.result;\n");
    c_text(c, "}\n");
}
/* Compiler target macros belong to the emitted target, not this host.
 * The selected binary64 closure must fail before unsupported C can execute. */
static void c_preamble(LirC *c) {
    if (c->runtime) c_text(c, "#include <stdlib.h>\n");
    if (c->f64 || c->f32) {
        c_text(c, "#if defined(_M_FP_FAST) || defined(__FAST_MATH__) || "
            "(defined(__FINITE_MATH_ONLY__) && __FINITE_MATH_ONLY__ > 0)\n"
            "#error F64_TRANSPORT_REQUIRES_NONFAST_FLOATING_POINT_MODE\n#endif\n"
            "#include <stdint.h>\n#include <stddef.h>\n#include <limits.h>\n#include <float.h>\n#include <string.h>\n"
            "#include <stdio.h>\n"
            "#if CHAR_BIT != 8 || FLT_RADIX != 2 || DBL_MANT_DIG != 53 || "
            "DBL_MIN_EXP != -1021 || DBL_MAX_EXP != 1024\n"
            "#error F64_TRANSPORT_REQUIRES_BINARY64\n#endif\n"
            "_Static_assert(CHAR_BIT == 8 && sizeof(double) == 8 && sizeof(uint64_t) == 8, "
            "\"binary64 object size\");\n"
            "_Static_assert(FLT_RADIX == 2 && DBL_MANT_DIG == 53 && DBL_MIN_EXP == -1021 "
            "&& DBL_MAX_EXP == 1024, \"binary64 precision\");\n\n");
        if (c->f32)
            c_text(c, "_Static_assert(sizeof(float) == 4 && FLT_MANT_DIG == 24 && FLT_MIN_EXP == -125 "
                "&& FLT_MAX_EXP == 128, \"binary32 precision\");\n"
                "_Static_assert(FLT_EVAL_METHOD == 0, \"binary32 evaluation\");\n\n");
        if (c->f32_narrow) {
            c_text(c, "static float xrl_narrow_f32(double value) {\n"
                "    uint64_t raw;\n"
                "    memcpy(&raw, &value, sizeof(raw));\n"
                "    uint64_t magnitude = raw & UINT64_C(0x7fffffffffffffff);\n");
            c_format(c, "    if (magnitude <= UINT64_C(0x%" PRIx64 ")) return (float)value;\n",
                XR_LIR_F32_MAX_F64_BITS);
            c_text(c, "    uint32_t sign = (uint32_t)(raw >> 32) & UINT32_C(0x80000000);\n"
                "    uint32_t bits = magnitude > UINT64_C(0x7ff0000000000000) ? UINT32_C(0x7fc00000) :\n");
            c_format(c, "        sign | (magnitude < UINT64_C(0x%" PRIx64 ") ? UINT32_C(0x7f7fffff) : UINT32_C(0x7f800000));\n",
                XR_LIR_F32_OVERFLOW_F64_BITS);
            c_text(c, "    float result;\n"
                "    memcpy(&result, &bits, sizeof(result));\n"
                "    return result;\n"
                "}\n\n");
        }
        if (c->f32_arithmetic)
            c_text(c, "static float xrl_canonical_f32(float value) {\n"
                "    uint32_t bits;\n"
                "    memcpy(&bits, &value, sizeof(bits));\n"
                "    if ((bits & UINT32_C(0x7fffffff)) > UINT32_C(0x7f800000)) {\n"
                "        bits = UINT32_C(0x7fc00000);\n"
                "        memcpy(&value, &bits, sizeof(value));\n"
                "    }\n"
                "    return value;\n"
                "}\n\n");
    } else {
        c_text(c, "#include <stdint.h>\n#include <stddef.h>\n#include <string.h>\n#include <stdio.h>\n\n");
    }
}
static bool c_value_layout_status(LirC *, XrLirValueLayoutStatus);
/* Error reporters get their metadata rewritten to this module's value image
 * type ids, in its own array; the literal's own bytes stay as LIR wrote them. */
static void c_error_metadata(LirC *c, uint32_t id, const uint8_t *bytes, size_t length) {
    size_t written = 0;
    void *memory = NULL;
    if (!c->value_layouts) {
        c_error(c, XR_LIR_C_INVALID_LIR, "error metadata has no value layout set"); return;
    }
    if (!c_value_layout_status(c, xr_lir_error_metadata_resolve(c->value_layouts, bytes, length, NULL, 0, &written)) ||
        !c_resource(c, xr_compile_resources_calloc(c->request->resources, written, 1, &memory))) return;
    if (c_value_layout_status(c, xr_lir_error_metadata_resolve(c->value_layouts, bytes, length, memory, written, &written))) {
        c_format(c, "static const unsigned char xrl_error_metadata%" PRIu32 "[] = {", id);
        for (size_t b = 0; b < written && c_request_poll(c); ++b)
            c_format(c, "%s0x%02x", b ? "," : "", (unsigned)((const uint8_t *)memory)[b]);
        c_text(c, "};\n");
    }
    xr_compile_resources_free(memory);
}
static void c_literals(LirC *c) {
    for (uint32_t i = 0; i < xr_lir_literal_count(c->request->module) && c_request_poll(c); ++i) {
        if (!c->used_literals[i]) continue;
        XrLirLiteral literal = {0};const uint8_t *bytes = NULL;size_t length = 0;
        xr_lir_literal_at(c->request->module, i, &literal);
        xr_lir_literal_view(c->request->module, literal, &bytes, &length);
        if (c->used_literals[i] & C_LITERAL_ERROR_METADATA) c_error_metadata(c, i + 1, bytes, length);
        if (!(c->used_literals[i] & C_LITERAL_BYTES)) continue;
        c_format(c, "_Static_assert((uint64_t)(size_t)UINT64_C(%" PRIu64 ") == UINT64_C(%" PRIu64
            "), \"literal length fits size_t\");\n", (uint64_t)length, (uint64_t)length);
        c_format(c, "static const unsigned char xrl_literal%" PRIu32 "[] = {", i + 1);
        for (size_t b = 0; b < length && c_request_poll(c); ++b) c_format(c, "0x%02x,", (unsigned)bytes[b]);
        c_text(c, "0};\n");
    }
    /* The execution keeps one String per literal; this set names them. */
    if (c->literal_set)
        c_format(c, "static const XrtLiteralSet xrl_literal_set = {UINT32_C(%" PRIu32 ")};\n",
            xr_lir_literal_count(c->request->module));
}
static void c_emit(LirC *c, XrLirType root_result) {
    XR_DCHECK(c->closure_count && c->closure[0] == c->request->entry.id,
              "emission starts from the explicit execution root");
    c_preamble(c);
    if (c->test_action_count)
        c_text(c, "#include \"runtime/native/xnative_test_session.h\"\n");
    if (c->json_host_result)
        c_text(c, "#include \"runtime/native/xnative_json_host.h\"\n");
    if (c->channels) c_text(c, "#include \"xray_native_channel.h\"\n");
    if (c->tasks || c->test_deadlines.count) c_text(c, "#include \"xray_native_task.h\"\n");
    if (c->direct_step_results) {
        c_text(c, "typedef struct { const struct XrtInlineValueHome *home; const struct XrtInlineValueSpec *spec; } XrlResultHome;\n"
            "typedef struct { int64_t value, second; struct XrtManagedHeader *owner; const XrlResultHome *landing; ");
        if (c->step_staged_results) c_text(c, "void *staged; void (*staged_drop)(void *); ");
        c_text(c, "bool present, ok, ready, discard; } XrlDirectStepResult;\n");
    }
    if (c->resolver) c_text(c, "#include \"xray_native_resolve.h\"\n");
    if (c->connector) c_text(c, "#include \"xray_native_connect.h\"\n");
    if (c->tls_handshakes) c_text(c, "#include \"xray_native_net_tls.h\"\n");
    if (c->pipe_transfers) c_text(c, "#include \"xray_native_pipe.h\"\n");
    if (c->iterators) {
        c_text(c, "#include \"xray_native_iterator.h\"\n"
            "struct XrtStringBacking;\n"
            "XRAY_API XrtManagedHeader *xrt_native_iterator_rune_new(const struct XrtStringBacking *, uint32_t);\n"
            "XRAY_API bool xrt_native_iterator_rune_has_next(XrtManagedHeader *, uint32_t);\n"
            "XRAY_API uint64_t xrt_native_iterator_rune_next(XrtManagedHeader *, uint32_t);\n"
            "XRAY_API uint64_t xrt_native_iterator_rune_nth(XrtManagedHeader *, int64_t, uint32_t);\n"
            "XRAY_API void xrt_native_iterator_rune_close(XrtManagedHeader *, uint32_t);\n");
    }
    if (c->callables) c_text(c,"#include \"xray_native_function.h\"\n");
    if (c->runtime || c->runtime_header)
        c_text(c, "#include \"xray_native_runtime.h\"\n\n");
    if (c->string_values || c->arrays || c->maps || c->sets || c->inline_values || c->views || c->cells || c->host_directory)
        c_text(c, "#include <string.h>\n#include \"xray_native_values.h\"\n#include \"xray_native_place.h\"\n\n");
    else if (c->atomics || c->tasks || c->guarded_await || c->task_timeouts || c->iterators || c->sum_projection)
        c_text(c, "#include \"xray_native_values.h\"\n");
    else if (c->value_types) c_text(c, "typedef struct XrtManagedHeader XrtManagedHeader;\n");
    if (c->value_types) c_text(c, "#include \"xray_native_value_image.h\"\n\n");
    if (c->inline_values)
        c_text(c, "XRAY_API XrtManagedHeader *xrt_native_class_reference_field_copy(const XrtNativeClassField *, "
                  "uint32_t);\n");
    if (c->state || c->i64_refs) c_text(c, "#include \"xray_native_state.h\"\n\n");
    if (c->i64_refs)
        c_text(c,"typedef XrtNativeI64Ref XrlI64Ref;\n");
    if (c->views) c_text(c, "#include \"xray_native_window.h\"\n\n");
    if (c->arrays) c_text(c, "#include \"xray_native_array.h\"\n");
    if (c->arrays || c->task_arrays) c_text(c, "#include \"xray_native_task_array.h\"\n\n");
    if (c->maps) c_text(c, "#include \"xray_native_map.h\"\n\n");
    if (c->sets) c_text(c,"#include \"xray_native_set.h\"\n\n");
    if (c->displays) c_text(c, "#include \"xray_native_pod.h\"\n\n");
    /* Copies name the library function itself rather than a checked macro
     * form (C11 7.1.4), so the C compiler sees fixed-size copies as loads and
     * stores before it vectorizes a loop. Generated code bounds every copy. */
    c_text(c, "#undef memcpy\n\n");
    if (c->host_path_pair)
        c_text(c, "extern bool xrt_native_host_path_pair_bool(uint32_t, "
            "const XrtStringBacking *, const XrtStringBacking *, uint32_t);\n\n");
    if (c->json_displays)
        c_text(c, "extern XrtManagedHeader *xrt_native_json_scalar_display_create("
            "const XrtValueImage *, uint32_t, const void *, uint32_t);\n\n");
    c_constructed_types(c);
    c_pending_calls(c);
    c_values_landing_types(c);
    if (c->step_callables || c->compact_steps) c_step_value_types(c);
    c_task_split_mark(c);
    if (c->step_callables || c->task_splits) c_step_body_macro(c);
    c_callable_types(c);
    /* Edge and return helpers name value-home types in this image. */
    if (c->state) c_state_layout(c);
    else if (c->value_image) {
        c->value_image_begin = c->length;
        c_value_image(c,xr_lir_value_image_view(c->value_image));
        c->value_image_end = c->length;
    }
    c->value_helper_at = c->length;
    c_values_helpers(c);
    c_callable_publication(c);
    c_locations(c);
    c_literals(c);
    c_map_literals(c);
    for (uint32_t n = 0; n < c->closure_count && c->status == XR_LIR_C_OK; ++n) {
        c->function = (XrLirFunction) {c->request->module, c->closure[n]};
        xr_lir_function_view(c->request->module, c->function, &c->view);
        c_values_function(c);
        if (!c_request_poll(c))
            return;
        if (c->view.kind == XR_LIR_FUNCTION_EXTERNAL) {
            if (c->view.extern_kind == XR_LIR_EXTERN_STDLIB_MATH_LERP)
                c_text(c, "extern double xray_stdlib_math_lerp(double, double, double);\n");
            if (c->view.extern_kind == XR_LIR_EXTERN_PACKAGE_C_I64)
                c_format(c, "extern int64_t xrp_call_%" PRIu32 "(int64_t);\n", c->function.id);
            continue;
        }
        c_signature(c, false);
        uint32_t roles = c->seen[c->function.id - 1];
        /* The borrow guard takes an i64-returning function pointer. Keep the
         * leaf's void signature intact and discard the adapter result at the call. */
        if (roles & LIR_C_UNIT_FIELD_TARGET) {
            c_format(c, "static int64_t xrl_field_unit%" PRIu32 "(XrlI64Ref field) { ", c->function.id);
            c_function_name(c, c->function.id);
            c_text(c, "(field); return 0; }\n");
        }
        if (roles & LIR_C_PIPE_CALL_TARGET) c_pipe_call_target(c);
        if (roles & LIR_C_TASK_WORKER) c_task_worker(c, false);
        if (roles & LIR_C_STEP_WORKER) c_task_worker(c, true);
        if ((roles & LIR_C_TASK_BODY) && (c->view.parameter_count || c_step_implicit_result_arg(c, c->function.id)))
            c_format(c, "static XrtTaskStep xrl_restore%" PRIu32 "(void *frame, XrtTaskResult result) {\n"
                "    return xrl_f%" PRIu32 "(frame, result, NULL%s);\n}\n", c->function.id, c->function.id,
                c->view.parameter_count && c->view.parameter_types[c->view.parameter_count - 1] == XR_LIR_STATE &&
                (c->view.parameter_count > 1 || c_step_implicit_result_arg(c, c->function.id)) ? ", NULL" : "");
    }
    c_callable_entries(c);
    c_source_map(c);
    for (uint32_t n = 0; n < c->closure_count && c->status == XR_LIR_C_OK; ++n) {
        c->function = (XrLirFunction) {c->request->module, c->closure[n]};
        xr_lir_function_view(c->request->module, c->function, &c->view);
        if (!c_request_poll(c))
            return;
        if (c->view.kind == XR_LIR_FUNCTION_EXTERNAL)
            continue;
        c_prepare_divisors(c);
        c_values_function(c);
        c_callable_events_prepare(c);
        c_cell_events_prepare(c);
        xr_lir_loop_reads_free(&c->loop_reads);
        if (xr_lir_loop_reads(c->request->module, c->function, &c->loop_reads) != XR_LIR_OK) {
            c_error(c, XR_LIR_C_OUT_OF_MEMORY, "cannot analyse loop-invariant Map reads");
            return;
        }
        xr_lir_held_facts_free(&c->held_facts);
        if (xr_lir_held_facts(c->request->module, c->function, &c->held_facts) != XR_LIR_OK) {
            c_error(c, XR_LIR_C_OUT_OF_MEMORY, "cannot analyse held Array operations");
            return;
        }
        if (c_typed_pair_step(c,c->function.id)) {
            c_format(c,"static XrtTaskStep xrl_start_pair%u(void *context) { return ",c->function.id);
            c_fresh_step_call(c,c->function.id);
            c_format(c,", (const XrlStepArgs%u *)context); }\n",c->function.id);
        }
        c_task_frame(c);
        if (c->status != XR_LIR_C_OK || !c_deferred_literals(c) || (!c->task_live && !c_scalar_forms(c)) ||
            !c_owner_locals(c)) return;
        c_signature(c, true);
        for (uint32_t p = 0; p < c->view.parameter_count && c_request_poll(c); ++p) {
            XrLirType type = c->view.parameter_types[p];
            if (c_indirect_parameter(c, type))
                c_format(c, "    %s p%" PRIu32 " = *arg%" PRIu32 ";\n", c_type(c, type), p, p);
        }
        c->pending_return = false;
        c->frame_ready = false;
        c->leave_edge = 0;
        c->cold_length = 0;
        c->cold_count = 0;
        c_declarations(c);
        c_task_dispatch(c);
        if (c->seen[c->function.id - 1] & LIR_C_EAGER_RESULT_FRAME) {
            /* As in the register VM, establish the caller's result frame
             * before executing any of its cleanup registrations. */
            c->block = c->view.entry;
            c->instruction = 1;
            c_values_ensure(c, 0);
        }
        c_format(c, "    goto bb%" PRIu32 ";\n", c->view.entry);
        uint32_t *layout = c_block_layout(c);
        if (!layout) return;
        void *offsets = NULL;
        if (!c_resource(c, xr_compile_resources_calloc(c->request->resources, (size_t)c->view.block_count + 1,
                sizeof(size_t), &offsets))) {
            xr_compile_resources_free(layout); xr_compile_resources_free(offsets);
            return;
        }
        size_t *starts = offsets;
        /* A landing records where each of its instructions starts, ending
         * at the next block's start. */
        uint32_t mark_count = 0;
        for (uint32_t b = 0; b < c->view.block_count; ++b) {
            XrLirBlock block;
            XrLirBlockView view;
            xr_lir_block_at(c->request->module, c->function, b, &block);
            xr_lir_block_view(c->request->module, block, &view);
            if (c_ladder_block(c, block, &view)) {
                if (view.instruction_count >= UINT32_MAX - mark_count) {
                    xr_compile_resources_free(layout); xr_compile_resources_free(offsets);
                    c_error(c, XR_LIR_C_OVERFLOW, "too many release ladder marks");
                    return;
                }
                mark_count += view.instruction_count + 1;
            }
        }
        void *mark_storage = NULL, *landing_storage = NULL;
        if (!c_resource(c, xr_compile_resources_calloc(c->request->resources, (size_t)mark_count + 1,
                sizeof(size_t), &mark_storage)) ||
            !c_resource(c, xr_compile_resources_calloc(c->request->resources, c->view.block_count,
                sizeof(uint32_t), &landing_storage))) {
            xr_compile_resources_free(layout); xr_compile_resources_free(offsets);
            xr_compile_resources_free(mark_storage); xr_compile_resources_free(landing_storage);
            return;
        }
        size_t *marks = mark_storage;
        uint32_t *landing_mark = landing_storage, marked = 0;
        /* The layout stack and predecessor IDs remain available until
         * reordering. Read facts only from already emitted blocks. */
        uint32_t *frame_at_exit = layout + c->view.block_count;
        const uint32_t *predecessor = frame_at_exit + 2 * (size_t)c->view.block_count;
        for (uint32_t b = 0; b < c->view.block_count && c->status == XR_LIR_C_OK; ++b) {
            XrLirBlock block;
            XrLirBlockView view;
            xr_lir_block_at(c->request->module, c->function, b, &block);
            xr_lir_block_view(c->request->module, block, &view);
            c->block = block.id;
            if (!c_request_poll(c)) {
                xr_compile_resources_free(layout); xr_compile_resources_free(starts);
                xr_compile_resources_free(marks); xr_compile_resources_free(landing_mark);
                return;
            }
            starts[b] = c->length;
            uint32_t pred = predecessor[b];
            c->frame_ready = pred && pred <= b && frame_at_exit[pred - 1];
            c->array_frame_block = 0;
            c_format(c, "bb%" PRIu32 ": ;\n", block.id);
            bool ladder = c_ladder_block(c, block, &view);
            c->release_ladder = ladder;
            c->string_clear_until = 0;
            landing_mark[b] = ladder ? marked : UINT32_MAX;
            for (uint32_t i = 0; i < view.instruction_count && c->status == XR_LIR_C_OK; ++i) {
                XrLirInstructionView v;
                xr_lir_instruction_view(c->request->module, block, i, &v);
                c->instruction = i + 1;
                c->source = v.source;
                if (ladder) marks[marked++] = c->length;
                c_instruction(c, &v);
            }
            if (ladder) marks[marked++] = c->length;
            frame_at_exit[b] = c->frame_ready;
        }
        starts[c->view.block_count] = c->length;
        if (c->status == XR_LIR_C_OK) c_block_reorder(c, layout, starts, marks, landing_mark, mark_count);
        xr_compile_resources_free(layout); xr_compile_resources_free(starts);
        xr_compile_resources_free(marks); xr_compile_resources_free(landing_mark);
        /* Every block ends in a jump, return or nonreturning call, so only
         * the jumps into the out-of-line paths reach them. */
        if (c->cold_length) c_bytes(c, c->cold, c->cold_length);
        if (c->pending_return) {
            c_text(c, "xrl_pending: ;\n");
            /* Each consumed C parameter owns its reference until take
             * clears it. The landing formal already belongs to the caller. */
            for (uint32_t k = 0; k < c->view.consumed_parameter_count && c_request_poll(c); ++k) {
                uint32_t p = c->view.consumed_parameters[k];
                if (!c_landing_formal(c, p))
                    c_format(c, "    if (p%" PRIu32 ") xrt_managed_home_clear(&p%" PRIu32 ");\n", p, p);
            }
            if (c->seen[c->function.id - 1] & LIR_C_LOCAL_OWNER_SLOTS) c_local_owners(c, true);
            c_values_leave(c, 0);
            c_pending_return(c);
        }
        c_text(c, "}\n\n");
        if (c_values_status(c, c->function.id) && !(c->seen[c->function.id - 1] & LIR_C_OWNER_RETURN))
            c_values_status_entry(c);
        else if (c_exec_form(c, c->function.id)) c_status_entry(c);
        xr_compile_resources_free(c->task_live); c->task_live = NULL;
        xr_compile_resources_free(c->task_spills); c->task_spills = NULL;
        xr_lir_loop_reads_free(&c->loop_reads);
        xr_lir_held_facts_free(&c->held_facts);
        xr_compile_resources_free(c->deferred_literals); c->deferred_literals = NULL;
        xr_compile_resources_free(c->held_slots); c->held_slots = NULL;
        xr_compile_resources_free(c->aliases); c->aliases = NULL;
        xr_compile_resources_free(c->fused); c->fused = NULL;
        xr_compile_resources_free(c->owner_local); c->owner_local = NULL;
    }
    if (c->status == XR_LIR_C_OK) {
        if (c->test_action_count) c_test_session_roots(c);
        else if (c->json_host_result) c_values_json_host_result(c);
        else if (c->runtime) c_standalone_root(c, root_result);
    }
    c_value_helpers_splice(c);
    c_value_image_prune(c);
    XR_DCHECK(c->status != XR_LIR_C_OK || c->location_cursor == c->location_count,
              "ordinary output calls consume their own static location IDs");
}
XR_FUNC void xr_lir_c_output_free(XrLirCOutput *output) {
    if (!output)
        return;
    xr_compile_resources_free(output->bytes);
    *output = (XrLirCOutput) {0};
}
static void c_verify_text(LirC *c) {
    if (!c_request_poll(c)) return;
    XiCgenVerifyStatus verified = xr_compile_cgen_verify_output_or_ice(c->request->resources,
        c->text, c->length, c->request->translation_unit);
    if (verified == XI_CGEN_VERIFY_PASSED) return;
    XrLirCStatus mapped;
    switch (verified) {
        case XI_CGEN_VERIFY_OUT_OF_MEMORY: mapped = XR_LIR_C_OUT_OF_MEMORY; break;
        case XI_CGEN_VERIFY_MEMORY_LIMIT: mapped = XR_LIR_C_MEMORY_LIMIT; break;
        case XI_CGEN_VERIFY_OVERFLOW: mapped = XR_LIR_C_OVERFLOW; break;
        case XI_CGEN_VERIFY_BUDGET: mapped = XR_LIR_C_BUDGET; break;
        case XI_CGEN_VERIFY_CANCELLED: mapped = XR_LIR_C_CANCELLED; break;
        case XI_CGEN_VERIFY_DEADLINE: mapped = XR_LIR_C_DEADLINE; break;
        case XI_CGEN_VERIFY_CLOCK_FAILURE: mapped = XR_LIR_C_CLOCK_FAILURE; break;
        default: mapped = XR_LIR_C_BAD_ARGUMENT; break;
    }
    c_error(c, mapped, "C output verifier could not complete");
}
#include "xlir_c_value_types.inc.c"
#include "xlir_c_value_drop.inc.c"
#include "xlir_c_cell.inc.c"
#include "xlir_c_value_transfers.inc.c"
#include "xlir_c_binding_forwarding.inc.c"
#include "xlir_c_values.inc.c"
#include "xlir_c_sum.inc.c"
static bool c_input_slice_result(const XrLirModule *module, XrLirType type) {
    XrLirTypeView shape = {0};
    return type == XR_LIR_SLICE_I64 || (type >= XR_LIR_TYPE_COUNT &&
        xr_lir_type_view(module, type, &shape) == XR_LIR_OK && shape.kind == XR_LIR_TYPE_SLICE);
}
static bool c_export_symbol_valid(const char *symbol) {
    static const char prefix[] = "xray_stdlib_";
    if (strncmp(symbol, prefix, sizeof(prefix) - 1)) return false;
    const char *suffix = symbol + sizeof(prefix) - 1;
    if (!*suffix) return false;
    for (const char *p = suffix; *p; ++p)
        if (!((*p >= 'a' && *p <= 'z') || (*p >= 'A' && *p <= 'Z') ||
                (*p >= '0' && *p <= '9') || *p == '_'))
            return false;
    return true;
}
typedef enum LirCRootKind { LIR_C_ENTRY, LIR_C_STANDALONE, LIR_C_HOSTED, LIR_C_JSON_HOST_RESULT } LirCRootKind;

static XrLirCStatus c_emit_output(const XrLirCRequest *request, XrLirCOutput *output,
    XrLirCDiagnostic *diagnostic, LirCRootKind root_kind, const XrLirFunction *actions, uint32_t action_count,
    const char *export_symbol, const XrLirFunction *json_host_reader, XrLirTestDeadlines deadlines) {
    if (diagnostic)
        *diagnostic = (XrLirCDiagnostic) {0};
    LirC c = {.request = request, .diagnostic = diagnostic, .test_actions = actions,
        .test_action_count = action_count, .test_deadlines = deadlines, .export_symbol = export_symbol,
        .json_host_reader = json_host_reader,
        .runtime = root_kind == LIR_C_HOSTED || root_kind == LIR_C_JSON_HOST_RESULT,
        .json_host_result = root_kind == LIR_C_JSON_HOST_RESULT};
    if (export_symbol && !c_export_symbol_valid(export_symbol)) {
        c_error(&c, XR_LIR_C_BAD_ARGUMENT, "scalar export requires a valid standard library C symbol");
        return c.status;
    }
    XrLirFunctionView entry;
    if (!request || !output || output->bytes || output->length || output->entry_result ||
        output->entry_shape.kind || output->entry_shape.element || output->entry_shape.count ||
        output->entry_layout.size || output->entry_layout.alignment ||
        output->entry_layout.scalar_count || output->entry_layout.managed ||
        !request->resources || !request->translation_unit || !request->module ||
        request->entry.module != request->module ||
        xr_lir_function_view(request->module, request->entry, &entry) != XR_LIR_OK ||
        entry.kind != XR_LIR_FUNCTION_DEFINITION || entry.error || entry.cleanup_owner ||
        request->module->functions[request->entry.id - 1].task_parameter_errors ||
        request->module->functions[request->entry.id - 1].test_error_boundary ||
        request->module->functions[request->entry.id - 1].test_deadline_guarded ||
        c_input_slice_result(request->module, entry.result) ||
        (!export_symbol && entry.parameter_count &&
            (entry.parameter_count != 1 || entry.parameter_types[0] != XR_LIR_STATE))) {
        c_error(&c, XR_LIR_C_BAD_ARGUMENT, export_symbol ?
            "C emission requires empty output and a scalar definition" :
            "C emission requires empty output and a no-argument root");
        return c.status;
    }
    if (action_count) {
        if (entry.result != XR_LIR_UNIT || action_count > xr_lir_function_count(request->module)) {
            c_error(&c, XR_LIR_C_BAD_ARGUMENT, "invalid test session initializer or roles");
            return c.status;
        }
        for (uint32_t i = 0; i < action_count; ++i) {
            XrLirFunctionView action;
            if (actions[i].id == request->entry.id ||
                xr_lir_function_view(request->module, actions[i], &action) != XR_LIR_OK ||
                action.kind != XR_LIR_FUNCTION_DEFINITION || action.cleanup_owner ||
                action.initializer_module || action.error || action.result != XR_LIR_UNIT ||
                (action.parameter_count &&
                    (action.parameter_count != 1 || action.parameter_types[0] != XR_LIR_STATE))) {
                c_error(&c, XR_LIR_C_BAD_ARGUMENT, "invalid test session action");
                return c.status;
            }
        }
        c.runtime = true;
    }
    if (!export_symbol && entry.parameter_count) {
        XrLirFunction state_entry = {0};
        if (xr_lir_state_entry(request->module, &state_entry) != XR_LIR_OK ||
            state_entry.id != request->entry.id ||
            xr_lir_state_layout_view(request->module, &c.state_layout) != XR_LIR_OK) {
            c_error(&c, XR_LIR_C_INVALID_LIR, "C entry lost its module state layout");
            return c.status;
        }
        c.state = c.runtime = true;
    }
    if (!c_request_poll(&c))
        return c.status;
    if (c.json_host_result) {
        const XrLirRecordField *fields = NULL;
        const XrLirSumVariant *variants = NULL;
        uint32_t field_count = 0, variant_count = 0;
        if (entry.parameter_count || !xr_lir_json_scalar_type(request->module, entry.result) ||
            !xr_lir_sum_variants(request->module, entry.result, &fields, &field_count, &variants, &variant_count) ||
            variant_count != XR_XIR_JSON_ARM_COUNT) {
            c_error(&c, XR_LIR_C_UNSUPPORTED, "private host result requires an exact no-argument JSON root");
            return c.status;
        }
        XrLirFunctionView reader;
        XrLirClosureTarget closure;
        if (xr_lir_function_view(request->module, *json_host_reader, &reader) != XR_LIR_OK ||
            reader.kind != XR_LIR_FUNCTION_DEFINITION || reader.initializer_module || reader.cleanup_owner ||
            reader.error || reader.parameter_count != 1 || reader.parameter_types[0] != entry.result ||
            reader.result != XR_LIR_I64 || xr_lir_function_consumes(&reader, 0) ||
            xr_lir_closure_target_view(request->module, *json_host_reader, &closure) != XR_LIR_OK ||
            closure.callable || closure.capture_count || closure.state_capture ||
            request->module->functions[json_host_reader->id - 1].test_error_boundary) {
            c_error(&c, XR_LIR_C_UNSUPPORTED, "private host reader requires one read-only JSON formal and an i64 result");
            return c.status;
        }
    }
    XrLirArrayShape array_result = {0};
    if (entry.result == XR_LIR_ARRAY &&
        xr_lir_array_result_view(request->module, request->entry, &array_result) == XR_LIR_OK &&
        xr_lir_inline_array_ordinal(request->module, array_result.element)) {
        c_error(&c, XR_LIR_C_UNSUPPORTED, "inline value results require an internal typed caller");
        return c.status;
    }
    if (!c.json_host_result && xr_lir_boxed_type(request->module, entry.result)) {
        c_error(&c, XR_LIR_C_UNSUPPORTED, "standalone boxed results require an external outcome owner");
        return c.status;
    }
    XrLirCallableType callable_result;
    if (xr_lir_callable_type_view(request->module, entry.result, &callable_result) == XR_LIR_OK) {
        c_error(&c, XR_LIR_C_UNSUPPORTED, "standalone callable results require an external outcome owner");
        return c.status;
    }
    bool verify = deadlines.count != 0;
#if defined(XR_XIR_PARANOID) && XR_XIR_PARANOID
    verify = true;
#endif
    if (verify) {
        XrLirDiagnostic invalid;
        XrLirStatus status = xr_lir_verify(request->module, &invalid);
        if (status != XR_LIR_OK) {
            c.function.id = invalid.function;
            c.block = invalid.block;
            c.instruction = invalid.instruction;
            c.source = invalid.source;
            c_error(&c, status == XR_LIR_OUT_OF_MEMORY ? XR_LIR_C_OUT_OF_MEMORY : XR_LIR_C_INVALID_LIR,
                    invalid.message);
            return c.status;
        }
    }
    for (uint32_t i = 0; i < deadlines.count; ++i)
        if (!xr_lir_test_deadline_root_guarded(request->module, deadlines.items[i].function)) {
            c_error(&c, XR_LIR_C_UNSUPPORTED, "deadline requires a guarded test-only root");
            return c.status;
        }
    if (!c_request_poll(&c))
        return c.status;
    c_prepare_types(&c);
    uint32_t literal_count = xr_lir_literal_count(request->module);
    if (literal_count && c.status == XR_LIR_C_OK) {
        void *used = NULL;
        if (c_resource(&c, xr_compile_resources_calloc(request->resources, literal_count, 1, &used)))
            c.used_literals = used;
        void *locals = NULL;
        if (c.status == XR_LIR_C_OK &&
            c_resource(&c, xr_compile_resources_calloc(request->resources, literal_count, sizeof(uint32_t), &locals)))
            c.literal_locals = locals;
    }
    if (c.status == XR_LIR_C_OK)
        c_admit(&c);
    if (c.status == XR_LIR_C_OK) c_task_calls(&c);
    if (c.status == XR_LIR_C_OK && c_task_step(&c, request->entry.id))
        c_error(&c, XR_LIR_C_UNSUPPORTED, "C entry requires a synchronous root driver for the selected task step");
    if (c.status == XR_LIR_C_OK && action_count && c.host_text_result)
        c_error(&c, XR_LIR_C_UNSUPPORTED, "test session requires synchronous actions without host text receiving");
    if (c.status == XR_LIR_C_OK && c.json_host_result && (c.tasks || c.host_text_result || c.host_directory))
        c_error(&c, XR_LIR_C_UNSUPPORTED, "private host JSON result requires a synchronous closed root");
    if (c.status == XR_LIR_C_OK)
        c_values_prepare(&c);
    if (export_symbol && (c.runtime || c.runtime_header || c.state || c.callables ||
            c.value_image || c.value_types))
        c_error(&c, XR_LIR_C_UNSUPPORTED, "scalar export requires a runtime-free call closure");
    if (c.status == XR_LIR_C_OK && root_kind == LIR_C_HOSTED)
        c_text(&c, "#include <stdlib.h>\n");
    if (c.status == XR_LIR_C_OK)
        c_emit(&c, entry.result);
    if (c.status == XR_LIR_C_OK && root_kind == LIR_C_HOSTED)
        c_hosted_entry(&c, entry.result);
    if (c.status == XR_LIR_C_OK && root_kind == LIR_C_STANDALONE) {
        /* A program built by `xray build` owns no resource profile, so it
         * refuses the product options instead of silently running without
         * them. Exit codes follow the CLI model: 3 unavailable, 2 usage. The
         * command paths answer the same option with 1 because there the
         * requested execution failed, while a program built without the
         * feature can only report it as unavailable. */
        c_text(&c, "\nstatic int xrl_reject_options(int argc, char **argv) {\n"
            "    for (int i = 1; i < argc; ++i) {\n"
            "        if (strcmp(argv[i], \"--\") == 0) break;\n"
            "        if (strncmp(argv[i], \"--\", 2) != 0) continue;\n"
            "        if (strncmp(argv[i], \"--sandbox\", 9) == 0\n"
            "                && (argv[i][9] == '\\0' || argv[i][9] == '=')) {\n"
            "            fputs(\"error: --sandbox is not available in a generated program\\n\",\n"
            "                stderr);\n"
            "            fprintf(stderr, \"Usage: %s\\n\", argv[0]);\n"
            "            return 3;\n"
            "        }\n"
            "        fprintf(stderr, \"error: unknown option %s\\n\", argv[i]);\n"
            "        fprintf(stderr, \"Usage: %s\\n\", argv[0]);\n"
            "        return 2;\n"
            "    }\n"
            "    return 0;\n"
            "}\n");
        if (c_managed_leaf(entry.result))
            c_text(&c, "int main(int argc, char **argv) {\n"
                "    int rejected = xrl_reject_options(argc, argv);\n"
                "    if (rejected) return rejected;\n"
                "    XrtManagedHeader *result = xray_lir_entry();\n"
                "    xrt_managed_drop(result);\n    return 0;\n}\n");
        else
            c_text(&c, "int main(int argc, char **argv) {\n"
                "    int rejected = xrl_reject_options(argc, argv);\n"
                "    if (rejected) return rejected;\n"
                "    (void)xray_lir_entry();\n    return 0;\n}\n");
    }
    c_verify_text(&c);

    if (c_request_poll(&c)) {
        XrLirTypeView shape = {0};
        XrLirTypeLayout layout = {0};
        XR_CHECK(xr_lir_type_view(request->module, entry.result, &shape) == XR_LIR_OK,
            "admitted C result has a complete value identity");
        if (c.json_host_result) {
            layout = c.constructed_types[entry.result - XR_LIR_TYPE_COUNT].layout;
            XR_CHECK(layout.size && layout.managed, "a host JSON result uses its receiving plan");
        } else if (xr_lir_inline_aggregate_type(request->module, entry.result)) {
            layout = c.constructed_types[entry.result - XR_LIR_TYPE_COUNT].layout;
            XR_CHECK(layout.size && !layout.managed, "plain inline result uses its receiving plan");
        } else XR_CHECK(xr_lir_type_layout(request->module, entry.result, &layout) == XR_LIR_OK,
            "admitted C result has a complete value layout");
        *output = (XrLirCOutput) {.bytes = c.text, .length = c.length, .entry_result = entry.result,
            .entry_shape = shape, .entry_layout = layout};
        c.text = NULL;
    }
    xr_compile_resources_free(c.text);
    xr_compile_resources_free(c.task_live);
    xr_compile_resources_free(c.task_spills);
    xr_compile_resources_free(c.closure);
    xr_compile_resources_free(c.seen);
    xr_compile_resources_free(c.fixed_divisors);
    xr_compile_resources_free(c.used_literals);
    xr_compile_resources_free(c.literal_locals);
    xr_compile_resources_free(c.used_map_literals);
    xr_compile_resources_free(c.callable_used);
    xr_compile_resources_free(c.constructed_types);
    xr_compile_resources_free(c.callable_events);
    xr_compile_resources_free(c.cell_events);
    xr_lir_loop_reads_free(&c.loop_reads);
    xr_lir_held_facts_free(&c.held_facts);
    xr_compile_resources_free(c.deferred_literals);
    xr_compile_resources_free(c.held_slots);
    xr_compile_resources_free(c.cold);
    xr_compile_resources_free(c.aliases);
    xr_compile_resources_free(c.fused);
    xr_compile_resources_free(c.owner_local);
    c_values_destroy(&c);
    return c.status;
}

XR_FUNC XrLirCStatus xr_lir_emit_c(const XrLirCRequest *request, XrLirCOutput *output,
    XrLirCDiagnostic *diagnostic) {
    return c_emit_output(request, output, diagnostic, LIR_C_ENTRY, NULL, 0, NULL, NULL, (XrLirTestDeadlines){0});
}

XR_FUNC XrLirCStatus xr_lir_emit_c_standalone(const XrLirCRequest *request, XrLirCOutput *output,
    XrLirCDiagnostic *diagnostic) {
    return c_emit_output(request, output, diagnostic, LIR_C_STANDALONE, NULL, 0, NULL, NULL, (XrLirTestDeadlines){0});
}

XR_FUNC XrLirCStatus xr_lir_emit_c_hosted(const XrLirCRequest *request, XrLirCOutput *output,
    XrLirCDiagnostic *diagnostic) {
    return c_emit_output(request, output, diagnostic, LIR_C_HOSTED, NULL, 0, NULL, NULL, (XrLirTestDeadlines){0});
}

XR_FUNC XrLirCStatus xr_lir_emit_c_json_host(const XrLirCRequest *request, XrLirFunction reader,
    XrLirCOutput *output, XrLirCDiagnostic *diagnostic) {
    return c_emit_output(request, output, diagnostic, LIR_C_JSON_HOST_RESULT, NULL, 0, NULL, &reader, (XrLirTestDeadlines){0});
}

XR_FUNC XrLirCStatus xr_lir_emit_c_test_session(const XrLirCRequest *request,
    const XrLirFunction *actions, uint32_t count, XrLirCOutput *output, XrLirCDiagnostic *diagnostic) {
    if (!actions || !count) {
        LirC c = {.request=request,.diagnostic=diagnostic};
        if (diagnostic) *diagnostic = (XrLirCDiagnostic){0};
        c_error(&c, XR_LIR_C_BAD_ARGUMENT, "test session requires an action");
        return c.status;
    }
    return c_emit_output(request, output, diagnostic, LIR_C_ENTRY, actions, count, NULL, NULL, (XrLirTestDeadlines){0});
}

XR_FUNC XrLirCStatus xr_lir_emit_c_test_session_with_deadline(const XrLirCRequest *request, const XrLirTestPlan *plan,
    uint32_t role, const XrLirFunction *actions, uint32_t count, uint32_t milliseconds,
    XrLirCOutput *output, XrLirCDiagnostic *diagnostic) {
    XrLirTestDeadline deadline;
    const char *error = xr_lir_test_plan_select_deadline(plan, role, actions, count, milliseconds, &deadline);
    XrLirFunction initializer = xr_lir_test_plan_initializer(plan);
    if (!error && (!request || request->module != initializer.module || request->entry.module != initializer.module ||
        request->entry.id != initializer.id)) error = "deadline requires the selected test plan initializer";
    if (error) {
        LirC c = {.request=request,.diagnostic=diagnostic};
        if (diagnostic) *diagnostic = (XrLirCDiagnostic){0};
        c_error(&c, XR_LIR_C_BAD_ARGUMENT, error);
        return c.status;
    }
    return c_emit_output(request, output, diagnostic, LIR_C_ENTRY, actions, count, NULL, NULL, (XrLirTestDeadlines){&deadline, 1});
}

XR_FUNC XrLirCStatus xr_lir_emit_c_test_session_plan(const XrLirCRequest *request, const XrLirTestPlan *plan,
    const XrLirFunction *actions, uint32_t count, XrLirCOutput *output, XrLirCDiagnostic *diagnostic) {
    if (diagnostic) *diagnostic = (XrLirCDiagnostic){0};
    LirC c = {.request=request, .diagnostic=diagnostic};
    XrLirFunction initializer = xr_lir_test_plan_initializer(plan);
    uint32_t timed = xr_lir_test_plan_deadline_count(plan);
    if (!request || !request->resources || !plan || !actions || !count || timed > count ||
        request->module != initializer.module || request->entry.module != initializer.module ||
        request->entry.id != initializer.id) {
        c_error(&c, XR_LIR_C_BAD_ARGUMENT, "invalid selected test role plan");
        return c.status;
    }
    if (!timed) return xr_lir_emit_c_test_session(request, actions, count, output, diagnostic);
    void *memory = NULL;
    if (!c_resource(&c, xr_compile_resources_calloc(request->resources, timed, sizeof(XrLirTestDeadline), &memory)))
        return c.status;
    XrLirTestDeadline *items = memory;
    const char *error = xr_lir_test_plan_select_deadlines(plan, actions, count, items, timed);
    if (error) c_error(&c, XR_LIR_C_BAD_ARGUMENT, error);
    else c.status = c_emit_output(request, output, diagnostic, LIR_C_ENTRY, actions, count, NULL, NULL,
        (XrLirTestDeadlines){items, timed});
    xr_compile_resources_free(items);
    return c.status;
}

XR_FUNC XrLirCStatus xr_lir_emit_c_scalar_export(const XrLirCRequest *request,
    const char *symbol, XrLirCOutput *output, XrLirCDiagnostic *diagnostic) {
    return c_emit_output(request, output, diagnostic, LIR_C_ENTRY, NULL, 0, symbol ? symbol : "", NULL, (XrLirTestDeadlines){0});
}
