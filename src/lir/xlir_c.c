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
#include "xlir_scope_error.h"
#include "xlir_cfg.h"
#include "xlir_builtin_admission.h"
#include "xlir_state.h"
#include "xlir_state_projection.h"
#include "xlir_pod.h"
#include "shared/xnative_declaration.h"
#include "shared/xerror_codes.h"
#include "shared/xr_integer_conversion_core.h"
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

typedef struct LirCConstructedType {
    XrLirTypeView shape;
    XrLirTypeLayout layout;
    bool step_callable, batch_callable;
    uint32_t pod_index;
    char name[32];
} LirCConstructedType;

enum { LIR_C_FUNCTION_VISITED = 1u, LIR_C_FUNCTION_STRING_BINDING = 2u, LIR_C_TASK_WORKER = 4u,
    LIR_C_TASK_BODY = 8u, LIR_C_TASK_FORWARD = 16u, LIR_C_STEP_WORKER = 32u, LIR_C_TASK_CALLER = 64u, LIR_C_CHANNEL_WAIT = 128u,
    LIR_C_CALLED_FROM_ROOT = 256u, LIR_C_NONROOT_USE = 512u, LIR_C_REPORT_NAME = 1024u, LIR_C_CALLED_BY_NAME = 2048u,
    LIR_C_COMPACT_STEP = 4096u, LIR_C_COMPACT_READY_LEAF = 8192u, LIR_C_SCANNED = 16384u,
    LIR_C_CHECK_STEP_USES = 32768u, LIR_C_TASK_SPLIT = 65536u,
    LIR_C_LOCAL_OWNER_SLOTS = 16777216u, LIR_C_LANDING_REQUIRED = 33554432u,
    LIR_C_OWNER_RETURN = 67108864u };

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
    uint32_t task_pc;
    struct LirCTaskLive {
        uint32_t birth, last;
        uint8_t cell_use;
        bool spilled, parked_aggregate;
    } *task_live;
    uint8_t *task_spills;
    size_t task_row_bytes;
    /* Leaf waits of this task body detach its managed frame instead of
     * leaving it, so every owner stays in place across the suspension. */
    bool task_parks_frame, task_parks_aggregates, overflow_checks;
    bool track_live_values;
    bool tasks, channels, atomics, task_timeouts, iterators;
    bool literal_set; /* some String literal is kept through the execution's literal table */
    /* Some error reporter names a value image type in its metadata, so the
     * module emits its value image. */
    bool error_metadata;
    uint32_t *literal_locals; /* literal ordinal - 1 -> function whose local for it is declared */
    LirCConstructedType *constructed_types;
    bool step_callables, compact_steps, task_splits, direct_step_results, step_staged_results;
    bool unit_step_callers, direct_step_calls, step_successor;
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
    bool state, arrays, views, displays, format_displays, json_displays, maps, i64_refs;
    bool string_values, inline_values, callables, cells, binding_forwarding;
    /* The failure status a drive or a step call jumped to on a failure,
     * whose FAIL_BR places the label; 0 when none is pending. */
    uint32_t driven_failure;
    /* The failure status that a ready scalar call jumps past, whose FAIL_BR
     * places the label; 0 when none is pending. */
    uint32_t ready_success;
    /* The failure status of the step call being emitted, whose leaves take
     * its failure edge; 0 elsewhere. */
    uint32_t leave_edge;
    bool pending_return;
    bool json_host_result;
    bool padded_class_rows; /* some class keeps its field row beyond the end of the header */
    bool program_arguments; /* main records its arguments for the host functions it calls */
    XrLirStateLayout state_layout;
    XrtBillingOwner *value_billing;
    XrLirValueLayouts *value_layouts;
    XrLirOwnershipPlan *ownership;
    XrLirValueHomes **value_homes;
    XrLirValueImage *value_image;
    XrLirStateProjection *state_projection;
    const XrLirValueHomes *homes;
    struct LirCValueTypes *value_types;
    _Atomic(XrCompileResourceStatus) value_allocation_failure;
    size_t home_edge_block_start;
    /* The next home edge record a selected edge is looked up from. */
    size_t home_edge_cursor;
    size_t string_event_cursor, set_event_cursor;
    size_t array_copy_event_cursor, map_copy_event_cursor;
    size_t view_call_cursor, view_event_cursor, landing_call_cursor;
    /* Only a complete, unconditional Array NEW establishes this block fact. */
    uint32_t array_frame_block;
    bool frame_ready; /* all paths to this point have an active frame */
    uint32_t inline_frame_checks;
    size_t binding_forward_cursor;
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
static uint32_t c_step_owning_row(const LirC *, uint32_t value);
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
static void c_values_root(LirC *);
static void c_values_json_host_result(LirC *);
static void c_root_domain(LirC *, XrLirFunction);
static bool c_values_edge(LirC *, const XrLirEdgeView *, uint32_t, uint32_t, uint32_t);
static void c_values_ensure(LirC *, uint32_t);
static bool c_call_may_cancel(LirC *, const XrLirInstructionView *);
static void c_runtime_open(LirC *c);
static void c_runtime_close(LirC *c);
static void c_frame_owner(LirC *, size_t);
static void c_frame_owner_clear(LirC *, const char *, size_t);
static void c_cell_take(LirC *, const XrLirInstructionView *, uint32_t);
static void c_frame_home_store(LirC *, size_t);
static void c_frame_home_replace(LirC *, size_t);
static void c_nullable_home_open(LirC *);
static void c_nullable_home_close(LirC *, uint32_t);
static void c_values_leave(LirC *, uint32_t);
static void c_local_owners(LirC *, bool);
static void c_values_replace_arguments(LirC *, uint32_t);
static void c_edge(LirC *, const XrLirEdgeView *, uint32_t, uint32_t, uint32_t);
static uint32_t c_failure_status(const LirC *);
static bool c_channel_i64_answer(LirC *, const XrLirInstructionView *);
static void c_channel_sent(LirC *, const XrLirInstructionView *, XrLirType, const char *, const char *, bool);
static void c_word_open(LirC *, XrLirType);
static void c_word(LirC *, XrLirType, uint32_t);
static void c_from_word(LirC *, XrLirType, const char *);
static void c_leave_pending(LirC *c, const char *indent);
static void c_managed_leave(LirC *, const char *, uint32_t);
static const char *c_exec(LirC *);
static void c_values_literal_keeper(LirC *, const XrLirInstructionView *, uint32_t);
static void c_held_instruction(LirC *, const XrLirInstructionView *, uint32_t);
static void c_values_call_landing(LirC *, uint32_t, uint32_t);
static void c_values_replace_begin(LirC *, uint32_t, uint32_t);
static void c_values_replace_end(LirC *, uint32_t);
static void c_record_value_copy_begin(LirC *, const XrLirValueHome *);
static void c_record_value_copy_end(LirC *, const XrLirValueHome *, uint32_t);
static void c_record_publish(LirC *, uint32_t, uint32_t);
static void c_record_store(LirC *, XrLirType, uint32_t, uint32_t);
static bool c_values_owned_type(const LirC *, XrLirType);
static bool c_landed_result(const LirC *, XrLirType);
static const XrLirHomeWorkspace *c_view_call_check(LirC *, const XrLirInstructionView *);
static void c_cell_instruction(LirC *, const XrLirInstructionView *, uint32_t);
static void c_collection_binding_copy(LirC *, uint32_t, uint32_t, uint32_t);
static bool c_carried(LirC *, const XrLirInstructionView *);
static const XrtValuePlanSpec *c_sum_spec(LirC *, uint32_t);
static bool c_given(LirC *, const XrLirInstructionView *);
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
/* Make room for length more bytes and the terminator. */
static bool c_reserve(LirC *c, size_t length) {
    if (c->status != XR_LIR_C_OK)
        return false;
    if (length > SIZE_MAX - c->length - 1) {
        c_error(c, XR_LIR_C_OVERFLOW, "C text exceeds machine capacity");
        return false;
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
            return false;
        c->text = memory;
        c->capacity = grown;
    }
    XR_DCHECK(c->capacity >= required, "owned text contains the appended bytes and terminator");
    return true;
}
static void c_bytes(LirC *c, const char *bytes, size_t length) {
    if (!c_reserve(c, length))
        return;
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
    va_list arguments, again;
    va_start(arguments, format);
    va_copy(again, arguments);
    int length = vsnprintf(buffer, sizeof(buffer), format, arguments);
    va_end(arguments);
    XR_CHECK(length >= 0, "output formats have no failing conversion");
    if ((size_t) length < sizeof(buffer)) {
        c_bytes(c, buffer, (size_t) length);
    } else if (c_reserve(c, (size_t) length)) {
        (void) vsnprintf(c->text + c->length, (size_t) length + 1, format, again);
        c->length += (size_t) length;
    }
    va_end(again);
}
static bool c_managed_leaf(const LirC *c, XrLirType type) {
    return xr_lir_runtime_handle(c->request->module, type) || xr_lir_failure_snapshot(type) ||
        type == XR_LIR_STRING || type == XR_LIR_ARRAY ||
        xr_lir_hash_type(c->request->module, type);
}
static const char *c_builtin_type(XrLirType type) {
    if (xr_lir_channel_endpoint(NULL, type) || xr_lir_failure_snapshot(type) || xr_lir_atomic_handle(type)) return "XrtManagedHeader *";
    if (type == XR_LIR_TASK_GROUP) return "XrtTaskScope *";
    if (type == XR_LIR_I64_CELL) return "int64_t *";
    if (type == XR_LIR_I64_REF) return "XrlI64Ref";
    if (type == XR_LIR_RUNE) return "uint32_t";
    if (type == XR_LIR_ARRAY || type == XR_LIR_MAP_STRING_I64) return "XrtManagedHeader *";
    if (type == XR_LIR_STRING_CELL || type == XR_LIR_STRING_REF ||
        type == XR_LIR_ARRAY_CELL || type == XR_LIR_ARRAY_REF ||
        type == XR_LIR_MAP_STRING_I64_CELL || type == XR_LIR_MAP_STRING_I64_REF) return "XrtPlace";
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
/* Whether BLOCK, the handler of an INVOKE's error edge, opens by reading the
 * status that edge delivers. */
static bool c_status_handler(const LirC *c, uint32_t block) {
    return xr_lir_invoke_dispatch(&c->request->module->functions[c->function.id - 1], block);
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
static const XrLirHomeBinding *c_inline_binding(const LirC *, uint32_t);
static bool c_inline_cell(const LirC *, uint32_t);
static bool c_inline_cell_local(const LirC *, uint32_t);
static void c_inline_cell_name(LirC *, uint32_t);
static bool c_plain_value(const LirC *, uint32_t);
static bool c_part(const LirC *, uint32_t);
static void c_inline_cell_declarations(LirC *);
static void c_field_address(LirC *, const XrLirInstructionView *);
/* The read or take of the class field that still holds what VALUE stands for. */
static const XrLirInstructionView *c_field_take(const LirC *c, uint32_t value) {
    const uint32_t owner = c->homes ? c->homes->values[value].field_owner : 0;
    return owner ? xr_lir_internal_value_definition(&c->request->module->functions[c->function.id - 1], owner) : NULL;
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
    const XrLirInstructionView *field = c_field_take(c, id);
    if (field) {
        c_text(c, field->type == XR_LIR_I64 ? "((int64_t *)(void *)(" : "XRT_FIELD_PLACE(");
        c_field_address(c, field);
        c_text(c, field->type == XR_LIR_I64 ? "))" : ")");
        return;
    }
    for (uint32_t p = 0; p < c->view.parameter_count; ++p) {
        if (c->view.parameters[p] == id) {
            c_format(c, "p%" PRIu32, p);
            return;
        }
    }
    if (c_part(c, id)) c_format(c, "(*v%" PRIu32 ")", id);
    else if (c->homes && c->homes->values[id].literal_borrow) {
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
    } else if (c_inline_cell(c, id)) c_inline_cell_name(c, id);
    else if (c->homes && c->homes->bindings && c->homes->bindings[id].kind == XR_LIR_HOME_BINDING_LOCAL)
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
static bool c_argument_consumed(const LirC *c, const XrLirInstructionView *v, uint32_t a) {
    const XrLirModule *m = c->request->module;
    return xr_lir_internal_call_consumes(m, &m->functions[c->function.id - 1], v, a);
}
/* Each consumed argument leaves the caller's slot before the call, so the
 * callee's adopted owner is the only record of that reference. The scope of
 * those moved values stays open until the matching end. */
static bool c_consumed_arguments_begin(LirC *c, const XrLirInstructionView *v) {
    bool open = false;
    for (uint32_t a = 0; a < v->operand_count && c->status == XR_LIR_C_OK; ++a) {
        if (!c_argument_consumed(c, v, a)) continue;
        if (!open) c_text(c, "    {\n");
        open = true;
        if (a + 1 == c->landing_argument) continue;
        const XrLirValueHome *home = c->homes ? &c->homes->values[v->operands[a]] : NULL;
        if (!home || (!home->owner_count && !home->value_home) || home->parameter) {
            c_error(c, XR_LIR_C_INVALID_LIR, "consumed argument has no owner home");
            break;
        }
        if (c_managed_leaf(c, c_value_type(c, v->operands[a]))) {
            c_format(c, "    XrtManagedHeader *xrl_moved%" PRIu32 " = ", a);
            if (c->owner_local && c->owner_local[v->operands[a]]) {
                c_value(c, v->operands[a]); c_text(c, ";\n");
                continue;
            }
            c_text(c, "xrt_managed_home_take(");
            c_frame_owner(c, home->first_owner); c_text(c, ");\n");
        } else {
            /* The whole value leaves, and zero bytes are its empty home. */
            c_format(c, "    XrlValue_%" PRIu32 " xrl_moved%" PRIu32 " = ", home->type, a);
            c_value(c, v->operands[a]);
            c_text(c, ";\n    memset(&"); c_value(c, v->operands[a]);
            c_format(c, ", 0, sizeof(xrl_moved%" PRIu32 "));\n", a);
        }
    }
    return open;
}
static void c_passed_argument(LirC *c, const XrLirInstructionView *v, XrLirType formal, uint32_t a) {
    if (!c_argument_consumed(c, v, a)) c_call_argument(c, formal, v->operands[a]);
    else c_format(c, "%sxrl_moved%" PRIu32, c_indirect_parameter(c, formal) ? "&" : "", a);
}
static void c_consumed_arguments_end(LirC *c, bool open) {
    if (open) c_text(c, "    }\n");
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
    if (v->op == XR_LIR_CELL_NEW) return c_cell_type(c,v->type,NULL);
    return (v->op == XR_LIR_CELL_READ || v->op == XR_LIR_CELL_WRITE || v->op == XR_LIR_MAP_BORROW) &&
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
static void c_fresh_step_call(LirC *c, uint32_t callee);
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
    c_format(c, " { xrt_fatal_managed(%s, %s, ", c_exec(c), status);
    if (source) c_format(c, "UINT32_C(%" PRIu32 ")", source);
    else c_text(c, "0");
    c_text(c, ");\n");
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
static bool c_task_boundary(const LirC *c, const XrLirInstructionView *v);
/* The value type table is defined with the value helpers below. */
static const char *c_step_owner_kind(const LirC *, XrLirType);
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
    if (c_callable_type(c,type,NULL)) {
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
    c->maps |= xr_lir_hash_type(c->request->module, type) || type == XR_LIR_MAP_STRING_I64_CELL ||
        xr_lir_collection_ref(c->request->module, type);
    c->views |= c_slice_type(c, type);
    c->i64_refs |= type == XR_LIR_I64_REF;
    c->runtime |= c->string_values || c->state || c->arrays || c->views || c->maps || c->i64_refs;
    return c->status == XR_LIR_C_OK;
}
static bool c_runtime_call(LirC *c, const XrLirInstructionView *v) {
    if (v->op != XR_LIR_CALL)
        return false;
    XrLirFunction callee = {c->request->module, v->callee};
    XrLirFunctionView view;
    xr_lir_function_view(c->request->module, callee, &view);
    return view.kind == XR_LIR_FUNCTION_EXTERNAL &&
        view.extern_kind != XR_LIR_EXTERN_LIBRARY_F64_TERNARY;
}
static bool c_display_point(LirC *, const XrLirInstructionView *);
static bool c_string_binding_point(LirC *c, const XrLirInstructionView *v) {
    uint32_t role = xr_lir_string_role(c->request->module, v);
    if (role > XR_LIR_STRING_OP_APPEND_OWNED && role < XR_LIR_STRING_OP_END) return true;
    if (v->op == XR_LIR_CELL_NEW) return v->type == XR_LIR_STRING_CELL;
    if (v->op == XR_LIR_STRING_CELL_DROP) return true;
    return (xr_lir_cell_load(v->op) || v->op == XR_LIR_CELL_WRITE ||
        v->op == XR_LIR_STATE_READ || v->op == XR_LIR_STATE_WRITE) && v->operand_count &&
        xr_lir_string_binding(c->request->module,
            (XrLirValue){c->request->module, c->function.id, v->operands[0]});
}
static bool c_status_result_point(LirC *c, XrLirType type) {
    /* Status calls and returns reserve source IDs before value homes exist. */
    return c_values_owned_type(c, type) || xr_lir_internal_plain_type(c->request->module, type);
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
        v->op == XR_LIR_ARRAY_EQUAL || v->op == XR_LIR_STRING_EQUAL || v->op == XR_LIR_STRING_INDEX_OF || v->op == XR_LIR_STRING_TEST ||
        v->op == XR_LIR_STRING_ORDER ||
        v->op == XR_LIR_STRING_LAST_INDEX_OF ||
        v->op == XR_LIR_ASSERT_CONDITION) return true;
    return (v->op == XR_LIR_CELL_NEW && v->type == XR_LIR_STRING_CELL) ||
        (xr_lir_cell_load(v->op) && v->type == XR_LIR_STRING) ||
        (v->op == XR_LIR_CELL_WRITE && c_value_type(c, v->operands[0]) == XR_LIR_STRING_CELL);
}
static const char *c_execution_flags(const LirC *c) {
    return c->track_live_values ? "XRT_EXECUTION_TRACK_LIVE_VALUES" : "0";
}

static const char *c_task_runtime(const LirC *c) {
    return c->tasks || c->channels || c->atomics || c->test_deadlines.count ?
        "xrt_task_runtime()" : "NULL";
}

static void c_array_require(LirC *c, uint32_t source);
static void c_binding_require(LirC *c, uint32_t source);
/* A binding takes VALUE from its own slot. Storage can start empty, and then
 * both places say so. */
static void c_binding_source(LirC *c, uint32_t value) {
    const XrLirValueHome *home = &c->homes->values[value];
    c_format(c, "(XrtPlace){.frame=xrl_frame, .slot=%zu, .nulls=%s}", home->first_owner,
        home->vacant ? "XRT_PLACE_NULLABLE" : "XRT_PLACE_NONNULL");
}
/* The binding that a write fills. It admits an empty owner when VALUE may be
 * one, also in a place that a caller lent. */
static void c_binding_target(LirC *c, uint32_t binding, uint32_t value) {
    const XrLirHomeBinding *home = &c->homes->bindings[binding];
    if (!c->homes->values[value].vacant) c_value(c, binding);
    else if (home->kind == XR_LIR_HOME_BINDING_LOCAL)
        c_format(c, "(XrtPlace){.frame=xrl_frame, .slot=%zu, .nulls=XRT_PLACE_NULLABLE}", home->first_owner);
    else {
        c_text(c, "(XrtPlace){.frame="); c_value(c, binding);
        c_text(c, ".frame, .slot="); c_value(c, binding);
        c_text(c, ".slot, .external="); c_value(c, binding);
        c_text(c, ".external, .nulls=XRT_PLACE_NULLABLE}");
    }
}
#include "xlir_c_state.inc.c"
#include "xlir_c_array.inc.c"
static void c_integer(LirC *c, const XrLirInstructionView *v);
#include "xlir_c_array_held.inc.c"
#include "xlir_c_map.inc.c"
static void c_inline_ref_instruction(LirC *, const XrLirInstructionView *, uint32_t);
#include "xlir_c_record.inc.c"
static bool c_sum_point(const XrLirInstructionView *);
static bool c_sum_location_point(LirC *, const XrLirInstructionView *);
static void c_sum_instruction(LirC *, const XrLirInstructionView *, uint32_t);
static void c_part_admit(LirC *, const XrLirInstructionView *);
static void c_part_instruction(LirC *, const XrLirInstructionView *, uint32_t);
static bool c_owner_locals(LirC *);
static void c_owned_source(LirC *c, uint32_t source) {
    c_format(c, "UINT32_C(%" PRIu32 ")", source);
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
    return v->op == XR_LIR_FTOI ||
        v->op == XR_LIR_RUNE_FROM_I64 || v->op == XR_LIR_RUNE_IS ||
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
        case XR_LIR_FAIL_STATUS: case XR_LIR_FAIL_BR: case XR_LIR_FAIL_RETURN:
            return true;
        default:
            return false;
    }
}
static void c_path(LirC *, const XrLirSource *);
static const char *c_task_owner_kind(XrLirType type) {
    if (type == XR_LIR_ARRAY) return "XRT_TASK_ARRAY";
    return type == XR_LIR_STRING ? "XRT_TASK_STRING" : NULL;
}
static const char *c_step_owner_kind(const LirC *c, XrLirType type) {
    if (xr_lir_class_storage(c->request->module, type) == XR_NATIVE_DECLARATION_NET_CONN_STORAGE)
        return "XRT_TASK_NET_SOCKET";
    if (xr_lir_nullable_array_element(c->request->module, type) == XR_LIR_U8)
        return "XRT_TASK_NULLABLE_ARRAY_U8";
    return c_task_owner_kind(type);
}

/* A result is installed only after the receive (and any consuming await)
 * has succeeded. */
static void c_task_nullable_receive(LirC *c, const char *result, bool borrowed, uint32_t site) {
    c_nullable_home_open(c);
    c_format(c, "xrt_native_task_receive_nullable_bytes(%s, %s, %u);\n", result, borrowed ? "true" : "false", site);
}

#include "xlir_c_tasks.inc.c"

#include "xlir_c_admission.inc.c"
/* Source text as a C literal. An escaped & keeps a name or a path from
 * spelling the address of an object of the output. */
static void c_path(LirC *c, const XrLirSource *source) {
    c_text(c, "\"");
    for (size_t n = 0; n < source->path_length && c->status == XR_LIR_C_OK; ++n) {
        unsigned char byte = (unsigned char) source->path[n];
        if (byte == '"' || byte == '\\')
            c_format(c, "\\%c", byte);
        else if (byte < 32 || byte >= 127 || byte == '&')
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
    return op == XR_LIR_STRING_DROP || op == XR_LIR_MAP_DROP || op == XR_LIR_VALUE_DROP;
}
/* A typed error can reach RETURN_ERROR in a block that only retires owners
 * before it. Such landings share their releases when the error itself waits
 * in one place for all of them: a scalar by value, or the surviving payload
 * home until the last release. Neither case publishes to the caller early.
 * PLAN holds one entry per block: the error operand of such a landing. */
static const uint32_t *c_error_landings(LirC *c, uint32_t *plan) {
    const XrLirFunctionData *f = &c->request->module->functions[c->function.id - 1];
    if (!f->error || c_task_step(c, c->function.id)) return NULL;
    memset(plan, 0, (size_t)f->block_count * sizeof(*plan));
    bool scalar = false, payload = false;
    for (uint32_t b = 0; b < f->block_count && c_request_poll(c); ++b) {
        const XrLirBlockData *body = &f->blocks[b];
        uint32_t last = body->instruction_count - 1;
        const XrLirInstructionView *end = &body->instructions[last].view;
        if (!last || end->op != XR_LIR_RETURN_ERROR) continue;
        uint32_t i = 0;
        while (i < last && c_landing_release(body->instructions[i].view.op)) ++i;
        if (i != last) continue;
        uint32_t value = end->operands[0];
        const XrLirValueHome *home = c->homes ? &c->homes->values[value] : NULL;
        if (home && home->value_home) payload = true;
        else if (home && home->owner_count) continue;
        else scalar = true;
        plan[b] = value;
    }
    if (c->status != XR_LIR_C_OK) return plan;
    if (scalar) c_format(c, "    %s xrl_raised;\n", c_type(c, f->error));
    if (payload) c_text(c, "    unsigned char *xrl_raised_home;\n");
    return plan;
}

static void c_stage_error(LirC *c, uint32_t value) {
    const XrLirValueHome *home = c->homes ? &c->homes->values[value] : NULL;
    if (home && home->value_home) {
        c_format(c, "    xrl_raised_home = (unsigned char *)xrl_payload + %zu;\n", home->offset);
    } else {
        c_text(c, "    xrl_raised = ");
        c_value(c, value);
        c_text(c, ";\n");
    }
}

static void c_return_staged_error(LirC *c, uint32_t value) {
    const XrLirValueHome *home = c->homes ? &c->homes->values[value] : NULL;
    if (home && home->value_home) {
        c_format(c, "    memcpy(xrl_error, xrl_raised_home, %zu);\n"
            "    memset(xrl_raised_home, 0, %zu);\n", home->size, home->size);
    } else c_text(c, "    *xrl_error = xrl_raised;\n");
    c_values_leave(c, 0);
    c_text(c, "    return UINT8_C(1);\n");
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
                if ((!xr_lir_atomic_op(v.op) && (v.op < XR_LIR_CHANNEL_NEW || v.op > XR_LIR_CHANNEL_CLOSE) && !xr_lir_channel_stream(v.op) && !c_task_points(&v) && !xr_lir_generator_op(v.op) && !c_task_call_site(c, &v) && !c_runtime_call(c, &v) && !c_string_point(c, &v) && !c_cell_point(c,&v) && !c_callable_point(c,&v) && !c_state_point(&v) && !c_array_point(c, &v) && !c_map_point(c, &v) && !c_record_point(c, &v) && !c_view_point(c, &v) &&
                     !c_nullable_managed_point(c, &v) && !c_value_ref_point(c, &v) &&
                     !c_arithmetic_point(c, &v) && !c_sum_location_point(c, &v) && !xr_lir_buffer_pointer_op(v.op) &&
                     v.op != XR_LIR_FIXED_ARRAY_GET && v.op != XR_LIR_FIXED_ARRAY_UPDATE && v.op != XR_LIR_NULLABLE_UNWRAP &&
                     v.op != XR_LIR_PART && v.op != XR_LIR_PANIC_ERROR && !xr_lir_parallel_batch(v.op)) || !c_located(&v.source))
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
    c_text(c, ");\n    if (cold.slow) return xrt_task_pending_step(&cold.step);\n"
        "    return (XrtTaskStep){.result={.kind=XRT_TASK_VALUE,.value=value}};\n}\n");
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
        bool mixed = c_tagged_arguments(c, c->function.id);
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
        const char *arguments = typed ? typed_arguments : mixed ? ", const XrtTaskArgument *args" :
            count ? ", const int64_t *args" : "";
        if (body && !definition) {
            c_task_step_entries(c, arguments, count || typed ? ", args" : "", state ? count : UINT32_MAX);
            return;
        }
        c_format(c, "%s XrtTaskStep %s%" PRIu32 "(void *saved, XrtTaskResult dependency%s",
            body ? (split ? "XRL_STEP_BODY" : c_callable_step_body(c)) : "static", body ? "xrl_step_body" : "xrl_f",
            c->function.id, arguments);
        if (state) c_format(c, ", XrtModuleState *p%u", count);
        c_text(c, definition ? ") {\n" : ");\n");
        if (definition) {
            c_text(c, "    (void)saved; (void)dependency;\n"
                "    XrtExec *xrl_exec = NULL; (void)xrl_exec;\n");
            for (uint32_t p = 0; p < count; ++p) {
                if (typed) {
                    const char *type = c_type(c,c->view.parameter_types[p]);
                    c_format(c,"    %s p%" PRIu32 " = args ? args->p%" PRIu32 " : (%s){0}; (void)p%" PRIu32 ";\n",
                        type, p, p, type, p);
                    continue;
                }
                XrLirType type = c->view.parameter_types[p];
                bool owner = xr_lir_runtime_handle(c->request->module, type) || type == XR_LIR_STRING ||
                    xr_lir_task_class_argument(c->request->module,type);
                c_format(c, "    %s p%" PRIu32 " = args ? args[%" PRIu32 "]%s : %s; (void)p%" PRIu32 ";\n",
                    owner ? "XrtManagedHeader *" : "int64_t", p, p,
                    mixed ? (owner ? ".as.managed" : ".as.scalar") : "", owner ? "NULL" : "0", p);
            }
        }
        return;
    }
    if (c_values_signature(c, definition)) return;
    XR_DCHECK(c_type(c, c->view.result) != NULL, "function result passed scalar admission");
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
/* Only the status is live on this return. A byte-returning INVOKE must
 * select its failure edge without publishing a success value. */
static void c_pending_return(LirC *c) {
    if (c_compact_task(c, c->function.id))
        c_text(c, "    out->step = (XrtTaskStep){.failed=true}; out->slow = true; return 0;\n");
    else if (c_task_step(c, c->function.id))
        c_text(c, "    return (XrtTaskStep){.failed=true};\n");
    else if (c->view.error) c_text(c, "    return XRT_STATUS_CANCEL;\n");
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
    c_inline_cell_declarations(c);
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
            if (c_part(c, id)) {
                c_format(c, "    const %s *v%" PRIu32 " = NULL;\n    (void)&v%" PRIu32 ";\n",
                    c_type(c, c_value_type(c, id)), id, id);
                continue;
            }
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
    if (c->view.error && !c_task_step(c,c->function.id)) {
        if (c->view.result!=XR_LIR_UNIT && !c_values_owned_type(c,c->view.result))
            c_text(c,"    (void)xrl_success;\n");
        c_text(c,"    (void)xrl_error;\n");
    }
}
#include "xlir_c_instruction.inc.c"
#include "xlir_c_module.inc.c"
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
#include "xlir_c_value_refs.inc.c"
#include "xlir_c_cell.inc.c"
#include "xlir_c_value_transfers.inc.c"
#include "xlir_c_binding_forwarding.inc.c"
#include "xlir_c_values.inc.c"
#include "xlir_c_sum.inc.c"
#include "xlir_c_part.inc.c"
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
        entry.kind != XR_LIR_FUNCTION_DEFINITION || entry.error ||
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
                action.kind != XR_LIR_FUNCTION_DEFINITION ||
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
            reader.kind != XR_LIR_FUNCTION_DEFINITION || reader.initializer_module ||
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
    if (c.status == XR_LIR_C_OK && c.json_host_result && c.tasks)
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
        /* Every argument belongs to the program, whatever it looks like. */
        c_text(&c, c.program_arguments ? "\nint main(int argc, char **argv) {\n"
            "    xrt_native_program_arguments(argc, argv);\n" : "\nint main(void) {\n");
        c_text(&c, c_managed_leaf(&c, entry.result) ? "    xrt_managed_drop(xray_lir_entry());\n    return 0;\n}\n" :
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
