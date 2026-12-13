/*
 * xray - Lightweight typed scripting with native concurrency
 * https://www.xray-lang.org
 *
 * Copyright (c) 2026 Xinglei Xu <xingleixu@gmail.com>
 * Licensed under the MIT License
 *
 * xlir_verify.c - Scalar signatures, graph structure and SSA dominance
 *
 * KEY CONCEPT:
 *   Validation derives dominance from the actual edges and checks every
 *   definition, including block parameters and values passed along backedges.
 */
#include "xlir_internal.h"
#include "../shared/xnative_host_leaf.h"
#include "xlir_verify.h"
#include "xlir_pod.h"
#include "xlir_ownership.h"
#include "xlir_cell.h"
#include "../xir/xxir_prelude_identity.h"
#include "../xir/xxir_task_result.h"
#include "../base/xchecks.h"
#include "shared/xr_atomic_order.h"
#include "shared/xr_json_arms.h"
#include "shared/xr_text_kernel.h"
#include "../base/xmalloc.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

XR_FUNC bool xr_lir_fieldless_error(const XrLirModule *m, XrLirType type, uint32_t *variants) {
    XrLirRecordIdentity identity={0};
    const XrLirTypeData *row=xr_lir_internal_constructed_data(m,type);
    if (!row || !xr_lir_error_sum_identity(m,type,&identity) || identity.flags || identity.argument_count ||
        !row->variant_count) return false;
    for (uint32_t n=0;n<row->variant_count;++n)
        if (row->variants[n].field_count) return false;
    if (variants) *variants = row->variant_count;
    return true;
}

/* The erased pointer is read from the named Error arm. A retain only extends
 * the pointer's lifetime and preserves the projection's declared type. */
XR_FUNC XrLirType xr_lir_internal_task_error_projection(const XrLirModule *m, const XrLirFunctionData *f,
    uint32_t value) {
    for (uint32_t depth = 0; depth < f->value_count; ++depth) {
        const XrLirInstructionView *definition = xr_lir_internal_value_definition(f, value);
        if (!definition || definition->type != XR_LIR_ERASED_ERROR || definition->operand_count != 1 ||
            !definition->operands) return XR_LIR_TYPE_INVALID;
        value = definition->operands[0];
        if (definition->op == XR_LIR_VALUE_RETAIN) continue;
        if (definition->op == XR_LIR_ERROR_SNAPSHOT && value && value <= f->value_count)
            return f->values[value - 1].type;
        if (definition->op != XR_LIR_SUM_GET || !value || value > f->value_count) return XR_LIR_TYPE_INVALID;
        XrLirType sum = f->values[value - 1].type;
        XrLirType error = xr_lir_internal_task_result_error(m, sum);
        const XrLirTypeData *row = xr_lir_internal_constructed_data(m, sum);
        return error && row->variants && row->variant_count == XR_XIR_TASK_RESULT_COUNT &&
            definition->bits == row->variants[XR_XIR_TASK_RESULT_ERROR].field_begin ? error : XR_LIR_TYPE_INVALID;
    }
    return XR_LIR_TYPE_INVALID;
}

static bool lir_test_failure(const XrLirModule *m, XrLirType type) {
    XrLirRecordIdentity id;
    return xr_lir_error_sum_identity(m, type, &id) && id.exported && !id.argument_count &&
        id.module_length == sizeof(XIR_PRELUDE_CANONICAL) - 1 &&
        !memcmp(id.module, XIR_PRELUDE_CANONICAL, id.module_length) &&
        id.name_length == sizeof("TestFailure") - 1 && !memcmp(id.name, "TestFailure", id.name_length);
}

XR_FUNC bool xr_lir_prelude_timeout(const XrLirModule *m, XrLirType type) {
    const XrLirTypeData *row=xr_lir_internal_constructed_data(m,type);
    if (!row || row->shape.kind!=XR_LIR_TYPE_SUM || row->variant_count!=1 ||
        row->variants[0].field_count) return false;
    const XrLirRecordIdentity *identity=&row->record;
    const XrLirSumVariant *variant=&row->variants[0];
    return identity->exported && !identity->argument_count && identity->module_length==sizeof(XIR_PRELUDE_CANONICAL)-1 &&
        !memcmp(identity->module,XIR_PRELUDE_CANONICAL,identity->module_length) &&
        identity->name_length==sizeof("Timeout")-1 && !memcmp(identity->name,"Timeout",identity->name_length) &&
        variant->name_length==sizeof("Timeout")-1 && !memcmp(variant->name,"Timeout",variant->name_length);
}

XR_FUNC bool xr_lir_timeout_union(const XrLirModule *m,XrLirType type,uint32_t *business_arm) {
    if (!xr_lir_error_union(m,type)) return false;
    const XrLirTypeData *bound=xr_lir_internal_constructed_data(m,type);
    if (bound->variant_count!=2) return false;
    bool first=xr_lir_prelude_timeout(m,bound->fields[0].type);
    bool second=xr_lir_prelude_timeout(m,bound->fields[1].type);
    if (first==second || !xr_lir_fieldless_error(m,bound->fields[first].type,NULL)) return false;
    if (business_arm) *business_arm=first;
    return true;
}

XR_FUNC bool xr_lir_typed_timeout_shape(const XrLirModule *m, const XrLirFunctionData *f,
    const XrLirInstructionView *v, uint32_t *business_arm) {
    const XrLirInstructionView *spawn=xr_lir_internal_value_definition(f,v->operands[0]);
    XrLirTypeView shape={0};
    const XrLirRecordField *fields=NULL;
    uint32_t count=0;
    if (!spawn || spawn->op!=XR_LIR_GO || spawn->type!=XR_LIR_TASK_UNIT || !spawn->callee ||
        spawn->callee>m->function_count || !m->functions[spawn->callee-1].error ||
        xr_lir_type_view(m,v->type,&shape)!=XR_LIR_OK ||
        shape.kind!=XR_LIR_TYPE_TUPLE || xr_lir_aggregate_fields(m,v->type,&fields,&count)!=XR_LIR_OK ||
        count!=2 || fields[1].type!=XR_LIR_I1 || !xr_lir_error_union(m,fields[0].type)) return false;
    const XrLirTypeData *bound=xr_lir_internal_constructed_data(m,fields[0].type);
    XrLirType error=m->functions[spawn->callee-1].error;
    uint32_t arm=0;
    if (!xr_lir_timeout_union(m,fields[0].type,&arm) || bound->fields[arm].type!=error) return false;
    if (business_arm) *business_arm=arm;
    return true;
}

static const char *const lir_type_names[] = {"invalid", "unit", "i1",  "i8",  "i16", "i32", "i64",
                                             "u8", "u16", "u32", "u64", "f32", "f64", "ptr", "i64_cell",
                                             "string", "string_cell", "state", "state_ref", "array", "array_cell", "array_ref", "view_frame", "view_cell", "slice_i64", "string_ref", "function_scope",
                                             "map_string_i64", "map_string_i64_cell", "map_string_i64_ref", "set_i64", "set_i64_cell", "set_i64_ref", "i64_ref", "map_string_string", "task_i64", "sender_i64", "receiver_i64", "task_unit", "task_group", "sender_string", "receiver_string", "atomic_i64", "atomic_bool", "task_string", "atomic_f64", "panic_info", "erased_error", "task_array_i64", "iterator_i64", "json_container", "map_json_cell", "rune", "map_string_bool", "map_string_f64", "iterator_rune"};
static const char *const lir_op_names[] = {
    "invalid",
#define XR_LIR_OP(name, text, arity) text,
#include "xlir_ops.def"
#undef XR_LIR_OP
};
static const int lir_arities[] = {
    -1,
#define XR_LIR_OP(name, text, arity) arity,
#include "xlir_ops.def"
#undef XR_LIR_OP
};

XR_FUNC const char *xr_lir_type_name(XrLirType type) {
    return type > XR_LIR_TYPE_INVALID && type < XR_LIR_TYPE_COUNT ? lir_type_names[type]
                                                                  : "invalid";
}
XR_FUNC const char *xr_lir_op_name(XrLirOp op) {
    return op > XR_LIR_OP_INVALID && op < XR_LIR_OP_COUNT ? lir_op_names[op] : "invalid";
}
XR_FUNC bool xr_lir_internal_type_valid(const XrLirModule *m, XrLirType type, bool unit) {
    if (type < XR_LIR_TYPE_COUNT) return type > XR_LIR_TYPE_INVALID && (unit || type != XR_LIR_UNIT) &&
        type != XR_LIR_VIEW_FRAME && type != XR_LIR_VIEW_CELL && type != XR_LIR_SLICE_I64 &&
        type != XR_LIR_JSON_CONTAINER;
    const XrLirTypeData *data = xr_lir_internal_constructed_data(m, type);
    return data && !data->class_payload_only && data->shape.kind != XR_LIR_TYPE_ARRAY_ELEMENT &&
        (data->shape.kind != XR_LIR_TYPE_CALLABLE || !data->callable.throws ||
            xr_lir_internal_throwing_callable_abi(m, &data->callable));
}
XR_FUNC bool xr_lir_internal_terminal(XrLirOp op) {
    return op == XR_LIR_BR || op == XR_LIR_CONDBR || op == XR_LIR_RET ||
        op == XR_LIR_TASK_AWAIT || op == XR_LIR_TASK_WAIT_RESULT || op == XR_LIR_SCOPE_JOIN || xr_lir_typed_invoke(op) || op == XR_LIR_RETURN_ERROR || op == XR_LIR_PANIC_ERROR ||
        op == XR_LIR_UNCAUGHT_ERROR || op == XR_LIR_ARITHMETIC_PANIC || op == XR_LIR_SLEEP_RAISE || op == XR_LIR_CHANNEL_SEND_RAISE || op == XR_LIR_TASK_RAISE_CANCEL ||
        op == XR_LIR_HOST_DIRECTORY_NEXT_CHECKED || op == XR_LIR_HOST_DIRECTORY_FAIL ||
        xr_lir_checked_managed(op) || op == XR_LIR_CHECKED_EMPTY_ARRAY || op == XR_LIR_MANAGED_FAILURE || op == XR_LIR_TASK_AWAIT_RAISE ||
        op == XR_LIR_SCOPE_RAISE_DRAINED || op == XR_LIR_SCOPE_RAISE_OPEN ||
        op == XR_LIR_SCOPE_PROPAGATE_PENDING || op == XR_LIR_FAIL_BR || op == XR_LIR_FAIL_RETURN;
}

static const XrLirInstructionView *lir_append_definition(const XrLirFunctionData *f, uint32_t value) {
    return value && value <= f->value_count ? xr_lir_internal_value_definition(f, value) : NULL;
}

static bool lir_append_zero(const XrLirFunctionData *f, uint32_t value) {
    const XrLirInstructionView *v = lir_append_definition(f, value);
    return v && v->op == XR_LIR_CONST && v->type == XR_LIR_U64 && !v->bits;
}

static bool lir_append_failure_return(const XrLirFunctionData *f, uint32_t block, uint32_t fault) {
    const XrLirBlockData *landing = &f->blocks[block];
    if (block + 1 == f->entry || landing->parameter_count || landing->instruction_count != 1) return false;
    const XrLirInstructionView *ret = &landing->instructions[0].view;
    if (ret->op != XR_LIR_RET || ret->operand_count != 1 || ret->operands[0] != fault) return false;
    uint32_t incoming = 0;
    for (uint32_t b = 0; b < f->block_count; ++b) {
        const XrLirBlockData *source = &f->blocks[b];
        if (!source->instruction_count) return false;
        const XrLirInstructionView *term = &source->instructions[source->instruction_count - 1].view;
        for (uint32_t e = 0; e < term->edge_count; ++e)
            if (term->edges[e].target == block + 1 && ++incoming > 1) return false;
    }
    return incoming == 1;
}

/* Rebuilding passes copy call signatures first. Complete admission checks
 * the closed body and proves that a fault immediately returns unchanged. */
static bool lir_checked_append_body(const XrLirFunctionData *f) {
    if (!f->defined || f->parameter_count != 1 || f->result != XR_LIR_U64 ||
        !f->entry || !f->block_count || f->has_cleanups || f->cleanup_owner ||
        f->error || f->consumed_parameter_count || f->closure.callable || f->generator) return false;
    bool append = false;
    for (uint32_t b = 0; b < f->block_count; ++b) {
        const XrLirBlockData *block = &f->blocks[b];
        if (!block->instruction_count || block->parameter_count) return false;
        const XrLirInstructionView *term = &block->instructions[block->instruction_count - 1].view;
        for (uint32_t i = 0; i < block->instruction_count; ++i) {
            const XrLirInstructionView *v = &block->instructions[i].view;
            switch (v->op) {
            case XR_LIR_CLASS_FIELD: case XR_LIR_CLASS_SCALAR_WRITE:
                if (!v->operand_count || v->operands[0] != f->parameters[0] ||
                    (v->op == XR_LIR_CLASS_FIELD ? v->type != XR_LIR_I64 :
                     v->operand_count != 2 || f->values[v->operands[1] - 1].type != XR_LIR_I64)) return false;
                break;
            case XR_LIR_CONST:
                if (v->type != XR_LIR_I64 && (v->type != XR_LIR_U64 || v->bits)) return false;
                break;
            case XR_LIR_ICMP:
                if (v->predicate != XR_LIR_EQ) return false;
                break;
            case XR_LIR_BR: case XR_LIR_CONDBR:
                break;
            case XR_LIR_RET: {
                if (v->operand_count != 1) return false;
                if (lir_append_zero(f, v->operands[0])) break;
                const XrLirInstructionView *origin = lir_append_definition(f, v->operands[0]);
                if (!origin || origin->op != XR_LIR_CLASS_ARRAY_PUSH_STATUS) return false;
                uint32_t from = f->values[origin->result - 1].block;
                if (!from || from > f->block_count || !f->blocks[from - 1].instruction_count) return false;
                const XrLirBlockData *guard = &f->blocks[from - 1];
                const XrLirInstructionView *split = &guard->instructions[guard->instruction_count - 1].view;
                if (split->op != XR_LIR_CONDBR || split->edge_count != 2 || split->edges[1].target != b + 1)
                    return false;
                break;
            }
            case XR_LIR_CLASS_ARRAY_PUSH_STATUS: {
                if (term->op != XR_LIR_CONDBR || term->operand_count != 1 || term->edge_count != 2 ||
                    !term->edges[1].target || term->edges[1].target > f->block_count) return false;
                const XrLirInstructionView *test = lir_append_definition(f, term->operands[0]);
                if (!test || test->op != XR_LIR_ICMP || test->operand_count != 2 ||
                    test->operands[0] != v->result || !lir_append_zero(f, test->operands[1]) ||
                    !lir_append_failure_return(f, term->edges[1].target - 1, v->result)) return false;
                for (uint32_t n = i + 1; n + 1 < block->instruction_count; ++n) {
                    const XrLirInstructionView *after = &block->instructions[n].view;
                    if (after != test && after->op != XR_LIR_CONST) return false;
                }
                append = true;
                break;
            }
            default: return false;
            }
        }
    }
    return append;
}

static bool lir_directory_string_result(const XrLirModule *m, XrLirType type) {
    XrLirTypeView shape;
    return xr_lir_type_view(m, type, &shape) == XR_LIR_OK &&
        shape.kind == XR_LIR_TYPE_NULLABLE && shape.element == XR_LIR_STRING;
}
static bool lir_directory_array_result(const XrLirModule *m, XrLirType type) {
    return xr_lir_nullable_array_element(m, type) == XR_LIR_STRING;
}

static bool lir_directory_loop_result(const XrLirModule *m, XrLirType type) {
    return type == XR_LIR_I64 || lir_directory_array_result(m, type);
}

XR_FUNC XrLirStatus xr_lir_internal_error(XrLirDiagnostic *d, const char *message,
                                          uint32_t function, uint32_t block, uint32_t instruction,
                                          const XrLirSource *source) {
    if (d) {
        *d = (XrLirDiagnostic) {.status = XR_LIR_VERIFY_ERROR,
                                .function = function,
                                .block = block,
                                .instruction = instruction};
        if (source)
            d->source = *source;
        snprintf(d->message, sizeof(d->message), "%s", message);
    }
    return XR_LIR_VERIFY_ERROR;
}

static XrLirStatus lir_status_error(XrLirDiagnostic *d, XrLirStatus status, const char *message) {
    xr_lir_internal_error(d, message, 0, 0, 0, NULL);
    if (d)
        d->status = status;
    return status;
}

static bool lir_integer(XrLirType type) {
    return type >= XR_LIR_I8 && type <= XR_LIR_U64;
}
static bool lir_float(XrLirType type) {
    return type == XR_LIR_F32 || type == XR_LIR_F64;
}
static bool lir_constant_valid(XrLirType type, uint64_t bits) {
    if (type == XR_LIR_I1)
        return bits <= 1;
    if (type == XR_LIR_PTR)
        return bits == 0;
    if (type == XR_LIR_RUNE)
        return bits <= UINT32_MAX && xr_text_rune_is_scalar((uint32_t)bits);
    if (lir_integer(type)) {
        unsigned ordinal =
            type <= XR_LIR_I64 ? (unsigned) (type - XR_LIR_I8) : (unsigned) (type - XR_LIR_U8);
        unsigned width = 8u << ordinal;
        return width == 64 || (bits >> width) == 0;
    }
    if (type == XR_LIR_F32)
        return lir_f32_bits_valid(bits);
    if (type == XR_LIR_F64) {
        bool nan = (bits & UINT64_C(0x7ff0000000000000)) == UINT64_C(0x7ff0000000000000) &&
                   (bits & UINT64_C(0x000fffffffffffff));
        return !nan || bits == UINT64_C(0x7ff8000000000000);
    }
    return false;
}

static bool lir_signature_matches(const XrLirModule *m, const XrLirFunctionData *f, const XrLirInstructionView *v,
                                  const XrLirType *parameters, uint32_t count, XrLirType result) {
    if (v->operand_count != count || v->type != result)
        return false;
    for (uint32_t i = 0; i < count; ++i) {
        const XrLirValueData *actual = &f->values[v->operands[i] - 1];
        if (parameters[i] == XR_LIR_I64_REF && v->op == XR_LIR_CALL &&
            (actual->type == XR_LIR_I64_CELL || (actual->type == XR_LIR_STATE_REF &&
                actual->state_reference.payload == XR_LIR_I64 && actual->state_reference.mutable))) continue;
        if (actual->type != parameters[i] && !xr_lir_callable_accepts(m, parameters[i], actual->type))
            return false;
    }
    return true;
}

static bool lir_protected_i64_callback(const XrLirModule *m, XrLirType type, XrLirType result) {
    XrLirCallableType signature;
    return xr_lir_callable_type_view(m, type, &signature) == XR_LIR_OK &&
        !(signature.flags & ~XR_LIR_CALLABLE_NO_SUSPEND) && !signature.throws &&
        (result == XR_LIR_I64 || result == XR_LIR_I1) && signature.result == result &&
        signature.parameter_count == 1 && signature.parameters[0].mode == XR_PARAM_REF &&
        signature.parameters[0].type == XR_LIR_I64_REF && !signature.parameters[0].escaping;
}

static bool lir_parallel_callback(const XrLirModule *m, XrLirType type, uint32_t count,
    XrLirType parameter, XrLirType result) {
    XrLirCallableType signature;
    if (xr_lir_callable_type_view(m, type, &signature) != XR_LIR_OK ||
        signature.flags != XR_LIR_CALLABLE_NO_SUSPEND || signature.throws ||
        signature.parameter_count != count || signature.result != result) return false;
    for (uint32_t p = 0; p < count; ++p)
        if (signature.parameters[p].mode != XR_PARAM_READ || signature.parameters[p].type != parameter ||
            signature.parameters[p].escaping) return false;
    return true;
}

static bool lir_parallel_plan_i64(const XrLirModule *m, XrLirType type) {
    /* The runtime enters the exact Class guard for the lifecycle field. */
    XrLirType payload;
    const XrLirRecordField *fields;
    uint32_t count;
    if (!xr_lir_class_payload(m, type, &payload) ||
        xr_lir_aggregate_fields(m, payload, &fields, &count) != XR_LIR_OK || count != 4) return false;
    return fields[1].type == XR_LIR_ARRAY && fields[1].array_element == XR_LIR_I64 &&
        fields[1].flags == (XR_LIR_RECORD_PRIVATE | XR_LIR_RECORD_MUTABLE) &&
        fields[2].type == XR_LIR_I64 && fields[2].flags == (XR_LIR_RECORD_PRIVATE | XR_LIR_RECORD_MUTABLE) &&
        fields[3].type == XR_LIR_ARRAY && fields[3].array_element == XR_LIR_I64 &&
        fields[3].flags == XR_LIR_RECORD_PRIVATE;
}

static XrLirType lir_pipe_call_class(const XrLirModule *m, XrLirType result) {
    XrLirTypeView optional;
    return xr_lir_type_view(m, result, &optional) == XR_LIR_OK && optional.kind == XR_LIR_TYPE_NULLABLE &&
        xr_lir_block_owner_type(m, result) && xr_lir_sys_pipe_class(m, optional.element) ? optional.element : XR_LIR_TYPE_INVALID;
}

static bool lir_exec_spawn_result(const XrLirModule *m, XrLirType result) {
    XrLirTypeView optional;
    return xr_lir_type_view(m, result, &optional) == XR_LIR_OK && optional.kind == XR_LIR_TYPE_NULLABLE &&
        xr_lir_sys_process_class(m, optional.element);
}

#include "xlir_pipe_call_verify.inc.c"

static const XrLirInstructionView *lir_terminator(const XrLirFunctionData *, uint32_t);
#include "xlir_state_verify.inc.c"
#include "xlir_array_verify.inc.c"

#include "xlir_callable_verify.inc.c"

static bool lir_slice_cleanup_target(const XrLirModule *m, const XrLirFunctionData *f, uint64_t id) {
    if (!id || id > f->value_count || !xr_lir_internal_slice_type(m, f->values[id - 1].type)) return false;
    XrLirValueData value = f->values[id - 1];
    if (value.parameter) return value.block && value.block <= f->block_count &&
        value.instruction < f->blocks[value.block - 1].parameter_count &&
        f->blocks[value.block - 1].parameters[value.instruction] == id;
    const XrLirInstructionView *definition = xr_lir_internal_value_definition(f, (uint32_t)id);
    XrLirSliceIntrinsic role;
    if (!definition || definition->result != id || definition->type != value.type) return false;
    if (definition->op == XR_LIR_CALL) {
        XrLirSliceFunctionFact fact;
        return xr_lir_internal_slice_function_fact(m, definition->callee, &fact) == XR_LIR_OK &&
            fact.available && fact.result_parameter < definition->operand_count;
    }
    return definition->op == XR_LIR_CALL_INTRINSIC && xr_lir_slice_intrinsic_view(m, definition->intrinsic, &role) == XR_LIR_OK &&
        xr_lir_slice_role_creates(role.operation);
}
static bool lir_slice_formal_cleanup_target(const XrLirModule *m, const XrLirFunctionData *f, uint64_t id) {
    if (!id || id > f->value_count || !xr_lir_internal_slice_type(m, f->values[id - 1].type)) return false;
    const XrLirValueData *value = &f->values[id - 1];
    return value->parameter && !value->block && value->instruction < f->parameter_count &&
        f->parameters[value->instruction] == id;
}

static bool lir_consumed_formal(const XrLirFunctionData *, uint32_t);

XR_FUNC bool xr_lir_class_guard_cleanup(const XrLirModule *m, uint32_t function, bool allow_counted, XrLirInstructionView *result) {
    if (!m || !function || function > m->function_count) return false;
    const XrLirFunctionData *f = &m->functions[function - 1];
    if (!f->cleanup_owner || f->consumed_parameter_count || f->parameter_count != 1 ||
        !f->parameters || !f->parameter_types || f->result != XR_LIR_UNIT || f->error ||
        f->block_count != 1 || f->entry != 1 || !f->blocks ||
        f->blocks[0].parameter_count || f->blocks[0].cleanup ||
        f->blocks[0].instruction_count != 2 || !f->blocks[0].instructions) return false;
    const XrLirInstructionView *clear = &f->blocks[0].instructions[0].view;
    const XrLirInstructionView *ret = &f->blocks[0].instructions[1].view;
    bool counted = clear->op == XR_LIR_CLEANUP_CLASS_READ_RELEASE;
    if ((counted ? !allow_counted : clear->op != XR_LIR_CLEANUP_CLASS_BOOL_CLEAR) || clear->type != XR_LIR_UNIT ||
        clear->operand_count != 1 || !clear->operands || clear->operands[0] != f->parameters[0] ||
        ret->op != XR_LIR_RET || ret->operand_count ||
        !xr_lir_class_release_shape(m, f->parameter_types[0], clear->bits, counted)) return false;
    if (result) *result = *clear;
    return true;
}

static bool lir_scalar_instruction_types(const XrLirModule *m, const XrLirFunctionData *f,
                                         const XrLirInstructionView *v) {
    XrLirType a = v->operand_count ? f->values[v->operands[0] - 1].type : XR_LIR_TYPE_INVALID;
    XrLirType b = v->operand_count > 1 ? f->values[v->operands[1] - 1].type : XR_LIR_TYPE_INVALID;
    switch (v->op) {
        case XR_LIR_MAP_LITERAL_NEW: {
            XrLirType element = xr_lir_map_value_type(m, v->type);
            if (!element || !v->bits || v->bits > m->map_literal_count) return false;
            const XrLirMapLiteral *literal=&m->map_literals[v->bits-1];uint32_t operand=0;
            for(uint32_t n=0;n<literal->count;++n) {
                bool spread=literal->items[n].kind!=0;
                uint32_t width=spread?1u:2u;
                if(operand>v->operand_count || width>v->operand_count-operand ||
                    f->values[v->operands[operand]-1].type!=(XrLirType)(spread ? v->type : XR_LIR_STRING) ||
                    (!spread && f->values[v->operands[operand+1]-1].type != element))return false;
                operand+=width;
            }
            return operand==v->operand_count;
        }
        case XR_LIR_CHANNEL_SELECT: {
            bool timed = v->bits == XR_LIR_SELECT_AFTER;
            if (v->bits > XR_LIR_SELECT_AFTER || v->operand_count <= (uint32_t)timed || v->operand_count > 65536u)
                return false;
            uint32_t arms = v->operand_count - (uint32_t)timed;
            const XrLirRecordField *fields = NULL;
            uint32_t count = 0;
            XrLirTypeView shape;
            if (arms >= 65536u || xr_lir_type_view(m, v->type, &shape) != XR_LIR_OK ||
                shape.kind != XR_LIR_TYPE_TUPLE || xr_lir_aggregate_fields(m, v->type, &fields, &count) != XR_LIR_OK ||
                count != arms + 1 || fields[0].type != XR_LIR_I64) return false;
            for (uint32_t i = 0; i < arms; ++i) {
                XrLirChannelArm arm = xr_lir_channel_select_arm(m, f->values[v->operands[i] - 1].type);
                XrLirType element = arm >= XR_LIR_SELECT_STRING_RECEIVE ? XR_LIR_STRING : XR_LIR_I64;
                if (!arm || xr_lir_type_view(m, fields[i + 1].type, &shape) != XR_LIR_OK ||
                    shape.kind != XR_LIR_TYPE_NULLABLE ||
                    shape.element != element) return false;
            }
            return !timed || f->values[v->operands[arms] - 1].type == XR_LIR_I64;
        }
        case XR_LIR_ATOMIC_FETCH_ADD: case XR_LIR_ATOMIC_FETCH_SUB:
            return (a == XR_LIR_ATOMIC_I64 || a == XR_LIR_ATOMIC_F64) && b == xr_lir_atomic_payload(a) &&
                v->bits <= XR_ORDER_SEQ_CST && (v->type == b || v->type == XR_LIR_UNIT);
        case XR_LIR_ATOMIC_SWAP:
            return xr_lir_atomic_handle(a) && b == xr_lir_atomic_payload(a) && v->type == b && v->bits <= XR_ORDER_SEQ_CST;
        case XR_LIR_ATOMIC_TOGGLE:
            return a == XR_LIR_ATOMIC_BOOL && v->type == XR_LIR_I1 && v->bits <= XR_ORDER_SEQ_CST;
        case XR_LIR_ATOMIC_COMPARE_EXCHANGE: {
            const XrLirRecordField *fields = NULL;
            uint32_t count = 0;
            XrLirTypeView shape;
            return xr_lir_atomic_handle(a) && b == xr_lir_atomic_payload(a) && f->values[v->operands[2] - 1].type == b &&
                v->bits <= XR_ORDER_SEQ_CST && xr_lir_type_view(m, v->type, &shape) == XR_LIR_OK &&
                shape.kind == XR_LIR_TYPE_TUPLE && xr_lir_aggregate_fields(m, v->type, &fields, &count) == XR_LIR_OK &&
                count == 2 && fields[0].type == b && fields[1].type == XR_LIR_I1;
        }
        case XR_LIR_ATOMIC_NEW:
            return !v->bits && xr_lir_atomic_handle(v->type) && a == xr_lir_atomic_payload(v->type);
        case XR_LIR_ATOMIC_LOAD:
            return xr_atomic_read_order(v->bits) && xr_lir_atomic_handle(a) && v->type == xr_lir_atomic_payload(a);
        case XR_LIR_ATOMIC_STORE:
            return xr_atomic_write_order(v->bits) && xr_lir_atomic_handle(a) && b == xr_lir_atomic_payload(a) && v->type == XR_LIR_UNIT;
        case XR_LIR_TASK_TIMEOUT_UNIT: return a == XR_LIR_TASK_UNIT && b == XR_LIR_I64 && v->type == XR_LIR_I1;
        case XR_LIR_TASK_TIMEOUT_ERROR:
            return a == XR_LIR_TASK_UNIT && b == XR_LIR_I64 && !v->bits &&
                xr_lir_typed_timeout_shape(m,f,v,NULL);
        case XR_LIR_TASK_TIMEOUT_I64: {
            XrLirTypeView shape = {0};
            const XrLirRecordField *fields = NULL;
            uint32_t count = 0;
            return a == XR_LIR_TASK_I64 && b == XR_LIR_I64 &&
                xr_lir_type_view(m,v->type,&shape) == XR_LIR_OK && shape.kind == XR_LIR_TYPE_TUPLE &&
                xr_lir_aggregate_fields(m,v->type,&fields,&count) == XR_LIR_OK && count == 2 &&
                fields[0].type == XR_LIR_I64 && fields[1].type == XR_LIR_I1;
        }
        case XR_LIR_CHANNEL_NEW: return a == XR_LIR_I64 && xr_lir_channel_pair(m, v->type);
        case XR_LIR_CHECKED_TASK_AGGREGATE: {
            XrLirType item = v->type;
            if (v->bits == XR_LIR_ARRAY_OP_TASK_ALL_I64 && v->type == XR_LIR_TASK_ARRAY_I64)
                item = XR_LIR_TASK_I64;
            else if (v->bits != XR_LIR_ARRAY_OP_TASK_FIRST || !xr_lir_task_handle(item) || item == XR_LIR_TASK_ARRAY_I64)
                return false;
            for (uint32_t i = 0; i < v->operand_count; ++i)
                if (f->values[v->operands[i] - 1].type != item) return false;
            return true;
        }
        case XR_LIR_CHANNEL_RECV_OR: return a == XR_LIR_RECEIVER_I64 && b == XR_LIR_I64 && v->type == XR_LIR_I64;
        case XR_LIR_CHANNEL_SEND_GUARD: return v->type == XR_LIR_I1 &&
            ((a == XR_LIR_SENDER_I64 && b == XR_LIR_I64) || (a == XR_LIR_SENDER_STRING && b == XR_LIR_STRING));
        case XR_LIR_CHANNEL_RECV_DISCARD_GUARD:
            return v->type == XR_LIR_I1 && (a == XR_LIR_RECEIVER_I64 || a == XR_LIR_RECEIVER_STRING);
        case XR_LIR_CHECKED_STRING_RECV:
            return a == XR_LIR_RECEIVER_STRING && (v->operand_count == 1 ||
                (v->operand_count == 2 && b == XR_LIR_I64)) && xr_lir_string_receive_layout(m, v->type);
        case XR_LIR_CHANNEL_SEND: return v->type == XR_LIR_I64 &&
            ((a == XR_LIR_SENDER_I64 && b == XR_LIR_I64) || (a == XR_LIR_SENDER_STRING && b == XR_LIR_STRING));
        case XR_LIR_CHANNEL_SEND_TIMEOUT: case XR_LIR_CHANNEL_RECV_TIMEOUT:
        case XR_LIR_CHANNEL_RECV: case XR_LIR_CHANNEL_TRY_SEND: case XR_LIR_CHANNEL_TRY_RECV: {
            bool send = v->op == XR_LIR_CHANNEL_TRY_SEND || v->op == XR_LIR_CHANNEL_SEND_TIMEOUT;
            if (v->op == XR_LIR_CHANNEL_SEND_TIMEOUT && f->values[v->operands[2] - 1].type != XR_LIR_I64) return false;
            if (v->op == XR_LIR_CHANNEL_RECV_TIMEOUT && b != XR_LIR_I64) return false;
            const XrLirRecordField *fields = NULL;
            const XrLirSumVariant *variants = NULL;
            uint32_t count = 0, variant_count = 0;
            XrLirType element = xr_lir_channel_element(a, send);
            XrLirType array_element = element == XR_LIR_ARRAY ? XR_LIR_U8 : XR_LIR_TYPE_INVALID;
            if (array_element && v->op == XR_LIR_CHANNEL_RECV &&
                !xr_lir_task_continuation_result(f->result, f->array_result)) return false;
            if (!element || (array_element && v->op != XR_LIR_CHANNEL_TRY_SEND &&
                v->op != XR_LIR_CHANNEL_TRY_RECV && v->op != XR_LIR_CHANNEL_RECV) ||
                (send && (b != element || (array_element && f->values[v->operands[1] - 1].array_element != array_element))) ||
                !xr_lir_sum_variants(m, v->type, &fields, &count, &variants, &variant_count) ||
                variant_count != 4 || count != (send ? 0u : 1u)) return false;
            return send || (fields[0].type == element && fields[0].array_element == array_element && variants[0].field_count == 1);
        }
        case XR_LIR_SLEEP_GUARD: case XR_LIR_SLEEP: {
            const XrLirType result = v->op == XR_LIR_SLEEP_GUARD ? XR_LIR_I1 : XR_LIR_UNIT;
            return v->type == result &&
                !v->bits && (!v->operand_count || (v->operand_count == 1 && a == XR_LIR_I64));
        }
        case XR_LIR_NET_RESOLVE: return a == XR_LIR_STRING && v->type == XR_LIR_ARRAY &&
            v->bits == XR_NATIVE_CALLABLE_NET_RESOLVE_ALL;
        case XR_LIR_NET_CONNECT:
            return a == XR_LIR_STRING && b == XR_LIR_I64 &&
                f->values[v->operands[2] - 1].type == XR_LIR_I64 &&
                xr_lir_class_storage(m, v->type) == XR_NATIVE_DECLARATION_NET_CONN_STORAGE &&
                v->bits == XR_NATIVE_CALLABLE_NET_CONNECT_FD;
        case XR_LIR_NET_CONN_CODE:
            return v->type == XR_LIR_I64 && v->bits == XR_NATIVE_CALLABLE_NET_CONN_LAST_CODE &&
                xr_lir_class_storage(m, a) == XR_NATIVE_DECLARATION_NET_CONN_STORAGE;
        case XR_LIR_NET_SOCKET_FD: case XR_LIR_NET_SOCKET_ERRNO: {
            const uint32_t storage = xr_lir_class_storage(m, a);
            const bool fd = v->op == XR_LIR_NET_SOCKET_FD;
            const uint32_t conn = fd ? XR_NATIVE_CALLABLE_NET_CONN_FD : XR_NATIVE_CALLABLE_NET_CONN_ERRNO;
            const uint32_t listener = fd ? XR_NATIVE_CALLABLE_NET_LISTENER_FD : XR_NATIVE_CALLABLE_NET_LISTENER_ERRNO;
            return v->type == XR_LIR_I64 &&
                ((v->bits == conn && storage == XR_NATIVE_DECLARATION_NET_CONN_STORAGE) ||
                 (v->bits == listener && storage == XR_NATIVE_DECLARATION_NET_LISTENER_STORAGE));
        }
        case XR_LIR_NET_CONN_IS_TLS:
            return v->type == XR_LIR_I1 && v->bits == XR_NATIVE_CALLABLE_NET_CONN_IS_TLS &&
                xr_lir_class_storage(m, a) == XR_NATIVE_DECLARATION_NET_CONN_STORAGE;
        case XR_LIR_NET_UDP_PEER_HOST: case XR_LIR_NET_UDP_PEER_PORT:
            return xr_lir_class_storage(m, a) == XR_NATIVE_DECLARATION_NET_CONN_STORAGE &&
                (v->op == XR_LIR_NET_UDP_PEER_HOST ?
                    (v->type == XR_LIR_STRING && v->bits == XR_NATIVE_CALLABLE_NET_UDP_PEER_HOST) :
                    (v->type == XR_LIR_I64 && v->bits == XR_NATIVE_CALLABLE_NET_UDP_PEER_PORT));
        case XR_LIR_NET_TLS_PROTOCOL: {
            XrLirTypeView result;
            return v->bits == XR_NATIVE_CALLABLE_NET_TLS_PROTOCOL &&
                xr_lir_class_storage(m, a) == XR_NATIVE_DECLARATION_NET_CONN_STORAGE &&
                xr_lir_type_view(m, v->type, &result) == XR_LIR_OK &&
                result.kind == XR_LIR_TYPE_NULLABLE && result.element == XR_LIR_STRING;
        }
        case XR_LIR_NET_CONN_CLOSE:
            return v->type == XR_LIR_UNIT && v->bits == XR_NATIVE_CALLABLE_NET_CONN_CLOSE &&
                xr_lir_class_storage(m, a) == XR_NATIVE_DECLARATION_NET_CONN_STORAGE;
        case XR_LIR_BUFFER_ALLOC: {
            bool aligned = v->bits == XR_NATIVE_CALLABLE_BUFFER_ALLOCATE_ALIGNED;
            return (aligned || v->bits == XR_NATIVE_CALLABLE_BUFFER_ALLOCATE ||
                    v->bits == XR_NATIVE_CALLABLE_BUFFER_ALLOCATE_ZEROED) &&
                v->operand_count == (aligned ? 2u : 1u) && a == XR_LIR_I64 &&
                (!aligned || b == XR_LIR_I64) &&
                xr_lir_class_storage(m, v->type) == XR_NATIVE_DECLARATION_BUFFER_STORAGE;
        }
        case XR_LIR_BUFFER_BORROW_PTR:
            return v->bits == XR_NATIVE_CALLABLE_BUFFER_BORROW_PTR &&
                xr_lir_class_storage(m, a) == XR_NATIVE_DECLARATION_BUFFER_STORAGE &&
                xr_lir_class_storage(m, v->type) == XR_NATIVE_DECLARATION_BUFFER_MUT_PTR;
        case XR_LIR_BUFFER_LENGTH:
            return v->bits == XR_NATIVE_CALLABLE_BUFFER_LENGTH && v->type == XR_LIR_I64 &&
                xr_lir_class_storage(m, a) == XR_NATIVE_DECLARATION_BUFFER_STORAGE;
        case XR_LIR_BUFFER_RESIZE:
            return v->bits == XR_NATIVE_CALLABLE_BUFFER_RESIZE && v->type == XR_LIR_I1 && b == XR_LIR_I64 &&
                xr_lir_class_storage(m, a) == XR_NATIVE_DECLARATION_BUFFER_STORAGE;
        case XR_LIR_BUFFER_PTR_READONLY: case XR_LIR_BUFFER_PTR_OFFSET:
        case XR_LIR_BUFFER_PTR_LOAD: case XR_LIR_BUFFER_PTR_STORE: {
            uint32_t storage = xr_lir_class_storage(m, a);
            bool writable = storage == XR_NATIVE_DECLARATION_BUFFER_MUT_PTR;
            if (!writable && storage != XR_NATIVE_DECLARATION_BUFFER_PTR) return false;
            if (v->op == XR_LIR_BUFFER_PTR_READONLY)
                return xr_lir_class_storage(m, v->type) == XR_NATIVE_DECLARATION_BUFFER_PTR;
            if (b != XR_LIR_I64) return false;
            if (v->op == XR_LIR_BUFFER_PTR_OFFSET) return a == v->type;
            if (v->op == XR_LIR_BUFFER_PTR_LOAD) return v->type == XR_LIR_U8;
            return writable && v->type == XR_LIR_UNIT && f->values[v->operands[2] - 1].type == XR_LIR_U8;
        }
        case XR_LIR_MEM_FENCE:
            return v->type == XR_LIR_UNIT && a == XR_LIR_I64;
        case XR_LIR_BUFFER_PTR_COPY: case XR_LIR_BUFFER_PTR_MOVE: {
            uint32_t input = xr_lir_class_storage(m, b);
            return xr_lir_class_storage(m, a) == XR_NATIVE_DECLARATION_BUFFER_MUT_PTR &&
                (input == XR_NATIVE_DECLARATION_BUFFER_PTR ||
                    (v->op == XR_LIR_BUFFER_PTR_COPY && input == XR_NATIVE_DECLARATION_BUFFER_MUT_PTR)) &&
                v->type == XR_LIR_UNIT && f->values[v->operands[2] - 1].type == XR_LIR_I64;
        }
        case XR_LIR_NET_LISTEN: {
            XrLirTypeView result;
            return a == XR_LIR_I64 && b == XR_LIR_I64 && f->values[v->operands[2] - 1].type == XR_LIR_I1 &&
                v->bits == XR_NATIVE_CALLABLE_NET_LISTEN_FD &&
                xr_lir_type_view(m, v->type, &result) == XR_LIR_OK && result.kind == XR_LIR_TYPE_NULLABLE &&
                xr_lir_class_storage(m, result.element) == XR_NATIVE_DECLARATION_NET_LISTENER_STORAGE;
        }
        case XR_LIR_NET_TLS_SERVER_CONTEXT: {
            const XrLirValueData *wire = &f->values[v->operands[4] - 1];
            XrLirTypeView result;
            return v->bits == XR_NATIVE_CALLABLE_NET_TLS_SERVER_CONTEXT && a == XR_LIR_STRING && b == XR_LIR_STRING &&
                f->values[v->operands[2] - 1].type == XR_LIR_STRING && f->values[v->operands[3] - 1].type == XR_LIR_I1 &&
                wire->type == XR_LIR_ARRAY && wire->array_element == XR_LIR_U8 &&
                xr_lir_type_view(m, v->type, &result) == XR_LIR_OK && result.kind == XR_LIR_TYPE_NULLABLE &&
                xr_lir_class_storage(m, result.element) == XR_NATIVE_DECLARATION_TLS_CONTEXT_STORAGE;
        }
        case XR_LIR_NET_UDP_BIND: case XR_LIR_NET_UDP_MULTICAST_BIND: {
            const bool multicast = v->op == XR_LIR_NET_UDP_MULTICAST_BIND;
            if (multicast) {
                if (a != XR_LIR_STRING || b != XR_LIR_I64 || v->bits != XR_NATIVE_CALLABLE_NET_UDP_MULTICAST_BIND ||
                    f->values[v->operands[2] - 1].type != XR_LIR_I64 || f->values[v->operands[3] - 1].type != XR_LIR_I1)
                    return false;
            } else if (a != XR_LIR_I64 || b != XR_LIR_STRING || v->bits != XR_NATIVE_CALLABLE_NET_UDP_BIND) return false;
            XrLirTypeView result;
            return xr_lir_type_view(m, v->type, &result) == XR_LIR_OK && result.kind == XR_LIR_TYPE_NULLABLE &&
                xr_lir_class_storage(m, result.element) == XR_NATIVE_DECLARATION_NET_CONN_STORAGE;
        }
        case XR_LIR_NET_LISTENER_PORT: case XR_LIR_NET_LISTENER_CODE:
            return v->type == XR_LIR_I64 &&
                v->bits == (v->op == XR_LIR_NET_LISTENER_PORT ?
                    XR_NATIVE_CALLABLE_NET_LISTENER_PORT : XR_NATIVE_CALLABLE_NET_LISTENER_LAST_CODE) &&
                xr_lir_class_storage(m, a) == XR_NATIVE_DECLARATION_NET_LISTENER_STORAGE;
        case XR_LIR_NET_LISTENER_CLOSE:
            return v->type == XR_LIR_UNIT && v->bits == XR_NATIVE_CALLABLE_NET_LISTENER_CLOSE &&
                xr_lir_class_storage(m, a) == XR_NATIVE_DECLARATION_NET_LISTENER_STORAGE;
        case XR_LIR_NET_ACCEPT: {
            XrLirTypeView result;
            return v->bits == XR_NATIVE_CALLABLE_NET_ACCEPT && v->source.path &&
                v->source.line && v->source.column &&
                xr_lir_class_storage(m, a) == XR_NATIVE_DECLARATION_NET_LISTENER_STORAGE &&
                xr_lir_type_view(m, v->type, &result) == XR_LIR_OK && result.kind == XR_LIR_TYPE_NULLABLE &&
                xr_lir_class_storage(m, result.element) == XR_NATIVE_DECLARATION_NET_CONN_STORAGE;
        }
        case XR_LIR_NET_TLS_HANDSHAKE: {
            if (v->bits == XR_NATIVE_CALLABLE_NET_TLS_SERVER_HANDSHAKE_CONTEXT)
                return v->operand_count == 3 && v->type == XR_LIR_I64 && v->source.path && v->source.line &&
                    v->source.column && xr_lir_class_storage(m, a) == XR_NATIVE_DECLARATION_NET_CONN_STORAGE &&
                    xr_lir_class_storage(m, b) == XR_NATIVE_DECLARATION_TLS_CONTEXT_STORAGE &&
                    f->values[v->operands[2] - 1].type == XR_LIR_I64;
            if (v->operand_count != 4) return false;
            const XrLirValueData *wire = &f->values[v->operands[3] - 1];
            return v->type == XR_LIR_I64 && v->bits == XR_NATIVE_CALLABLE_NET_TLS_HANDSHAKE &&
                v->source.path && v->source.line && v->source.column &&
                xr_lir_class_storage(m, a) == XR_NATIVE_DECLARATION_NET_CONN_STORAGE &&
                b == XR_LIR_STRING && f->values[v->operands[2] - 1].type == XR_LIR_I64 &&
                wire->type == XR_LIR_ARRAY && wire->array_element == XR_LIR_U8;
        }
        case XR_LIR_NET_CONN_SET_DEADLINE:
            return v->type == XR_LIR_I1 && v->bits == XR_NATIVE_CALLABLE_NET_CONN_SET_DEADLINE &&
                xr_lir_class_storage(m, a) == XR_NATIVE_DECLARATION_NET_CONN_STORAGE &&
                b == XR_LIR_I64 && f->values[v->operands[2] - 1].type == XR_LIR_I64;
        case XR_LIR_NET_CONN_SHUTDOWN:
            return v->type == XR_LIR_I1 && v->bits == XR_NATIVE_CALLABLE_NET_CONN_SHUTDOWN &&
                xr_lir_class_storage(m, a) == XR_NATIVE_DECLARATION_NET_CONN_STORAGE && b == XR_LIR_I64;
        case XR_LIR_NET_UDP_SEND:
            return v->bits == XR_NATIVE_CALLABLE_NET_UDP_SEND && v->type == XR_LIR_I64 &&
                v->source.path && v->source.line && v->source.column &&
                xr_lir_class_storage(m, a) == XR_NATIVE_DECLARATION_NET_CONN_STORAGE &&
                b == XR_LIR_ARRAY && f->values[v->operands[1] - 1].array_element == XR_LIR_U8 &&
                f->values[v->operands[2] - 1].type == XR_LIR_STRING &&
                f->values[v->operands[3] - 1].type == XR_LIR_I64 &&
                f->values[v->operands[4] - 1].type == XR_LIR_I64;
        case XR_LIR_NET_WRITE:
            return (v->bits == XR_NATIVE_CALLABLE_NET_TCP_WRITE || v->bits == XR_NATIVE_CALLABLE_NET_STREAM_WRITE) &&
                v->type == XR_LIR_I64 &&
                v->source.path && v->source.line && v->source.column &&
                xr_lir_class_storage(m, a) == XR_NATIVE_DECLARATION_NET_CONN_STORAGE &&
                b == XR_LIR_ARRAY && f->values[v->operands[1] - 1].array_element == XR_LIR_U8;
        case XR_LIR_NET_READ_INTO: {
            const XrLirValueData *cell = &f->values[v->operands[1] - 1];
            const XrLirInstructionView *origin = xr_lir_internal_value_definition(f, v->operands[1]);
            return v->type == XR_LIR_I64 && (v->bits == XR_NATIVE_CALLABLE_NET_READ_INTO || v->bits == XR_NATIVE_CALLABLE_NET_UDP_RECEIVE) &&
                v->source.path && v->source.line && v->source.column &&
                xr_lir_class_storage(m, a) == XR_NATIVE_DECLARATION_NET_CONN_STORAGE &&
                b == XR_LIR_ARRAY_CELL && cell->array_element == XR_LIR_U8 && origin && origin->op == XR_LIR_CELL_NEW &&
                f->values[v->operands[2] - 1].type == XR_LIR_I64;
        }
        case XR_LIR_NET_TCP_READ_OWNED: case XR_LIR_NET_TLS_READ_OWNED: case XR_LIR_NET_STREAM_READ_OWNED: {
            const uint32_t callable = v->op == XR_LIR_NET_TCP_READ_OWNED ? XR_NATIVE_CALLABLE_NET_TCP_READ_OWNED :
                v->op == XR_LIR_NET_TLS_READ_OWNED ? XR_NATIVE_CALLABLE_NET_TLS_READ_OWNED :
                XR_NATIVE_CALLABLE_NET_STREAM_READ_OWNED;
            return v->bits == callable &&
                v->source.path && v->source.line && v->source.column &&
                xr_lir_class_storage(m, a) == XR_NATIVE_DECLARATION_NET_CONN_STORAGE &&
                b == XR_LIR_I64 && f->values[v->operands[2] - 1].type == XR_LIR_I64 &&
                xr_lir_nullable_array_element(m, v->type) == XR_LIR_U8;
        }
        case XR_LIR_NET_ACCEPT_DEADLINE:
            return b == XR_LIR_I64 && v->type == XR_LIR_I1 && v->bits == XR_NATIVE_CALLABLE_NET_ACCEPT_DEADLINE &&
                xr_lir_class_storage(m, a) == XR_NATIVE_DECLARATION_NET_LISTENER_STORAGE;
        case XR_LIR_CHANNEL_CLOSE: return xr_lir_channel_endpoint(a) && v->type == XR_LIR_UNIT;
        case XR_LIR_CHANNEL_CAPACITY: return xr_lir_channel_endpoint(a) && v->type == XR_LIR_I64;
        case XR_LIR_CHANNEL_IS_CLOSED: return xr_lir_channel_endpoint(a) && v->type == XR_LIR_I1;
        case XR_LIR_ERROR_IS: case XR_LIR_ERROR_NARROW: {
            XrLirType target = (XrLirType)(v->bits >> 32);
            XrLirRecordIdentity identity = {0};
            return a == XR_LIR_ERASED_ERROR &&
                v->type == (v->op == XR_LIR_ERROR_IS ? XR_LIR_I1 : target) &&
                xr_lir_error_sum_identity(m, target, &identity) &&
                xr_lir_error_literal_matches(m, target, (uint32_t)v->bits);
        }
        /* Match the snapshot layout against the nominal error of the observed task. */
        case XR_LIR_ERROR_SNAPSHOT: {
            XrLirRecordIdentity identity = {0};
            return v->type == XR_LIR_ERASED_ERROR && v->bits <= UINT32_MAX &&
                xr_lir_error_sum_identity(m, a, &identity) && !identity.flags &&
                xr_lir_error_literal_matches(m, a, (uint32_t)v->bits);
        }
        case XR_LIR_TASK_ERROR_EXACT:
            return a == XR_LIR_ERASED_ERROR &&
                xr_lir_internal_task_error_projection(m, f, v->operands[0]) == v->type &&
                (xr_lir_fieldless_error(m, v->type, NULL) ? !v->bits :
                    v->bits <= UINT32_MAX && xr_lir_error_literal_matches(m, v->type, (uint32_t)v->bits));
        case XR_LIR_VALUE_RETAIN:
            return v->type == a && (xr_lir_failure_snapshot(a) || xr_lir_iterator_handle(a) || xr_lir_atomic_handle(a) || xr_lir_channel_endpoint(a) || xr_lir_boxed_type(m, a) || xr_lir_cell_value_type(m,a,NULL));
        case XR_LIR_TASK_LOCAL_LOOKUP: return a==v->type && xr_lir_class_payload(m,a,NULL);
        case XR_LIR_TASK_LOCAL_PUSH: return a==b && v->type==XR_LIR_UNIT && xr_lir_class_payload(m,a,NULL);
        case XR_LIR_TASK_LOCAL_POP: return v->type==XR_LIR_UNIT;
        case XR_LIR_CONTEXT_CAPTURE: return v->type==XR_LIR_I64;
        case XR_LIR_CONTEXT_SPREAD: return v->type==XR_LIR_UNIT && xr_lir_context_class(m,a);
        case XR_LIR_CLASS_ADOPT: {
            XrLirTypeView target;
            return v->operand_count == 1 && xr_lir_type_view(m, v->type, &target) == XR_LIR_OK &&
                !xr_lir_class_storage(m, v->type) && !xr_lir_class_storage(m, a) &&
                target.kind == XR_LIR_TYPE_CLASS && xr_lir_type_view(m, a, &target) == XR_LIR_OK &&
                target.kind == XR_LIR_TYPE_CLASS;
        }
        case XR_LIR_CLASS_IS: {
            XrLirTypeView target;
            return v->operand_count == 1 && v->type == XR_LIR_I1 &&
                xr_lir_type_view(m, a, &target) == XR_LIR_OK && target.kind == XR_LIR_TYPE_CLASS &&
                v->bits && xr_lir_type_view(m, (XrLirType)v->bits, &target) == XR_LIR_OK &&
                target.kind == XR_LIR_TYPE_CLASS;
        }
        case XR_LIR_VALUE_DROP:
            return v->type == XR_LIR_UNIT && (xr_lir_failure_snapshot(a) || xr_lir_iterator_handle(a) || xr_lir_atomic_handle(a) || xr_lir_channel_endpoint(a) || xr_lir_boxed_type(m, a) || xr_lir_cell_value_type(m,a,NULL));
        case XR_LIR_PROTECTED_I64_CALL:
            return !v->callee && !v->bits && !v->edge_count &&
                v->source.path && v->source.line && v->source.column && lir_protected_i64_callback(m, a, v->type) &&
                xr_lir_class_storage(m, b) == XR_NATIVE_DECLARATION_PROTECTED_SLOT_STORAGE;
        case XR_LIR_PROTECTED_SLOT_NEW: case XR_LIR_PROTECTED_SLOT_READ: {
            bool create = v->op == XR_LIR_PROTECTED_SLOT_NEW;
            XrLirType payload = create ? a : v->type;
            return !v->callee && !v->bits && !v->edge_count &&
                xr_lir_class_storage(m, create ? v->type : a) == XR_NATIVE_DECLARATION_PROTECTED_SLOT_STORAGE &&
                (payload == XR_LIR_I64 || payload == XR_LIR_STRING || (payload == XR_LIR_ARRAY &&
                    (!create || f->values[v->operands[0] - 1].array_element == XR_LIR_I64)));
        }
        case XR_LIR_RECORD_NEW: case XR_LIR_CLASS_NEW: {
            XrLirType target = v->type;
            if (v->op == XR_LIR_CLASS_NEW &&
                (xr_lir_class_storage(m, target) || !xr_lir_class_payload(m, target, &target))) return false;
            const XrLirRecordField *fields;
            uint32_t count;
            if (xr_lir_aggregate_fields(m, target, &fields, &count) != XR_LIR_OK || count != v->operand_count) return false;
            for (uint32_t n = 0; n < count; ++n) {
                const XrLirValueData *input = &f->values[v->operands[n] - 1];
                if (input->type != fields[n].type || input->array_element != fields[n].array_element) return false;
            }
            return true;
        }
        case XR_LIR_RECORD_FIELD: case XR_LIR_CLASS_FIELD: {
            if (v->op == XR_LIR_CLASS_FIELD && !xr_lir_class_payload(m, a, &a)) return false;
            const XrLirRecordField *fields;
            uint32_t count;
            return xr_lir_aggregate_fields(m, a, &fields, &count) == XR_LIR_OK &&
                v->bits < count && fields[v->bits].type == v->type;
        }
        case XR_LIR_CLASS_ATOMIC_I64_RMW: {
            XrLirType payload;
            const XrLirRecordField *fields;
            uint32_t count;
            uint32_t field = (uint32_t)(v->bits >> 32);
            return v->type == XR_LIR_I64 && b == XR_LIR_I64 && xr_lir_class_rmw_order(v->bits) <= XR_ORDER_SEQ_CST &&
                !f->cleanup_owner && f->parameter_count && f->parameters[0] == v->operands[0] &&
                !lir_consumed_formal(f, v->operands[0]) && xr_lir_class_payload(m, a, &payload) &&
                !xr_lir_class_storage(m, a) && xr_lir_aggregate_fields(m, payload, &fields, &count) == XR_LIR_OK &&
                /* Atomic field replacement has no physical Class write operation. */
                field < count && fields[field].type == XR_LIR_ATOMIC_I64;
        }
        case XR_LIR_CLEANUP_CLASS_BOOL_CLEAR: case XR_LIR_CLEANUP_CLASS_READ_RELEASE:
            return v->type == XR_LIR_UNIT && f->cleanup_owner && f->parameter_count == 1 &&
                v->operands[0] == f->parameters[0] && !lir_consumed_formal(f, v->operands[0]) &&
                xr_lir_class_release_shape(m, a, v->bits, v->op == XR_LIR_CLEANUP_CLASS_READ_RELEASE);
        case XR_LIR_CLASS_REFERENCE_CLEAR:
            return v->type == XR_LIR_UNIT && xr_lir_class_reference_clear_field(m, a, v->bits);
        case XR_LIR_CLASS_SCALAR_WRITE: case XR_LIR_CLASS_STRING_WRITE:
        case XR_LIR_CLASS_ARRAY_WRITE: case XR_LIR_CLASS_ARRAY_PUSH:
        case XR_LIR_CLASS_ARRAY_REPEAT_BYTES: case XR_LIR_CLASS_ARRAY_SET:
        case XR_LIR_CLASS_ARRAY_SHIFT_I64: case XR_LIR_CLASS_ARRAY_PUSH_STATUS:
        case XR_LIR_CHECKED_CLASS_ARRAY_PUSH: case XR_LIR_CHECKED_CLASS_ARRAY_SHIFT_I64: {
            bool status = v->op == XR_LIR_CLASS_ARRAY_PUSH_STATUS;
            bool shift = v->op == XR_LIR_CHECKED_CLASS_ARRAY_SHIFT_I64 || v->op == XR_LIR_CLASS_ARRAY_SHIFT_I64;
            const XrLirType expected_result = status ? XR_LIR_U64 : XR_LIR_UNIT;
            const XrLirRecordField *fields;
            uint32_t count;
            if (!xr_lir_class_payload(m,a,&a) || xr_lir_aggregate_fields(m,a,&fields,&count) != XR_LIR_OK ||
                v->bits >= count || (!shift && v->type != expected_result)) return false;
            const XrLirRecordField *field = &fields[v->bits];
            if (!(field->flags & XR_LIR_RECORD_MUTABLE)) return false;
            if (v->op == XR_LIR_CLASS_SCALAR_WRITE)
                return field->type == b && (xr_lir_class_scalar_field_supported(m, b) || xr_lir_writable_class_map(m, b));
            if (v->op == XR_LIR_CLASS_STRING_WRITE)
                return field->type == b && xr_lir_class_string_field_supported(m, b);
            if (field->type != XR_LIR_ARRAY) return false;
            XrLirType element = field->array_element;
            if (v->op == XR_LIR_CLASS_ARRAY_REPEAT_BYTES)
                return element == XR_LIR_U8 && b == XR_LIR_I64 && f->values[v->operands[2]-1].type == XR_LIR_I64;
            if (v->op == XR_LIR_CLASS_ARRAY_SET)
                return (xr_lir_class_array_set_element_supported(element) || xr_lir_class_record_array_element(m, element)) &&
                    b == XR_LIR_I64 &&
                    f->values[v->operands[2] - 1].type == element;
            if (shift) {
                XrLirTypeView result;
                return element == XR_LIR_I64 && f->parameter_count && v->operands[0] == f->parameters[0] &&
                    !lir_consumed_formal(f, v->operands[0]) &&
                    xr_lir_type_view(m, v->type, &result) == XR_LIR_OK &&
                    result.kind == XR_LIR_TYPE_NULLABLE && result.element == XR_LIR_I64;
            }
            const XrLirValueData *input = &f->values[v->operands[1] - 1];
            if (v->op == XR_LIR_CHECKED_CLASS_ARRAY_PUSH || status)
                return f->parameter_count && v->operands[0] == f->parameters[0] &&
                    !lir_consumed_formal(f, v->operands[0]) && b == XR_LIR_I64 && element == XR_LIR_I64;
            if (v->op == XR_LIR_CLASS_ARRAY_PUSH && xr_lir_class_string_matrix_element(m, element))
                return b == XR_LIR_ARRAY && input->array_element == XR_LIR_STRING;
            if (v->op == XR_LIR_CLASS_ARRAY_PUSH)
                return b == element && (xr_lir_writable_class_array_element_supported(element) ||
                    xr_lir_class_inline_array_element(m, element));
            return (xr_lir_writable_class_array_element_supported(element) || xr_lir_class_replaceable_inline_element(m, element)) &&
                b == XR_LIR_ARRAY && input->array_element == element;
        }
        case XR_LIR_FUNCTION_SCOPE_ENTER:
            return v->type == XR_LIR_FUNCTION_SCOPE && v->operand_count <= 1 &&
                (!v->operand_count || a == XR_LIR_FUNCTION_SCOPE);
        case XR_LIR_FUNCTION_SCOPE_LEAVE: {
            XrLirCallableType signature;
            return a == XR_LIR_FUNCTION_SCOPE && (v->operand_count == 1 ? v->type == XR_LIR_UNIT :
                v->operand_count == 2 && v->type == b && (xr_lir_callable_type_view(m, b, &signature) == XR_LIR_OK ||
                    xr_lir_cell_value_type(m,b,NULL)));
        }
        case XR_LIR_FUNCTION_BIND: {
            XrLirCallableType signature;
            return a == XR_LIR_FUNCTION_SCOPE && v->type == b && v->bits < UINT32_MAX &&
                (xr_lir_callable_type_view(m, b, &signature) == XR_LIR_OK ||
                    xr_lir_cell_value_type(m,b,NULL));
        }
        case XR_LIR_FIXED_ARRAY_NEW: {
            XrLirTypeView shape;
            if (xr_lir_type_view(m, v->type, &shape) != XR_LIR_OK ||
                shape.kind != XR_LIR_TYPE_FIXED_ARRAY ||
                v->operand_count != shape.count) return false;
            for (uint32_t p = 0; p < v->operand_count; ++p)
                if (f->values[v->operands[p] - 1].type != shape.element) return false;
            return true;
        }
        case XR_LIR_FIXED_ARRAY_GET: case XR_LIR_FIXED_ARRAY_UPDATE: {
            XrLirTypeView shape;
            if (b != XR_LIR_I64 || xr_lir_type_view(m, a, &shape) != XR_LIR_OK ||
                shape.kind != XR_LIR_TYPE_FIXED_ARRAY) return false;
            if (v->op == XR_LIR_FIXED_ARRAY_GET) return v->type == shape.element;
            return v->type == a && f->values[v->operands[2] - 1].type == shape.element;
        }
        case XR_LIR_SUM_NEW: {
            const XrLirRecordField *fields = NULL; uint32_t field_count = 0;
            const XrLirSumVariant *variants = NULL; uint32_t variant_count = 0;
            if (!xr_lir_sum_variants(m, v->type, &fields, &field_count, &variants, &variant_count) ||
                v->bits >= variant_count) return false;
            const XrLirSumVariant *variant = &variants[v->bits];
            if (v->operand_count != variant->field_count) return false;
            XrLirType task_error = xr_lir_internal_task_result_error(m, v->type);
            if (xr_lir_internal_task_result(m, v->type) && v->bits == XR_XIR_TASK_RESULT_ERROR) {
                XrLirType member = xr_lir_internal_task_error_projection(m, f, v->operands[0]);
                uint32_t ordinal;
                if (!member || !task_error || (member != task_error &&
                    !xr_lir_sum_widen_variant(m, member, task_error, 0, &ordinal))) return false;
            }
            for (uint32_t n = 0; n < variant->field_count; ++n) {
                const XrLirValueData *input = &f->values[v->operands[n] - 1];
                XrLirRecordField field = fields[variant->field_begin + n];
                XrLirCallableType signature;
                if (field.type >= XR_LIR_TYPE_COUNT && xr_lir_callable_type_view(m, field.type, &signature) == XR_LIR_OK &&
                    (variant->field_count != 1 || !xr_lir_internal_callable_persistent(m, f, v->operands[n])))
                    return false;
                if (field.type == XR_LIR_JSON_CONTAINER) {
                    if (!xr_lir_json_scalar_type(m, v->type)) return false;
                    if (v->bits == XR_XIR_JSON_ARRAY_ARM) {
                        if (input->type != XR_LIR_ARRAY || input->array_element != v->type) return false;
                    } else if (v->bits != XR_XIR_JSON_OBJECT_ARM || input->array_element ||
                        xr_lir_json_map_element(m, input->type) != v->type) return false;
                } else if (input->type != field.type || input->array_element != field.array_element) return false;
            }
            return true;
        }
        case XR_LIR_SUM_WIDEN: {
            /* A member enters its variant; a smaller union maps every variant. */
            uint32_t variant = 0;
            if (v->operand_count != 1 || v->bits || a == v->type || xr_lir_json_scalar_type(m, v->type) ||
                f->values[v->operands[0] - 1].array_element) return false;
            if (!xr_lir_error_union(m, a)) return xr_lir_sum_widen_variant(m, a, v->type, 0, &variant);
            const XrLirRecordField *fields = NULL; uint32_t field_count = 0;
            const XrLirSumVariant *variants = NULL; uint32_t variant_count = 0;
            if (!xr_lir_sum_variants(m, a, &fields, &field_count, &variants, &variant_count)) return false;
            for (uint32_t n = 0; n < variant_count; ++n)
                if (!xr_lir_sum_widen_variant(m, a, v->type, n, &variant)) return false;
            return true;
        }
        case XR_LIR_SUM_TAG: {
            const XrLirRecordField *fields = NULL; uint32_t field_count = 0;
            const XrLirSumVariant *variants = NULL; uint32_t variant_count = 0;
            return v->operand_count == 1 && v->type == XR_LIR_I64 &&
                xr_lir_sum_variants(m, a, &fields, &field_count, &variants, &variant_count);
        }
        case XR_LIR_SUM_GET: case XR_LIR_SUM_TAKE: {
            const XrLirRecordField *fields = NULL; uint32_t field_count = 0;
            const XrLirSumVariant *variants = NULL; uint32_t variant_count = 0;
            if (v->operand_count != 1 || (v->op == XR_LIR_SUM_TAKE && v->type != XR_LIR_STRING) ||
                !xr_lir_sum_variants(m, a, &fields, &field_count, &variants, &variant_count) ||
                v->bits >= field_count) return false;
            if (fields[v->bits].type != XR_LIR_JSON_CONTAINER) return fields[v->bits].type == v->type;
            if (!xr_lir_json_scalar_type(m, a) || v->op != XR_LIR_SUM_GET) return false;
            return v->bits == XR_XIR_JSON_ARRAY_ARM - 1 ? v->type == XR_LIR_ARRAY :
                v->bits == XR_XIR_JSON_OBJECT_ARM - 1 && xr_lir_json_map_element(m, v->type) == a;
        }
        case XR_LIR_CONST:
            return lir_constant_valid(v->type, v->bits);
        case XR_LIR_NULLABLE_NONE: {
            XrLirTypeView shape;
            return xr_lir_type_view(m, v->type, &shape) == XR_LIR_OK && shape.kind == XR_LIR_TYPE_NULLABLE;
        }
        case XR_LIR_NULLABLE_SOME: {
            XrLirTypeView shape;
            return xr_lir_type_view(m, v->type, &shape) == XR_LIR_OK && shape.kind == XR_LIR_TYPE_NULLABLE &&
                (shape.element == XR_LIR_UNIT ? v->operand_count == 0 : v->operand_count == 1 && a == shape.element &&
                    (a != XR_LIR_ARRAY || f->values[v->operands[0] - 1].array_element ==
                        xr_lir_nullable_array_element(m, v->type)));
        }
        case XR_LIR_NULLABLE_IS_SOME: case XR_LIR_NULLABLE_UNWRAP: {
            XrLirTypeView shape;
            return xr_lir_type_view(m, a, &shape) == XR_LIR_OK && shape.kind == XR_LIR_TYPE_NULLABLE &&
                v->type == (v->op == XR_LIR_NULLABLE_IS_SOME ? XR_LIR_I1 : shape.element);
        }
        case XR_LIR_CLASS_CELL_DROP:
            return v->type == XR_LIR_UNIT && xr_lir_class_ref_payload(m, a);
        case XR_LIR_CELL_NEW: {
            if (xr_lir_class_ref_payload(m, v->type))
                return a == xr_lir_class_ref_payload(m, v->type);
            XrLirCellType cell;
            if (xr_lir_cell_type_view(m, v->type, &cell) == XR_LIR_OK)
                return (cell.payload == XR_LIR_I64 || cell.payload == XR_LIR_MAP_STRING_I64) && a == cell.payload;
            return (v->type == XR_LIR_I64_CELL && a == XR_LIR_I64) ||
                (v->type == XR_LIR_STRING_CELL && a == XR_LIR_STRING) ||
                (v->type == XR_LIR_MAP_STRING_I64_CELL && a == XR_LIR_MAP_STRING_I64) ||
                (v->type == XR_LIR_MAP_JSON_CELL && xr_lir_json_map_element(m, a)) ||
                xr_lir_local_map_binding_payload(m, v->type) == a ||
                (v->type == XR_LIR_SET_I64_CELL && a == XR_LIR_SET_I64) ||
                (v->type == XR_LIR_ARRAY_CELL && a == XR_LIR_ARRAY);
        }
        case XR_LIR_CELL_READ: {
            XrLirCellType cell;
            if (xr_lir_cell_type_view(m, a, &cell) == XR_LIR_OK)
                return (cell.payload == XR_LIR_I64 || cell.payload == XR_LIR_MAP_STRING_I64) && v->type == cell.payload;
            XrLirType class = xr_lir_class_ref_payload(m, a);
            if (class) return v->type == class;
            return (v->type == XR_LIR_I64 && (a == XR_LIR_I64_CELL || a == XR_LIR_I64_REF)) ||
                (v->type == XR_LIR_STRING && a == XR_LIR_STRING_CELL) ||
                (v->type == XR_LIR_MAP_STRING_I64 && a == XR_LIR_MAP_STRING_I64_CELL) ||
                (a == XR_LIR_MAP_JSON_CELL && xr_lir_json_map_element(m, v->type)) ||
                xr_lir_local_map_binding_payload(m, a) == v->type ||
                (v->type == XR_LIR_SET_I64 && a == XR_LIR_SET_I64_CELL) ||
                (v->type == XR_LIR_ARRAY && a == XR_LIR_ARRAY_CELL);
        }
        case XR_LIR_CELL_WRITE: {
            XrLirCellType cell;
            if (xr_lir_cell_type_view(m, a, &cell) == XR_LIR_OK)
                return (cell.payload == XR_LIR_I64 || cell.payload == XR_LIR_MAP_STRING_I64) &&
                    b == cell.payload && v->type == XR_LIR_UNIT;
            XrLirType class = xr_lir_class_ref_payload(m, a);
            if (class) return b == class && v->type == XR_LIR_UNIT &&
                (!f->values[v->operands[1] - 1].parameter || f->values[v->operands[1] - 1].block);
            return v->type == XR_LIR_UNIT && (((a == XR_LIR_I64_CELL || a == XR_LIR_I64_REF) && b == XR_LIR_I64) ||
                (a == XR_LIR_STRING_CELL && b == XR_LIR_STRING) ||
                (a == XR_LIR_MAP_STRING_I64_CELL && b == XR_LIR_MAP_STRING_I64) ||
                (a == XR_LIR_MAP_JSON_CELL && xr_lir_json_map_element(m, b)) ||
                xr_lir_local_map_binding_payload(m, a) == b ||
                (a == XR_LIR_SET_I64_CELL && b == XR_LIR_SET_I64) ||
                (a == XR_LIR_ARRAY_CELL && b == XR_LIR_ARRAY));
        }
        case XR_LIR_CLASS_REF_STATE: {
            XrLirType class = xr_lir_class_ref_payload(m, v->type);
            return class && a == XR_LIR_STATE_REF && f->values[v->operands[0] - 1].state_reference.mutable &&
                f->values[v->operands[0] - 1].state_reference.payload == class;
        }
        case XR_LIR_SET_NEW:return v->type==XR_LIR_SET_I64;
        case XR_LIR_SET_LEN:return v->type==XR_LIR_I64 && a==XR_LIR_SET_I64;
        case XR_LIR_SET_CONTAINS:return v->type==XR_LIR_I1 && a==XR_LIR_SET_I64 && b==XR_LIR_I64;
        case XR_LIR_SET_DISPLAY:return v->type==XR_LIR_STRING && a==XR_LIR_SET_I64;
        case XR_LIR_SET_ADD:case XR_LIR_SET_REMOVE:
            return v->type==(XrLirType)(v->op==XR_LIR_SET_ADD?XR_LIR_UNIT:XR_LIR_I1) &&
                (a==XR_LIR_SET_I64_CELL || a==XR_LIR_SET_I64_REF) && b==XR_LIR_I64;
        case XR_LIR_SET_CLEAR:return v->type==XR_LIR_UNIT && (a==XR_LIR_SET_I64_CELL || a==XR_LIR_SET_I64_REF);
        case XR_LIR_SET_RETAIN:return v->type==XR_LIR_SET_I64 && a==XR_LIR_SET_I64;
        case XR_LIR_SET_DROP:return v->type==XR_LIR_UNIT && a==XR_LIR_SET_I64;
        case XR_LIR_SET_CELL_DROP:return v->type==XR_LIR_UNIT && a==XR_LIR_SET_I64_CELL;
        case XR_LIR_SET_BORROW:return v->type==XR_LIR_SET_I64_REF && (a==XR_LIR_SET_I64_CELL ||
            (a==XR_LIR_STATE_REF && f->values[v->operands[0]-1].state_reference.payload==XR_LIR_SET_I64 && f->values[v->operands[0]-1].state_reference.mutable));
        case XR_LIR_SET_REF_READ:return v->type==XR_LIR_SET_I64 && a==XR_LIR_SET_I64_REF;
        case XR_LIR_SET_REF_WRITE:return v->type==XR_LIR_UNIT && a==XR_LIR_SET_I64_REF && b==XR_LIR_SET_I64;
        case XR_LIR_MAP_RETAIN: return v->type == a && xr_lir_map_element(a);
        case XR_LIR_MAP_DROP: return v->type == XR_LIR_UNIT && xr_lir_map_element(a);
        case XR_LIR_MAP_CELL_DROP: return v->type == XR_LIR_UNIT && xr_lir_map_local_cell(m, a);
        case XR_LIR_MAP_BORROW: {
            XrLirCellType cell;
            return v->type == XR_LIR_MAP_STRING_I64_REF && (a == XR_LIR_MAP_STRING_I64_CELL ||
                (xr_lir_cell_type_view(m, a, &cell) == XR_LIR_OK && cell.payload == XR_LIR_MAP_STRING_I64) ||
                (a == XR_LIR_STATE_REF && f->values[v->operands[0] - 1].state_reference.payload == XR_LIR_MAP_STRING_I64 &&
                 f->values[v->operands[0] - 1].state_reference.mutable));
        }
        case XR_LIR_MAP_REF_READ: return v->type == XR_LIR_MAP_STRING_I64 && a == XR_LIR_MAP_STRING_I64_REF;
        case XR_LIR_MAP_REF_WRITE:
            return v->type == XR_LIR_UNIT && a == XR_LIR_MAP_STRING_I64_REF && b == XR_LIR_MAP_STRING_I64;
        case XR_LIR_ARRAY_RETAIN: return v->type == XR_LIR_ARRAY && a == XR_LIR_ARRAY;
        case XR_LIR_ARRAY_DROP: return v->type == XR_LIR_UNIT && a == XR_LIR_ARRAY;
        case XR_LIR_ARRAY_CELL_DROP: return v->type == XR_LIR_UNIT && a == XR_LIR_ARRAY_CELL;
        case XR_LIR_ARRAY_BORROW:
            return v->type == XR_LIR_ARRAY_REF && (a == XR_LIR_ARRAY_CELL ||
                (a == XR_LIR_STATE_REF && f->values[v->operands[0] - 1].state_reference.payload == XR_LIR_ARRAY &&
                 f->values[v->operands[0] - 1].state_reference.mutable &&
                 !xr_lir_internal_state_byte_sender_array(m, f->values[v->operands[0] - 1].state_reference.array_element,
                    true)));
        case XR_LIR_ARRAY_REF_READ: return v->type == XR_LIR_ARRAY && a == XR_LIR_ARRAY_REF;
        case XR_LIR_ARRAY_REF_WRITE:
            return v->type == XR_LIR_UNIT && a == XR_LIR_ARRAY_REF && b == XR_LIR_ARRAY;
        case XR_LIR_STRING_I64:
            return v->type == XR_LIR_STRING && a == XR_LIR_I64;
        case XR_LIR_STRING_F64:
            return v->type == XR_LIR_STRING && a == XR_LIR_F64;
        case XR_LIR_STRING_RUNE:
            return v->type == XR_LIR_STRING && a == XR_LIR_RUNE;
        case XR_LIR_RUNE_FROM_I64:
            return v->type == XR_LIR_RUNE && a == XR_LIR_I64;
        case XR_LIR_RUNE_IS_LETTER:
        case XR_LIR_RUNE_IS_NUMBER:
        case XR_LIR_RUNE_IS_ALPHANUMERIC:
        case XR_LIR_RUNE_IS_WHITESPACE:
            return v->type == XR_LIR_I1 && a == XR_LIR_RUNE;
        case XR_LIR_RUNE_ORDINAL:
            return a == XR_LIR_RUNE && (v->type == XR_LIR_I64 || v->type == XR_LIR_U32);
        case XR_LIR_STRING_CONCAT:
            return v->type == XR_LIR_STRING && a == XR_LIR_STRING && b == XR_LIR_STRING;
        case XR_LIR_STRING_REPLACE:
            return v->type == XR_LIR_STRING && v->operand_count == 3 && a == XR_LIR_STRING &&
                b == XR_LIR_STRING && f->values[v->operands[2] - 1].type == XR_LIR_STRING && v->bits <= 1;
        case XR_LIR_STRING_SLICE:
            return v->type == XR_LIR_STRING && a == XR_LIR_STRING && b == XR_LIR_I64 &&
                f->values[v->operands[2] - 1].type == XR_LIR_I64;
        case XR_LIR_STRING_INDEX_OF:
            return v->type == XR_LIR_I64 && a == XR_LIR_STRING && b == XR_LIR_STRING &&
                f->values[v->operands[2] - 1].type == XR_LIR_I64;
        case XR_LIR_STRING_ORDER:
            return v->type == XR_LIR_I1 && v->operand_count == 2 && a == XR_LIR_STRING &&
                b == XR_LIR_STRING && v->predicate >= XR_LIR_LT && v->predicate <= XR_LIR_GE;
        case XR_LIR_STRING_LAST_INDEX_OF:
            return v->type == XR_LIR_I64 && v->operand_count == 2 && a == XR_LIR_STRING && b == XR_LIR_STRING;
        case XR_LIR_STRING_TEST:
            return v->type == XR_LIR_I1 && v->operand_count == 2 && a == XR_LIR_STRING &&
                b == XR_LIR_STRING && v->bits <= 2;
        case XR_LIR_UNICODE_PROPERTY_ID:
            return a == XR_LIR_STRING && v->type == XR_LIR_I64;
        case XR_LIR_UNICODE_HAS_PROPERTY:
            return a == XR_LIR_I64 && b == XR_LIR_I64 && v->type == XR_LIR_I1;
        case XR_LIR_ASSERT_CONDITION:
            return v->type == XR_LIR_UNIT && a == XR_LIR_I1 && b == XR_LIR_STRING;
        case XR_LIR_STRING_RETAIN:
            return v->type == XR_LIR_STRING && a == XR_LIR_STRING;
        case XR_LIR_HOST_PATH_BOOL: {
            uint32_t paths = v->bits <= UINT32_MAX ? xr_native_blocking_path_count((uint32_t)v->bits) : 0;
            return paths && v->operand_count == paths && v->type == XR_LIR_I1 &&
                a == XR_LIR_STRING && (paths == 1 || b == XR_LIR_STRING);
        }
        case XR_LIR_HOST_FILE_OPEN_WRITE: case XR_LIR_HOST_PATH_CLASS: {
            XrLirTypeView shape;
            bool writing = v->op == XR_LIR_HOST_FILE_OPEN_WRITE;
            if (a != XR_LIR_STRING || v->bits > UINT32_MAX) return false;
            uint32_t id = (uint32_t)v->bits;
            uint32_t storage = writing ? XR_NATIVE_DECLARATION_FILE_STORAGE : xr_native_host_path_result_class(id);
            return storage && (!writing || (b == XR_LIR_I1 && xr_native_host_shape(id) == XR_NATIVE_HOST_FILE_OPEN_WRITE)) &&
                xr_lir_type_view(m, v->type, &shape) == XR_LIR_OK && shape.kind == XR_LIR_TYPE_NULLABLE &&
                xr_lir_class_storage(m, shape.element) == storage;
        }
        case XR_LIR_HOST_FILE_READ:
            return xr_lir_class_storage(m, a) == XR_NATIVE_DECLARATION_FILE_STORAGE &&
                b == XR_LIR_I64 && v->bits <= UINT32_MAX &&
                xr_native_host_shape((uint32_t)v->bits) == XR_NATIVE_HOST_FILE_READ &&
                xr_lir_nullable_array_element(m, v->type) == XR_LIR_U8;
        case XR_LIR_HOST_STRING_QUERY:
            return v->type == XR_LIR_STRING && v->bits <= UINT32_MAX &&
                xr_native_host_shape((uint32_t)v->bits) == XR_NATIVE_HOST_OWNED_STRING_QUERY;
        case XR_LIR_HOST_PIPE_OPEN: case XR_LIR_CHECKED_PIPE_OPEN: case XR_LIR_CHECKED_EXEC_PIPE_OPEN: {
            XrLirTypeView optional, pair;
            const XrLirRecordField *fields = NULL;
            uint32_t count = 0;
            return v->bits == (v->op == XR_LIR_CHECKED_EXEC_PIPE_OPEN ?
                    XR_NATIVE_CALLABLE_OS_EXEC_PIPE_OPEN : XR_NATIVE_CALLABLE_SYS_PIPE_OPEN) &&
                xr_lir_type_view(m, v->type, &optional) == XR_LIR_OK && optional.kind == XR_LIR_TYPE_NULLABLE &&
                xr_lir_type_view(m, optional.element, &pair) == XR_LIR_OK && pair.kind == XR_LIR_TYPE_TUPLE &&
                xr_lir_aggregate_fields(m, optional.element, &fields, &count) == XR_LIR_OK &&
                count == 2 && fields[0].type == XR_LIR_I64 && fields[1].type == XR_LIR_I64;
        }
        case XR_LIR_HOST_PIPE_CLOSE:
            return a == XR_LIR_I64 && v->type == XR_LIR_I1 &&
                (((v->bits == XR_NATIVE_CALLABLE_SYS_PIPE_CLOSE ||
                   v->bits == XR_NATIVE_CALLABLE_OS_EXEC_PIPE_CLOSE_WRITE) && v->operand_count == 1) ||
                 (v->bits == XR_NATIVE_CALLABLE_OS_EXEC_PIPE_CLOSE && v->operand_count == 2 && b == XR_LIR_I64));
        case XR_LIR_HOST_ONCE_GATE:
            return !f->cleanup_owner && v->bits == XR_NATIVE_CALLABLE_SYS_ONCE_GATE &&
                v->type == XR_LIR_ATOMIC_BOOL;
        case XR_LIR_HOST_ONCE_ACQUIRE:
            return !f->cleanup_owner && v->bits == XR_NATIVE_CALLABLE_SYS_ONCE_ACQUIRE &&
                a == XR_LIR_ATOMIC_BOOL && v->type == XR_LIR_UNIT;
        case XR_LIR_HOST_PIPE_READ:
            return v->bits == XR_NATIVE_CALLABLE_SYS_PIPE_READ && a == XR_LIR_I64 && b == XR_LIR_I64 &&
                xr_lir_nullable_array_element(m, v->type) == XR_LIR_U8;
        case XR_LIR_CHECKED_PIPE_READ:
            return !f->cleanup_owner && !v->bits && v->source.path_length && v->source.line && v->source.column &&
                a == XR_LIR_I64 && b == XR_LIR_I64 && xr_lir_nullable_array_element(m, v->type) == XR_LIR_U8;
        case XR_LIR_CHECKED_PROCESS_WAIT:
            return !f->cleanup_owner && !v->bits && v->source.path_length && v->source.line && v->source.column &&
                v->type == XR_LIR_I64 && xr_lir_sys_process_class(m, a);
        case XR_LIR_HOST_PIPE_WRITE:
            return v->bits == XR_NATIVE_CALLABLE_SYS_PIPE_WRITE && a == XR_LIR_I64 && b == XR_LIR_ARRAY &&
                f->values[v->operands[1] - 1].array_element == XR_LIR_U8 && v->type == XR_LIR_I64;
        case XR_LIR_HOST_IDENTITY_QUERY: {
            XrLirTypeView shape;
            return v->bits <= UINT32_MAX &&
                xr_native_host_shape((uint32_t)v->bits) == XR_NATIVE_HOST_IDENTITY_QUERY &&
                xr_lir_type_view(m, v->type, &shape) == XR_LIR_OK &&
                shape.kind == XR_LIR_TYPE_NULLABLE && shape.element == XR_LIR_I64;
        }
        case XR_LIR_HOST_PROCESS_TRY_WAIT: {
            XrLirTypeView shape;
            return !f->cleanup_owner && v->bits == XR_NATIVE_CALLABLE_SYS_PROCESS_TRY_WAIT && a == XR_LIR_I64 &&
                xr_lir_type_view(m, v->type, &shape) == XR_LIR_OK &&
                shape.kind == XR_LIR_TYPE_NULLABLE && shape.element == XR_LIR_I64;
        }
        case XR_LIR_HOST_LOAD_AVERAGE:
            return v->bits == XR_NATIVE_CALLABLE_OS_LOADAVG &&
                xr_lir_nullable_array_element(m, v->type) == XR_LIR_F64;
        case XR_LIR_HOST_PROCESS_SIGNAL:
            return a == XR_LIR_I64 && b == XR_LIR_I64 && v->type == XR_LIR_I1 &&
                v->bits == XR_NATIVE_CALLABLE_OS_KILL;
        case XR_LIR_HOST_EXEC_SHELL_SPAWN:
            return !f->cleanup_owner && v->bits == XR_NATIVE_CALLABLE_OS_EXEC_SHELL_SPAWN &&
                v->type == XR_LIR_I64 && a == XR_LIR_STRING && b == XR_LIR_I64 &&
                f->values[v->operands[2] - 1].type == XR_LIR_I64;
        case XR_LIR_HOST_PROCESS_SPAWN: {
            if (f->cleanup_owner || v->bits != XR_NATIVE_CALLABLE_SYS_PROCESS_SPAWN || v->type != XR_LIR_I64 ||
                a != XR_LIR_STRING || b != XR_LIR_ARRAY || f->values[v->operands[1] - 1].array_element != XR_LIR_STRING ||
                f->values[v->operands[8] - 1].type != XR_LIR_I1) return false;
            for (uint32_t p = 2; p < 8; ++p) {
                XrLirType type = f->values[v->operands[p] - 1].type;
                XrLirTypeView optional;
                if (xr_lir_type_view(m, type, &optional) != XR_LIR_OK || optional.kind != XR_LIR_TYPE_NULLABLE)
                    return false;
                if (p == 2 && optional.element != XR_LIR_STRING) return false;
                if (p > 2 && p < 5 && xr_lir_nullable_array_element(m, type) != XR_LIR_STRING) return false;
                if (p >= 5 && optional.element != XR_LIR_I64) return false;
            }
            return true;
        }
        case XR_LIR_HOST_PROCESS_EXIT:
            return a == XR_LIR_I64 && v->type == XR_LIR_UNIT && !v->result;
        case XR_LIR_HOST_ENVIRONMENT_EDIT: {
            const uint32_t arity = v->bits <= UINT32_MAX ?
                xr_native_host_environment_edit_arity((uint32_t)v->bits) : 0;
            return !f->cleanup_owner && arity && v->operand_count == arity && v->type == XR_LIR_I1 &&
                a == XR_LIR_STRING && (arity == 1 || b == XR_LIR_STRING);
        }
        case XR_LIR_HOST_CHDIR:
            return !f->cleanup_owner && v->bits == XR_NATIVE_CALLABLE_IO_CHDIR && v->type == XR_LIR_I1 &&
                xr_lir_host_path_class(m, a);
        case XR_LIR_HOST_CHMOD:
            return !f->cleanup_owner && v->bits == XR_NATIVE_CALLABLE_IO_CHMOD && v->type == XR_LIR_I1 &&
                xr_lir_host_path_class(m, a) && b == XR_LIR_I64;
        case XR_LIR_HOST_ENVIRONMENT_SNAPSHOT:
            return !f->cleanup_owner && v->bits == XR_NATIVE_CALLABLE_OS_ENVIRON_BLOCK && v->type == XR_LIR_ARRAY &&
                (!v->result || (v->result <= f->value_count && f->values[v->result - 1].array_element == XR_LIR_STRING));
        case XR_LIR_HOST_OPTIONAL_STRING_QUERY: {
            XrLirTypeView shape;
            const uint32_t operands = v->bits == XR_NATIVE_CALLABLE_OS_GETENV ? 1u : 0u;
            return v->operand_count == operands && (!operands || a == XR_LIR_STRING) && v->bits <= UINT32_MAX &&
                xr_native_host_shape((uint32_t)v->bits) == XR_NATIVE_HOST_OPTIONAL_STRING_QUERY &&
                xr_lir_type_view(m, v->type, &shape) == XR_LIR_OK &&
                shape.kind == XR_LIR_TYPE_NULLABLE && shape.element == XR_LIR_STRING;
        }
        case XR_LIR_HOST_TEXT_RESULT: {
            XrLirTypeView shape;
            return a == XR_LIR_STRING && v->bits <= UINT32_MAX &&
                xr_native_host_shape((uint32_t)v->bits) == XR_NATIVE_HOST_TEXT_RESULT &&
                xr_lir_type_view(m, v->type, &shape) == XR_LIR_OK &&
                shape.kind == XR_LIR_TYPE_NULLABLE &&
                ((v->bits == XR_NATIVE_CALLABLE_IO_MAKE_TEMP_DIR || v->bits == XR_NATIVE_CALLABLE_IO_MAKE_TEMP_FILE) ?
                    xr_lir_host_path_class(m, shape.element) :
                    shape.element == XR_LIR_STRING);
        }
        case XR_LIR_HOST_DIRECTORY: {
            if (v->bits > UINT32_MAX || xr_native_host_shape((uint32_t)v->bits) != XR_NATIVE_HOST_DIRECTORY)
                return false;
            switch ((uint32_t)v->bits) {
            case XR_NATIVE_CALLABLE_IO_DIR_OPEN: return a == XR_LIR_STRING && v->type == XR_LIR_I64;
            case XR_NATIVE_CALLABLE_IO_DIR_CLOSE: return a == XR_LIR_I64 && v->type == XR_LIR_I1;
            case XR_NATIVE_CALLABLE_IO_DIR_NEXT: {
                XrLirTypeView shape;
                return a == XR_LIR_I64 && xr_lir_type_view(m, v->type, &shape) == XR_LIR_OK &&
                    shape.kind == XR_LIR_TYPE_NULLABLE && shape.element == XR_LIR_STRING;
            }
            default: return false;
            }
        }
        case XR_LIR_HOST_DIRECTORY_CLEANUP_CLOSE:
        case XR_LIR_HOST_DIRECTORY_CLEANUP_POLL:
            return v->type == XR_LIR_UNIT && v->source.path && v->source.path_length &&
                v->source.line && v->source.column &&
                (v->op == XR_LIR_HOST_DIRECTORY_CLEANUP_CLOSE ? f->cleanup_owner && a == XR_LIR_I64 :
                    !f->cleanup_owner);
        case XR_LIR_HOST_PIPE_CLEANUP_CLOSE:
            return v->type == XR_LIR_UNIT && f->cleanup_owner && a == XR_LIR_I64 && b == XR_LIR_I64 &&
                v->source.path && v->source.path_length && v->source.line && v->source.column;
        case XR_LIR_HOST_PIPE_CLEANUP_FINISH:
            return v->type == XR_LIR_UNIT && !f->cleanup_owner;
        case XR_LIR_CHECKED_EMPTY_ARRAY: return v->type == XR_LIR_ARRAY;
        case XR_LIR_CHECKED_ARRAY_PUSH:
            return v->type == XR_LIR_U64 && a == XR_LIR_ARRAY_CELL && b == XR_LIR_STRING &&
                f->values[v->operands[0] - 1].array_element == XR_LIR_STRING;
        case XR_LIR_CHECKED_DIRECT_CALL: {
            if (v->type != XR_LIR_UNIT || !v->callee || v->callee > m->function_count ||
                !f->parameter_count || v->operands[0] != f->parameters[0] ||
                lir_consumed_formal(f, v->operands[0])) return false;
            const XrLirFunctionData *target = &m->functions[v->callee - 1];
            return target->kind == XR_LIR_FUNCTION_DEFINITION && !target->error &&
                !target->has_cleanups && !target->cleanup_owner && !target->closure.callable &&
                !target->consumed_parameter_count && target->parameter_count == 1 &&
                target->parameter_types[0] == a && target->result == XR_LIR_U64 &&
                xr_lir_class_payload(m, a, NULL);
        }
        case XR_LIR_CHECKED_PIPE_CALL: {
            if (!v->callee || v->callee > m->function_count || !v->source.path || !v->source.path_length ||
                !v->source.line || !v->source.column) return false;
            const XrLirFunctionData *target = &m->functions[v->callee - 1];
            if (target->kind != XR_LIR_FUNCTION_DEFINITION || target->parameter_count != v->operand_count ||
                target->error || target->result != v->type) return false;
            return v->operand_count == 2 ? a == XR_LIR_I64 && b == XR_LIR_I64 && xr_lir_sys_pipe_class(m, v->type) :
                !v->operand_count && lir_pipe_call_class(m, v->type) != XR_LIR_TYPE_INVALID;
        }
        case XR_LIR_CHECKED_EXEC_SPAWN: {
            if (!v->callee || v->callee > m->function_count || !v->source.path_length || !v->source.line ||
                !v->source.column || a != XR_LIR_STRING || b != XR_LIR_I64 ||
                f->values[v->operands[2] - 1].type != XR_LIR_I64 || !lir_exec_spawn_result(m, v->type)) return false;
            const XrLirFunctionData *target = &m->functions[v->callee - 1];
            return target->kind == XR_LIR_FUNCTION_DEFINITION && target->parameter_count == 3 &&
                target->parameter_types[0] == XR_LIR_STRING && target->parameter_types[1] == XR_LIR_I64 &&
                target->parameter_types[2] == XR_LIR_I64 && !target->consumed_parameter_count &&
                !target->error && target->result == v->type;
        }
        case XR_LIR_CHECKED_NULLABLE_I64_UNWRAP:
            return v->type == XR_LIR_I64 && xr_lir_internal_optional_i64_field(m, a);
        case XR_LIR_CHECKED_CAPTURE_NEW:
            if (v->operand_count == 2)
                return xr_lir_capture_class(m, v->type) && a == XR_LIR_ARRAY && b == XR_LIR_I1 &&
                    f->values[v->operands[0] - 1].array_element == XR_LIR_U8;
            return v->operand_count == 5 && xr_lir_exec_result_class(m, v->type) && a == XR_LIR_ARRAY &&
                b == XR_LIR_ARRAY && f->values[v->operands[0] - 1].array_element == XR_LIR_U8 &&
                f->values[v->operands[1] - 1].array_element == XR_LIR_U8 &&
                f->values[v->operands[2] - 1].type == XR_LIR_I64 &&
                f->values[v->operands[3] - 1].type == XR_LIR_I1 && f->values[v->operands[4] - 1].type == XR_LIR_I1;
        case XR_LIR_CHECKED_CAPTURE_BYTE:
            return v->type == XR_LIR_U8 && a == XR_LIR_ARRAY && b == XR_LIR_I64 &&
                f->values[v->operands[0] - 1].array_element == XR_LIR_U8;
        case XR_LIR_CHECKED_CAPTURE_EMPTY: return v->type == XR_LIR_ARRAY;
        case XR_LIR_CHECKED_CAPTURE_PUSH:
            return v->type == XR_LIR_UNIT && a == XR_LIR_ARRAY_CELL && b == XR_LIR_U8 &&
                f->values[v->operands[0] - 1].array_element == XR_LIR_U8;
        case XR_LIR_MANAGED_FAILURE:
            return v->type == XR_LIR_UNIT && a == XR_LIR_U64 && v->bits <= XR_LIR_MANAGED_PIPE_READ &&
                (v->operand_count == 1 || (!v->bits && v->operand_count == 2 && b == XR_LIR_U64));
        case XR_LIR_HOST_DIRECTORY_FRAME: return v->type == XR_LIR_UNIT;
        case XR_LIR_HOST_DIRECTORY_NEXT_CHECKED:
            return a == XR_LIR_I64 && lir_directory_string_result(m, v->type) &&
                (lir_directory_loop_result(m, f->result) || v->type == f->result);
        case XR_LIR_HOST_DIRECTORY_CLOSE_CHECKED:
            return v->type == XR_LIR_U64 && a == XR_LIR_I64 &&
                (v->operand_count == 1 || (v->operand_count == 2 && b == XR_LIR_U64)) &&
                v->bits && v->bits <= m->function_count;
        case XR_LIR_HOST_DIRECTORY_RETURN_GUARD:
            if (v->type != XR_LIR_UNIT) return false;
            if (v->operand_count == 1) return lir_directory_loop_result(m, f->result) && a == XR_LIR_U64;
            return v->operand_count == 2 && b == XR_LIR_U64 &&
                (lir_directory_array_result(m, f->result) ?
                    a == XR_LIR_ARRAY_CELL && f->values[v->operands[0] - 1].array_element == XR_LIR_STRING :
                    a == f->result);
        case XR_LIR_HOST_DIRECTORY_FAIL:
            return v->type == XR_LIR_UNIT && a == XR_LIR_U64 && b == XR_LIR_U64;
        case XR_LIR_HOST_FILE_STANDARD:
            return a == XR_LIR_I64 && xr_lir_class_storage(m, v->type) == XR_NATIVE_DECLARATION_FILE_STORAGE &&
                v->bits <= UINT32_MAX && xr_native_host_shape((uint32_t)v->bits) == XR_NATIVE_HOST_FILE_STANDARD;
        case XR_LIR_HOST_FILE_FLUSH:
        case XR_LIR_HOST_FILE_CLOSE:
            return v->type == XR_LIR_I1 && xr_lir_class_storage(m, a) == XR_NATIVE_DECLARATION_FILE_STORAGE &&
                v->bits <= UINT32_MAX && xr_native_host_shape((uint32_t)v->bits) ==
                    (v->op == XR_LIR_HOST_FILE_FLUSH ? XR_NATIVE_HOST_FILE_FLUSH : XR_NATIVE_HOST_FILE_CLOSE);
        case XR_LIR_HOST_FILE_WRITE: {
            if (v->type != XR_LIR_I64 || xr_lir_class_storage(m, a) != XR_NATIVE_DECLARATION_FILE_STORAGE ||
                v->operand_count != 3 || f->values[v->operands[2] - 1].type != XR_LIR_I64 || v->bits > UINT32_MAX)
                return false;
            XrNativeHostShape shape = xr_native_host_shape((uint32_t)v->bits);
            return (shape == XR_NATIVE_HOST_FILE_WRITE_STRING && b == XR_LIR_STRING) ||
                (shape == XR_NATIVE_HOST_FILE_WRITE_BYTES && b == XR_LIR_ARRAY &&
                    f->values[v->operands[1] - 1].array_element == XR_LIR_U8);
        }
        case XR_LIR_STRING_LEN: case XR_LIR_STRING_BYTE_LEN:
            return v->type == XR_LIR_I64 && a == XR_LIR_STRING;
        case XR_LIR_I64_TRY_PARSE: {
            XrLirTypeView shape;
            return a == XR_LIR_STRING &&
                xr_lir_type_view(m, v->type, &shape) == XR_LIR_OK &&
                shape.kind == XR_LIR_TYPE_NULLABLE && shape.element == XR_LIR_I64;
        }
        case XR_LIR_F64_TRY_PARSE: {
            XrLirTypeView shape;
            return a == XR_LIR_STRING &&
                xr_lir_type_view(m, v->type, &shape) == XR_LIR_OK &&
                shape.kind == XR_LIR_TYPE_NULLABLE && shape.element == XR_LIR_F64;
        }
        case XR_LIR_BOOL_TRY_PARSE: {
            XrLirTypeView shape;
            return a == XR_LIR_STRING &&
                xr_lir_type_view(m, v->type, &shape) == XR_LIR_OK &&
                shape.kind == XR_LIR_TYPE_NULLABLE && shape.element == XR_LIR_I1;
        }
        case XR_LIR_STRING_DROP:
            return v->type == XR_LIR_UNIT && a == XR_LIR_STRING;
        case XR_LIR_PRINT:
            if (v->type != XR_LIR_UNIT || !v->operand_count || v->bits) return false;
            for (uint32_t p = 0; p < v->operand_count; ++p)
                if (!xr_lir_print_operand(f->values[v->operands[p] - 1].type)) return false;
            return true;
        case XR_LIR_STRING_CELL_DROP:
            return v->type == XR_LIR_UNIT && a == XR_LIR_STRING_CELL;
        case XR_LIR_ADD:
        case XR_LIR_SUB:
        case XR_LIR_MUL:
        case XR_LIR_DIV:
        case XR_LIR_REM:
        case XR_LIR_BIT_AND: case XR_LIR_BIT_OR: case XR_LIR_BIT_XOR:
            return lir_integer(v->type) && a == v->type && b == v->type;
        case XR_LIR_SHL: case XR_LIR_SHR:
            return lir_integer(v->type) && a == v->type && lir_integer(b);
        case XR_LIR_NEG:
            return lir_integer(v->type) && a == v->type;
        case XR_LIR_FADD:
        case XR_LIR_FSUB:
        case XR_LIR_FMUL:
        case XR_LIR_FDIV:
            return lir_float(v->type) && a == v->type && b == v->type;
        case XR_LIR_FNEG:
            return lir_float(v->type) && a == v->type;
        case XR_LIR_ICMP:
            return v->type == XR_LIR_I1 && a == b &&
                   (lir_integer(a) || ((a == XR_LIR_I1 || a == XR_LIR_PTR || a == XR_LIR_RUNE) &&
                                       (v->predicate == XR_LIR_EQ || v->predicate == XR_LIR_NE)));
        case XR_LIR_FCMP:
            return v->type == XR_LIR_I1 && lir_float(a) && a == b;
        case XR_LIR_STRING_EQUAL:
            /* One owned string backing on each side. A synchronous borrow is not
             * admissible here: the reference pass refuses it and neither backend
             * has a comparison that reads through a place. */
            return v->type == XR_LIR_I1 && a == XR_LIR_STRING && b == XR_LIR_STRING &&
                   (v->predicate == XR_LIR_EQ || v->predicate == XR_LIR_NE);
        case XR_LIR_INTCAST:
            return lir_integer(a) && lir_integer(v->type);
        case XR_LIR_ITOF:
            return lir_integer(a) && lir_float(v->type);
        case XR_LIR_FTOI:
            return a == XR_LIR_F64 && v->type == XR_LIR_I64;
        case XR_LIR_FCAST:
            return lir_float(a) && lir_float(v->type);
        case XR_LIR_BR:
            return v->type == XR_LIR_UNIT;
        case XR_LIR_CONDBR:
            return v->type == XR_LIR_UNIT && a == XR_LIR_I1;
        case XR_LIR_RET:
            return v->type == XR_LIR_UNIT &&
                   v->operand_count == (f->result == XR_LIR_UNIT ? 0u : 1u) &&
                   (f->result == XR_LIR_UNIT || a == f->result);
        default:
            return false;
    }
}

static bool lir_edges_valid(const XrLirModule *m, const XrLirFunctionData *f, const XrLirInstructionView *v) {
    const XrLirFunctionData *callee = v->op == XR_LIR_INVOKE && v->callee && v->callee <= m->function_count ?
        &m->functions[v->callee - 1] : NULL;
    XrLirCallableType indirect = {0};
    if (v->op == XR_LIR_INVOKE_INDIRECT && (!v->operand_count ||
        xr_lir_callable_type_view(m, f->values[v->operands[0] - 1].type, &indirect) != XR_LIR_OK ||
        !indirect.throws)) return false;
    XrLirType invoke_error = callee ? callee->error : indirect.error_type;
    if (xr_lir_typed_invoke(v->op) && (!invoke_error || v->edges[0].target == v->edges[1].target))
        return false;
    bool directory = v->op == XR_LIR_HOST_DIRECTORY_NEXT_CHECKED;
    bool allocation = v->op == XR_LIR_CHECKED_EMPTY_ARRAY;
    bool managed = xr_lir_checked_managed(v->op);
    const XrLirArrayIntrinsic *array = allocation && v->bits <= UINT32_MAX
        ? xr_lir_internal_array_intrinsic(m, (uint32_t)v->bits) : NULL;
    if (allocation && (!array || array->operation != XR_LIR_ARRAY_OP_NEW)) return false;
    if ((directory || allocation || managed) && v->edges[0].target == v->edges[1].target) return false;
    bool failure = v->op == XR_LIR_FAIL_BR;
    if (failure && (v->edge_count != 2 || v->edges[0].target == v->edges[1].target)) return false;
    bool landed = xr_lir_failure_landed(v);
    for (uint32_t e = 0; e < v->edge_count; ++e) {
        const XrLirEdgeView *edge = &v->edges[e];
        if (!edge->target || edge->target > f->block_count ||
            (edge->argument_count && !edge->arguments))
            return false;
        const XrLirBlockData *target = &f->blocks[edge->target - 1];
        /* A landed await's failure edge enters a target of its own. */
        if (landed && e + 1 == v->edge_count)
            for (uint32_t o = 0; o < e; ++o)
                if (v->edges[o].target == edge->target) return false;
        if ((failure && e) || (landed && e + 1 == v->edge_count)) {
            /* The failure edge delivers the status, then the forwarded owners. */
            uint32_t status = target->parameter_count && target->parameters ? target->parameters[0] : 0;
            if (!status || status > f->value_count || f->values[status - 1].type != XR_LIR_U8 ||
                edge->argument_count != target->parameter_count - 1) return false;
            for (uint32_t a = 0; a < edge->argument_count; ++a) {
                uint32_t actual = edge->arguments[a], formal = target->parameters[a + 1];
                if (!actual || actual > f->value_count || !formal || formal > f->value_count ||
                    f->values[actual - 1].type != f->values[formal - 1].type ||
                    (xr_lir_internal_array_type(f->values[actual - 1].type) &&
                        f->values[actual - 1].array_element != f->values[formal - 1].array_element)) return false;
            }
            continue;
        }
        if ((v->op == XR_LIR_TASK_AWAIT && (e || v->type != XR_LIR_UNIT)) || (v->op == XR_LIR_SCOPE_JOIN && e)) {
            /* The second edge receives the worker's business error. */
            XrLirType received = !e ? v->type : v->op == XR_LIR_SCOPE_JOIN ?
                xr_lir_internal_scope_error(m, f, v->operands[0]) : xr_lir_internal_task_error(m, f, v->operands[0]);
            if (!received || !target->parameter_count || !target->parameters ||
                edge->argument_count != target->parameter_count - 1 ||
                (e && edge->target == v->edges[0].target)) return false;
            uint32_t produced = target->parameters[0];
            if (!produced || produced > f->value_count || f->values[produced - 1].type != received ||
                (!e && v->type == XR_LIR_ARRAY && f->values[produced - 1].array_element != XR_LIR_I64)) return false;
            for (uint32_t a = 0; a < edge->argument_count; ++a) {
                uint32_t actual = edge->arguments[a], formal = target->parameters[a + 1];
                if (!actual || actual > f->value_count || !formal || formal > f->value_count ||
                    f->values[actual - 1].type != f->values[formal - 1].type) return false;
            }
            continue;
        }
        if (directory || allocation) {
            uint32_t parameter = target->parameter_count == 1 && target->parameters ? target->parameters[0] : 0;
            if (edge->argument_count || !parameter || parameter > f->value_count ||
                f->values[parameter - 1].type != (e ? XR_LIR_U64 : v->type) ||
                (allocation && !e && f->values[parameter - 1].array_element != array->result_element)) return false;
            continue;
        }
        if (managed) {
            uint32_t offset = xr_lir_edge_parameter_offset(v, e);
            if (target->parameter_count < offset || edge->argument_count != target->parameter_count - offset ||
                (target->parameter_count && !target->parameters)) return false;
            if (offset) {
                uint32_t result = target->parameters[0];
                if (!result || result > f->value_count ||
                    f->values[result - 1].type != (e ? XR_LIR_U64 : v->type) ||
                    (!e && v->op == XR_LIR_CHECKED_CAPTURE_EMPTY &&
                     f->values[result - 1].array_element != XR_LIR_U8)) return false;
            }
            for (uint32_t a = 0; a < edge->argument_count; ++a) {
                uint32_t incoming = edge->arguments[a], parameter = target->parameters[a + offset];
                if (!incoming || incoming > f->value_count || !parameter || parameter > f->value_count ||
                    f->values[incoming - 1].type != f->values[parameter - 1].type ||
                    f->values[incoming - 1].array_element != f->values[parameter - 1].array_element) return false;
            }
            continue;
        }
        if (invoke_error) {
            XrLirType produced = e ? invoke_error : callee ? callee->result : indirect.result;
            uint32_t parameter = target->parameter_count && target->parameters ? target->parameters[0] : 0;
            uint32_t offset = xr_lir_edge_parameter_offset(v, e);
            if (target->parameter_count < offset ||
                edge->argument_count != target->parameter_count - offset ||
                (offset && (!parameter || parameter > f->value_count ||
                    f->values[parameter - 1].type != produced))) return false;
            if (produced == XR_LIR_ARRAY &&
                f->values[parameter - 1].array_element != (callee ? callee->array_result : indirect.result_element)) return false;
            for (uint32_t a = 0; a < edge->argument_count; ++a) {
                uint32_t actual = edge->arguments[a], formal = target->parameters[a + offset];
                if (!actual || actual > f->value_count || !formal || formal > f->value_count ||
                    !xr_lir_invoke_forward_owner_type(m, v->op, f->values[actual - 1].type) ||
                    f->values[actual - 1].type != f->values[formal - 1].type) return false;
            }
            continue;
        }
        if (edge->argument_count != target->parameter_count ||
            (target->parameter_count && !target->parameters))
            return false;
        for (uint32_t i = 0; i < edge->argument_count; ++i) {
            uint32_t id = edge->arguments[i], parameter = target->parameters[i];
            if (!id || id > f->value_count || !parameter || parameter > f->value_count ||
                f->values[id - 1].type != f->values[parameter - 1].type)
                return false;
            if (xr_lir_internal_array_type(f->values[id - 1].type) &&
                f->values[id - 1].array_element != f->values[parameter - 1].array_element) return false;
        }
    }
    return true;
}

/* The formal named by this SSA ID is one the caller transfers. */
static bool lir_consumed_formal(const XrLirFunctionData *f, uint32_t id) {
    for (uint32_t c = 0; c < f->consumed_parameter_count; ++c)
        if (f->parameters[f->consumed_parameters[c]] == id) return true;
    return false;
}
/* The callee formal receiving operand ordinal a takes the operand's reference. */
static bool lir_call_consumes(const XrLirModule *m, const XrLirInstructionView *v, uint32_t a) {
    if (v->op != XR_LIR_CALL || !v->callee || v->callee > m->function_count) return false;
    const XrLirFunctionData *callee = &m->functions[v->callee - 1];
    for (uint32_t c = 0; c < callee->consumed_parameter_count; ++c)
        if (callee->consumed_parameters[c] == a) return true;
    return false;
}

/* Held operations take their held owner as operand zero; hold takes it unheld. */
static bool lir_held_operation(XrLirOp op) {
    return (op >= XR_LIR_ARRAY_UNHOLD && op <= XR_LIR_ARRAY_HELD_LEN) ||
        (op >= XR_LIR_STRING_UNHOLD && op <= XR_LIR_STRING_HELD_LEN);
}
static bool lir_held_write(XrLirOp op) {
    return op == XR_LIR_ARRAY_HELD_SET || op == XR_LIR_ARRAY_HELD_PUSH || op == XR_LIR_STRING_HELD_APPEND;
}
/* Held String operations read and write a String owner and borrow a String suffix. */
static bool lir_held_string_instruction(const XrLirFunctionData *f, const XrLirInstructionView *v) {
    if (f->values[v->operands[0] - 1].type != XR_LIR_STRING || v->edge_count) return false;
    switch (v->op) {
    case XR_LIR_STRING_HOLD: return v->type == XR_LIR_STRING && v->bits <= 1; /* 1: the chain appends */
    case XR_LIR_STRING_UNHOLD: return v->type == XR_LIR_STRING;
    case XR_LIR_STRING_HELD_APPEND: return v->type == XR_LIR_UNIT && f->values[v->operands[1] - 1].type == XR_LIR_STRING;
    case XR_LIR_STRING_HELD_DROP: return v->type == XR_LIR_UNIT;
    case XR_LIR_STRING_HELD_LEN: return v->type == XR_LIR_I64;
    default: return false;
    }
}

/* Hold and unhold keep the operand's exact shape; the element operations read
 * and write its fixed scalar element type through an I64 index. */
static bool lir_held_instruction(const XrLirFunctionData *f, const XrLirInstructionView *v) {
    const XrLirValueData *array = &f->values[v->operands[0] - 1];
    if (array->type != XR_LIR_ARRAY || !xr_lir_array_holdable(array->array_element) || v->edge_count) return false;
    XrLirType element = array->array_element;
    switch (v->op) {
    case XR_LIR_ARRAY_HOLD: return v->type == XR_LIR_ARRAY && v->bits <= 1; /* 1: the chain mutates */
    case XR_LIR_ARRAY_UNHOLD: return v->type == XR_LIR_ARRAY;
    case XR_LIR_ARRAY_HELD_DROP: return v->type == XR_LIR_UNIT;
    case XR_LIR_ARRAY_HELD_GET: return v->type == element && f->values[v->operands[1] - 1].type == XR_LIR_I64;
    case XR_LIR_ARRAY_HELD_SET:
        return v->type == XR_LIR_UNIT && f->values[v->operands[1] - 1].type == XR_LIR_I64 &&
            f->values[v->operands[2] - 1].type == element;
    case XR_LIR_ARRAY_HELD_PUSH: return v->type == XR_LIR_UNIT && f->values[v->operands[1] - 1].type == element;
    case XR_LIR_ARRAY_HELD_LEN: return v->type == XR_LIR_I64;
    default: return false;
    }
}

/* A generator body is an internal unit function that names its element
 * type; it binds scalar arguments and yields only from its own frame. */
static bool lir_generator_instruction(const XrLirModule *m, const XrLirFunctionData *f,
    const XrLirInstructionView *v) {
    XrLirType a = v->operand_count ? f->values[v->operands[0] - 1].type : XR_LIR_TYPE_INVALID;
    switch (v->op) {
    case XR_LIR_GENERATOR_NEW: {
        XrLirType element = xr_lir_iterator_element(v->type);
        if (!element || !v->callee || v->callee > m->function_count ||
            v->callee == m->startup_entry || v->operand_count > XR_LIR_GENERATOR_ARGUMENTS) return false;
        const XrLirFunctionData *body = &m->functions[v->callee - 1];
        if (body->kind == XR_LIR_FUNCTION_EXTERNAL || body->generator != element || body->result != XR_LIR_UNIT ||
            body->error || body->cleanup_owner || body->initializer_module || body->test_error_boundary ||
            body->consumed_parameter_count || body->parameter_count != v->operand_count) return false;
        for (uint32_t p = 0; p < v->operand_count; ++p) {
            XrLirType actual = f->values[v->operands[p] - 1].type;
            if (actual != body->parameter_types[p] ||
                (actual != XR_LIR_I64 && actual != XR_LIR_I1 && actual != XR_LIR_STRING)) return false;
        }
        return true;
    }
    case XR_LIR_GENERATOR_YIELD: return f->generator && a == f->generator && v->type == XR_LIR_I1;
    case XR_LIR_STRING_RUNES: return a == XR_LIR_STRING && v->type == XR_LIR_ITERATOR_RUNE && !v->bits;
    case XR_LIR_ITERATOR_HAS_NEXT: return xr_lir_iterator_handle(a) && v->type == XR_LIR_I1;
    case XR_LIR_ITERATOR_NEXT: return xr_lir_iterator_handle(a) && v->type == xr_lir_iterator_element(a);
    case XR_LIR_ITERATOR_NTH:
        return xr_lir_iterator_handle(a) && f->values[v->operands[1] - 1].type == XR_LIR_I64 &&
            v->type == xr_lir_iterator_element(a);
    case XR_LIR_ITERATOR_CLOSE: return xr_lir_iterator_handle(a) && v->type == XR_LIR_UNIT;
    default: return false;
    }
}

/* A stream's sources: an Iterator after the capacity for produce, at least
 * one receiver for merge. Both make a Receiver<i64>. */
static bool lir_stream_instruction(const XrLirFunctionData *f, const XrLirInstructionView *v) {
    if (v->type != XR_LIR_RECEIVER_I64) return false;
    if (v->op == XR_LIR_CHANNEL_PRODUCE)
        return v->operand_count == 2 && f->values[v->operands[0] - 1].type == XR_LIR_I64 &&
            f->values[v->operands[1] - 1].type == XR_LIR_ITERATOR_I64;
    if (!v->operand_count || v->operand_count > XR_LIR_STREAM_SOURCES) return false;
    for (uint32_t a = 0; a < v->operand_count; ++a)
        if (f->values[v->operands[a] - 1].type != XR_LIR_RECEIVER_I64) return false;
    return true;
}

static bool lir_invoke_forwarded(const XrLirModule *m, const XrLirFunctionData *f,
    const XrLirInstructionView *v) {
    uint32_t forwarded_count = v->edges[0].argument_count;
    if (forwarded_count != v->edges[1].argument_count || (forwarded_count &&
        memcmp(v->edges[0].arguments, v->edges[1].arguments,
            (size_t)forwarded_count * sizeof(*v->edges[0].arguments)))) return false;
    for (uint32_t a = 0; a < v->operand_count; ++a) {
        uint32_t id = v->operands[a];
        const XrLirValueData *actual = &f->values[id - 1];
        if (!xr_lir_invoke_edge_owner_type(m, actual->type) || (actual->parameter && !actual->block)) continue;
        bool forwarded = false;
        for (uint32_t p = 0; p < forwarded_count; ++p)
            forwarded |= v->edges[0].arguments[p] == id;
        if (!forwarded) return false;
    }
    for (uint32_t p=0; p<forwarded_count; ++p) {
        uint32_t forwarded = v->edges[0].arguments[p];
        if (!forwarded || forwarded > f->value_count) return false;
        const XrLirValueData *owner = &f->values[forwarded - 1];
        if (!xr_lir_invoke_forward_owner_type(m, v->op, owner->type) || (owner->parameter && !owner->block))
            return false;
    }
    return true;
}

XR_FUNC XrLirStatus xr_lir_internal_instruction_check(const XrLirModule *m, uint32_t function,
                                                      const XrLirInstructionView *v,
                                                      XrLirDiagnostic *d) {
    if (d)
        memset(d, 0, sizeof(*d));
    if (!m || !function || function > m->function_count || !v)
        return lir_status_error(d, XR_LIR_INVALID_ARGUMENT,
                                "invalid LIR instruction check argument");
    const XrLirFunctionData *f = &m->functions[function - 1];
    const char *message = "instruction type or signature mismatch";
    if (v->op <= XR_LIR_OP_INVALID || v->op >= XR_LIR_OP_COUNT ||
        v->op == XR_LIR_VIEW_FRAME_ENTER || v->op == XR_LIR_VIEW_FRAME_LEAVE ||
        !xr_lir_internal_type_valid(m, v->type, true) || v->type == XR_LIR_I64_REF ||
        (v->type == XR_LIR_TASK_GROUP && v->op != XR_LIR_SCOPE_BEGIN))
        goto invalid;
    if ((v->operand_count && !v->operands) ||
        (lir_arities[v->op] >= 0 && v->operand_count != (uint32_t) lir_arities[v->op]))
        goto invalid;
    for (uint32_t i = 0; i < v->operand_count; ++i) {
        if (!v->operands[i] || v->operands[i] > f->value_count) {
            message = "instruction uses an undefined value";
            goto invalid;
        }
        uint32_t id = v->operands[i];
        if (f->task_parameter_errors && xr_lir_internal_task_borrowed(&f->values[id - 1]) &&
            xr_lir_internal_task_error(m, f, id) && v->op != XR_LIR_CALL && v->op != XR_LIR_GO &&
            v->op != XR_LIR_TASK_WAIT_RESULT && v->op != XR_LIR_TASK_POLL && v->op != XR_LIR_TASK_CANCEL) {
            message = "typed Task formal requires a direct call, go or observation";
            goto invalid;
        }
    }
    bool comparison = v->op == XR_LIR_ICMP || v->op == XR_LIR_FCMP || v->op == XR_LIR_STRING_ORDER;
    bool equality = v->op == XR_LIR_STRING_EQUAL;
    if (comparison ? v->predicate < XR_LIR_EQ || v->predicate > XR_LIR_GE
                   : equality ? v->predicate != XR_LIR_EQ && v->predicate != XR_LIR_NE
                              : v->predicate != XR_LIR_PREDICATE_NONE)
        goto invalid;
    if (!xr_lir_atomic_op(v->op) &&
        v->op != XR_LIR_CONST &&
        v->op != XR_LIR_STRING_LITERAL && v->op != XR_LIR_MODULE_BEGIN &&
        v->op != XR_LIR_MODULE_READY && v->op != XR_LIR_STATE_CONSTRUCT &&
        v->op != XR_LIR_STATE_INITIALIZE && v->op != XR_LIR_STATE_REFERENCE &&
        v->op != XR_LIR_GO && v->op != XR_LIR_SCOPED_GO && v->op != XR_LIR_SCOPE_BEGIN &&
        v->op != XR_LIR_SCOPE_WATCH_RESULT && v->op != XR_LIR_SCOPE_AWAIT_RESULT &&
        v->op != XR_LIR_FUNCTION_REF && v->op != XR_LIR_FUNCTION_BIND &&
        v->op != XR_LIR_CHECKED_TASK_AGGREGATE &&
        v->op != XR_LIR_RECORD_FIELD && v->op != XR_LIR_CLASS_FIELD &&
        v->op != XR_LIR_CLASS_IS &&
        v->op != XR_LIR_PANIC_ERROR && v->op != XR_LIR_UNCAUGHT_ERROR &&
        v->op != XR_LIR_ERROR_IS && v->op != XR_LIR_ERROR_NARROW && v->op != XR_LIR_TASK_ERROR_EXACT &&
        v->op != XR_LIR_ERROR_SNAPSHOT &&
        v->op != XR_LIR_REPLACED_ERROR_ENTER && v->op != XR_LIR_FAIL_DOUBLE &&
        v->op != XR_LIR_ARITHMETIC_PANIC &&
        v->op != XR_LIR_SUM_NEW && v->op != XR_LIR_SUM_GET && v->op != XR_LIR_SUM_TAKE &&
        v->op != XR_LIR_HOST_PATH_BOOL &&
        v->op != XR_LIR_HOST_FILE_OPEN_WRITE && v->op != XR_LIR_HOST_FILE_CLOSE && v->op != XR_LIR_HOST_FILE_WRITE &&
        v->op != XR_LIR_HOST_FILE_STANDARD && v->op != XR_LIR_HOST_FILE_FLUSH &&
        v->op != XR_LIR_HOST_PATH_CLASS && v->op != XR_LIR_HOST_FILE_READ && v->op != XR_LIR_HOST_OPTIONAL_STRING_QUERY &&
        v->op != XR_LIR_HOST_TEXT_RESULT && v->op != XR_LIR_HOST_STRING_QUERY &&
        v->op != XR_LIR_HOST_IDENTITY_QUERY && v->op != XR_LIR_HOST_PROCESS_TRY_WAIT && v->op != XR_LIR_HOST_LOAD_AVERAGE &&
        v->op != XR_LIR_HOST_PROCESS_SIGNAL && v->op != XR_LIR_HOST_EXEC_SHELL_SPAWN &&
        v->op != XR_LIR_HOST_PROCESS_SPAWN && v->op != XR_LIR_HOST_ENVIRONMENT_EDIT &&
        v->op != XR_LIR_HOST_ENVIRONMENT_SNAPSHOT && v->op != XR_LIR_HOST_CHDIR &&
        v->op != XR_LIR_HOST_CHMOD && v->op != XR_LIR_HOST_DIRECTORY &&
        v->op != XR_LIR_NET_RESOLVE && v->op != XR_LIR_NET_CONNECT &&
        v->op != XR_LIR_NET_CONN_CODE && v->op != XR_LIR_NET_CONN_IS_TLS && v->op != XR_LIR_NET_TLS_PROTOCOL &&
        v->op != XR_LIR_NET_UDP_PEER_HOST && v->op != XR_LIR_NET_UDP_PEER_PORT &&
        v->op != XR_LIR_NET_CONN_CLOSE && v->op != XR_LIR_NET_LISTEN && v->op != XR_LIR_NET_UDP_BIND &&
        v->op != XR_LIR_NET_UDP_MULTICAST_BIND && v->op != XR_LIR_NET_TLS_SERVER_CONTEXT &&
        v->op != XR_LIR_NET_LISTENER_PORT && v->op != XR_LIR_NET_LISTENER_CODE && v->op != XR_LIR_NET_LISTENER_CLOSE &&
        v->op != XR_LIR_NET_ACCEPT && v->op != XR_LIR_NET_ACCEPT_DEADLINE &&
        v->op != XR_LIR_NET_CONN_SET_DEADLINE && v->op != XR_LIR_NET_CONN_SHUTDOWN && v->op != XR_LIR_NET_TLS_HANDSHAKE &&
        v->op != XR_LIR_NET_TLS_READ_OWNED && v->op != XR_LIR_NET_TCP_READ_OWNED && v->op != XR_LIR_NET_STREAM_READ_OWNED &&
        v->op != XR_LIR_NET_READ_INTO && v->op != XR_LIR_NET_SOCKET_FD && v->op != XR_LIR_NET_SOCKET_ERRNO &&
        v->op != XR_LIR_NET_WRITE && v->op != XR_LIR_NET_UDP_SEND &&
        v->op != XR_LIR_BUFFER_ALLOC && v->op != XR_LIR_BUFFER_LENGTH && v->op != XR_LIR_BUFFER_BORROW_PTR &&
        v->op != XR_LIR_HOST_PIPE_OPEN && v->op != XR_LIR_CHECKED_PIPE_OPEN && v->op != XR_LIR_CHECKED_EXEC_PIPE_OPEN &&
        v->op != XR_LIR_HOST_PIPE_CLOSE &&
        v->op != XR_LIR_HOST_PIPE_READ && v->op != XR_LIR_HOST_PIPE_WRITE &&
        v->op != XR_LIR_HOST_ONCE_GATE && v->op != XR_LIR_HOST_ONCE_ACQUIRE &&
        v->op != XR_LIR_BUFFER_RESIZE &&
        v->op != XR_LIR_HOST_DIRECTORY_CLOSE_CHECKED && v->op != XR_LIR_CHECKED_EMPTY_ARRAY &&
        v->op != XR_LIR_CLASS_REFERENCE_CLEAR && v->op != XR_LIR_CLASS_I64_REF_CALL &&
        v->op != XR_LIR_CLASS_SCALAR_WRITE && v->op != XR_LIR_CLASS_STRING_WRITE &&
        v->op != XR_LIR_CLASS_ARRAY_SHIFT_I64 && v->op != XR_LIR_CLASS_ARRAY_WRITE && v->op != XR_LIR_CLASS_ARRAY_PUSH && v->op != XR_LIR_CLASS_ARRAY_REPEAT_BYTES &&
        v->op != XR_LIR_CLASS_ARRAY_SET &&
        v->op != XR_LIR_CHECKED_CLASS_ARRAY_PUSH && v->op != XR_LIR_CHECKED_CLASS_ARRAY_SHIFT_I64 &&
        v->op != XR_LIR_CLASS_ARRAY_PUSH_STATUS &&
        v->op != XR_LIR_MANAGED_FAILURE &&
        v->op != XR_LIR_CLEANUP_CLASS_BOOL_CLEAR && v->op != XR_LIR_CLEANUP_CLASS_READ_RELEASE && v->op != XR_LIR_GUARDED_CLASS_SLOT_READ && v->op != XR_LIR_GUARDED_CLASS_SLOT_WRITE && v->op != XR_LIR_CLASS_ATOMIC_I64_RMW &&
        v->op != XR_LIR_STATE_GROUP_INITIALIZE && v->op != XR_LIR_SLICE_CLEANUP &&
        v->op != XR_LIR_SLICE_FORMAL_CLEANUP && v->op != XR_LIR_MAP_LITERAL_NEW &&
        v->op != XR_LIR_STRING_TEST && v->op != XR_LIR_STRING_REPLACE && v->op != XR_LIR_ARRAY_HOLD &&
        v->op != XR_LIR_STRING_HOLD && v->op != XR_LIR_CHANNEL_SELECT && v->op != XR_LIR_TASK_AWAIT_RAISE &&
        v->op != XR_LIR_TASK_AWAIT && v->op != XR_LIR_TASK_POLL && v->op != XR_LIR_TASK_TRACK &&
        !xr_lir_await_landed(v) && !(v->op == XR_LIR_NULLABLE_UNWRAP && v->bits == XR_LIR_UNWRAP_PRESENT) && v->bits &&
        !xr_lir_test_deadline_guard(v->op, v->bits))
        goto invalid;
    if ((v->op != XR_LIR_CALL && v->op != XR_LIR_INVOKE && v->op != XR_LIR_FUNCTION_REF && v->op != XR_LIR_GO &&
         v->op != XR_LIR_SCOPED_GO && v->op != XR_LIR_GENERATOR_NEW && v->op != XR_LIR_CHECKED_DIRECT_CALL &&
         !xr_lir_guarded_call(v->op) && v->op != XR_LIR_GUARDED_CLASS_SLOT_READ && v->op != XR_LIR_GUARDED_CLASS_SLOT_WRITE && v->op != XR_LIR_CLASS_I64_REF_CALL && !xr_lir_checked_sync_call(v->op) && v->callee) ||
        (v->op != XR_LIR_CALL_INTRINSIC && v->intrinsic))
        goto invalid;
    if (v->op == XR_LIR_UNWIND_BEGIN || v->op == XR_LIR_UNWIND_END) {
        if (v->edge_count || v->operand_count || v->type != XR_LIR_UNIT || v->bits) goto invalid;
        return XR_LIR_OK;
    }
    if (v->op == XR_LIR_FAIL_STATUS || v->op == XR_LIR_FAIL_DOUBLE ||
        v->op == XR_LIR_FAIL_BR || v->op == XR_LIR_FAIL_RETURN) {
        bool value = v->op == XR_LIR_FAIL_STATUS || v->op == XR_LIR_FAIL_DOUBLE;
        XrLirType expected = value ? XR_LIR_U8 : XR_LIR_UNIT;
        if (v->op == XR_LIR_FAIL_DOUBLE && v->bits) {
            XrLirType error = f->values[v->operands[0] - 1].type;
            if (!f->may_cancel || v->type != expected || v->edge_count || v->bits > UINT32_MAX ||
                f->values[v->operands[1] - 1].type != XR_LIR_U8 ||
                !xr_lir_error_literal_matches(m, error, (uint32_t)v->bits)) goto invalid;
            return XR_LIR_OK;
        }
        if (v->type != expected || v->bits ||
            v->edge_count != (v->op == XR_LIR_FAIL_BR ? 2u : 0u)) goto invalid;
        for (uint32_t a = 0; a < v->operand_count; ++a)
            if (f->values[v->operands[a] - 1].type != XR_LIR_U8) goto invalid;
        if (v->op == XR_LIR_FAIL_BR && !lir_edges_valid(m, f, v)) {
            message = "control flow edge target or parameter signature mismatch";
            goto invalid;
        }
        return XR_LIR_OK;
    }
    if (v->op == XR_LIR_SLICE_CLEANUP || v->op == XR_LIR_SLICE_FORMAL_CLEANUP) {
        bool target = v->op == XR_LIR_SLICE_FORMAL_CLEANUP ?
            lir_slice_formal_cleanup_target(m, f, v->bits) : lir_slice_cleanup_target(m, f, v->bits);
        if (v->type != XR_LIR_UNIT || v->edge_count || v->result || !target) goto invalid;
        return XR_LIR_OK;
    }
    if (xr_lir_generator_op(v->op)) {
        if (v->edge_count || !lir_generator_instruction(m, f, v)) goto invalid;
        return XR_LIR_OK;
    }
    if (v->op == XR_LIR_PARALLEL_PLAN_LIMIT) {
        if (v->type != XR_LIR_I64 || v->edge_count || f->values[v->operands[0] - 1].type != XR_LIR_I64)
            goto invalid;
        return XR_LIR_OK;
    }
    if (v->op == XR_LIR_PARALLEL_PLAN_RANGE || v->op == XR_LIR_PARALLEL_PLAN_REDUCE ||
        v->op == XR_LIR_PARALLEL_PLAN_MAP || v->op == XR_LIR_PARALLEL_PLAN_MAP_INTO) {
        bool reduce = v->op == XR_LIR_PARALLEL_PLAN_REDUCE;
        bool map = v->op == XR_LIR_PARALLEL_PLAN_MAP;
        bool into = v->op == XR_LIR_PARALLEL_PLAN_MAP_INTO;
        XrLirType result = map ? XR_LIR_ARRAY : into ? XR_LIR_UNIT : XR_LIR_I64;
        uint32_t callback = reduce ? 5u : 4u;
        if ((reduce ? !xr_lir_parallel_reduce_type(v->type) : v->type != result) ||
            (into && v->result) || v->edge_count || v->operand_count != (reduce ? 7u : into ? 6u : 5u) ||
            !lir_parallel_plan_i64(m, f->values[v->operands[0] - 1].type)) goto invalid;
        XrLirType callback_result = map ? xr_lir_internal_array_result(m, f, v) :
            reduce ? v->type : XR_LIR_UNIT;
        if (into) {
            const XrLirValueData *output = &f->values[v->operands[callback + 1] - 1];
            if (output->type != XR_LIR_ARRAY_REF) goto invalid;
            callback_result = output->array_element;
        }
        if (((map || into) && !xr_lir_array_holdable(callback_result)) ||
            !lir_parallel_callback(m, f->values[v->operands[callback] - 1].type, 2, XR_LIR_I64, callback_result) ||
            (reduce && !lir_parallel_callback(m, f->values[v->operands[6] - 1].type, 2, v->type, v->type)) ||
            !xr_lir_internal_array_instruction(m, f, v)) goto invalid;
        for (uint32_t p = 1; p < 4; ++p)
            if (f->values[v->operands[p] - 1].type != XR_LIR_I64) goto invalid;
        if (reduce && f->values[v->operands[4] - 1].type != v->type) goto invalid;
        return XR_LIR_OK;
    }
    if (xr_lir_parallel_op(v->op)) {
        bool map = v->op == XR_LIR_PARALLEL_MAP;
        bool reduce = v->op == XR_LIR_PARALLEL_REDUCE;
        bool into = v->op == XR_LIR_PARALLEL_MAP_INTO;
        XrLirType result = reduce ? v->type : map ? XR_LIR_ARRAY : XR_LIR_UNIT;
        if (v->type != result || (result == XR_LIR_UNIT && v->result) ||
            (reduce && !xr_lir_parallel_reduce_type(result)) ||
            v->edge_count || v->operand_count != (reduce ? 6u : into ? 5u : 4u))
            goto invalid;
        for (uint32_t p = 0; p < 3; ++p)
            if (f->values[v->operands[p] - 1].type != XR_LIR_I64) goto invalid;
        if (reduce && f->values[v->operands[3] - 1].type != result) goto invalid;
        uint32_t first = reduce ? 4 : 3;
        XrLirType callback_result = map ? xr_lir_internal_array_result(m, f, v) :
            reduce ? result : XR_LIR_UNIT;
        if (map && callback_result != XR_LIR_STRING && !xr_lir_array_holdable(callback_result)) goto invalid;
        if (into) {
            const XrLirValueData *output = &f->values[v->operands[4] - 1];
            if (output->type != XR_LIR_ARRAY_REF || !xr_lir_array_holdable(output->array_element)) goto invalid;
            callback_result = output->array_element;
        }
        if (!lir_parallel_callback(m, f->values[v->operands[first] - 1].type, 1, XR_LIR_I64, callback_result) ||
            (reduce && !lir_parallel_callback(m, f->values[v->operands[5] - 1].type, 2, result, result)) ||
            !xr_lir_internal_array_instruction(m, f, v)) goto invalid;
        return XR_LIR_OK;
    }
    if (xr_lir_channel_stream(v->op)) {
        if (v->edge_count || !lir_stream_instruction(f, v)) goto invalid;
        return XR_LIR_OK;
    }
    bool branching = v->op == XR_LIR_CONDBR || xr_lir_typed_invoke(v->op) ||
        v->op == XR_LIR_HOST_DIRECTORY_NEXT_CHECKED || xr_lir_checked_managed(v->op) || v->op == XR_LIR_CHECKED_EMPTY_ARRAY;
    uint32_t edges = (v->op == XR_LIR_BR || v->op == XR_LIR_TASK_WAIT_RESULT) ? 1 : branching ? 2 : 0;
    /* An await of a worker that may throw also leaves on its business error,
     * and so does the join of a group whose members may throw. */
    if (v->op == XR_LIR_TASK_AWAIT) edges = 1 + (xr_lir_internal_task_error(m, f, v->operands[0]) != 0);
    /* A landed await adds its failure edge; a landed try assertion has only
     * that edge. */
    if (xr_lir_await_landed(v)) edges += 1;
    if (v->op == XR_LIR_PANIC_ERROR && v->edge_count == 1) edges = 1;
    if ((v->op == XR_LIR_SCOPE_RAISE_DRAINED || v->op == XR_LIR_SCOPE_RAISE_OPEN) && v->edge_count == 1) edges = 1;
    if (v->op == XR_LIR_SCOPE_JOIN) {
        XrLirType error = v->operand_count == 1 ? xr_lir_internal_scope_error(m, f, v->operands[0]) : UINT32_MAX;
        edges = error == UINT32_MAX ? UINT32_MAX : 1u + (error != 0) + (xr_lir_await_landed(v) ? 1u : 0u);
    }
    if (v->edge_count != edges || !lir_edges_valid(m, f, v)) {
        message = "control flow edge target or parameter signature mismatch";
        goto invalid;
    }
    for (uint32_t a = 0; a < v->operand_count; ++a) {
        const XrLirInstructionView *definition = xr_lir_internal_value_definition(f, v->operands[a]);
        if (f->values[v->operands[a] - 1].type == XR_LIR_TASK_GROUP &&
            (!definition || definition->op != XR_LIR_SCOPE_BEGIN || a ||
             (v->op != XR_LIR_SCOPED_GO && v->op != XR_LIR_SCOPE_JOIN &&
              v->op != XR_LIR_SCOPE_DRAIN_SLEEP && v->op != XR_LIR_SCOPE_RAISE_DRAINED &&
              v->op != XR_LIR_SCOPE_JOIN_CHECK && v->op != XR_LIR_SCOPE_FINISH_OK &&
              v->op != XR_LIR_SCOPE_OPEN_FAILED && v->op != XR_LIR_SCOPE_RAISE_OPEN &&
              v->op != XR_LIR_SCOPE_SUBMIT_FAILED && v->op != XR_LIR_SCOPE_DRAIN_SUBMIT &&
              v->op != XR_LIR_SCOPE_OPEN_STATUS && v->op != XR_LIR_SCOPE_WATCH_UNIT &&
              v->op != XR_LIR_SCOPE_DRAIN_PENDING && v->op != XR_LIR_SCOPE_CAPTURE_DRAINED &&
              v->op != XR_LIR_SCOPE_CAPTURE_OPEN &&
              v->op != XR_LIR_SCOPE_AWAIT_UNIT && v->op != XR_LIR_SCOPE_WATCH_RESULT &&
              v->op != XR_LIR_SCOPE_AWAIT_RESULT))) goto invalid;
    }
    for (uint32_t e = 0; e < v->edge_count; ++e)
        for (uint32_t a = 0; a < v->edges[e].argument_count; ++a) {
            const XrLirInstructionView *definition = xr_lir_internal_value_definition(f, v->edges[e].arguments[a]);
            if (definition && definition->op == XR_LIR_SCOPE_BEGIN) goto invalid;
        }
    if (v->op >= XR_LIR_ARRAY_HOLD && v->op <= XR_LIR_ARRAY_HELD_LEN) {
        if (!lir_held_instruction(f, v)) goto invalid;
        return XR_LIR_OK;
    }
    if (v->op >= XR_LIR_STRING_HOLD && v->op <= XR_LIR_STRING_HELD_LEN) {
        if (!lir_held_string_instruction(f, v)) goto invalid;
        return XR_LIR_OK;
    }
    if (v->op == XR_LIR_PARAMETER_ADOPT) {
        const XrLirValueData *formal = &f->values[v->operands[0] - 1];
        if (!formal->parameter || formal->block || v->type != formal->type || v->edge_count ||
            !lir_consumed_formal(f, v->operands[0]) ||
            (formal->type == XR_LIR_ARRAY && !xr_lir_identity_free_owner(XR_LIR_ARRAY, formal->array_element)))
            goto invalid;
        return XR_LIR_OK;
    }
    if (v->op == XR_LIR_STRING_LITERAL) {
        if (v->type != XR_LIR_STRING || !v->bits || v->bits > m->literal_count) goto invalid;
        return XR_LIR_OK;
    }
    if (v->op == XR_LIR_CLASS_I64_REF_CALL) {
        if (!v->callee || v->callee > m->function_count ||
            (v->type != XR_LIR_I64 && v->type != XR_LIR_UNIT) || v->edge_count ||
            !v->source.path || !v->source.line || !v->source.column) goto invalid;
        const XrLirFunctionData *target = &m->functions[v->callee - 1];
        const XrLirRecordField *fields;
        XrLirType payload;
        uint32_t count;
        if (target->kind != XR_LIR_FUNCTION_DEFINITION || target->result != v->type ||
            target->error || target->cleanup_owner || target->closure.callable ||
            target->parameter_count != 1 || target->parameter_types[0] != XR_LIR_I64_REF ||
            xr_lir_class_storage(m, f->values[v->operands[0] - 1].type) ||
            !xr_lir_class_payload(m, f->values[v->operands[0] - 1].type, &payload) ||
            xr_lir_aggregate_fields(m, payload, &fields, &count) != XR_LIR_OK ||
            v->bits >= count || fields[v->bits].type != XR_LIR_I64 ||
            !(fields[v->bits].flags & XR_LIR_RECORD_MUTABLE)) goto invalid;
        return XR_LIR_OK;
    }
    if (v->op == XR_LIR_GUARDED_CLASS_SLOT_READ) {
        message = "guarded slot snapshot requires its immutable field and receiver";
        if (!v->source.path || !v->source.line || !v->source.column || f->cleanup_owner || !f->parameter_count ||
            (v->type != XR_LIR_I64 && v->type != XR_LIR_STRING && v->type != XR_LIR_ARRAY) ||
            !xr_lir_internal_array_instruction(m, f, v) || v->edge_count || f->parameters[0] != v->operands[0] ||
            lir_consumed_formal(f, v->operands[0]) || !xr_lir_class_protected_slot_field(m, f->parameter_types[0], v->bits) ||
            !v->callee || v->callee > m->function_count) goto invalid;
        return XR_LIR_OK;
    }
    if (v->op == XR_LIR_GUARDED_CLASS_SLOT_WRITE) {
        message = "protected edit requires its receiver, writer registration and exact ref callback";
        if (!v->source.path || !v->source.line || !v->source.column || f->cleanup_owner || f->consumed_parameter_count ||
            f->parameter_count != 2 || !v->callee || v->callee > m->function_count || v->edge_count ||
            f->parameters[0] != v->operands[1] || f->parameters[1] != v->operands[0] ||
            !xr_lir_class_protected_slot_field(m, f->parameter_types[0], v->bits) ||
            !lir_protected_i64_callback(m, f->parameter_types[1], v->type)) goto invalid;
        return XR_LIR_OK;
    }
    if (xr_lir_guarded_call(v->op)) {
        XrLirCallableType signature;
        message = "guarded callback signature or formal differs";
        if (!v->source.path || !v->source.line || !v->source.column ||
            f->cleanup_owner || f->consumed_parameter_count || f->parameter_count != 2 ||
            f->parameters[0] != v->operands[1] || f->parameters[1] != v->operands[0] ||
            !v->callee || v->callee > m->function_count || !xr_lir_class_payload(m, f->parameter_types[0], NULL) ||
            xr_lir_callable_type_view(m, f->parameter_types[1], &signature) != XR_LIR_OK ||
            (signature.flags & ~XR_LIR_CALLABLE_NO_SUSPEND) || signature.throws || signature.result != v->type)
            goto invalid;
        if (v->op == XR_LIR_GUARDED_UNIT_CALL) {
            if (v->result || v->type != XR_LIR_UNIT || signature.parameter_count) goto invalid;
        } else if ((v->type != XR_LIR_I64 && v->type != XR_LIR_I1) || signature.parameter_count != 1 ||
            signature.parameters[0].type != XR_LIR_I64 || signature.parameters[0].mode != XR_PARAM_READ ||
            signature.parameters[0].escaping || f->values[v->operands[2] - 1].type != XR_LIR_I64) goto invalid;
        return XR_LIR_OK;
    }
    if (v->op == XR_LIR_FUNCTION_REF || v->op == XR_LIR_CALL_INDIRECT ||
        v->op == XR_LIR_INVOKE_INDIRECT || v->op == XR_LIR_FUNCTION_WEAKEN) {
        if (v->op == XR_LIR_FUNCTION_REF) {
            if (!v->callee || v->callee > m->function_count || v->callee == m->startup_entry)
                goto invalid;
            const XrLirFunctionData *target = &m->functions[v->callee - 1];
            if (target->task_parameter_errors) {
                message = "typed Task formals require a direct call";
                goto invalid;
            }
            /* A function value has one calling convention: every formal borrows.
             * A generator body is reached only through its Iterator. */
            if (target->cleanup_owner || target->test_error_boundary || target->test_deadline_guarded ||
                target->consumed_parameter_count ||
                target->generator) goto invalid;
        }
        if (!xr_lir_internal_callable_instruction(m, f, v) ||
            (v->op == XR_LIR_INVOKE_INDIRECT && !lir_invoke_forwarded(m, f, v))) goto invalid;
        return XR_LIR_OK;
    }
    if (v->op == XR_LIR_ARITHMETIC_PANIC) {
        if (f->cleanup_owner || v->type != XR_LIR_UNIT || v->result ||
            (v->bits != 420 && v->bits != 421) ||
            !v->source.path || !v->source.path_length || !v->source.line || !v->source.column) goto invalid;
        return XR_LIR_OK;
    }
    if (v->op >= XR_LIR_HOST_DIRECTORY_FRAME && v->op <= XR_LIR_HOST_DIRECTORY_FAIL &&
        (f->cleanup_owner || f->error ||
         (!lir_directory_loop_result(m, f->result) && !lir_directory_string_result(m, f->result)) ||
         !v->source.path || !v->source.path_length || !v->source.line || !v->source.column)) goto invalid;
    if (v->op == XR_LIR_CHECKED_ARRAY_PUSH && !lir_directory_loop_result(m, f->result))
        goto invalid;
    if ((xr_lir_checked_managed(v->op) || v->op == XR_LIR_CHECKED_EMPTY_ARRAY || v->op == XR_LIR_CHECKED_ARRAY_PUSH ||
         v->op == XR_LIR_MANAGED_FAILURE || v->op == XR_LIR_CLASS_ARRAY_PUSH_STATUS) &&
        (f->cleanup_owner || (f->error && !(v->op == XR_LIR_SCOPE_AWAIT_RESULT && v->type == XR_LIR_I64)) || !v->source.path || !v->source.path_length ||
         !v->source.line || !v->source.column)) goto invalid;
    if (v->op==XR_LIR_RETURN_ERROR || v->op==XR_LIR_PANIC_ERROR || v->op==XR_LIR_UNCAUGHT_ERROR) {
        XrLirRecordIdentity identity={0};
        XrLirType error=f->values[v->operands[0]-1].type;
        if (v->type!=XR_LIR_UNIT || !xr_lir_error_sum_identity(m,error,&identity)) goto invalid;
        if (v->op==XR_LIR_RETURN_ERROR) {
            if (f->error!=error) goto invalid;
            return XR_LIR_OK;
        }
        if (v->bits>UINT32_MAX || !xr_lir_error_literal_matches(m,error,(uint32_t)v->bits)) goto invalid;
        if (v->op==XR_LIR_PANIC_ERROR) {
            /* A landed assertion copies its error for the report; an error
             * that owns a value rides its failure edge, whose landing
             * releases it. */
            if (!v->source.path) goto invalid;
            if (v->edge_count && xr_lir_block_owner_type(m, error)) {
                const XrLirEdgeView *edge = &v->edges[0];
                bool carried = false;
                for (uint32_t a = 0; a < edge->argument_count; ++a) carried |= edge->arguments[a] == v->operands[0];
                if (!carried) goto invalid;
            }
        } else {
            XrLirSource where=v->source;
            if ((function != m->startup_entry && !f->test_error_boundary) || where.path || where.path_length ||
                where.line || where.column || where.end_line || where.end_column) goto invalid;
        }
        return XR_LIR_OK;
    }
    if (v->op == XR_LIR_REPLACED_ERROR_ENTER || v->op == XR_LIR_REPLACED_ERROR_LEAVE) {
        if (v->type != XR_LIR_UNIT || v->result || v->edge_count) goto invalid;
        if (v->op == XR_LIR_REPLACED_ERROR_LEAVE) {
            if (v->bits) goto invalid;
            return XR_LIR_OK;
        }
        XrLirRecordIdentity identity = {0};
        XrLirType error = f->values[v->operands[0] - 1].type;
        if (!xr_lir_error_sum_identity(m, error, &identity) || v->bits > UINT32_MAX ||
            !xr_lir_error_literal_matches(m, error, (uint32_t)v->bits)) goto invalid;
        return XR_LIR_OK;
    }
    if (v->op == XR_LIR_TASK_TRACK) {
        XrLirType task = f->values[v->operands[0] - 1].type;
        if (v->type != XR_LIR_UNIT || v->bits >= XR_LIR_TASK_OWNER_MAX ||
            (task != XR_LIR_TASK_I64 && task != XR_LIR_TASK_BOOL && task != XR_LIR_TASK_UNIT && task != XR_LIR_TASK_CAPTURE) ||
            xr_lir_internal_task_borrowed(&f->values[v->operands[0] - 1]) ||
            xr_lir_internal_task_error(m, f, v->operands[0])) goto invalid;
        return XR_LIR_OK;
    }
    if (v->op == XR_LIR_TASK_AWAIT) {
        XrLirType task = f->values[v->operands[0] - 1].type;
        if (!xr_lir_task_handle(task) || (task == XR_LIR_TASK_CAPTURE ?
            !xr_lir_capture_result_type(m, v->type) : v->type != xr_lir_task_payload(task))) goto invalid;
        if (v->bits && v->bits != XR_LIR_AWAIT_LANDED && (v->bits != XR_LIR_AWAIT_CONSUME ||
            (task != XR_LIR_TASK_I64 && task != XR_LIR_TASK_BOOL && task != XR_LIR_TASK_UNIT && task != XR_LIR_TASK_CAPTURE) ||
            v->edge_count != 1 || xr_lir_internal_task_borrowed(&f->values[v->operands[0] - 1])))
            goto invalid;
        return XR_LIR_OK;
    }
    if (v->op == XR_LIR_THREAD_JOIN || v->op == XR_LIR_THREAD_DONE) {
        XrLirType task = f->values[v->operands[0] - 1].type;
        XrLirType result = v->op == XR_LIR_THREAD_DONE ? XR_LIR_I1 : xr_lir_task_payload(task);
        if (!xr_lir_task_handle(task) || v->type != result || v->bits || v->edge_count) goto invalid;
        return XR_LIR_OK;
    }
    if (v->op == XR_LIR_TASK_GUARDED_I64) {
        /* It reads what the guard ending the single predecessor proved. */
        if (f->values[v->operands[0] - 1].type != XR_LIR_TASK_I64 || v->type != XR_LIR_I64 || v->bits ||
            v->edge_count) goto invalid;
        return XR_LIR_OK;
    }
    if (v->op == XR_LIR_TASK_AWAIT_DISCARD_GUARD || v->op == XR_LIR_TASK_AWAIT_RAISE) {
        XrLirType task = f->values[v->operands[0] - 1].type;
        XrLirType result = v->op == XR_LIR_TASK_AWAIT_RAISE ? XR_LIR_UNIT : XR_LIR_I1;
        uint32_t borrowed = v->op == XR_LIR_TASK_AWAIT_RAISE && xr_lir_internal_task_borrowed(&f->values[v->operands[0] - 1]) ?
            XR_LIR_AWAIT_BORROWED : 0;
        if (!xr_lir_task_handle(task) || v->type != result || v->bits != borrowed || v->edge_count) goto invalid;
        return XR_LIR_OK;
    }
    if (v->op == XR_LIR_TASK_BEGIN_CANCEL_UNWIND || v->op == XR_LIR_TASK_IS_MAIN) {
        if (v->type != XR_LIR_I1 || v->edge_count ||
            (v->bits && !(f->test_deadline_guarded && v->source.path_length &&
                xr_lir_test_deadline_guard(v->op, v->bits)))) goto invalid;
        return XR_LIR_OK;
    }
    if (v->op == XR_LIR_TASK_YIELD && (f->cleanup_owner || f->generator)) goto invalid;
    if (v->op == XR_LIR_TASK_YIELD || v->op == XR_LIR_TASK_CHECK_CANCELLED || v->op == XR_LIR_SLEEP_RAISE || v->op == XR_LIR_CHANNEL_SEND_RAISE || v->op == XR_LIR_TASK_RAISE_CANCEL) {
        if (v->type != XR_LIR_UNIT || v->result || v->edge_count ||
            (v->bits && !(f->test_deadline_guarded && v->source.path_length &&
                xr_lir_test_deadline_guard(v->op, v->bits)))) goto invalid;
        return XR_LIR_OK;
    }
    if (v->op == XR_LIR_TASK_WAIT_RESULT) {
        XrLirType task = f->values[v->operands[0] - 1].type;
        if (v->type != XR_LIR_UNIT || !xr_lir_task_handle(task) || (v->bits && v->bits != XR_LIR_AWAIT_LANDED))
            goto invalid;
        return XR_LIR_OK;
    }
    if (v->op == XR_LIR_TASK_POLL) {
        XrLirType task = f->values[v->operands[0] - 1].type;
        XrLirTypeView option;
        const XrLirRecordField *fields = NULL;
        const XrLirSumVariant *variants = NULL;
        uint32_t field_count = 0, variant_count = 0;
        bool unit = task == XR_LIR_TASK_UNIT;
        XrLirType payload = xr_lir_task_payload(task);
        if (task == XR_LIR_TASK_AGGREGATE) {
            const XrLirInstructionView *spawn = xr_lir_internal_value_definition(f, v->operands[0]);
            if (!spawn || spawn->op != XR_LIR_GO || !spawn->callee || spawn->callee > m->function_count)
                goto invalid;
            payload = m->functions[spawn->callee - 1].result;
        }
        if (!xr_lir_task_handle(task) || v->bits != xr_lir_internal_task_error(m, f, v->operands[0]) ||
            xr_lir_type_view(m, v->type, &option) != XR_LIR_OK || option.kind != XR_LIR_TYPE_NULLABLE ||
            xr_lir_internal_task_result_error(m, option.element) != v->bits ||
            !xr_lir_sum_variants(m, option.element, &fields, &field_count, &variants, &variant_count) ||
            field_count != (unit ? 1u : 2u) || variant_count != XR_XIR_TASK_RESULT_COUNT ||
            (!unit && fields[0].type != payload) ||
            (task == XR_LIR_TASK_ARRAY_I64 && fields[0].array_element != XR_LIR_I64) ||
            fields[unit ? 0 : 1].type != XR_LIR_ERASED_ERROR) goto invalid;
        for (uint32_t i = 0, first = 0; i < variant_count; ++i) {
            uint32_t count = i != XR_XIR_TASK_RESULT_CANCELLED && !(unit && !i);
            if (variants[i].field_begin != first || variants[i].field_count != count) goto invalid;
            first += count;
        }
        return XR_LIR_OK;
    }
    if (v->op == XR_LIR_TASK_RELEASE || v->op == XR_LIR_TASK_UNWIND_RELEASE || v->op == XR_LIR_TASK_CANCEL) {
        if (v->type != XR_LIR_UNIT || !xr_lir_task_handle(f->values[v->operands[0] - 1].type)) goto invalid;
        return XR_LIR_OK;
    }
    if (v->op == XR_LIR_SCOPE_BEGIN) {
        if (v->type != XR_LIR_TASK_GROUP || v->bits > XR_LIR_SCOPE_CHECKED) goto invalid;
        return XR_LIR_OK;
    }
    if (v->op == XR_LIR_SCOPE_WATCH_UNIT || v->op == XR_LIR_SCOPE_WATCH_RESULT) {
        bool value = v->op == XR_LIR_SCOPE_WATCH_RESULT;
        const XrLirInstructionView *spawn = xr_lir_internal_value_definition(f,v->operands[1]);
        if (v->type != XR_LIR_UNIT || v->bits >= (value ? XR_LIR_SCOPE_CAPTURE_SLOTS : 1u) ||
            f->values[v->operands[0] - 1].type != XR_LIR_TASK_GROUP || !spawn || spawn->op != XR_LIR_SCOPED_GO ||
            (value ? spawn->type != XR_LIR_TASK_CAPTURE && spawn->type != XR_LIR_TASK_I64 : spawn->type != XR_LIR_TASK_UNIT) || spawn->operands[0] != v->operands[0] ||
            xr_lir_internal_task_error(m,f,v->operands[1]) ||
            xr_lir_internal_value_definition(f,v->operands[0])->bits != XR_LIR_SCOPE_CHECKED) goto invalid;
        return XR_LIR_OK;
    }
    if (v->op == XR_LIR_SCOPE_AWAIT_RESULT) {
        if (v->bits >= XR_LIR_SCOPE_CAPTURE_SLOTS || (v->type != XR_LIR_I64 && !xr_lir_capture_result_type(m,v->type)) ||
            f->values[v->operands[0] - 1].type != XR_LIR_TASK_GROUP ||
            xr_lir_internal_value_definition(f,v->operands[0])->bits != XR_LIR_SCOPE_CHECKED) goto invalid;
        return XR_LIR_OK;
    }
    if (v->op == XR_LIR_SCOPE_JOIN || v->op == XR_LIR_SCOPE_DRAIN_SLEEP || v->op == XR_LIR_SCOPE_RAISE_DRAINED ||
        v->op == XR_LIR_SCOPE_AWAIT_UNIT ||
        v->op == XR_LIR_SCOPE_JOIN_CHECK || v->op == XR_LIR_SCOPE_FINISH_OK ||
        v->op == XR_LIR_SCOPE_OPEN_FAILED || v->op == XR_LIR_SCOPE_RAISE_OPEN || v->op == XR_LIR_SCOPE_SUBMIT_FAILED ||
        v->op == XR_LIR_SCOPE_DRAIN_SUBMIT || v->op == XR_LIR_SCOPE_OPEN_STATUS ||
        v->op == XR_LIR_SCOPE_DRAIN_PENDING || v->op == XR_LIR_SCOPE_CAPTURE_DRAINED ||
        v->op == XR_LIR_SCOPE_CAPTURE_OPEN) {
        XrLirType result = v->op == XR_LIR_SCOPE_JOIN_CHECK || v->op == XR_LIR_SCOPE_OPEN_FAILED ||
            v->op == XR_LIR_SCOPE_SUBMIT_FAILED || v->op == XR_LIR_SCOPE_AWAIT_UNIT ? XR_LIR_I1 :
            v->op == XR_LIR_SCOPE_OPEN_STATUS ? XR_LIR_I64 : XR_LIR_UNIT;
        if (v->type != result || f->values[v->operands[0] - 1].type != XR_LIR_TASK_GROUP ||
            (v->bits && !(v->op == XR_LIR_SCOPE_JOIN && v->bits == XR_LIR_AWAIT_LANDED))) goto invalid;
        if (v->op != XR_LIR_SCOPE_JOIN &&
            xr_lir_internal_value_definition(f,v->operands[0])->bits != XR_LIR_SCOPE_CHECKED) goto invalid;
        if ((v->op == XR_LIR_SCOPE_RAISE_OPEN || v->op == XR_LIR_SCOPE_CAPTURE_OPEN) &&
            f->values[v->operands[1] - 1].type != XR_LIR_I64) goto invalid;
        return XR_LIR_OK;
    }
    if (v->op == XR_LIR_SCOPE_PROPAGATE_PENDING) {
        if (v->type != XR_LIR_UNIT || v->bits) goto invalid;
        return XR_LIR_OK;
    }
    if (v->op == XR_LIR_GO || v->op == XR_LIR_SCOPED_GO) {
        uint32_t prefix = v->op == XR_LIR_SCOPED_GO;
        if (v->operand_count < prefix || (prefix && f->values[v->operands[0] - 1].type != XR_LIR_TASK_GROUP)) goto invalid;
        if (!v->callee || v->callee > m->function_count || !xr_lir_task_handle(v->type) ||
            (v->bits & ~(uint64_t)(XR_LIR_GO_MAY_SUSPEND | XR_LIR_GO_MAIN | XR_LIR_GO_BACKGROUND | XR_LIR_GO_PINNED |
                XR_LIR_GO_THREAD))) goto invalid;
        /* A scope waits for its members, so none is ever background. */
        if (prefix && (v->bits & XR_LIR_GO_BACKGROUND)) goto invalid;
        if ((v->bits & XR_LIR_GO_MAIN) && (v->bits & XR_LIR_GO_PINNED)) goto invalid;
        /* A thread is a pinned spawn of a body that never suspends, outside
         * every scope, and the end of the program waits for it. */
        if ((v->bits & XR_LIR_GO_THREAD) &&
            (prefix || (v->bits & ~(uint64_t)XR_LIR_GO_THREAD) != XR_LIR_GO_PINNED)) goto invalid;
        const XrLirFunctionData *worker = &m->functions[v->callee - 1];
        const bool capture = v->type == XR_LIR_TASK_CAPTURE;
        const bool aggregate = v->type == XR_LIR_TASK_AGGREGATE;
        if (aggregate && (!xr_lir_internal_task_result(m, worker->result) || worker->error ||
            v->op != XR_LIR_GO || v->bits != XR_LIR_GO_SYNC)) goto invalid;
        if (capture && (!xr_lir_capture_result_type(m, worker->result) || worker->error ||
            (v->bits & (XR_LIR_GO_THREAD | XR_LIR_GO_BACKGROUND)) || !(v->bits & XR_LIR_GO_MAY_SUSPEND)))
            goto invalid;
        if (worker->generator || (worker->task_parameter_errors &&
            (prefix || (v->bits & (XR_LIR_GO_THREAD | XR_LIR_GO_MAIN | XR_LIR_GO_BACKGROUND | XR_LIR_GO_PINNED))))) goto invalid;
        uint32_t arguments = xr_lir_worker_arguments(worker->parameter_count, worker->parameter_types);
        bool mixed_parameters = xr_lir_task_mixed_parameters(m, arguments, worker->parameter_types);
        if (worker->error && !xr_lir_fieldless_error(m,worker->error,NULL) &&
            (!worker->task_error_literal || v->op == XR_LIR_SCOPED_GO)) goto invalid;
        if (worker->kind == XR_LIR_FUNCTION_EXTERNAL || worker->initializer_module || worker->cleanup_owner ||
            worker->test_error_boundary || worker->test_deadline_guarded ||
            (!capture && !aggregate && worker->result != xr_lir_task_payload(v->type)) ||
            (v->type == XR_LIR_TASK_ARRAY_I64 && worker->array_result != XR_LIR_I64) ||
            arguments != v->operand_count - prefix || v->callee == m->startup_entry) goto invalid;
        for (uint32_t a = 0; a < arguments; ++a) {
            const XrLirValueData *actual = &f->values[v->operands[a + prefix] - 1];
            if (worker->parameter_types[a] != actual->type) goto invalid;
            if (xr_lir_task_handle(actual->type) && xr_lir_internal_task_error(m, f, v->operands[a + prefix]) !=
                xr_lir_internal_task_parameter_error(worker, a)) {
                message = "Task spawn argument and formal have different business error types";
                goto invalid;
            }
            if (xr_lir_net_argument_storage(m, actual->type) &&
                ((v->op != XR_LIR_GO && v->op != XR_LIR_SCOPED_GO) ||
                 (v->bits & ~(uint64_t)(XR_LIR_GO_MAY_SUSPEND | XR_LIR_GO_MAIN)))) goto invalid;
            if (actual->type == XR_LIR_I64 || (actual->type == XR_LIR_I1 && mixed_parameters)) continue;
            if (worker->consumed_parameter_count || xr_lir_channel_byte_array_endpoint(actual->type)) goto invalid;
            if (mixed_parameters && xr_lir_task_callable_argument(m, actual->type)) {
                uint32_t value = v->operands[a + prefix];
                const XrLirInstructionView *origin = xr_lir_internal_value_definition(f, value);
                while (origin) {
                    uint32_t source;
                    if (origin->op == XR_LIR_FUNCTION_WEAKEN && origin->operand_count == 1)
                        source = origin->operands[0];
                    else if (origin->op == XR_LIR_FUNCTION_BIND && origin->operand_count == 2)
                        source = origin->operands[1];
                    else break;
                    if (!source || source >= value) goto invalid;
                    value = source;
                    origin = xr_lir_internal_value_definition(f, value);
                }
                XrLirCallableType signature;
                if (xr_lir_callable_type_view(m, actual->type, &signature) != XR_LIR_OK ||
                    (signature.flags & XR_LIR_CALLABLE_C_ABI) || (v->op != XR_LIR_GO && v->op != XR_LIR_SCOPED_GO) ||
                    (v->bits & ~((uint64_t)XR_LIR_GO_MAY_SUSPEND))) goto invalid;
                if (!origin) {
                    const XrLirValueData *formal = &f->values[value - 1];
                    if (!(signature.flags & XR_LIR_CALLABLE_SENDABLE) || !formal->parameter ||
                        formal->instruction >= f->parameter_count || f->parameters[formal->instruction] != value ||
                        formal->instruction < f->closure.capture_count ||
                        !lir_callable_parameter_persistent(f, formal->instruction, NULL)) goto invalid;
                    continue;
                }
                if (origin->op != XR_LIR_FUNCTION_REF) goto invalid;
                for (uint32_t p = 0; p < origin->operand_count; ++p) {
                    uint32_t capture_value = origin->operands[p];
                    if (!capture_value || capture_value > f->value_count || f->values[capture_value - 1].type != XR_LIR_I64) goto invalid;
                }
                continue;
            }
            if (xr_lir_channel_endpoint(actual->type) || ((actual->type == XR_LIR_STRING || xr_lir_task_atomic_argument(actual->type) ||
                xr_lir_task_handle(actual->type) ||
                xr_lir_task_class_argument(m,actual->type)) && mixed_parameters)) continue;
            if (arguments != 1 || (v->bits & XR_LIR_GO_MAY_SUSPEND) || actual->type != XR_LIR_ARRAY || actual->array_element != XR_LIR_I64 ||
                worker->values[worker->parameters[a] - 1].array_element != XR_LIR_I64) goto invalid;
        }
        return XR_LIR_OK;
    }
    if (v->op == XR_LIR_CALL || v->op == XR_LIR_INVOKE) {
        if (!v->callee || v->callee > m->function_count)
            goto invalid;
        const XrLirFunctionData *callee = &m->functions[v->callee - 1];
        if ((callee->error != 0) != (v->op == XR_LIR_INVOKE) || v->callee==m->startup_entry ||
            callee->test_error_boundary || (callee->test_deadline_guarded &&
                (!f->test_error_boundary || v->op != XR_LIR_INVOKE)) || callee->generator ||
            (callee->cleanup_owner && callee->cleanup_owner != function) ||
            (v->op==XR_LIR_INVOKE && (!!callee->initializer_module!=(function==m->startup_entry)) &&
                !(function==m->startup_entry && callee->result==XR_LIR_UNIT && lir_test_failure(m,callee->error))))
            goto invalid;
        for (uint32_t p = 0; p < callee->callable_parameter_count; ++p) {
            XrLirFunctionCallableParameter parameter = callee->callable_parameters[p];
            if ((parameter.contract.escaping || parameter.parameter < callee->closure.capture_count) &&
                parameter.parameter < v->operand_count &&
                !xr_lir_internal_callable_persistent(m, f, v->operands[parameter.parameter])) goto invalid;
        }
        if (!lir_signature_matches(m, f, v, callee->parameter_types, callee->parameter_count,
                                   callee->result))
            goto invalid;
        for (uint32_t p = 0; p < callee->parameter_count; ++p) {
            if (!xr_lir_task_handle(callee->parameter_types[p])) continue;
            if (xr_lir_internal_task_error(m, f, v->operands[p]) !=
                xr_lir_internal_task_parameter_error(callee, p)) {
                message = "Task argument and formal have different business error types";
                goto invalid;
            }
        }
        if (v->op == XR_LIR_INVOKE && !lir_invoke_forwarded(m, f, v)) goto invalid;
        if (!xr_lir_internal_array_instruction(m, f, v)) goto invalid;
        return XR_LIR_OK;
    }
    if (v->op == XR_LIR_CALL_INTRINSIC) {

        for (uint32_t i = 0; i < m->intrinsic_count; ++i) {
            const XrLirIntrinsic *entry = &m->intrinsics[i];
            if (entry->id != v->intrinsic)
                continue;
            if (xr_lir_map_intrinsic_valid(m, entry)) {
                if (entry->operation == XR_LIR_MAP_OP_NEW) {
                    if (entry->result != v->type || v->operand_count % 2 ||
                        (xr_lir_json_map_element(m,v->type) && v->operand_count)) goto invalid;
                    if (v->type == XR_LIR_MAP_STRING_STRING || v->type == XR_LIR_MAP_STRING_BOOL ||
                        v->type == XR_LIR_MAP_STRING_F64) {
                        if (v->operand_count != 2) goto invalid;
                        const XrLirValueData *keys = &f->values[v->operands[0] - 1];
                        const XrLirValueData *values = &f->values[v->operands[1] - 1];
                        if (keys->type != XR_LIR_ARRAY || keys->array_element != XR_LIR_STRING ||
                            values->type != XR_LIR_ARRAY || values->array_element != xr_lir_map_element(v->type))
                            goto invalid;
                    } else for (uint32_t p = 0; p < v->operand_count; ++p) {
                        XrLirType expected = p % 2 ? XR_LIR_I64 : XR_LIR_STRING;
                        if (f->values[v->operands[p] - 1].type != expected) goto invalid;
                    }
                } else if (!lir_signature_matches(m, f, v, entry->parameters, entry->parameter_count, entry->result) ||
                    !xr_lir_internal_array_instruction(m, f, v)) goto invalid;
                if (entry->parameter_count && entry->parameters[0] == XR_LIR_STATE_REF) {
                    XrLirStateReference shape = f->values[v->operands[0] - 1].state_reference;
                    XrLirType element = xr_lir_json_map_element(m,shape.payload);
                    if (!shape.mutable || !element ||
                        (entry->operation == XR_LIR_MAP_OP_SET && entry->parameters[2] != element)) goto invalid;
                }
                return XR_LIR_OK;
            }
            if (xr_lir_range_intrinsic_valid(entry)) {
                if (!lir_signature_matches(m, f, v, entry->parameters, entry->parameter_count, entry->result)) goto invalid;
                return XR_LIR_OK;
            }
            if (xr_lir_string_intrinsic_valid(entry)) {
                if (!lir_signature_matches(m, f, v, entry->parameters, entry->parameter_count, entry->result)) goto invalid;
                if ((entry->operation == XR_LIR_STRING_OP_APPEND_STATE || entry->operation == XR_LIR_STRING_OP_BORROW_STATE)) {
                    XrLirStateReference shape = f->values[v->operands[0] - 1].state_reference;
                    if (shape.payload != XR_LIR_STRING || !shape.mutable) goto invalid;
                }
                return XR_LIR_OK;
            }
            if (entry->operation == XR_LIR_INTRINSIC_DISPLAY) {
                if (!xr_lir_display_intrinsic_valid(entry) || v->operand_count != 1 ||
                    v->type != XR_LIR_STRING ||
                    !xr_lir_display_type(m, f->values[v->operands[0] - 1].type)) goto invalid;
                return XR_LIR_OK;
            }
            if (xr_lir_internal_slice_intrinsic_valid(m, entry)) {
                XrLirSliceIntrinsic slice;
                if (!lir_signature_matches(m, f, v, entry->parameters, entry->parameter_count, entry->result) ||
                    xr_lir_slice_intrinsic_view(m, entry->id, &slice) != XR_LIR_OK) goto invalid;
                if (slice.operation == XR_LIR_SLICE_OP_STRICT_UTF8 &&
                    (!f->strict_utf8 || f->parameter_count != 1 || v->operands[0] != f->parameters[0])) goto invalid;
                if (slice.operation == XR_LIR_SLICE_OP_NEW) {
                    const XrLirValueData *binding = &f->values[v->operands[0] - 1];
                    if (slice.binding_type == XR_LIR_STATE_REF) {
                        XrLirType payload = slice.state_string ? XR_LIR_STRING : XR_LIR_ARRAY;
                        XrLirType element = slice.state_string ? XR_LIR_TYPE_INVALID : slice.element;
                        if (binding->state_reference.payload != payload ||
                            binding->state_reference.array_element != element) goto invalid;
                    } else if (slice.binding_type == XR_LIR_STRING_CELL) {
                        const XrLirInstructionView *root = xr_lir_internal_value_definition(f, v->operands[0]);
                        if (slice.element != XR_LIR_U8 || binding->array_element || v->operand_count != 1 ||
                            !root || root->op != XR_LIR_CELL_NEW) goto invalid;
                    } else if (slice.binding_type == XR_LIR_STRING) {
                        if (slice.element != XR_LIR_U8 || binding->array_element || v->operand_count != 1) goto invalid;
                    } else if (binding->array_element != slice.element) goto invalid;
                }
                return XR_LIR_OK;
            }
            if (entry->operation) {
                goto invalid;
            }
            const XrLirArrayIntrinsic *shape = xr_lir_internal_array_intrinsic(m, v->intrinsic);
            if (shape) {
                if (!lir_array_intrinsic_signature(m, f, v, entry, shape) ||
                    !xr_lir_internal_array_instruction(m, f, v)) goto invalid;
                return XR_LIR_OK;
            }
            bool cell = entry->result >= XR_LIR_I64_CELL;
            for (uint32_t p = 0; p < entry->parameter_count; ++p)
                cell |= entry->parameters[p] >= XR_LIR_I64_CELL;
            if (cell || !entry->scalar_sync ||
                !lir_signature_matches(m, f, v, entry->parameters, entry->parameter_count,
                                       entry->result))
                goto invalid;
            return XR_LIR_OK;
        }
        xr_lir_internal_error(d, "intrinsic is not registered", function, 0, 0, &v->source);
        if (d)
            d->status = XR_LIR_UNSUPPORTED;
        return XR_LIR_UNSUPPORTED;
    }
    if (((v->op >= XR_LIR_MODULE_BEGIN && v->op <= XR_LIR_STATE_WRITE) ||
         v->op == XR_LIR_STATE_GROUP_INITIALIZE) ? !lir_state_instruction_types(m, f, v) :
        !lir_scalar_instruction_types(m, f, v))
        goto invalid;
    if (!xr_lir_internal_array_instruction(m, f, v)) goto invalid;
    return XR_LIR_OK;
invalid:
    return xr_lir_internal_error(d, message, function, 0, 0, &v->source);
}

static bool lir_definition(const XrLirFunctionData *f, uint8_t *seen, uint32_t value,
                           XrLirType type, uint32_t block, uint32_t instruction, bool parameter) {
    if (!value || value > f->value_count || seen[value - 1])
        return false;
    const XrLirValueData *v = &f->values[value - 1];
    if (v->type != type || v->block != block || v->instruction != instruction ||
        v->parameter != parameter)
        return false;
    seen[value - 1] = 1;
    return true;
}

/* Whether one-based block B is entered only on a failure edge: the second
 * edge of a FAIL_BR or the last edge of a landed await. */
static bool lir_failure_landing(const XrLirFunctionData *f, uint32_t b) {
    for (uint32_t p = 0; p < f->block_count; ++p) {
        const XrLirBlockData *block = &f->blocks[p];
        if (!block->instruction_count) continue;
        const XrLirInstructionView *term = &block->instructions[block->instruction_count - 1].view;
        if ((term->op == XR_LIR_FAIL_BR || xr_lir_failure_landed(term)) && term->edge_count &&
            term->edges[term->edge_count - 1].target == b) return true;
    }
    return false;
}

static XrLirStatus lir_definitions(const XrLirModule *m, uint32_t index, uint8_t *seen,
                                   bool *scopes, XrLirDiagnostic *d) {
    const XrLirFunctionData *f = &m->functions[index];
    uint32_t scope_count = 0;
    for (uint32_t p = 0; p < f->parameter_count; ++p) {
        *scopes |= xr_lir_cell_value_type(m,f->parameter_types[p],NULL);
        if (!lir_definition(f, seen, f->parameters[p], f->parameter_types[p], 0, p, true))
            return xr_lir_internal_error(d, "function parameter definition is inconsistent",
                                         index + 1, 0, 0, NULL);
    }
    for (uint32_t b = 0; b < f->block_count; ++b) {
        const XrLirBlockData *block = &f->blocks[b];
        if ((block->parameter_count && !block->parameters) || !block->instructions ||
            !block->instruction_count || block->instruction_count > block->instruction_capacity ||
            !block->terminated)
            return xr_lir_internal_error(d, "block has no complete terminator", index + 1, b + 1, 0,
                                         NULL);
        for (uint32_t p = 0; p < block->parameter_count; ++p) {
            uint32_t id = block->parameters[p];
            if (!id || id > f->value_count ||
                f->values[id - 1].type == XR_LIR_FUNCTION_SCOPE || f->values[id - 1].type == XR_LIR_I64_REF ||
                f->values[id - 1].type == XR_LIR_MAP_JSON_CELL ||
                xr_lir_local_map_binding_payload(m, f->values[id - 1].type) ||
                !xr_lir_internal_type_valid(m, f->values[id - 1].type, false) ||
                !lir_definition(f, seen, id, f->values[id - 1].type, b + 1, p, true))
                return xr_lir_internal_error(d, "block parameter definition is inconsistent",
                                             index + 1, b + 1, 0, NULL);
            *scopes |= xr_lir_cell_value_type(m,f->values[id - 1].type,NULL);
        }
        for (uint32_t i = 0; i < block->instruction_count; ++i) {
            const XrLirInstructionView *v = &block->instructions[i].view;
            *scopes |= v->op == XR_LIR_FUNCTION_SCOPE_ENTER || v->op == XR_LIR_FUNCTION_SCOPE_LEAVE ||
                v->op == XR_LIR_FUNCTION_BIND || xr_lir_cell_value_type(m,v->type,NULL);
            scope_count += v->op == XR_LIR_FUNCTION_SCOPE_ENTER;
            if (v->op == XR_LIR_CELL_NEW && b + 1 != f->entry && !xr_lir_class_ref_payload(m, v->type) &&
                v->type != XR_LIR_I64_CELL && v->type != XR_LIR_ARRAY_CELL &&
                v->type != XR_LIR_STRING_CELL && !xr_lir_map_local_cell(m, v->type) && v->type != XR_LIR_SET_I64_CELL &&
                !xr_lir_cell_value_type(m,v->type,NULL))
                return xr_lir_internal_error(d, "Cell storage requires the activation entry block",
                                             index + 1, b + 1, i + 1, &v->source);
            bool terminal = xr_lir_internal_terminal(v->op);
            if (terminal != (i == block->instruction_count - 1))
                return xr_lir_internal_error(d, "terminator must be the final instruction",
                                             index + 1, b + 1, i + 1, &v->source);
            if ((xr_lir_task_timeout(v->op) || v->op == XR_LIR_TASK_YIELD) &&
                (f->cleanup_owner || (block->cleanup && block->cleanup->frontier &&
                    !(f->may_cancel && block->instruction_count - i == 3 &&
                      block->instructions[i + 1].view.op == XR_LIR_FAIL_STATUS &&
                      block->instructions[i + 2].view.op == XR_LIR_FAIL_BR))))
                return xr_lir_internal_error(d, "yield or Task.timeout requires an ordinary activation and a failure edge under active cleanup",
                                             index + 1, b + 1, i + 1, &v->source);
            if ((v->op == XR_LIR_TASK_BEGIN_CANCEL_UNWIND || v->op == XR_LIR_TASK_RAISE_CANCEL ||
                 v->op == XR_LIR_TASK_AWAIT_DISCARD_GUARD || v->op == XR_LIR_TASK_AWAIT_RAISE ||
                 v->op == XR_LIR_SCOPE_DRAIN_SLEEP || v->op == XR_LIR_SCOPE_RAISE_DRAINED ||
                 v->op == XR_LIR_SCOPE_JOIN_CHECK || v->op == XR_LIR_SCOPE_FINISH_OK ||
                 v->op == XR_LIR_SCOPE_OPEN_FAILED || v->op == XR_LIR_SCOPE_RAISE_OPEN ||
                 v->op == XR_LIR_SCOPE_SUBMIT_FAILED || v->op == XR_LIR_SCOPE_DRAIN_SUBMIT ||
                 v->op == XR_LIR_SCOPE_OPEN_STATUS || v->op == XR_LIR_SCOPE_WATCH_UNIT || v->op == XR_LIR_SCOPE_AWAIT_UNIT ||
                 v->op == XR_LIR_SCOPE_WATCH_RESULT || v->op == XR_LIR_SCOPE_AWAIT_RESULT ||
                 v->op == XR_LIR_SCOPE_DRAIN_PENDING || v->op == XR_LIR_SCOPE_CAPTURE_DRAINED ||
                 v->op == XR_LIR_SCOPE_CAPTURE_OPEN || v->op == XR_LIR_SCOPE_PROPAGATE_PENDING ||
                 v->op == XR_LIR_SLEEP_GUARD || v->op == XR_LIR_SLEEP_RAISE || xr_lir_channel_wait_guard(v->op) || v->op == XR_LIR_CHANNEL_SEND_RAISE) &&
                !xr_lir_test_deadline_guard(v->op, v->bits) &&
                (!f->has_cleanups || !block->cleanup || !block->cleanup->frontier))
                return xr_lir_internal_error(d, (v->op == XR_LIR_SLEEP_GUARD || v->op == XR_LIR_SLEEP_RAISE)
                    ? "sleep landing requires an active cleanup frontier" : (xr_lir_channel_wait_guard(v->op) || v->op == XR_LIR_CHANNEL_SEND_RAISE)
                    ? "channel send landing requires an active cleanup frontier" : "cancellation landing requires an active cleanup frontier",
                    index + 1, b + 1, i + 1, &v->source);
            if (v->op == XR_LIR_TASK_UNWIND_RELEASE) {
                const XrLirInstructionView *term = lir_terminator(f,b);
                XrLirOp exit = term->op;
                if (exit != XR_LIR_TASK_RAISE_CANCEL && exit != XR_LIR_TASK_AWAIT_RAISE && exit != XR_LIR_SCOPE_RAISE_DRAINED &&
                    exit != XR_LIR_SLEEP_RAISE && exit != XR_LIR_CHANNEL_SEND_RAISE && exit != XR_LIR_SCOPE_RAISE_OPEN &&
                    exit != XR_LIR_MANAGED_FAILURE && exit != XR_LIR_RETURN_ERROR && exit != XR_LIR_FAIL_RETURN &&
                    !(exit == XR_LIR_PANIC_ERROR && !term->edge_count) &&
                    exit != XR_LIR_SCOPE_PROPAGATE_PENDING && !lir_failure_landing(f, b + 1))
                    return xr_lir_internal_error(d, "task unwind release requires a guarded failure exit",
                        index + 1, b + 1, i + 1, &v->source);
            }
            if (v->op == XR_LIR_GUARDED_CLASS_SLOT_READ &&
                (!f->has_cleanups || !block->cleanup || block->cleanup->frontier != v->callee ||
                 !xr_lir_class_guard_cleanup(m, v->callee, true, NULL)))
                return xr_lir_internal_error(d, "protected snapshot requires its active registered cleanup",
                    index + 1, b + 1, i + 1, &v->source);
            if ((xr_lir_guarded_call(v->op) || v->op == XR_LIR_GUARDED_CLASS_SLOT_WRITE) &&
                (!f->has_cleanups || !block->cleanup || block->cleanup->frontier != v->callee ||
                 f->callable_parameter_count != 1 || !f->callable_parameters ||
                 f->callable_parameters[0].parameter != 1 ||
                 f->callable_parameters[0].contract.mode != XR_PARAM_READ ||
                 f->callable_parameters[0].contract.escaping))
                return xr_lir_internal_error(d, "guarded callback requires its borrowed formal and active release",
                    index + 1, b + 1, i + 1, &v->source);
            if (v->op == XR_LIR_ARITHMETIC_PANIC &&
                (!f->has_cleanups || !block->cleanup || !block->cleanup->frontier))
                return xr_lir_internal_error(d, "arithmetic panic requires an active cleanup frontier",
                    index + 1, b + 1, i + 1, &v->source);
            if ((v->op == XR_LIR_HOST_DIRECTORY_CLEANUP_POLL ||
                 (v->op >= XR_LIR_HOST_DIRECTORY_FRAME && v->op <= XR_LIR_HOST_DIRECTORY_FAIL)) && !f->has_cleanups)
                return xr_lir_internal_error(d, "directory cancellation check requires a cleanup owner",
                    index + 1, b + 1, i + 1, &v->source);
            if ((xr_lir_checked_managed(v->op) || v->op == XR_LIR_CHECKED_EMPTY_ARRAY || v->op == XR_LIR_MANAGED_FAILURE) && !f->has_cleanups)
                return xr_lir_internal_error(d, "checked allocation requires a cleanup owner",
                    index + 1, b + 1, i + 1, &v->source);
            if (v->op == XR_LIR_HOST_PIPE_CLEANUP_FINISH && !f->has_cleanups)
                return xr_lir_internal_error(d, "Pipe cleanup finish requires a cleanup owner",
                    index + 1, b + 1, i + 1, &v->source);
            if (v->op == XR_LIR_CLASS_ARRAY_PUSH_STATUS && !lir_checked_append_body(f))
                return xr_lir_internal_error(d, "Class append status requires its synchronous borrow body",
                    index + 1, b + 1, i + 1, &v->source);
            if (v->callee > m->function_count)
                return xr_lir_internal_error(d, "callee is outside its module",
                    index + 1, b + 1, i + 1, &v->source);
            if (v->callee && lir_checked_append_body(&m->functions[v->callee - 1]) !=
                (v->op == XR_LIR_CHECKED_DIRECT_CALL))
                return xr_lir_internal_error(d, "checked direct call requires its private synchronous borrow body",
                    index + 1, b + 1, i + 1, &v->source);
            if (v->op == XR_LIR_CHECKED_ARRAY_PUSH && (!block->cleanup || !block->cleanup->frontier))
                return xr_lir_internal_error(d, "checked append requires an active cleanup frontier",
                    index + 1, b + 1, i + 1, &v->source);
            if ((v->op == XR_LIR_CLEANUP_CLASS_BOOL_CLEAR || v->op == XR_LIR_CLEANUP_CLASS_READ_RELEASE) &&
                !xr_lir_class_guard_cleanup(m, index + 1, true, NULL))
                return xr_lir_internal_error(d, "Class atomic release requires its complete cleanup body",
                    index + 1, b + 1, i + 1, &v->source);
            XrLirStatus status = xr_lir_internal_instruction_check(m, index + 1, v, d);
            if (status != XR_LIR_OK) {
                if (d) {
                    d->status = status;
                    d->function = index + 1;
                    d->block = b + 1;
                    d->instruction = i + 1;
                }
                return status;
            }
            if (terminal || v->type == XR_LIR_UNIT) {
                if (!v->result)
                    continue;
            } else if (lir_definition(f, seen, v->result, v->type, b + 1, i, false))
                continue;
            return xr_lir_internal_error(d, "instruction result definition is inconsistent",
                                         index + 1, b + 1, i + 1, &v->source);
        }
    }
    if (scope_count != f->scope_count)
        return xr_lir_internal_error(d, "scope producer count is inconsistent", index + 1, 0, 0, NULL);
    for (uint32_t v = 0; v < f->value_count; ++v)
        if (!seen[v])
            return xr_lir_internal_error(d, "value has no definition", index + 1, 0, 0, NULL);
    return XR_LIR_OK;
}

typedef struct LirGraph {
    uint32_t count, entry;
    uint32_t *memory, *offsets, *predecessors, *order, *rank, *idom, *stack, *next, *cursor;
    uint8_t *multiplicity;
    uint32_t *cleanup_rank;
    bool owns_multiplicity;
} LirGraph;

static const XrLirInstructionView *lir_terminator(const XrLirFunctionData *f, uint32_t block) {
    const XrLirBlockData *b = &f->blocks[block];
    XR_DCHECK(b->instruction_count > 0, "validated block has a terminator");
    return &b->instructions[b->instruction_count - 1].view;
}

static XrLirStatus lir_graph_create(const XrLirFunctionData *f, LirGraph *g) {
    uint64_t edge_count = 0;
    for (uint32_t b = 0; b < f->block_count; ++b)
        edge_count += lir_terminator(f, b)->edge_count;
    uint64_t words = (uint64_t) f->block_count * 7 + edge_count + 1;
    if (edge_count > UINT32_MAX || words > SIZE_MAX / sizeof(uint32_t))
        return XR_LIR_OUT_OF_MEMORY;
    g->memory = xr_malloc((size_t) words * sizeof(*g->memory));
    if (!g->memory)
        return XR_LIR_OUT_OF_MEMORY;
    memset(g->memory, 0, (size_t) words * sizeof(*g->memory));
    g->count = f->block_count;
    g->entry = f->entry - 1;
    g->offsets = g->memory;
    g->predecessors = g->offsets + g->count + 1;
    g->order = g->predecessors + (size_t) edge_count;
    g->rank = g->order + g->count;
    g->idom = g->rank + g->count;
    g->stack = g->idom + g->count;
    g->next = g->stack + g->count;
    g->cursor = g->next + g->count;
    for (uint32_t b = 0; b < g->count; ++b) {
        g->rank[b] = UINT32_MAX;
        g->idom[b] = UINT32_MAX;
        const XrLirInstructionView *term = lir_terminator(f, b);
        for (uint32_t e = 0; e < term->edge_count; ++e) {
            uint32_t target = term->edges[e].target - 1;
            if (target == g->entry)
                return XR_LIR_VERIFY_ERROR;
            ++g->offsets[target + 1];
        }
    }
    for (uint32_t b = 0; b < g->count; ++b) {
        g->offsets[b + 1] += g->offsets[b];
        g->cursor[b] = g->offsets[b];
    }
    for (uint32_t b = 0; b < g->count; ++b) {
        const XrLirInstructionView *term = lir_terminator(f, b);
        for (uint32_t e = 0; e < term->edge_count; ++e) {
            uint32_t target = term->edges[e].target - 1;
            g->predecessors[g->cursor[target]++] = b;
        }
    }
    return XR_LIR_OK;
}

static bool lir_graph_order(const XrLirFunctionData *f, LirGraph *g) {
    uint32_t depth = 1, count = 0;
    g->stack[0] = g->entry;
    g->rank[g->entry] = 0;
    while (depth) {
        uint32_t b = g->stack[depth - 1];
        const XrLirInstructionView *term = lir_terminator(f, b);
        if (g->next[b] < term->edge_count) {
            uint32_t target = term->edges[g->next[b]++].target - 1;
            if (g->rank[target] == UINT32_MAX) {
                g->rank[target] = 0;
                g->stack[depth++] = target;
            }
        } else {
            g->order[count++] = b;
            --depth;
        }
    }
    if (count != g->count)
        return false;
    for (uint32_t i = 0; i < count / 2; ++i) {
        uint32_t saved = g->order[i];
        g->order[i] = g->order[count - i - 1];
        g->order[count - i - 1] = saved;
    }
    for (uint32_t i = 0; i < count; ++i)
        g->rank[g->order[i]] = i;
    return true;
}

static bool lir_startup_publication(const XrLirModule *m,const XrLirFunctionData *f,
    uint32_t block,const XrLirInstructionView *call) {
    if (!m->functions[call->callee-1].initializer_module) {
        /* A selected test runs after all initializer publication and may
         * return TestFailure only to the startup's uncaught-error exit. */
        uint32_t success = call->edges[0].target - 1;
        return f->result == XR_LIR_UNIT && f->blocks[success].instruction_count == 1 &&
            lir_terminator(f, success)->op == XR_LIR_RET;
    }
    if (!m->state_layout_set) return true;
    const XrLirBlockData *from=&f->blocks[block],*normal=&f->blocks[call->edges[0].target-1];
    uint32_t owner=m->functions[call->callee-1].initializer_module-1;
    if (from->instruction_count<2) return false;
    const XrLirInstructionView *begin=&from->instructions[from->instruction_count-2].view;
    const XrLirInstructionView *ready=&normal->instructions[0].view;
    uint32_t state=f->parameters[0];
    return begin->op==XR_LIR_MODULE_BEGIN && ready->op==XR_LIR_MODULE_READY &&
        begin->bits==owner && ready->bits==owner &&
        begin->operands[0]==state && ready->operands[0]==state &&
        (!call->operand_count || call->operands[0]==state);
}

/* A try? landing discards its error. An owner-free error is not used at all;
 * a managed error is released exactly once, here, before the absent branch. */
static bool lir_optional_landing(const XrLirModule *m, const XrLirFunctionData *f, const XrLirBlockData *failed) {
    uint32_t error = failed->parameters[0], drops = 0;
    bool managed = xr_lir_block_owner_type(m, f->values[error - 1].type);
    for (uint32_t i = 0; i + 1 < failed->instruction_count; ++i) {
        const XrLirInstructionView *v = &failed->instructions[i].view;
        if (v->op == XR_LIR_VALUE_DROP && v->operands[0] == error) ++drops;
        else if (v->op != XR_LIR_SLICE_CLEANUP && v->op != XR_LIR_SLICE_FORMAL_CLEANUP) return false;
    }
    return drops == (managed ? 1u : 0u);
}
/* A propagation exit forwards the received error itself, or SUM_WIDEN of it
 * defined in the landing and read by nothing but the exit, so a landing can
 * widen what it received but never forge an error. */
static bool lir_landing_forwards(const XrLirBlockData *failed, const XrLirInstructionView *exit) {
    uint32_t received = failed->parameters[0], forwarded = exit->operands[0];
    if (forwarded == received) return true;
    if (exit->op != XR_LIR_RETURN_ERROR) return false;
    const XrLirInstructionView *widen = NULL;
    for (uint32_t i = 0; i + 1 < failed->instruction_count; ++i) {
        const XrLirInstructionView *v = &failed->instructions[i].view;
        if (v->op == XR_LIR_SUM_WIDEN && v->result == forwarded) { widen = v; continue; }
        for (uint32_t a = 0; a < v->operand_count; ++a)
            if (v->operands[a] == forwarded) return false;
    }
    return widen && widen->operands[0] == received;
}
static bool lir_invoke_releases_string_cell(const XrLirModule *m, const XrLirFunctionData *f,
    const XrLirInstructionView *invoke, const XrLirInstructionView *release) {
    if (invoke->op != XR_LIR_INVOKE || release->op != XR_LIR_STRING_CELL_DROP ||
        release->operand_count != 1 || !release->operands) return false;
    uint32_t cell = release->operands[0];
    if (!cell || cell > f->value_count || !xr_lir_late_string_cell(f, &f->values[cell - 1])) return false;
    for (uint32_t a = 0; a < invoke->operand_count; ++a) {
        const XrLirInstructionView *borrow = xr_lir_internal_value_definition(f, invoke->operands[a]);
        if (xr_lir_string_role(m, borrow) == XR_LIR_STRING_OP_BORROW_CELL && borrow->operands[0] == cell)
            return true;
    }
    return false;
}

static bool lir_invoke_landing_cleanup(const XrLirModule *m, const XrLirFunctionData *f,
    const XrLirInstructionView *invoke, const XrLirBlockData *failed) {
    for (uint32_t i = 0; i + 1 < failed->instruction_count; ++i) {
        const XrLirInstructionView *v = &failed->instructions[i].view;
        if (v->op != XR_LIR_SLICE_CLEANUP && v->op != XR_LIR_SLICE_FORMAL_CLEANUP &&
            !lir_invoke_releases_string_cell(m, f, invoke, v)) return false;
    }
    return true;
}

static bool lir_optional_error_branch(const XrLirFunctionData *f,const XrLirInstructionView *branch) {
    const XrLirBlockData *absent=&f->blocks[branch->edges[0].target-1];
    if (absent->instruction_count!=2) return false;
    const XrLirInstructionView *none=&absent->instructions[0].view;
    const XrLirInstructionView *join=&absent->instructions[1].view;
    return none->op==XR_LIR_NULLABLE_NONE && join->op==XR_LIR_BR &&
        join->edges[0].argument_count && join->edges[0].arguments[0]==none->result;
}

/* A dedicated landing block can still dominate later blocks. Check their
 * operands and edge arguments before accepting an intentionally unused E. */
static bool lir_discarded_errors_unused(const XrLirFunctionData *f,const uint8_t *discarded) {
    for (uint32_t b=0;b<f->block_count;++b) {
        const XrLirBlockData *block=&f->blocks[b];
        for (uint32_t i=0;i<block->instruction_count;++i) {
            const XrLirInstructionView *op=&block->instructions[i].view;
            /* The one release of a managed discarded error is its only use. */
            if (op->op==XR_LIR_VALUE_DROP) continue;
            for (uint32_t a=0;a<op->operand_count;++a)
                if (discarded[op->operands[a]-1]) return false;
            for (uint32_t e=0;e<op->edge_count;++e)
                for (uint32_t a=0;a<op->edges[e].argument_count;++a)
                    if (discarded[op->edges[e].arguments[a]-1]) return false;
        }
    }
    return true;
}

static bool lir_catch_receives_error(const XrLirBlockData *failed,
    const XrLirInstructionView *branch) {
    if (branch->op != XR_LIR_BR || failed->parameter_count != 1) return false;
    const XrLirEdgeView *edge = &branch->edges[0];
    return edge->argument_count && edge->arguments[0] == failed->parameters[0];
}

/* A deferred call on a business-error edge has two continuations.
 * Only the private success chain can forward the original error to catch.
 * Cleanup verification separately checks the captures and both frontiers. */
static const XrLirInstructionView * lir_invoke_cleanup_catch(const XrLirModule *m, const XrLirFunctionData *f,
    const LirGraph *g, uint32_t owner, uint32_t target, uint32_t frontier) {
    const XrLirBlockData *failed = &f->blocks[target];
    if (!frontier || !f->may_cancel || !failed->cleanup || failed->cleanup->frontier != frontier ||
        failed->parameter_count != 1) return NULL;
    for (uint32_t step = 0; step < f->block_count; ++step) {
        const XrLirBlockData *block = &f->blocks[target];
        const XrLirInstructionView *exit = lir_terminator(f, target);
        if (g->offsets[target + 1] - g->offsets[target] != 1) return NULL;
        if (exit->op == XR_LIR_BR)
            return step && block->instruction_count == 1 && lir_catch_receives_error(failed, exit) ? exit : NULL;
        if (exit->op != XR_LIR_FAIL_BR || exit->edge_count != 2 || exit->edges[0].argument_count ||
            block->instruction_count != 3 || block->instructions[1].view.op != XR_LIR_FAIL_STATUS ||
            block->instructions[1].view.result != exit->operands[0]) return NULL;
        const XrLirInstructionView *call = &block->instructions[0].view;
        if (!block->cleanup || call->callee != block->cleanup->frontier || call->op != XR_LIR_CALL || !call->callee || call->callee > m->function_count ||
            m->functions[call->callee - 1].cleanup_owner != owner) return NULL;
        target = exit->edges[0].target - 1;
    }
    return NULL;
}

static bool lir_invoke_borrowed_array_cell(const XrLirFunctionData *f,
    const XrLirInstructionView *invoke, uint32_t cell) {
    if (invoke->op != XR_LIR_INVOKE) return false;
    for (uint32_t a = 0; a < invoke->operand_count; ++a) {
        uint32_t argument = invoke->operands[a];
        const XrLirValueData *value = &f->values[argument - 1];
        if (value->type != XR_LIR_ARRAY_REF || !xr_lir_invoke_array_ref_element(value->array_element)) continue;
        const XrLirInstructionView *borrow = xr_lir_internal_value_definition(f, argument);
        if (borrow && borrow->op == XR_LIR_ARRAY_BORROW && borrow->operands[0] == cell) return true;
    }
    return false;
}

/* An unscoped landing can retire an owned container or the exact Array Cell
 * passed by reference. Cell flow checks the original binding on every path. */
static bool lir_invoke_owned_landing(const XrLirModule *m, const XrLirFunctionData *f,
    const XrLirInstructionView *invoke, const XrLirBlockData *block, const XrLirInstructionView *branch) {
    if (!block->parameter_count || branch->op != XR_LIR_BR ||
        !branch->edges[0].argument_count || branch->edges[0].arguments[0] != block->parameters[0]) return false;
    const bool unscoped = !block->cleanup || !block->cleanup->frontier;
    bool retires_cell = false;
    for (uint32_t i = 0; i + 1 < block->instruction_count; ++i) {
        const XrLirInstructionView *v = &block->instructions[i].view;
        if ((v->op == XR_LIR_MAP_CELL_DROP || v->op == XR_LIR_ARRAY_CELL_DROP ||
             v->op == XR_LIR_STRING_CELL_DROP) && unscoped) {
            if (v->operand_count != 1 || !v->operands || !v->operands[0] || v->operands[0] > f->value_count)
                return false;
            const XrLirInstructionView *cell = xr_lir_internal_value_definition(f, v->operands[0]);
            if (!cell || cell->op != XR_LIR_CELL_NEW) return false;
            bool borrowed_array = v->op == XR_LIR_ARRAY_CELL_DROP &&
                lir_invoke_borrowed_array_cell(f, invoke, v->operands[0]);
            const XrLirValueData *owner = &f->values[v->operands[0] - 1];
            bool local_cell = invoke->op == XR_LIR_INVOKE &&
                ((v->op == XR_LIR_ARRAY_CELL_DROP && xr_lir_byte_array_cell(owner)) ||
                 (v->op == XR_LIR_STRING_CELL_DROP && xr_lir_late_string_cell(f, owner)));
            if (!borrowed_array && !local_cell && !xr_lir_invoke_landing_cell(m, owner)) return false;
            retires_cell |= borrowed_array || local_cell;
            continue;
        }
        if (v->op != XR_LIR_STRING_DROP && v->op != XR_LIR_ARRAY_DROP &&
            v->op != XR_LIR_MAP_DROP && v->op != XR_LIR_VALUE_DROP) return false;
        XrLirType type = f->values[v->operands[0]-1].type;
        if ((v->op == XR_LIR_MAP_DROP && !xr_lir_map_element(type)) ||
            !xr_lir_invoke_forward_owner_type(m, invoke->op, type)) return false;
        bool received = false;
        for (uint32_t p = 1; p < block->parameter_count; ++p) received |= v->operands[0] == block->parameters[p];
        if (!received) return false;
    }
    return block->parameter_count > 1 || retires_cell;
}

/* FROM is the only predecessor of the zero-based HANDLER. Finds the INVOKE
 * whose error edge reaches the handler, directly or through a dispatch block
 * that reads the status first: TERM becomes that INVOKE's terminator and
 * FROM the block its error edge targets. Returns false if a dispatch block
 * has more than one predecessor or does not continue into the handler. */
static bool lir_invoke_through_dispatch(const XrLirFunctionData *f, const LirGraph *g, uint32_t handler,
    uint32_t *from, const XrLirInstructionView **term) {
    *term = lir_terminator(f, *from);
    if ((*term)->op != XR_LIR_FAIL_BR || !xr_lir_invoke_dispatch(f, *from + 1)) {
        *from = handler;
        return true;
    }
    if ((*term)->edges[0].target != handler + 1 || g->offsets[*from + 1] - g->offsets[*from] != 1) return false;
    *term = lir_terminator(f, g->predecessors[g->offsets[*from]]);
    return true;
}

static bool lir_invoke_edges(const XrLirModule *m,uint32_t function,const XrLirFunctionData *f,
    const LirGraph *g,uint8_t *discarded) {
    bool startup=function==m->startup_entry,optional=false;
    if (f->test_error_boundary && (f->block_count != 3 ||
        f->blocks[f->entry - 1].instruction_count != 1 ||
        lir_terminator(f, f->entry - 1)->op != XR_LIR_INVOKE))
        return false;
    if (f->strict_utf8) {
        const XrLirInstructionView *decode = &f->blocks[f->entry - 1].instructions[0].view;
        XrLirSliceIntrinsic role;
        if (decode->op != XR_LIR_CALL_INTRINSIC ||
            xr_lir_slice_intrinsic_view(m, decode->intrinsic, &role) != XR_LIR_OK ||
            role.operation != XR_LIR_SLICE_OP_STRICT_UTF8) return false;
    }
    for (uint32_t b = 0; b < f->block_count; ++b) {
        const XrLirInstructionView *term = lir_terminator(f,b);
        if (startup && term->op!=XR_LIR_INVOKE && term->op!=XR_LIR_UNCAUGHT_ERROR && term->op!=XR_LIR_RET)
            return false;
        if (xr_lir_typed_invoke(term->op)) {
            const XrLirCleanupBlock *cleanup = f->blocks[b].cleanup;
            const uint32_t frontier = cleanup ? cleanup->frontier : 0;
            if (term->op == XR_LIR_INVOKE_INDIRECT && (f->cleanup_owner || frontier))
                return false;
            for (uint32_t e = 0; e < 2; ++e) {
                uint32_t target = term->edges[e].target - 1;
                if (g->offsets[target + 1] - g->offsets[target] != 1) return false;
            }
            /* A status read in front of the handler forwards what the
             * edge delivers; the handler keeps the landing's shape. */
            uint32_t target=xr_lir_invoke_handler(f, term->edges[1].target)-1;
            const XrLirBlockData *failed=&f->blocks[target];
            const XrLirInstructionView *exit=lir_terminator(f,target);
            bool owner_landing = lir_invoke_owned_landing(m, f, term, failed, exit);
            if (term->edges[1].argument_count || owner_landing) {
                /* Inside an active cleanup scope the landing stays in that
                 * scope and reaches a handler there by an ordinary branch. */
                if (startup || f->test_error_boundary || !owner_landing) return false;
                if (frontier) {
                    const XrLirCleanupBlock *handler = f->blocks[exit->edges[0].target - 1].cleanup;
                    if (!failed->cleanup || failed->cleanup->frontier != frontier ||
                        !handler || handler->frontier != frontier) return false;
                }
                continue;
            }
            if (failed->parameter_count!=1) return false;
            if (startup) {
                if (exit->op!=XR_LIR_UNCAUGHT_ERROR || failed->instruction_count!=1 ||
                    !lir_startup_publication(m,f,b,term)) return false;
            } else if (f->test_error_boundary) {
                uint32_t success = term->edges[0].target - 1;
                if (term->type != XR_LIR_UNIT || exit->op != XR_LIR_UNCAUGHT_ERROR ||
                    failed->instruction_count != 1 || f->blocks[success].instruction_count != 1 ||
                    lir_terminator(f, success)->op != XR_LIR_RET)
                    return false;
            } else if (exit->op == XR_LIR_FAIL_BR) {
                if (!lir_invoke_cleanup_catch(m, f, g, function, target, frontier)) return false;
                continue;
            } else if (exit->op==XR_LIR_BR) {
                /* A catch receives this exact edge result as its first parameter.
                 * The landing may retire temporary loans and their late Cell,
                 * or run a proved cleanup suffix under the same frontier. */
                if (!frontier && failed->instruction_count == 2 && exit->edges[0].argument_count == 1) {
                    const XrLirInstructionView *widen = &failed->instructions[0].view;
                    if (widen->op == XR_LIR_SUM_WIDEN && widen->operand_count == 1 &&
                        widen->operands[0] == failed->parameters[0] && widen->result == exit->edges[0].arguments[0]) continue;
                }
                if (lir_catch_receives_error(failed, exit)) {
                    if (failed->instruction_count == 1) continue;
                    if (lir_invoke_landing_cleanup(m, f, term, failed)) continue;
                    const XrLirCleanupBlock *source = f->blocks[b].cleanup;
                    if (f->has_cleanups && source && source->frontier && failed->cleanup &&
                        failed->cleanup->frontier == source->frontier) continue;
                    return false;
                }
                if (!lir_optional_landing(m,f,failed)) return false;
                if (!lir_optional_error_branch(f,exit)) return false;
                if (!optional) memset(discarded,0,f->value_count);
                optional=true;
                discarded[failed->parameters[0]-1]=1;
                continue;
            } else if (exit->op!=XR_LIR_PANIC_ERROR && exit->op!=XR_LIR_RETURN_ERROR) {
                return false;
            }
            if (!lir_landing_forwards(failed,exit)) return false;
        }
        if (term->op!=XR_LIR_PANIC_ERROR && term->op!=XR_LIR_UNCAUGHT_ERROR) continue;
        const XrLirBlockData *block = &f->blocks[b];
        /* A landed assertion's block also receives the owners its landing
         * releases. */
        if (!block->parameter_count || (block->parameter_count != 1 && !term->edge_count) ||
            term->operands[0] != block->parameters[0] || g->offsets[b + 1] - g->offsets[b] != 1) return false;
        uint32_t predecessor = g->predecessors[g->offsets[b]], landing = b;
        const XrLirInstructionView *source = lir_terminator(f,predecessor);
        if (source->op == XR_LIR_BR) {
            if (g->offsets[predecessor + 1] - g->offsets[predecessor] != 1) return false;
            uint32_t from = g->predecessors[g->offsets[predecessor]];
            const XrLirInstructionView *invoke = NULL;
            if (!lir_invoke_through_dispatch(f, g, predecessor, &from, &invoke) ||
                !lir_invoke_owned_landing(m, f, invoke, &f->blocks[predecessor], source)) return false;
            landing = from;
            source = invoke;
        } else {
            uint32_t from = predecessor;
            if (!lir_invoke_through_dispatch(f, g, landing, &from, &source)) return false;
            landing = from;
            /* A try! await receives E directly, or through the status dispatch
             * in a recovered function. Only the business-error arm may assert:
             * the other arm has no E on cancellation or worker panic. */
            if (source->op == XR_LIR_TASK_AWAIT) {
                if (term->op != XR_LIR_PANIC_ERROR || !xr_lir_await_error(source) ||
                    source->edges[1].target != landing + 1 || (landing != b) != f->may_cancel) return false;
                uint32_t normal = source->edges[0].target - 1;
                if (g->offsets[normal + 1] - g->offsets[normal] != 1) return false;
                continue;
            }
        }
        if (!xr_lir_typed_invoke(source->op) || source->edges[1].target != landing + 1) return false;
    }
    return !optional || lir_discarded_errors_unused(f,discarded);
}

static uint32_t lir_intersect(const LirGraph *g, uint32_t a, uint32_t b) {
    while (a != b) {
        while (g->rank[a] > g->rank[b])
            a = g->idom[a];
        while (g->rank[b] > g->rank[a])
            b = g->idom[b];
    }
    return a;
}

static void lir_graph_dominators(LirGraph *g) {
    g->idom[g->entry] = g->entry;
    bool changed = true;
    while (changed) {
        changed = false;
        for (uint32_t i = 1; i < g->count; ++i) {
            uint32_t b = g->order[i], parent = UINT32_MAX;
            for (uint32_t p = g->offsets[b]; p < g->offsets[b + 1]; ++p) {
                uint32_t predecessor = g->predecessors[p];
                if (g->idom[predecessor] == UINT32_MAX)
                    continue;
                parent = parent == UINT32_MAX ? predecessor : lir_intersect(g, parent, predecessor);
            }
            if (parent != g->idom[b]) {
                g->idom[b] = parent;
                changed = true;
            }
        }
    }
}

static bool lir_dominates_use(const XrLirFunctionData *f, const LirGraph *g, uint32_t id,
                              uint32_t block, uint32_t instruction) {
    const XrLirValueData *value = &f->values[id - 1];
    if (!value->block)
        return value->parameter;
    uint32_t definition = value->block - 1;
    if (definition == block)
        return value->parameter || value->instruction < instruction;
    while (g->rank[block] > g->rank[definition])
        block = g->idom[block];
    return block == definition;
}

/* A spawn publishes one linear owner. At a join every incoming path must
 * bring the same live set, including backedges to a previously visited
 * block. Only task-typed values take a bit in these per-block states. */
static bool lir_scope_callable_marker(const XrLirInstructionView *op) {
    return op->op == XR_LIR_FUNCTION_SCOPE_ENTER ||
        (op->op == XR_LIR_FUNCTION_SCOPE_LEAVE && op->type == XR_LIR_UNIT && op->operand_count == 1);
}
static bool lir_scope_operation(const XrLirModule *, const XrLirFunctionData *, const XrLirInstructionView *);
static bool lir_scope_body(const XrLirModule *, const XrLirFunctionData *, uint32_t, const LirGraph *, uint32_t);

static bool lir_tracked_task_operation(const XrLirInstructionView *v) {
    switch (v->op) {
    case XR_LIR_GO: case XR_LIR_TASK_TRACK: case XR_LIR_BR: case XR_LIR_CONDBR:
    case XR_LIR_STRING_HELD_DROP:
    case XR_LIR_ARRAY_HELD_DROP: case XR_LIR_VALUE_DROP: case XR_LIR_STRING_DROP: case XR_LIR_ARRAY_DROP:
    case XR_LIR_CONST: case XR_LIR_ARITHMETIC_PANIC:
        return true;
    case XR_LIR_TASK_AWAIT:
        return v->bits == XR_LIR_AWAIT_CONSUME;
    default:
        return false;
    }
}

typedef struct LirTaskGroupFlow {
    uint32_t group;
    XrLirType captures[XR_LIR_SCOPE_CAPTURE_SLOTS];
} LirTaskGroupFlow;

static XrLirStatus lir_task_owners(const XrLirModule *m, const XrLirFunctionData *f, uint32_t function, const LirGraph *g,
    const uint8_t *yielding, XrLirDiagnostic *d) {
    uint32_t count = 0;
    bool groups = false, tracks = false;
    for (uint32_t id = 0; id < f->value_count; ++id) {
        const XrLirValueData *value = &f->values[id];
        groups |= value->type == XR_LIR_TASK_GROUP;
        if (value->type == XR_LIR_TASK_GROUP && (!value->block || value->parameter || value->instruction ||
            !lir_scope_body(m, f, function, g, value->block - 1)))
            return xr_lir_internal_error(d, "task group requires its registered lexical body and drain",
                function, value->block, value->instruction + 1, NULL);
        count += xr_lir_task_handle(value->type) && !xr_lir_internal_task_borrowed(value);
        tracks |= xr_lir_task_handle(value->type) && xr_lir_internal_task_owner_slot(f,id + 1) != 0;
    }
    if (tracks) {
        bool awaits = false;
        for (uint32_t b = 0; b < f->block_count && !awaits; ++b) {
            const XrLirBlockData *block = &f->blocks[b];
            for (uint32_t i = 0; i < block->instruction_count; ++i) {
                const XrLirInstructionView *instruction = &block->instructions[i].view;
                if (instruction->op == XR_LIR_TASK_AWAIT && instruction->bits == XR_LIR_AWAIT_CONSUME) {
                    awaits = true;
                    break;
                }
            }
        }
        if (!awaits) return xr_lir_internal_error(d, "tracked task owner requires a consuming await in its activation",
            function, 0, 0, NULL);
    }
    bool borrows = false;
    for (uint32_t p = 0; p < f->parameter_count; ++p) borrows |= xr_lir_internal_task_borrowed(&f->values[p]);
    if (!count && !groups && !borrows) return XR_LIR_OK;
    size_t bytes = count / 8 + (count % 8 != 0);
    /* Byte zero marks a block's incoming row as initialized. The last row
     * is scratch, so a backedge never compares against a mutated entry. */
    size_t stride = 1 + bytes;
    if (g->count >= SIZE_MAX / stride) return XR_LIR_OUT_OF_MEMORY;
    uint8_t *rows = xr_calloc((size_t)g->count + 1, stride);
    uint32_t *bits = xr_calloc(f->value_count, sizeof(*bits));
    LirTaskGroupFlow *incoming_groups = groups ? xr_calloc(g->count, sizeof(*incoming_groups)) : NULL;
    if (!rows || !bits || (groups && !incoming_groups)) {
        xr_free(rows); xr_free(bits); xr_free(incoming_groups); return XR_LIR_OUT_OF_MEMORY;
    }
    uint32_t ordinal = 0;
    for (uint32_t id = 0; id < f->value_count; ++id)
        if (xr_lir_task_handle(f->values[id].type) && !xr_lir_internal_task_borrowed(&f->values[id])) bits[id] = ordinal++;
    rows[(size_t)g->entry * stride] = 1;
    uint8_t *live = rows + (size_t)g->count * stride;
    XrLirStatus status = XR_LIR_OK;
    for (uint32_t n = 0; n < g->count && status == XR_LIR_OK; ++n) {
        uint32_t b = g->order[n];
        const XrLirBlockData *block = &f->blocks[b];
        const uint8_t *incoming = rows + (size_t)b * stride;
        LirTaskGroupFlow group_flow = groups ? incoming_groups[b] : (LirTaskGroupFlow){0};
        uint32_t group = group_flow.group;
        const XrLirInstructionView *origin = g->offsets[b + 1] - g->offsets[b] == 1 ?
            lir_terminator(f,g->predecessors[g->offsets[b]]) : NULL;
        bool managed_task_failure = origin && (origin->op == XR_LIR_CHECKED_TASK_AGGREGATE ||
            origin->op == XR_LIR_CHECKED_DIRECT_CALL || origin->op == XR_LIR_CHECKED_NULLABLE_I64_UNWRAP) &&
            origin->edges[1].target == b + 1;
        XR_DCHECK(incoming[0], "each reachable block has a preceding path in reverse postorder");
        memcpy(live, incoming + 1, bytes);
        uint8_t occupied[(XR_LIR_TASK_OWNER_MAX + 7) / 8] = {0};
        uint32_t local = 0, plain = 0;
        bool incoming_owners = false;
        for (size_t k = 0; tracks && k < bytes; ++k) incoming_owners |= live[k] != 0;
        for (uint32_t id = 0; incoming_owners && id < f->value_count; ++id) {
            if (!xr_lir_task_handle(f->values[id].type) || xr_lir_internal_task_borrowed(&f->values[id]))
                continue;
            uint32_t bit = bits[id];
            if (!(live[bit / 8] & (1u << (bit % 8)))) continue;
            uint32_t slot = xr_lir_internal_task_owner_slot(f,id + 1);
            if (slot) {
                --slot;
                occupied[slot / 8] |= (uint8_t)(1u << (slot % 8));
                ++local;
            } else ++plain;
        }
        for (uint32_t i = 0; i < block->instruction_count; ++i) {
            const XrLirInstructionView *v = &block->instructions[i].view;
            const char *error = NULL;
            bool consumes = v->op == XR_LIR_TASK_AWAIT && v->bits == XR_LIR_AWAIT_CONSUME;
            if (v->op == XR_LIR_TASK_TRACK) {
                const XrLirInstructionView *spawn = i ? &block->instructions[i - 1].view : NULL;
                if (group || block->cleanup || !spawn || spawn->op != XR_LIR_GO ||
                    spawn->result != v->operands[0] || (spawn->bits & XR_LIR_GO_THREAD))
                    error = "task tracking requires an immediately preceding ordinary spawn";
            }
            if (local && (group || block->cleanup || !lir_tracked_task_operation(v)))
                error = "tracked task owner crosses an unsupported operation";
            bool yield = v->op == XR_LIR_TASK_YIELD ||
                (yielding && (v->op == XR_LIR_CALL || v->op == XR_LIR_INVOKE) && yielding[v->callee - 1]);
            if (yield)
                for (size_t k = 0; k < bytes; ++k)
                    if (live[k]) { error = "yield cannot suspend a live local Task owner"; break; }
            if (v->op == XR_LIR_SCOPE_BEGIN) {
                if (group) error = "task scope replaces a live group";
                group = v->result;
            }
            if (group && !lir_scope_operation(m,f,v))
                error = "task scope body has an operation without a guarded exit";
            if (group && xr_lir_internal_value_definition(f,group)->bits == XR_LIR_SCOPE_CHECKED &&
                (v->op == XR_LIR_CHANNEL_SEND || v->op == XR_LIR_CHANNEL_CLOSE || v->op == XR_LIR_STATE_REFERENCE ||
                 v->op == XR_LIR_STATE_READ || v->op == XR_LIR_SCOPE_JOIN || v->op == XR_LIR_STRING_DROP))
                error = "checked scope body has an operation without a checked exit";
            const XrLirArrayIntrinsic *array = v->op == XR_LIR_CALL_INTRINSIC ?
                xr_lir_internal_array_intrinsic(m, v->intrinsic) : NULL;
            XrLirArrayOperation array_op = array ? array->operation : XR_LIR_ARRAY_OP_INVALID;
            if (v->op == XR_LIR_GO || v->op == XR_LIR_SCOPED_GO ||
                ((array_op == XR_LIR_ARRAY_OP_GET || array_op == XR_LIR_ARRAY_OP_TASK_FIRST ||
                  array_op == XR_LIR_ARRAY_OP_TASK_ALL_I64) && xr_lir_task_handle(v->type))) {
                uint32_t bit = bits[v->result - 1];
                uint8_t mask = (uint8_t)(1u << (bit % 8));
                if (live[bit / 8] & mask) error = "spawn replaces a live task owner";
                live[bit / 8] |= mask;
                if (tracks) {
                    uint32_t slot = xr_lir_internal_task_owner_slot(f,v->result);
                    if (slot) {
                        --slot;
                        uint8_t owner = (uint8_t)(1u << (slot % 8));
                        if (plain || (occupied[slot / 8] & owner) || group || block->cleanup)
                            error = "task tracking requires a vacant slot and no untracked local Task owners";
                        occupied[slot / 8] |= owner;
                        ++local;
                    } else {
                        if (local) error = "untracked spawn crosses a tracked local Task owner";
                        ++plain;
                    }
                }
            }
            for (uint32_t a = 0; !error && a < v->operand_count; ++a) {
                uint32_t id = v->operands[a] - 1;
                if (f->values[id].type == XR_LIR_TASK_GROUP) {
                    bool settled = v->op == XR_LIR_SCOPE_RAISE_DRAINED || v->op == XR_LIR_SCOPE_FINISH_OK ||
                        v->op == XR_LIR_SCOPE_RAISE_OPEN || v->op == XR_LIR_SCOPE_CAPTURE_DRAINED ||
                        v->op == XR_LIR_SCOPE_CAPTURE_OPEN;
                    if (group != id + 1 && !(settled && !group))
                        error = "task group used outside its registered scope";
                    if (v->op == XR_LIR_SCOPED_GO) {
                        const XrLirInstructionView *next = i + 1 < block->instruction_count ?
                            &block->instructions[i + 1].view : NULL;
                        bool retired = next && ((next->op == XR_LIR_TASK_RELEASE && next->operands[0] == v->result) ||
                            ((next->op == XR_LIR_SCOPE_WATCH_UNIT || next->op == XR_LIR_SCOPE_WATCH_RESULT) &&
                             next->operands[1] == v->result));
                        if (!retired) error = "scope membership must immediately retire its local task handle";
                        if (xr_lir_internal_value_definition(f,id + 1)->bits == XR_LIR_SCOPE_CHECKED &&
                            (i + 2 >= block->instruction_count || block->instructions[i + 2].view.op != XR_LIR_SCOPE_SUBMIT_FAILED))
                            error = "checked scope submission lacks its failure continuation";
                        bits[id] = 1; /* Group values carry no task-owner ordinal. */
                    }
                    if (v->op == XR_LIR_SCOPE_WATCH_RESULT) {
                        uint32_t slot = (uint32_t)v->bits;
                        const XrLirInstructionView *spawn = xr_lir_internal_value_definition(f,v->operands[1]);
                        if (group_flow.captures[slot]) error = "scope replaces a live capture observer";
                        group_flow.captures[slot] = m->functions[spawn->callee - 1].result;
                    }
                    if (v->op == XR_LIR_SCOPE_AWAIT_RESULT) {
                        uint32_t slot = (uint32_t)v->bits;
                        if (group_flow.captures[slot] != v->type)
                            error = "scope capture await requires its exact live observer";
                        group_flow.captures[slot] = XR_LIR_TYPE_INVALID;
                    }
                    if (v->op == XR_LIR_SCOPE_JOIN || v->op == XR_LIR_SCOPE_JOIN_CHECK ||
                        v->op == XR_LIR_SCOPE_WATCH_UNIT || v->op == XR_LIR_SCOPE_AWAIT_UNIT)
                        for (uint32_t slot = 0; slot < XR_LIR_SCOPE_CAPTURE_SLOTS; ++slot)
                            if (group_flow.captures[slot]) error = "scope must finish its explicit capture observers";
                    if (v->op == XR_LIR_SCOPE_JOIN) {
                        const XrLirBlockData *leaving = &f->blocks[v->edges[0].target - 1];
                        /* With an error edge, the normal edge may pass a block
                         * that only retires owners before the cleanup call. */
                        if (v->edge_count == 2 && leaving->instruction_count &&
                            leaving->cleanup && block->cleanup && leaving->cleanup->frontier == block->cleanup->frontier) {
                            const XrLirInstructionView *last = &leaving->instructions[leaving->instruction_count - 1].view;
                            bool retiring = last->op == XR_LIR_BR;
                            for (uint32_t at = 0; retiring && at + 1 < leaving->instruction_count; ++at) {
                                XrLirOp op = leaving->instructions[at].view.op;
                                retiring = op == XR_LIR_VALUE_DROP || op == XR_LIR_STRING_DROP || op == XR_LIR_ARRAY_DROP ||
                                    op == XR_LIR_MAP_DROP || op == XR_LIR_SET_DROP;
                            }
                            if (retiring) leaving = &f->blocks[last->edges[0].target - 1];
                        }
                        const XrLirInstructionView *cleanup = &leaving->instructions[0].view;
                        if (!leaving->cleanup || !block->cleanup || cleanup->op != XR_LIR_CALL ||
                            cleanup->callee != block->cleanup->frontier ||
                            leaving->cleanup->frontier != block->cleanup->frontier)
                            error = "task scope join lacks its cleanup continuation";
                        group = 0;
                    }
                    if (v->op == XR_LIR_SCOPE_DRAIN_SLEEP || v->op == XR_LIR_SCOPE_DRAIN_SUBMIT ||
                        v->op == XR_LIR_SCOPE_JOIN_CHECK || v->op == XR_LIR_SCOPE_OPEN_STATUS ||
                        v->op == XR_LIR_SCOPE_DRAIN_PENDING) {
                        group = 0;
                        group_flow = (LirTaskGroupFlow){0};
                    }
                    continue;
                }
                if (!xr_lir_task_handle(f->values[id].type)) continue;
                if (xr_lir_internal_task_borrowed(&f->values[id])) {
                    /* The caller's owner outlives this activation, which may
                     * observe the handle, pass it on or copy it into an
                     * Array that owns its elements, but never retires it. */
                    if (v->op != XR_LIR_TASK_AWAIT && v->op != XR_LIR_TASK_AWAIT_DISCARD_GUARD &&
                        v->op != XR_LIR_TASK_GUARDED_I64 && v->op != XR_LIR_THREAD_JOIN && v->op != XR_LIR_THREAD_DONE &&
                        !xr_lir_task_timeout(v->op) && v->op != XR_LIR_TASK_WAIT_RESULT && v->op != XR_LIR_TASK_POLL &&
                        v->op != XR_LIR_TASK_CANCEL && v->op != XR_LIR_CALL && v->op != XR_LIR_GO && v->op != XR_LIR_SCOPED_GO &&
                        array_op != XR_LIR_ARRAY_OP_NEW && array_op != XR_LIR_ARRAY_OP_PUSH &&
                        v->op != XR_LIR_CHECKED_TASK_AGGREGATE &&
                        !(v->op == XR_LIR_TASK_AWAIT_RAISE && v->bits == XR_LIR_AWAIT_BORROWED))
                        error = "borrowed task handle cannot be retired or stored";
                    continue;
                }
                uint32_t bit = bits[id];
                uint8_t mask = (uint8_t)(1u << (bit % 8));
                uint32_t slot = xr_lir_internal_task_owner_slot(f,id + 1);
                bool release = v->op == XR_LIR_TASK_RELEASE || v->op == XR_LIR_TASK_UNWIND_RELEASE ||
                    v->op == XR_LIR_TASK_AWAIT_RAISE || v->op == XR_LIR_SCOPE_WATCH_UNIT ||
                    v->op == XR_LIR_SCOPE_WATCH_RESULT || consumes;
                if (consumes != (slot && v->op == XR_LIR_TASK_AWAIT) || (slot && v->op != XR_LIR_TASK_TRACK && !consumes))
                    error = "task tracking only permits consuming its verified await operand";
                /* A worker's business error is observed only where the
                 * receiver is checked against the worker's signature. */
                bool typed = xr_lir_internal_task_error(m, f, id + 1) != 0;
                if (typed && v->op != XR_LIR_CALL && v->op != XR_LIR_GO && v->op != XR_LIR_TASK_AWAIT &&
                    v->op != XR_LIR_TASK_WAIT_RESULT && v->op != XR_LIR_TASK_POLL &&
                    v->op != XR_LIR_TASK_TIMEOUT_ERROR && v->op != XR_LIR_TASK_CANCEL && !release)
                    error = "typed task requires its verified error receiver";
                if (!(live[bit / 8] & mask) || (v->op != XR_LIR_TASK_AWAIT && v->op != XR_LIR_TASK_TRACK &&
                    v->op != XR_LIR_TASK_AWAIT_DISCARD_GUARD && v->op != XR_LIR_TASK_GUARDED_I64 &&
                    !xr_lir_task_timeout(v->op) && v->op != XR_LIR_THREAD_JOIN && v->op != XR_LIR_THREAD_DONE &&
                    v->op != XR_LIR_TASK_WAIT_RESULT && v->op != XR_LIR_TASK_POLL && v->op != XR_LIR_TASK_CANCEL && !release &&
                    array_op != XR_LIR_ARRAY_OP_NEW && array_op != XR_LIR_ARRAY_OP_PUSH &&
                    v->op != XR_LIR_CALL && !(v->op == XR_LIR_GO || (v->op == XR_LIR_SCOPED_GO && a)) &&
                    v->op != XR_LIR_CHECKED_TASK_AGGREGATE))
                    error = "task read requires its live local owner";
                if (release && !error) {
                    live[bit / 8] &= (uint8_t)~mask;
                    if (slot) {
                        --slot;
                        occupied[slot / 8] &= (uint8_t)~(1u << (slot % 8));
                        --local;
                    } else if (tracks) --plain;
                }
            }
            for (uint32_t e = 0; !error && e < v->edge_count; ++e) {
                const XrLirEdgeView *edge = &v->edges[e];
                for (uint32_t a = 0; a < edge->argument_count; ++a)
                    if (xr_lir_task_handle(f->values[edge->arguments[a] - 1].type))
                        error = "task owner cannot be copied on an edge";
                uint8_t *target = rows + (size_t)(edge->target - 1) * stride;
                bool produces = !e && v->op == XR_LIR_CHECKED_TASK_AGGREGATE;
                uint32_t bit = produces ? bits[f->blocks[edge->target - 1].parameters[0] - 1] : 0;
                uint8_t mask = (uint8_t)(1u << (bit % 8));
                if (produces && (live[bit / 8] & mask)) {
                    error = "aggregate replaces a live task owner";
                    break;
                }
                if (produces) live[bit / 8] |= mask;
                if (groups) {
                    const XrLirCleanupBlock *to = f->blocks[edge->target - 1].cleanup;
                    if (group && (!to || !block->cleanup || to->frontier != block->cleanup->frontier ||
                        block->cleanup->registration))
                        error = "task scope edge escapes its registered frontier";
                    group_flow.group = group;
                    LirTaskGroupFlow *next = &incoming_groups[edge->target - 1];
                    if (target[0] && (next->group != group ||
                        memcmp(next->captures,group_flow.captures,sizeof(next->captures))))
                        error = "incoming task groups or capture observers disagree at join";
                    *next = group_flow;
                }
                /* An operation that fails, a spawn or a Task Array read, leaves
                 * no owner on its failure edge. */
                const XrLirInstructionView *spawn = v->op == XR_LIR_FAIL_BR && e && i >= 2 ?
                    &block->instructions[i - 2].view : NULL;
                uint32_t failed = spawn && spawn->result && xr_lir_task_handle(f->values[spawn->result - 1].type) &&
                    !xr_lir_internal_task_borrowed(&f->values[spawn->result - 1]) ? bits[spawn->result - 1] : UINT32_MAX;
                uint8_t failed_mask = failed == UINT32_MAX ? 0 : (uint8_t)(1u << (failed % 8));
                bool held = failed_mask && (live[failed / 8] & failed_mask);
                if (held) live[failed / 8] &= (uint8_t)~failed_mask;
                if (target[0] && memcmp(target + 1, live, bytes)) error = "incoming task owners disagree at join";
                if (!target[0]) { target[0] = 1; memcpy(target + 1, live, bytes); }
                if (held) live[failed / 8] |= failed_mask;
                if (produces) live[bit / 8] &= (uint8_t)~mask;
            }
            if (group && !v->edge_count && xr_lir_internal_terminal(v->op)) error = "exit leaves a task group live";
            if (v->op == XR_LIR_RET || v->op == XR_LIR_RETURN_ERROR || v->op == XR_LIR_TASK_RAISE_CANCEL ||
                v->op == XR_LIR_FAIL_RETURN ||
                v->op == XR_LIR_SLEEP_RAISE || v->op == XR_LIR_CHANNEL_SEND_RAISE || v->op == XR_LIR_TASK_AWAIT_RAISE ||
                v->op == XR_LIR_SCOPE_RAISE_DRAINED || v->op == XR_LIR_SCOPE_RAISE_OPEN ||
                v->op == XR_LIR_SCOPE_PROPAGATE_PENDING ||
                (managed_task_failure && v->op == XR_LIR_MANAGED_FAILURE))
                for (size_t k = 0; k < bytes; ++k)
                    if (live[k]) {
                        error = v->op == XR_LIR_RET ? "return leaves a task owner live" :
                            "cleanup failure leaves a task owner live";
                        break;
                    }
            if (error) { status = xr_lir_internal_error(d, error, function, b + 1, i + 1, &v->source); break; }
        }
    }
    if (groups && status == XR_LIR_OK)
        for (uint32_t id = 0; id < f->value_count; ++id) {
            const XrLirValueData *value = &f->values[id];
            if (value->type == XR_LIR_TASK_GROUP && !bits[id]) {
                status = xr_lir_internal_error(d, "task group has no lexical member", function, value->block, 1, NULL);
                break;
            }
        }
    xr_free(bits);
    xr_free(incoming_groups);
    xr_free(rows);
    return status;
}

static XrLirStatus lir_uses(const XrLirFunctionData *f, uint32_t function, const LirGraph *g,
                            XrLirDiagnostic *d) {
    for (uint32_t b = 0; b < f->block_count; ++b)
        for (uint32_t i = 0; i < f->blocks[b].instruction_count; ++i) {
            const XrLirInstructionView *v = &f->blocks[b].instructions[i].view;
            for (uint32_t a = 0; a < v->operand_count; ++a)
                if (!lir_dominates_use(f, g, v->operands[a], b, i))
                    return xr_lir_internal_error(d, "value definition does not dominate its use",
                                                 function, b + 1, i + 1, &v->source);
            for (uint32_t e = 0; e < v->edge_count; ++e)
                for (uint32_t a = 0; a < v->edges[e].argument_count; ++a)
                    if (!lir_dominates_use(f, g, v->edges[e].arguments[a], b, i)) {
                        XrLirStatus status = xr_lir_internal_error(
                            d, "edge argument definition does not dominate its use", function,
                            b + 1, i + 1, &v->source);
                        if (d)
                            d->edge = e + 1;
                        return status;
                    }
        }
    return XR_LIR_OK;
}
static XrLirStatus lir_frame_cell_constructors(const XrLirFunctionData *f,uint32_t function,
    const LirGraph *graph,XrLirDiagnostic *diagnostic) {
    if (!graph->multiplicity) return XR_LIR_VERIFY_ERROR;
    for (uint32_t b=0;b<f->block_count;++b) {
        if (!graph->multiplicity[b]) continue;
        const XrLirBlockData *block=f->blocks+b;
        for (uint32_t i=0;i<block->instruction_count;++i) {
            const XrLirInstructionView *v=&block->instructions[i].view;
            if (v->op==XR_LIR_CELL_NEW && v->type==XR_LIR_I64_CELL)
                return xr_lir_internal_error(diagnostic,"Frame scalar Cell construction may repeat in this activation",
                    function,b+1,i+1,&v->source);
        }
    }
    return XR_LIR_OK;
}

#include "xlir_cleanup_verify.inc.c"
#include "xlir_scope_verify.inc.c"

static bool lir_function_shape(const XrLirModule *m, const XrLirFunctionData *f) {
    if (f->result == XR_LIR_FUNCTION_SCOPE ||
        xr_lir_class_ref_payload(m, f->result) ||
        xr_lir_map_local_cell(m, f->result) ||
        f->result == XR_LIR_MAP_STRING_I64_REF || f->result == XR_LIR_SET_I64_CELL || f->result == XR_LIR_SET_I64_REF) return false;
    if (!f->name || !f->name_length || !xr_lir_internal_type_valid(m, f->result, true) ||
        f->result == XR_LIR_I64_CELL || f->result == XR_LIR_I64_REF || f->result == XR_LIR_STRING_REF || f->result == XR_LIR_STRING_CELL ||
        f->result == XR_LIR_STATE || f->result == XR_LIR_STATE_REF ||
        f->value_count > f->value_capacity || (f->value_count && !f->values) ||
        (f->parameter_count && (!f->parameters || !f->parameter_types)) ||
        !xr_lir_internal_callable_parameters_valid(m, f->parameter_types, f->parameter_count,
            f->callable_parameters, f->callable_parameter_count, false) ||
        !xr_lir_internal_closure_target_valid(m, f))
        return false;
    uint32_t function = (uint32_t)(f - m->functions) + 1;
    bool startup=m->startup_entry==function;
    if (!xr_lir_internal_task_parameters_valid(m, f->parameter_types, f->task_parameter_errors,
        f->parameter_count, f->kind == XR_LIR_FUNCTION_DEFINITION && !f->error && !f->cleanup_owner &&
            !f->closure.callable && !f->generator && !f->initializer_module && !startup && m->state_entry != function))
        return false;
    if (f->strict_utf8 && (startup || m->state_entry == function || f->initializer_module ||
        f->kind != XR_LIR_FUNCTION_DEFINITION || !f->error || f->result != XR_LIR_STRING ||
        f->parameter_count != 1 || f->cleanup_owner || f->closure.callable)) return false;
    if (startup && (f->kind!=XR_LIR_FUNCTION_DEFINITION || f->initializer_module ||
        f->error || f->closure.callable || f->parameter_count!=(uint32_t)m->state_layout_set ||
        (m->state_layout_set && (f->parameter_types[0]!=XR_LIR_STATE || m->state_entry!=m->startup_entry))))
        return false;
    if (f->initializer_module && (!m->startup_entry || f->initializer_module>m->startup_module_count ||
        !f->error || f->result!=XR_LIR_UNIT || f->kind!=XR_LIR_FUNCTION_DEFINITION ||
        f->parameter_count>1 || (f->parameter_count && f->parameter_types[0]!=XR_LIR_STATE))) return false;
    if (f->test_error_boundary && (startup || m->state_entry == function || f->initializer_module ||
        f->kind != XR_LIR_FUNCTION_DEFINITION || f->error || f->result != XR_LIR_UNIT ||
        f->parameter_count > 1 || (f->parameter_count && f->parameter_types[0] != XR_LIR_STATE) ||
        f->cleanup_owner || f->has_cleanups || f->closure.callable))
        return false;
    if (f->test_deadline_guarded && (startup || m->state_entry == function || f->initializer_module ||
        f->kind != XR_LIR_FUNCTION_DEFINITION || !lir_test_failure(m, f->error) ||
        f->result != XR_LIR_UNIT || f->parameter_count ||
        f->cleanup_owner || f->generator || f->closure.callable || f->test_error_boundary)) return false;
    if (f->cleanup_owner) {
        if (f->cleanup_owner >= function || f->kind != XR_LIR_FUNCTION_DEFINITION ||
            f->result != XR_LIR_UNIT || f->error || f->initializer_module || f->closure.callable ||
            f->callable_parameter_count || startup || m->state_entry == function ||
            !lir_cleanup_registration(m, f->cleanup_owner, function)) return false;
        for (uint32_t p = 0; p < f->parameter_count; ++p) {
            XrLirType type = f->parameter_types[p];
            if (type==XR_LIR_STATE && p+1==f->parameter_count) continue;
            if (xr_lir_iterator_handle(type) && lir_iterator_closer(m, function)) continue;
            if (xr_lir_channel_endpoint(type) && lir_cleanup_channel_closer(f)) continue;
            if (!f->consumed_parameter_count && (type == XR_LIR_STRING || type == XR_LIR_ARRAY ||
                type == XR_LIR_STRING_REF || type == XR_LIR_ARRAY_REF)) continue;
            /* A borrowed handle its owner's scope keeps alive, for a join. */
            if (xr_lir_task_handle(type)) continue;
            if (p == 0 && !f->consumed_parameter_count &&
                xr_lir_class_payload(m, type, NULL) && !xr_lir_class_storage(m, type)) continue;
            if (type != XR_LIR_I64 && type != XR_LIR_I1 && type != XR_LIR_I64_REF) return false;
        }
    } else if (f->cleanup_registration) return false;
    /* A generator body runs only as the producer behind its Iterator. */
    if (f->generator && ((f->generator != XR_LIR_I64 && f->generator != XR_LIR_RUNE) ||
        f->kind != XR_LIR_FUNCTION_DEFINITION ||
        f->result != XR_LIR_UNIT || f->error || f->cleanup_owner || f->initializer_module || startup ||
        m->state_entry == function || f->closure.callable || f->test_error_boundary || f->strict_utf8 ||
        f->consumed_parameter_count)) return false;
    uint32_t class_refs = 0;
    for (uint32_t p = 0; p < f->parameter_count; ++p) {
        XrLirType type = f->parameter_types[p];
        if (!xr_lir_internal_type_valid(m, type, false) || type == XR_LIR_FUNCTION_SCOPE ||
            type == XR_LIR_MAP_JSON_CELL || xr_lir_local_map_binding_payload(m, type) ||
            (type == XR_LIR_I64_REF && f->kind != XR_LIR_FUNCTION_DEFINITION))
            return false;
        if (xr_lir_class_ref_payload(m, type) &&
            (++class_refs > 1 || f->kind != XR_LIR_FUNCTION_DEFINITION || f->error ||
             f->generator || f->cleanup_owner || f->initializer_module || m->state_entry == function)) return false;
    }
    if ((f->package_main_only || f->package_pinned || f->package_blocks) &&
        (f->kind != XR_LIR_FUNCTION_EXTERNAL || f->extern_kind != XR_LIR_EXTERN_PACKAGE_C_I64)) return false;
    if (f->package_main_only && f->package_pinned) return false;
    if (f->kind == XR_LIR_FUNCTION_EXTERNAL) {
        if (f->defined || f->block_count || f->entry) return false;
        if (f->extern_kind == XR_LIR_EXTERN_ASSERT_CONDITION)
            return xr_lir_assertion_entry_signature(f->parameter_types, f->parameter_count, f->result);
        if (f->extern_kind == XR_LIR_EXTERN_PACKAGE_C_I64)
            return f->parameter_count == 1 && f->parameter_types[0] == XR_LIR_I64 && f->result == XR_LIR_I64;
        if (f->extern_kind == XR_LIR_EXTERN_STDLIB_MATH_LERP)
            return xr_lir_math_lerp_external_signature(f->name, f->name_length,
                f->parameter_types, f->parameter_count, f->result);
        XrLirMathExternal math = xr_lir_math_external(f->extern_kind);
        if (math.name) return xr_lir_math_external_signature(math, f->name, f->name_length,
            f->parameter_types, f->parameter_count, f->result);
        XrLirHostExternal host = xr_lir_host_external(f->extern_kind);
        if (host.name) return xr_lir_host_external_signature(host, f->name, f->name_length,
            f->parameter_types, f->parameter_count, f->result);
        return false;
    }
    return f->kind == XR_LIR_FUNCTION_DEFINITION && f->extern_kind == XR_LIR_EXTERN_NONE &&
           f->defined && f->entry && f->entry <= f->block_count && f->blocks &&
           f->block_count <= f->block_capacity && !f->blocks[f->entry - 1].parameter_count;
}

static bool lir_cfg_cell(const XrLirModule *m, XrLirType type);
static bool lir_managed_cell(const XrLirModule *m, XrLirType type) {
    return type == XR_LIR_STRING_CELL || lir_cfg_cell(m, type);
}
static bool lir_borrowed_set_formal(const XrLirFunctionData *f, uint32_t value) {
    const XrLirValueData *row = &f->values[value - 1];
    return row->type == XR_LIR_SET_I64 && row->parameter && !row->block;
}

static bool lir_frame_cell_owner(const XrLirModule *m, const XrLirFunctionData *f, uint32_t id) {
    const XrLirInstructionView *definition = xr_lir_internal_value_definition(f, id);
    return definition && definition->op == XR_LIR_CELL_NEW && lir_managed_cell(m, definition->type);
}

/* Entry String Cells without recovery preserve their frame lifetime. The
 * shared CFG analysis verifies recovered and later constructors. */
static XrLirStatus lir_frame_cells(const XrLirModule *m, const XrLirFunctionData *f, uint32_t function,
    uint8_t *released, XrLirDiagnostic *d) {
    for (uint32_t id = 1; id <= f->value_count; ++id) {
        const XrLirValueData *value = &f->values[id - 1];
        if (value->type != XR_LIR_STRING_CELL || xr_lir_late_string_cell(f, value)) continue;
        if (!lir_frame_cell_owner(m, f, id) && (!value->parameter || value->block))
            return xr_lir_internal_error(d, "Managed Cell requires an entry owner or incoming borrow",
                function, value->block, 0, NULL);
    }
    for (uint32_t b = 0; b < f->block_count; ++b) {
        memset(released, 0, f->value_count);
        const XrLirBlockData *block = &f->blocks[b];
        const XrLirInstructionView *term = lir_terminator(f, b);
        for (uint32_t i = 0; i < block->instruction_count; ++i) {
            const XrLirInstructionView *v = &block->instructions[i].view;
            for (uint32_t a = 0; a < v->operand_count; ++a) {
                uint32_t id = v->operands[a];
                if (f->values[id - 1].type != XR_LIR_STRING_CELL ||
                    xr_lir_late_string_cell(f, &f->values[id - 1])) continue;
                if (released[id - 1])
                    return xr_lir_internal_error(d, "Managed Cell use follows release", function, b+1, i+1, &v->source);
                XrLirSliceIntrinsic slice;
                bool bytes = a == 0 && v->op == XR_LIR_CALL_INTRINSIC &&
                    xr_lir_slice_intrinsic_view(m, v->intrinsic, &slice) == XR_LIR_OK &&
                    slice.operation == XR_LIR_SLICE_OP_NEW && slice.binding_type == XR_LIR_STRING_CELL;
                if (v->op != XR_LIR_CELL_READ && v->op != XR_LIR_CELL_WRITE &&
                    v->op != XR_LIR_CALL && v->op != XR_LIR_STRING_CELL_DROP &&
                    xr_lir_string_role(m, v) != XR_LIR_STRING_OP_APPEND_CELL &&
                    xr_lir_string_role(m, v) != XR_LIR_STRING_OP_BORROW_CELL && !bytes)
                    return xr_lir_internal_error(d, "Managed Cell handle cannot escape its frame",
                        function, b+1, i+1, &v->source);
            }
            if (v->op == XR_LIR_STRING_CELL_DROP) {
                uint32_t id = v->operands[0];
                if (xr_lir_late_string_cell(f, &f->values[id - 1])) continue;
                if (!lir_frame_cell_owner(m, f, id))
                    return xr_lir_internal_error(d, "incoming Managed Cell borrow cannot be released",
                        function, b+1, i+1, &v->source);
                if (f->block_count != 1 && !xr_lir_function_exit(term->op))
                    return xr_lir_internal_error(d, "frame Managed Cell release requires a normal return",
                        function, b+1, i+1, &v->source);
                released[id - 1] = 1;
            }
        }
        for (uint32_t e = 0; e < term->edge_count; ++e)
            for (uint32_t a = 0; a < term->edges[e].argument_count; ++a)
                if (f->values[term->edges[e].arguments[a] - 1].type == XR_LIR_STRING_CELL)
                    return xr_lir_internal_error(d, "Managed Cell handle cannot transfer on an edge",
                        function, b+1, 0, &term->source);
        if (xr_lir_function_exit(term->op))
            for (uint32_t id = 1; id <= f->value_count; ++id)
                if (f->values[id - 1].type == XR_LIR_STRING_CELL &&
                    !xr_lir_late_string_cell(f, &f->values[id - 1]) &&
                    lir_frame_cell_owner(m, f, id) && !released[id - 1])
                    return xr_lir_internal_error(d, "frame Managed Cell requires release on every normal return",
                        function, b+1, 0, &term->source);
    }
    return XR_LIR_OK;
}
#include "xlir_array_cell_flow.inc.c"
#include "xlir_string_verify.inc.c"
#include "xlir_ownership.inc.c"

/* A consumed formal is read exactly once, by the adopt at the start of its
 * transfer. Every later use names that owner. The adopts are the entry
 * block's leading instructions: until its adopt runs, the caller's
 * reference is held by nothing but the formal, so no other operation, and
 * no failure it might raise, may come between. */
static XrLirStatus lir_consumed_formals(const XrLirFunctionData *f, uint32_t function, XrLirDiagnostic *d) {
    if (f->consumed_parameter_count && f->entry && f->entry <= f->block_count) {
        const XrLirBlockData *entry = &f->blocks[f->entry - 1];
        bool leading = true;
        for (uint32_t i = 0; i < entry->instruction_count; ++i) {
            bool adopt = entry->instructions[i].view.op == XR_LIR_PARAMETER_ADOPT;
            if (adopt && !leading)
                return xr_lir_internal_error(d, "consumed formal adopt follows another operation",
                    function, f->entry, i, NULL);
            leading = leading && adopt;
        }
    }
    for (uint32_t c = 0; c < f->consumed_parameter_count; ++c) {
        uint32_t id = f->parameters[f->consumed_parameters[c]], uses = 0;
        bool adopted = false;
        for (uint32_t b = 0; b < f->block_count; ++b) {
            const XrLirBlockData *block = &f->blocks[b];
            for (uint32_t i = 0; i < block->instruction_count; ++i) {
                const XrLirInstructionView *v = &block->instructions[i].view;
                for (uint32_t a = 0; a < v->operand_count; ++a)
                    if (v->operands[a] == id) {
                        ++uses;
                        adopted |= v->op == XR_LIR_PARAMETER_ADOPT && b + 1 == f->entry;
                    }
                for (uint32_t e = 0; e < v->edge_count; ++e)
                    for (uint32_t a = 0; a < v->edges[e].argument_count; ++a)
                        uses += v->edges[e].arguments[a] == id;
            }
        }
        if (uses != 1 || !adopted)
            return xr_lir_internal_error(d, "consumed formal requires exactly one entry adopt",
                function, f->entry, 0, NULL);
    }
    return XR_LIR_OK;
}

/* Each block owns its managed parameters and instruction results. Boxed values
 * and direct references use the same selected-edge transfer rule. Physical Cell
 * handles retain their activation's lifetime. */
/* A borrowed sum field stays valid while its root sum is still owned in this
 * block; a sum held by a function formal is borrowed for the whole call. */
/* owned[] marks a block owner; a sum whose String field a SUM_TAKE moved out
 * stays owned for its release but may not be read, moved or borrowed again. */
enum { LIR_OWNED = 1, LIR_OWNED_TAKEN = 2 };
static bool lir_borrow_live(const XrLirFunctionData *f, const uint8_t *owned, uint32_t root) {
    const XrLirValueData *source = &f->values[root - 1];
    return owned[root - 1] || (source->parameter && !source->block);
}
/* A for-in registration owns the Iterator it captured. Blocks under it
 * borrow the handle; a block that leaves the region closes it through the
 * registration and then releases it. A loop over a borrowed formal closes
 * the caller's Iterator and never releases it. */
static bool lir_region_capture(const XrLirModule *m, const XrLirFunctionData *f, uint32_t function,
    uint32_t block, uint32_t id) {
    const XrLirCleanupBlock *cleanup = f->blocks[block].cleanup;
    for (uint32_t role = cleanup ? cleanup->frontier : 0; role;) {
        const XrLirCleanupBlock *registration = lir_cleanup_registration(m, function, role);
        if (!registration) return false;
        if (registration->capture_count == 1 && registration->captures[0] == id && lir_iterator_closer(m, role))
            return true;
        role = registration->frontier;
    }
    return false;
}

enum { LIR_REGION_BORROWED, LIR_REGION_CLOSED, LIR_REGION_RELEASED };

static XrLirStatus lir_managed_owners_in(const XrLirModule *m, const XrLirFunctionData *f, uint32_t function,
    const LirGraph *g, uint8_t *owned, uint32_t *borrowed, uint8_t *region, XrLirDiagnostic *d) {
    bool managed = false, cells = false, array_cells = false, string_references = false;
    for (uint32_t i = 0; i < f->value_count; ++i) {
        managed |= xr_lir_block_owner_type(m, f->values[i].type) || lir_managed_cell(m, f->values[i].type);
        cells |= f->values[i].type == XR_LIR_STRING_CELL;
        array_cells |= lir_cfg_cell_value(m, f, &f->values[i]) || lir_cfg_reference(m, f->values[i].type);
        string_references |= f->values[i].type == XR_LIR_STRING_REF;
    }
    if (string_references) {
        XrLirStatus references = lir_string_references(m, f, function, owned, d);
        if (references != XR_LIR_OK) return references;
    }
    if (!managed && !array_cells) return XR_LIR_OK;
    if (f->consumed_parameter_count) {
        XrLirStatus status = lir_consumed_formals(f, function, d);
        if (status != XR_LIR_OK) return status;
    }
    if (cells) {
        XrLirStatus status = lir_frame_cells(m, f, function, owned, d);
        if (status != XR_LIR_OK) return status;
    }
    if (array_cells) {
        XrLirStatus status = lir_array_cells(m, f, function, g, d);
        if (status != XR_LIR_OK) return status;
    }
    for (uint32_t b = 0; b < f->block_count; ++b) {
        const XrLirInstructionView *term = lir_terminator(f, b);
        for (uint32_t e = 0; e < term->edge_count; ++e)
            if (g->rank[term->edges[e].target - 1] <= g->rank[b]) {
                for (uint32_t a = 0; a < term->edges[e].argument_count; ++a) {
                    XrLirType type = f->values[term->edges[e].arguments[a] - 1].type;
                    if (lir_managed_cell(m, type))
                        return xr_lir_internal_error(d, "loop-carried managed transfer is not supported", function, b + 1, 0, &term->source);
                }
            }
    }
    for (uint32_t b = 0; b < f->block_count; ++b) {
        memset(owned, 0, f->value_count);
        memset(region, LIR_REGION_BORROWED, f->value_count);
        memset(borrowed, 0, (size_t)f->value_count * sizeof(*borrowed));
        const XrLirBlockData *block = &f->blocks[b];
        for (uint32_t p = 0; p < block->parameter_count; ++p)
            if (xr_lir_block_owner_type(m, f->values[block->parameters[p] - 1].type)) {
                owned[block->parameters[p] - 1] = 1;
            }
        for (uint32_t i = 0; i < block->instruction_count; ++i) {
            const XrLirInstructionView *v = &block->instructions[i].view;
            bool transfer = lir_plan_transfer(m, f, v) != 0;
            for (uint32_t a = 0; a < v->operand_count; ++a) {
                uint32_t id = v->operands[a];
                const XrLirValueData *value = &f->values[id - 1];
                if (!owned[id - 1] && xr_lir_iterator_handle(value->type) && lir_region_capture(m, f, function, b, id)) {
                    bool release = transfer && !a && v->op == XR_LIR_VALUE_DROP;
                    if (region[id - 1] == LIR_REGION_RELEASED || (release && value->parameter && !value->block) ||
                        (region[id - 1] == LIR_REGION_CLOSED) != release)
                        return xr_lir_internal_error(d, "for-in Iterator is used after its close or released before it", function, b + 1, i + 1, &v->source);
                    if (v->op == XR_LIR_CALL && lir_iterator_closer(m, v->callee)) region[id - 1] = LIR_REGION_CLOSED;
                    continue;
                }
                if (borrowed[id - 1]) {
                    if (!lir_borrow_live(f, owned, borrowed[id - 1]))
                        return xr_lir_internal_error(d, "borrowed sum field outlives its sum", function, b + 1, i + 1, &v->source);
                    if (owned[borrowed[id - 1] - 1] == LIR_OWNED_TAKEN)
                        return xr_lir_internal_error(d, "borrowed sum field is read after a field take", function, b + 1, i + 1, &v->source);
                } else if (owned[id - 1] == LIR_OWNED_TAKEN &&
                    (a || lir_plan_transfer(m, f, v) != XR_LIR_OWNERSHIP_RELEASE)) {
                    return xr_lir_internal_error(d, "a sum is used after a field take before its release", function, b + 1, i + 1, &v->source);
                } else if (xr_lir_block_owner_type(m, value->type) &&
                    (!value->parameter || value->block) && !owned[id - 1])
                    return xr_lir_internal_error(d, "Managed use follows release or precedes ownership", function, b + 1, i + 1, &v->source);
            }
            if (transfer && region[v->operands[0] - 1] == LIR_REGION_CLOSED) {
                region[v->operands[0] - 1] = LIR_REGION_RELEASED;
            } else if (transfer) {
                uint32_t id = v->operands[0];
                if (borrowed[id - 1])
                    return xr_lir_internal_error(d, "borrowed sum field cannot be released or transferred", function, b + 1, i + 1, &v->source);
                if (!owned[id - 1])
                    return xr_lir_internal_error(d, "Managed transfer requires an owned reference", function, b + 1, i + 1, &v->source);
                owned[id - 1] = 0;
            }
            /* SUM_NEW moves each distinct owner operand into its payload. */
            for (uint32_t a = 0; a < v->operand_count; ++a) {
                if (!lir_plan_payload_move(m, f, v, a)) continue;
                uint32_t id = v->operands[a];
                for (uint32_t o = 0; o < a; ++o)
                    if (v->operands[o] == id)
                        return xr_lir_internal_error(d, "sum payload moves one owner twice", function, b + 1, i + 1, &v->source);
                if (!owned[id - 1])
                    return xr_lir_internal_error(d, "sum payload requires an owned reference", function, b + 1, i + 1, &v->source);
                owned[id - 1] = 0;
            }
            /* A consuming call takes one distinct block owner per consumed
             * formal; no other operand of the same call may alias it. */
            for (uint32_t a = 0; a < v->operand_count; ++a) {
                if (!lir_call_consumes(m, v, a)) continue;
                uint32_t id = v->operands[a];
                for (uint32_t o = 0; o < v->operand_count; ++o)
                    if (o != a && v->operands[o] == id)
                        return xr_lir_internal_error(d, "consumed call operand is also borrowed by the call", function, b + 1, i + 1, &v->source);
                if (!xr_lir_block_owner_type(m, f->values[id - 1].type) || !owned[id - 1])
                    return xr_lir_internal_error(d, "consumed call operand requires an owned reference", function, b + 1, i + 1, &v->source);
                owned[id - 1] = 0;
            }
            /* A field take leaves its sum owned but only releasable. */
            if (v->op == XR_LIR_SUM_TAKE) {
                uint32_t sum = v->operands[0];
                if (borrowed[sum - 1] || owned[sum - 1] != LIR_OWNED)
                    return xr_lir_internal_error(d, "a field take requires a sum its block owns", function, b + 1, i + 1, &v->source);
                owned[sum - 1] = LIR_OWNED_TAKEN;
            }
            if (lir_plan_result_borrow(m, v)) {
                uint32_t source = v->operands[0];
                borrowed[v->result - 1] = borrowed[source - 1] ? borrowed[source - 1] : source;
            } else if (v->result && xr_lir_block_owner_type(m, v->type)) {
                owned[v->result - 1] = 1;
            }
        }
        const XrLirInstructionView *term = lir_terminator(f, b);
        /* A for-in registration takes the Iterator its block owns. */
        const XrLirCleanupBlock *registers = block->cleanup;
        if (registers && registers->registration && registers->capture_count == 1 &&
            lir_iterator_closer(m, registers->registration)) {
            uint32_t id = registers->captures[0];
            bool formal = f->values[id - 1].parameter && !f->values[id - 1].block;
            if (!formal && (owned[id - 1] != LIR_OWNED || borrowed[id - 1]))
                return xr_lir_internal_error(d, "for-in registration requires the Iterator its block owns", function, b + 1, 0, &term->source);
            owned[id - 1] = 0;
        }
        for (uint32_t e = 0; e < term->edge_count; ++e) {
            const XrLirEdgeView *edge = &term->edges[e];
            /* The result of a failed operation is not defined on its failure edge. */
            uint32_t failed = term->op == XR_LIR_FAIL_BR && e && block->instruction_count >= 3 ?
                block->instructions[block->instruction_count - 3].view.result : 0;
            /* A handler's status read follows an INVOKE whose error is
             * defined only for a business error. */
            if (term->op == XR_LIR_FAIL_BR && e && block->instruction_count == 2 && block->parameter_count)
                failed = block->parameters[0];
            for (uint32_t a = 0; a < edge->argument_count; ++a) {
                uint32_t id = edge->arguments[a];
                if (failed && id == failed)
                    return xr_lir_internal_error(d, "failure edge forwards the result of the failed operation", function, b + 1, 0, &term->source);
                if (!xr_lir_block_owner_type(m, f->values[id - 1].type)) continue;
                if (borrowed[id - 1])
                    return xr_lir_internal_error(d, "borrowed sum field cannot cross an edge", function, b + 1, 0, &term->source);
                if (owned[id - 1] == LIR_OWNED_TAKEN)
                    return xr_lir_internal_error(d, "a sum cannot cross an edge after a field take", function, b + 1, 0, &term->source);
                bool set_formal = lir_borrowed_set_formal(f, id);
                if (!owned[id - 1] && !set_formal)
                    return xr_lir_internal_error(d, "Managed edge requires a distinct owned reference", function, b + 1, 0, &term->source);
                for (uint32_t p = 0; p < a; ++p)
                    if (!set_formal && edge->arguments[p] == id)
                        return xr_lir_internal_error(d, "Managed edge duplicates one owned reference", function, b + 1, 0, &term->source);
            }
            for (uint32_t id = 1; id <= f->value_count; ++id) {
                if (!owned[id - 1] || id == failed) continue;
                bool transferred = false;
                for (uint32_t a = 0; a < edge->argument_count; ++a)
                    transferred |= edge->arguments[a] == id;
                if (!transferred)
                    return xr_lir_internal_error(d, "Managed owner is not released or transferred on every edge", function, b + 1, 0, &term->source);
            }
        }
        if (!term->edge_count)
            for (uint32_t id = 0; id < f->value_count; ++id)
                if (owned[id])
                    return xr_lir_internal_error(d, "Managed owner requires release or result transfer", function, b + 1, 0, NULL);
    }
    return XR_LIR_OK;
}
static XrLirStatus lir_managed_owners(const XrLirModule *m, const XrLirFunctionData *f, uint32_t function,
    const LirGraph *g, uint8_t *owned, XrLirDiagnostic *d) {
    uint32_t *borrowed = xr_calloc(f->value_count ? f->value_count : 1, sizeof(*borrowed));
    uint8_t *region = xr_calloc(f->value_count ? f->value_count : 1, 1);
    XrLirStatus status = borrowed && region ? lir_managed_owners_in(m, f, function, g, owned, borrowed, region, d) :
        lir_status_error(d, XR_LIR_OUT_OF_MEMORY, "managed owner verification allocation failed");
    xr_free(borrowed);
    xr_free(region);
    return status;
}

/* Only a hold that made its owner unique (bits 1) may reach an element write
 * or push. A held block parameter is writable when every incoming value is;
 * the greatest fixed point starts from writable parameters and only lowers. */
static XrLirStatus lir_held_writers(const XrLirFunctionData *f, uint32_t function, XrLirDiagnostic *d) {
    bool *writable = xr_calloc(f->value_count ? f->value_count : 1, sizeof(*writable));
    if (!writable) return lir_status_error(d, XR_LIR_OUT_OF_MEMORY, "held Array writer verification allocation failed");
    for (uint32_t id = 0; id < f->value_count; ++id)
        writable[id] = f->values[id].held && f->values[id].parameter;
    for (uint32_t b = 0; b < f->block_count; ++b)
        for (uint32_t i = 0; i < f->blocks[b].instruction_count; ++i) {
            const XrLirInstructionView *v = &f->blocks[b].instructions[i].view;
            if (v->op == XR_LIR_ARRAY_HOLD || v->op == XR_LIR_STRING_HOLD) writable[v->result - 1] = v->bits == 1;
        }
    for (bool changed = true; changed;) {
        changed = false;
        for (uint32_t b = 0; b < f->block_count; ++b) {
            const XrLirBlockData *block = &f->blocks[b];
            const XrLirInstructionView *term = &block->instructions[block->instruction_count - 1].view;
            for (uint32_t e = 0; e < term->edge_count; ++e) {
                const XrLirEdgeView *edge = &term->edges[e];
                const XrLirBlockData *target = &f->blocks[edge->target - 1];
                uint32_t offset = xr_lir_edge_parameter_offset(term, e);
                for (uint32_t a = 0; a < edge->argument_count; ++a) {
                    uint32_t parameter = target->parameters[offset + a] - 1;
                    if (writable[parameter] && !writable[edge->arguments[a] - 1]) {
                        writable[parameter] = false;
                        changed = true;
                    }
                }
            }
        }
    }
    for (uint32_t b = 0; b < f->block_count; ++b)
        for (uint32_t i = 0; i < f->blocks[b].instruction_count; ++i) {
            const XrLirInstructionView *v = &f->blocks[b].instructions[i].view;
            if (lir_held_write(v->op) && !writable[v->operands[0] - 1]) {
                xr_free(writable);
                return xr_lir_internal_error(d, v->op == XR_LIR_STRING_HELD_APPEND ?
                    "held String append without an appending hold" : "held Array write without a unique hold",
                    function, b + 1, i + 1, &v->source);
            }
        }
    xr_free(writable);
    return XR_LIR_OK;
}

/* A held chain runs from a hold result through held block parameters to an
 * unhold or a failure discard. Its values have no alias: only the held element operations, unhold
 * and edges into held parameters use them, and a block parameter is held
 * exactly when every incoming argument is. Hold takes an unheld owner. */
static XrLirStatus lir_held_chains(const XrLirModule *m, const XrLirFunctionData *f, uint32_t function,
    XrLirDiagnostic *d) {
    bool any = false;
    for (uint32_t i = 0; i < f->value_count && !any; ++i) any = f->values[i].held;
    if (!any) {
        for (uint32_t b = 0; b < f->block_count; ++b)
            for (uint32_t i = 0; i < f->blocks[b].instruction_count; ++i) {
                XrLirOp op = f->blocks[b].instructions[i].view.op;
                if (lir_held_operation(op))
                    return xr_lir_internal_error(d, "held Array operation outside a held chain", function, b + 1, i + 1,
                        &f->blocks[b].instructions[i].view.source);
            }
        return XR_LIR_OK;
    }
    for (uint32_t b = 0; b < f->block_count; ++b) {
        const XrLirBlockData *block = &f->blocks[b];
        for (uint32_t i = 0; i < block->instruction_count; ++i) {
            const XrLirInstructionView *v = &block->instructions[i].view;
            bool held_operation = lir_held_operation(v->op);
            for (uint32_t a = 0; a < v->operand_count; ++a) {
                bool held = f->values[v->operands[a] - 1].held;
                bool allowed = held_operation && !a;
                /* A synchronous String read keeps no reference to a held String. */
                if (held && !allowed && f->values[v->operands[a] - 1].type == XR_LIR_STRING &&
                    xr_lir_string_read_operand(m, v, a)) continue;
                if (held != allowed || ((v->op == XR_LIR_ARRAY_HOLD || v->op == XR_LIR_STRING_HOLD) && held))
                    return xr_lir_internal_error(d, held ? "held Array has an alias outside its chain" :
                        "held Array operation uses an unheld value", function, b + 1, i + 1, &v->source);
            }
            for (uint32_t e = 0; e < v->edge_count; ++e) {
                const XrLirEdgeView *edge = &v->edges[e];
                const XrLirBlockData *target = &f->blocks[edge->target - 1];
                uint32_t offset = xr_lir_edge_parameter_offset(v, e);
                for (uint32_t p = 0; p < offset; ++p)
                    if (f->values[target->parameters[p] - 1].held)
                        return xr_lir_internal_error(d, "held Array parameter receives an unheld edge result",
                            function, b + 1, i + 1, &v->source);
                for (uint32_t a = 0; a < edge->argument_count; ++a) {
                    uint32_t parameter = target->parameters[offset + a];
                    if (f->values[edge->arguments[a] - 1].held != f->values[parameter - 1].held)
                        return xr_lir_internal_error(d, "held Array edge does not match its block parameter",
                            function, b + 1, i + 1, &v->source);
                }
            }
        }
    }
    return lir_held_writers(f, function, d);
}

#include "xlir_callable_facts.inc.c"
#include "xlir_slice_facts.inc.c"
#include "xlir_cell_verify.inc.c"
#include "xlir_callable_scope_verify.inc.c"
#include "xlir_slice_verify.inc.c"
#include "xlir_fail_facts.inc.c"

typedef struct LirStartupRole {
    uint32_t initializer, call_block, ready_block;
} LirStartupRole;

static XrLirStatus lir_startup_boundaries(const XrLirModule *m,const LirStartupRole *roles,XrLirDiagnostic *d) {
    if (!m->state_layout_set) return XR_LIR_OK;
    for (uint32_t f=0;f<m->function_count;++f) {
        const XrLirFunctionData *function=&m->functions[f];
        for (uint32_t b=0;b<function->block_count;++b) {
            const XrLirBlockData *block=&function->blocks[b];
            for (uint32_t i=0;i<block->instruction_count;++i) {
                const XrLirInstructionView *op=&block->instructions[i].view;
                if (op->op!=XR_LIR_MODULE_BEGIN && op->op!=XR_LIR_MODULE_READY) continue;
                const LirStartupRole *role=&roles[op->bits];
                if (!role->initializer) continue;
                bool position=op->op==XR_LIR_MODULE_BEGIN ?
                    role->call_block==b+1 && i==block->instruction_count-2 :
                    role->ready_block==b+1 && i==0;
                if (f+1!=m->startup_entry || !position)
                    return xr_lir_internal_error(d,"typed module publication is outside its startup invoke",
                        f+1,b+1,i+1,&op->source);
            }
        }
    }
    return XR_LIR_OK;
}

static XrLirStatus lir_startup_inventory(const XrLirModule *m,XrLirDiagnostic *d) {
    if (!m->startup_entry) return XR_LIR_OK;
    LirStartupRole *roles=xr_calloc(m->startup_module_count,sizeof(*roles));
    if (!roles) return lir_status_error(d,XR_LIR_OUT_OF_MEMORY,"startup role verification allocation failed");
    bool good=true;
    uint32_t remaining=0;
    for (uint32_t f=0;good && f<m->function_count;++f) {
        uint32_t owner=m->functions[f].initializer_module;
        if (!owner) continue;
        if (roles[owner-1].initializer) good=false;
        roles[owner-1].initializer=f+1;
        ++remaining;
    }
    const XrLirFunctionData *startup=&m->functions[m->startup_entry-1];
    bool selected_test = false, typed_initializer = remaining != 0;
    for (uint32_t b=0;good && b<startup->block_count;++b) {
        const XrLirInstructionView *term=lir_terminator(startup,b);
        if (term->op!=XR_LIR_INVOKE) continue;
        uint32_t owner=m->functions[term->callee-1].initializer_module;
        if (!owner) {
            if (selected_test || !lir_test_failure(m, m->functions[term->callee-1].error)) good = false;
            selected_test = true;
            continue;
        }
        LirStartupRole *role=owner ? &roles[owner-1] : NULL;
        if (!role || role->initializer!=term->callee || role->call_block) good=false;
        else {
            role->call_block=b+1;
            role->ready_block=term->edges[0].target;
            --remaining;
        }
    }
    XrLirStatus status=good && !remaining && (typed_initializer || selected_test) ? lir_startup_boundaries(m,roles,d) :
        xr_lir_internal_error(d,"startup requires one invoke per typed initializer",m->startup_entry,0,0,NULL);
    xr_free(roles);
    return status;
}

static XrLirStatus lir_verify_structure(const XrLirModule *m, XrLirDiagnostic *d, XrLirCallableFacts **facts,
    XrLirBlockConstructionFacts *multiplicity) {
    if (d)
        memset(d, 0, sizeof(*d));
    if (!m || m->failure != XR_LIR_OK || m->function_count > m->function_capacity ||
        (m->function_count && !m->functions))
        return lir_status_error(d, XR_LIR_INVALID_ARGUMENT, "invalid LIR module");
    if (m->literal_count > m->literal_capacity || (m->literal_count && !m->literals))
        return lir_status_error(d, XR_LIR_INVALID_ARGUMENT, "invalid literal inventory");
    if (!xr_lir_internal_types_valid(m) || !xr_lir_internal_map_literals_valid(m))
        return lir_status_error(d, XR_LIR_VERIFY_ERROR, "constructed type pool is invalid");
    if (m->slice_facts && !lir_slice_effects_valid(m,m->slice_facts->view))
        return lir_status_error(d,XR_LIR_VERIFY_ERROR,"Slice receiving summary is invalid");
    uint32_t array_operations[XR_LIR_ARRAY_FAMILY_COUNT][XR_LIR_ARRAY_OP_TASK_ALL_I64] = {{0}};
    uint32_t array_ref_operations[XR_LIR_ARRAY_FAMILY_COUNT][2] = {{0}};
    uint32_t array_ref_random_bytes = 0, array_u8_timing_equal = 0, array_u8_append_bytes = 0, array_u8_repeat_bytes = 0;
    if (m->intrinsic_count && !m->intrinsics)
        return lir_status_error(d, XR_LIR_VERIFY_ERROR, "intrinsic registry is missing");
    for (uint32_t i = 0; i < m->intrinsic_count; ++i) {
        const XrLirIntrinsic *entry = &m->intrinsics[i];
        if (!entry->id || !entry->scalar_sync || !xr_lir_internal_type_valid(m, entry->result, true) ||
            entry->result == XR_LIR_I64_REF ||
            (entry->parameter_count && !entry->parameters))
            return lir_status_error(d, XR_LIR_VERIFY_ERROR, "intrinsic signature is invalid");
        bool array = xr_lir_internal_array_type(entry->result);
        if (!entry->operation && (entry->result == XR_LIR_MAP_STRING_I64_REF || entry->result == XR_LIR_STRING_REF || entry->result == XR_LIR_VIEW_FRAME ||
            entry->result == XR_LIR_VIEW_CELL || entry->result == XR_LIR_SLICE_I64 || xr_lir_internal_slice_type(m, entry->result)))
            return lir_status_error(d, XR_LIR_VERIFY_ERROR, "generic intrinsic cannot produce a view capability");
        for (uint32_t p = 0; p < entry->parameter_count; ++p) {
            if (!xr_lir_internal_type_valid(m, entry->parameters[p], false) || entry->parameters[p] == XR_LIR_I64_REF)
                return lir_status_error(d, XR_LIR_VERIFY_ERROR, "intrinsic parameter type is invalid");
            array |= xr_lir_internal_array_type(entry->parameters[p]);
            if (!entry->operation && (entry->parameters[p] == XR_LIR_MAP_STRING_I64_REF || entry->parameters[p] == XR_LIR_STRING_REF || entry->parameters[p] == XR_LIR_VIEW_FRAME ||
                entry->parameters[p] == XR_LIR_VIEW_CELL || entry->parameters[p] == XR_LIR_SLICE_I64 ||
                xr_lir_internal_slice_type(m, entry->parameters[p])))
                return lir_status_error(d, XR_LIR_VERIFY_ERROR, "generic intrinsic cannot receive a view capability");
        }
        const XrLirArrayIntrinsic *shape = m->array_intrinsics ? &m->array_intrinsics[i] : NULL;
        bool empty = !shape || (!shape->id && !shape->parameter_elements && !shape->parameter_count &&
            !shape->result_element && !shape->variadic && !shape->operation);
        if (entry->operation) {
            if (!empty || (!xr_lir_internal_slice_intrinsic_valid(m, entry) &&
                !xr_lir_display_intrinsic_valid(entry) &&
                !xr_lir_string_intrinsic_valid(entry) && !xr_lir_range_intrinsic_valid(entry) &&
                !xr_lir_map_intrinsic_valid(m, entry)))
                return lir_status_error(d, XR_LIR_VERIFY_ERROR, "view intrinsic signature is invalid");
            continue;
        }
        if (!m->array_intrinsics) {
            if (array) return lir_status_error(d, XR_LIR_VERIFY_ERROR, "Array intrinsic shape is missing");
            continue;
        }
        if ((array && empty) || (!empty && (shape->id != entry->id ||
            !xr_lir_internal_array_intrinsic_valid(m, entry, shape))))
            return lir_status_error(d, XR_LIR_VERIFY_ERROR, "Array intrinsic shape is invalid");
        if (!empty) {
            XrLirType element = xr_lir_array_intrinsic_element(shape);
            uint32_t family = xr_lir_internal_array_family(element);
            if (family == UINT32_MAX) {
                uint32_t slot = xr_lir_inline_array_slot(shape->operation);
                if (m->types[element - XR_LIR_TYPE_COUNT].inline_array_operations[slot] != i + 1)
                    return lir_status_error(d, XR_LIR_VERIFY_ERROR, "inline Array operation index is invalid");
                continue;
            }
            bool reference = entry->parameter_count && entry->parameters[0] == XR_LIR_ARRAY_REF;
            uint32_t *id = shape->operation == XR_LIR_ARRAY_OP_RANDOM_BYTES ? &array_ref_random_bytes :
                shape->operation == XR_LIR_ARRAY_OP_TIMING_EQUAL ? &array_u8_timing_equal :
                shape->operation == XR_LIR_ARRAY_OP_APPEND_BYTES ? &array_u8_append_bytes :
                shape->operation == XR_LIR_ARRAY_OP_REPEAT_BYTES ? &array_u8_repeat_bytes :
                reference ? &array_ref_operations[family][(uint32_t)shape->operation - XR_LIR_ARRAY_OP_SET] :
                &array_operations[family][(uint32_t)shape->operation - 1];
            if (*id) return lir_status_error(d, XR_LIR_VERIFY_ERROR, "Array operation is duplicated");
            *id = entry->id;
        }
    }
    if (array_u8_timing_equal != m->array_u8_timing_equal || array_u8_append_bytes != m->array_u8_append_bytes ||
        array_u8_repeat_bytes != m->array_u8_repeat_bytes ||
        memcmp(array_operations, m->array_operations, sizeof(array_operations)))
        return lir_status_error(d, XR_LIR_VERIFY_ERROR, "Array operation index is invalid");
    if (array_ref_random_bytes != m->array_ref_random_bytes ||
        memcmp(array_ref_operations, m->array_ref_operations, sizeof(array_ref_operations)))
        return lir_status_error(d, XR_LIR_VERIFY_ERROR, "Array reference operation index is invalid");
    if (m->inline_array_count) {
        uint32_t count = 0;
        for (uint32_t t = 0; t < m->type_count; ++t) {
            const XrLirTypeData *type = &m->types[t];
            if (!type->inline_array_ordinal) continue;
            if (type->inline_array_ordinal != ++count || !xr_lir_internal_array_element(m, XR_LIR_TYPE_COUNT + t))
                return lir_status_error(d, XR_LIR_VERIFY_ERROR, "inline Array element plan is invalid");
            for (uint32_t op = 0; op < XR_LIR_ARRAY_OP_GET; ++op) {
                uint32_t index = type->inline_array_operations[op];
                if (!index || index > m->intrinsic_count || !m->array_intrinsics)
                    return lir_status_error(d, XR_LIR_VERIFY_ERROR, "inline Array operation is missing");
                const XrLirArrayIntrinsic *shape = &m->array_intrinsics[index - 1];
                if ((uint32_t)shape->operation != op + 1 ||
                    xr_lir_array_intrinsic_element(shape) != XR_LIR_TYPE_COUNT + t)
                    return lir_status_error(d, XR_LIR_VERIFY_ERROR, "inline Array operation disagrees with its element");
            }
        }
        if (count != m->inline_array_count)
            return lir_status_error(d, XR_LIR_VERIFY_ERROR, "inline Array element count is invalid");
    }
    for (uint32_t i = 0; i < m->literal_count; ++i)
        if (!m->literals[i].bytes || m->literals[i].length == SIZE_MAX)
            return lir_status_error(d, XR_LIR_INVALID_ARGUMENT, "invalid literal record");
    if (!!m->startup_entry!=!!m->startup_module_count || m->startup_entry>m->function_count ||
        (m->startup_entry && m->state_layout_set && m->startup_module_count!=m->state_layout.module_count))
        return xr_lir_internal_error(d,"invalid startup entry",0,0,0,NULL);
    XrLirStatus state_status = lir_state_layout_verify(m, d);
    if (state_status != XR_LIR_OK) {
        if (d && d->status == XR_LIR_OK)
            lir_status_error(d, state_status, "state layout verification failed");
        return state_status;
    }
    for (uint32_t index = 0; index < m->function_count; ++index) {
        const XrLirFunctionData *f = &m->functions[index];
        if (!lir_function_shape(m, f) || !lir_state_signature(m, f) || !lir_array_function_shape(m, f))
            return xr_lir_internal_error(d, "function signature or entry is invalid", index + 1, 0,
                                         0, NULL);
        if (index + 1 == m->state_entry && (f->kind != XR_LIR_FUNCTION_DEFINITION ||
            !f->parameter_count || f->parameter_types[f->parameter_count - 1] != XR_LIR_STATE))
            return xr_lir_internal_error(d, "injected entry lacks its trailing state", index + 1, 0, 0, NULL);
        /* Constructed metadata queries follow this structural type boundary. */
        for (uint32_t value = 0; value < f->value_count; ++value)
            if (!xr_lir_internal_type_valid(m, f->values[value].type, true))
                return xr_lir_internal_error(d, "SSA value type is invalid", index + 1, 0, 0, NULL);
        if (f->kind == XR_LIR_FUNCTION_EXTERNAL) {
            XrLirStatus status = lir_callable_facts_capture(m, f, index + 1, (LirCallableGeometry){0}, facts);
            if (status != XR_LIR_OK) return lir_status_error(d, status, "callable description allocation failed");
            continue;
        }
        uint8_t *seen = f->value_count ? xr_malloc(f->value_count) : NULL;
        if (f->value_count && !seen)
            return lir_status_error(d, XR_LIR_OUT_OF_MEMORY, "LIR verifier allocation failed");
        if (seen)
            memset(seen, 0, f->value_count);
        bool scopes = false;
        XrLirStatus status = lir_definitions(m, index, seen, &scopes, d);
        if (status != XR_LIR_OK) { xr_free(seen); return status; }
        LirGraph graph = {0};
        status = lir_graph_create(f, &graph);
        if (status == XR_LIR_OK && !lir_graph_order(f, &graph))
            status = XR_LIR_VERIFY_ERROR;
        if (status == XR_LIR_VERIFY_ERROR)
            xr_lir_internal_error(d, "entry has an incoming edge or a block is unreachable",
                                  index + 1, 0, 0, NULL);
        if (status == XR_LIR_OK && !lir_invoke_edges(m,index+1,f,&graph,seen))
            status = xr_lir_internal_error(d, "invoke requires dedicated normal and error successors",
                                           index + 1, 0, 0, NULL);
        if (status==XR_LIR_OK) {
            XrLirBlockConstructionFacts blocks={0};
            status=lir_block_multiplicity_create(f,multiplicity && lir_cleanup_rank_needed(f),&blocks);
            graph.multiplicity=blocks.may_repeat;graph.cleanup_rank=blocks.sink_first;
            graph.owns_multiplicity=status==XR_LIR_OK;
        }
        if (status == XR_LIR_OK) status = lir_task_owners(m, f, index + 1, &graph, NULL, d);
        if (status==XR_LIR_OK) status=lir_frame_cell_constructors(f,index+1,&graph,d);
        if (status == XR_LIR_OK)
            status = lir_managed_owners(m, f, index + 1, &graph, seen, d);
        if (status == XR_LIR_OK) status = lir_fail_shape(m, f, index + 1, d);
        if (status == XR_LIR_OK) status = lir_held_chains(m, f, index + 1, d);
        if (status == XR_LIR_OK && scopes)
            status = lir_callable_scopes(m, f, index + 1, &graph, d, facts);
        else if (status == XR_LIR_OK)
            status = lir_callable_facts_capture(m, f, index + 1,
                (LirCallableGeometry){.multiplicity=graph.multiplicity}, facts);
        xr_free(seen);
        if (status == XR_LIR_OK) {
            lir_graph_dominators(&graph);
            status = lir_uses(f, index + 1, &graph, d);
        }
        if (status == XR_LIR_OK && !lir_cleanup_paths(m, f, index + 1, &graph))
            status = xr_lir_internal_error(d, "cleanup frontier, captures or exit order is invalid",
                index + 1, 0, 0, NULL);
        if (status == XR_LIR_OK) status = lir_state_function(m, index, d);
        if (status==XR_LIR_OK && multiplicity) {
            multiplicity[index]=(XrLirBlockConstructionFacts){graph.multiplicity,graph.cleanup_rank,f->block_count};
            graph.owns_multiplicity=false;
        }
        if (graph.owns_multiplicity) xr_free(graph.multiplicity);
        xr_free(graph.memory);
        if (status != XR_LIR_OK) {
            if (d && d->status == XR_LIR_OK) {
                lir_status_error(d, status, "LIR graph allocation failed");
                d->function = index + 1;
            }
            return status;
        }
    }
    XrLirStatus status = lir_startup_inventory(m,d);
    return status == XR_LIR_OK ? lir_cleanup_call_targets(m,d) : status;
}

typedef struct LirYieldCaller {
    size_t next;
    uint32_t function;
} LirYieldCaller;

/* A yielding direct call suspends all its callers. Keep the same task owner
 * and cleanup restriction along that call chain. A spawn starts a different
 * chain, and callable values need an independent receiving proof. */
static XrLirStatus lir_verify_yield_paths(const XrLirModule *m, XrLirDiagnostic *d) {
    size_t calls = 0;
    bool present = false;
    for (uint32_t fn = 0; fn < m->function_count; ++fn) {
        const XrLirFunctionData *f = &m->functions[fn];
        for (uint32_t b = 0; b < f->block_count; ++b)
            for (uint32_t i = 0; i < f->blocks[b].instruction_count; ++i) {
                XrLirOp op = f->blocks[b].instructions[i].view.op;
                present |= op == XR_LIR_TASK_YIELD;
                if (op == XR_LIR_CALL || op == XR_LIR_INVOKE) ++calls;
            }
    }
    if (!present) return XR_LIR_OK;
    size_t *heads = xr_calloc(m->function_count,sizeof(*heads));
    uint8_t *yielding = xr_calloc(m->function_count,1);
    uint32_t *work = xr_calloc(m->function_count,sizeof(*work));
    LirYieldCaller *callers = calls ? xr_calloc(calls,sizeof(*callers)) : NULL;
    XrLirStatus status = XR_LIR_OK;
    if (!heads || !yielding || !work || (calls && !callers)) {
        status = lir_status_error(d,XR_LIR_OUT_OF_MEMORY,"cannot verify yield call paths");
        goto done;
    }
    size_t at = 0;
    uint32_t queued = 0;
    for (uint32_t fn = 0; fn < m->function_count; ++fn) {
        const XrLirFunctionData *f = &m->functions[fn];
        for (uint32_t b = 0; b < f->block_count; ++b)
            for (uint32_t i = 0; i < f->blocks[b].instruction_count; ++i) {
                const XrLirInstructionView *v = &f->blocks[b].instructions[i].view;
                if (v->op == XR_LIR_TASK_YIELD && !yielding[fn]) {
                    yielding[fn] = 1;
                    work[queued++] = fn;
                }
                if (v->op == XR_LIR_CALL || v->op == XR_LIR_INVOKE) {
                    size_t *head = &heads[v->callee - 1];
                    callers[at] = (LirYieldCaller){.function=fn,.next=*head};
                    *head = ++at;
                }
            }
    }
    for (uint32_t n = 0; n < queued; ++n)
        for (size_t slot = heads[work[n]]; slot; slot = callers[slot - 1].next) {
            uint32_t caller = callers[slot - 1].function;
            if (!yielding[caller]) {
                yielding[caller] = 1;
                work[queued++] = caller;
            }
        }
    for (uint32_t n = 0; n < queued && status == XR_LIR_OK; ++n) {
        uint32_t fn = work[n];
        const XrLirFunctionData *f = &m->functions[fn];
        if (f->closure.callable || f->cleanup_owner || f->generator) {
            status = xr_lir_internal_error(d,"yield requires a direct ordinary activation",fn + 1,0,0,NULL);
            break;
        }
        for (uint32_t b = 0; b < f->block_count && status == XR_LIR_OK; ++b) {
            const XrLirBlockData *block = &f->blocks[b];
            if (!block->cleanup || !block->cleanup->frontier) continue;
            for (uint32_t i = 0; i < block->instruction_count && status == XR_LIR_OK; ++i) {
                const XrLirInstructionView *v = &block->instructions[i].view;
                if ((v->op == XR_LIR_CALL || v->op == XR_LIR_INVOKE) && yielding[v->callee - 1])
                    status = xr_lir_internal_error(d,"yield cannot cross an active caller cleanup",fn + 1,b + 1,i + 1,&v->source);
            }
        }
        if (status != XR_LIR_OK) break;
        LirGraph graph = {0};
        status = lir_graph_create(f,&graph);
        if (status == XR_LIR_OK && !lir_graph_order(f,&graph)) status = XR_LIR_VERIFY_ERROR;
        if (status == XR_LIR_OK) status = lir_task_owners(m,f,fn + 1,&graph,yielding,d);
        xr_free(graph.memory);
        if (status != XR_LIR_OK && d && d->status == XR_LIR_OK) {
            lir_status_error(d,status,"cannot verify yield owners");
            d->function = fn + 1;
        }
    }
done:
    xr_free(callers);
    xr_free(work);
    xr_free(yielding);
    xr_free(heads);
    return status;
}

/* Only the callee's own ref parameter can access storage. Control flow can
 * branch around scalar arithmetic; calls, escaping refs and waits are excluded. */
static bool lir_field_i64_leaf_op(const XrLirFunctionData *body, const XrLirInstructionView *v) {
    if (v->op == XR_LIR_CELL_READ || v->op == XR_LIR_CELL_WRITE)
        return v->operands[0] == body->parameters[0];
    /* A synchronous leaf can return the status of an access or arithmetic
     * point without transferring the exclusive reference to its landing. */
    if (body->may_cancel && v->op == XR_LIR_FAIL_STATUS) return v->type == XR_LIR_U8;
    if (body->may_cancel && (v->op == XR_LIR_FAIL_BR || v->op == XR_LIR_FAIL_RETURN))
        return v->type == XR_LIR_UNIT;
    switch (v->op) {
    case XR_LIR_CONST: case XR_LIR_ADD: case XR_LIR_SUB: case XR_LIR_MUL: case XR_LIR_NEG:
    case XR_LIR_DIV: case XR_LIR_REM: case XR_LIR_ICMP: case XR_LIR_BIT_AND: case XR_LIR_BIT_OR:
    case XR_LIR_BIT_XOR: case XR_LIR_SHL: case XR_LIR_SHR: case XR_LIR_BR: case XR_LIR_CONDBR:
    case XR_LIR_RET: case XR_LIR_ARITHMETIC_PANIC:
        return v->type == XR_LIR_I64 || v->type == XR_LIR_I1 || v->type == XR_LIR_UNIT;
    default: return false;
    }
}

static bool lir_scalar_ref_callback(const XrLirFunctionData *f) {
    return f->closure.callable && f->parameter_count == 1 && f->parameter_types[0] == XR_LIR_I64_REF;
}

static bool lir_class_ref_formal(const XrLirModule *m, const XrLirFunctionData *f) {
    if (f->field_ref_target || lir_scalar_ref_callback(f)) return true;
    if (xr_lir_scoped_class_ref_target(m, f)) return false;
    for (uint32_t p = 0; p < f->parameter_count; ++p)
        if (xr_lir_class_ref_payload(m, f->parameter_types[p])) return true;
    return false;
}

static bool lir_buffer_scope_formal(const XrLirModule *m, const XrLirFunctionData *f) {
    XrLirCallableType signature;
    if (xr_lir_callable_type_view(m, f->closure.callable, &signature) != XR_LIR_OK ||
        signature.parameter_count != 1 || signature.result != XR_LIR_UNIT) return false;
    const XrLirTypeData *window = xr_lir_internal_constructed_data(m, signature.parameters[0].type);
    return window && window->shape.kind == XR_LIR_TYPE_SLICE &&
        window->shape.element == XR_LIR_U8 && window->shape.count == 1;
}

/* Activation-only borrows may reach ordinary direct code. For a scoped
 * Buffer, an indirect call also needs its real known target in the graph. */
static XrLirStatus lir_verify_sync_borrow_paths(const XrLirModule *m, XrLirDiagnostic *d, bool buffer) {
    bool (*entry)(const XrLirModule *, const XrLirFunctionData *) =
        buffer ? lir_buffer_scope_formal : lir_class_ref_formal;
    uint32_t first = 0;
    while (first < m->function_count && !entry(m, &m->functions[first])) ++first;
    if (first == m->function_count) return XR_LIR_OK;
    uint8_t *seen = xr_calloc(m->function_count, 1);
    uint32_t *work = xr_calloc(m->function_count, sizeof(*work));
    if (!seen || !work) {
        xr_free(work); xr_free(seen);
        return lir_status_error(d, XR_LIR_OUT_OF_MEMORY, "cannot verify activation borrow call paths");
    }
    uint32_t count = 0;
    for (uint32_t f = first; f < m->function_count; ++f)
        if (entry(m, &m->functions[f])) { seen[f] = 1; work[count++] = f; }
    XrLirStatus status = XR_LIR_OK;
    for (uint32_t next = 0; next < count && status == XR_LIR_OK; ++next) {
        uint32_t f = work[next];
        const XrLirFunctionData *body = &m->functions[f];
        for (uint32_t b = 0; b < body->block_count && status == XR_LIR_OK; ++b) {
            const XrLirBlockData *block = &body->blocks[b];
            for (uint32_t i = 0; i < block->instruction_count; ++i) {
                const XrLirInstructionView *v = &block->instructions[i].view;
                if ((body->field_ref_target || lir_scalar_ref_callback(body)) && !lir_field_i64_leaf_op(body, v)) {
                    status = xr_lir_internal_error(d, body->field_ref_target ?
                        "class field reference requires a synchronous integer leaf" :
                        "scalar reference callback requires a synchronous integer leaf",
                        f + 1, b + 1, i + 1, &v->source);
                    break;
                }
                bool guarded = xr_lir_guarded_call(v->op) || v->op == XR_LIR_PROTECTED_I64_CALL ||
                    v->op == XR_LIR_GUARDED_CLASS_SLOT_WRITE;
                bool indirect = v->op == XR_LIR_CALL_INDIRECT || v->op == XR_LIR_INVOKE_INDIRECT || guarded;
                uint32_t callee = indirect && buffer && !guarded ? lir_scoped_target(body, v) : 0;
                if (v->op == XR_LIR_CALL || v->op == XR_LIR_INVOKE || v->op == XR_LIR_CLASS_I64_REF_CALL || v->op == XR_LIR_CHECKED_DIRECT_CALL ||
                    xr_lir_checked_sync_call(v->op)) callee = v->callee;
                if (xr_lir_internal_suspend_point(v->op) || (indirect && !callee) ||
                    (buffer && callee && m->functions[callee - 1].package_blocks)) {
                    status = xr_lir_internal_error(d, buffer ? "Buffer callback may suspend" :
                        "Class ref reaches a potentially suspending operation", f + 1, b + 1, i + 1, &v->source);
                    break;
                }
                if (callee && !seen[callee - 1]) {
                    seen[callee - 1] = 1;
                    work[count++] = callee - 1;
                }
            }
        }
    }
    xr_free(work); xr_free(seen);
    return status;
}

static XrLirStatus lir_verify(const XrLirModule *m, XrLirDiagnostic *d,XrLirCallableFacts **facts,
    XrLirBlockConstructionFacts *multiplicity) {
    XrLirCallableFacts *temporary=NULL;
    XrLirCallableFacts **receiving=facts ? facts : m && m->slice_facts ? &temporary : NULL;
    XrLirStatus status=lir_verify_structure(m,d,receiving,multiplicity);
    if (status == XR_LIR_OK) status = lir_verify_yield_paths(m,d);
    if (status == XR_LIR_OK) status = lir_verify_sync_borrow_paths(m,d,false);
    if (status == XR_LIR_OK) status = lir_verify_sync_borrow_paths(m,d,true);
    /* Every target's canonical captures are complete before the one loan pass.
     * Independent verification owns its receiving copy until that pass ends. */
    for (uint32_t f=0;status == XR_LIR_OK && f<m->function_count;++f) {
        status=lir_slice_function(m,&m->functions[f],f+1,receiving ? *receiving : NULL,d);
        if (status != XR_LIR_OK && d && d->status == XR_LIR_OK) {
            lir_status_error(d,status,"Slice loan receiving failed");d->function=f+1;
        }
    }
    xr_lir_callable_facts_destroy(temporary);
    return status;
}

XR_FUNC XrLirStatus xr_lir_verify(const XrLirModule *m, XrLirDiagnostic *d) {
    XrLirStatus status = lir_verify(m, d, NULL, NULL);
    return status == XR_LIR_OK ? lir_fail_facts(m, d) : status;
}
/* The producer retires its own metadata allocation, including when a builder
 * is compiled with an independent allocation provider for failure injection. */
XR_FUNC void xr_lir_internal_block_multiplicity_free(uint8_t *multiplicity) {
    xr_free(multiplicity);
}

XR_FUNC XrLirStatus xr_lir_internal_finish_verify(XrLirModule *m, XrLirDiagnostic *d) {
    if (!m || m->finished || m->callable_facts)
        return lir_status_error(d, XR_LIR_INVALID_STATE, "callable construction is already published");
    XrLirCallableFacts *pending = NULL;
    XrLirBlockConstructionFacts *multiplicity=m->function_count ? xr_calloc(m->function_count,sizeof(*multiplicity)) : NULL;
    if (m->function_count && !multiplicity)
        return lir_status_error(d,XR_LIR_OUT_OF_MEMORY,"cannot own block construction multiplicity");
    XrLirStatus status = lir_verify(m, d, &pending, multiplicity);
    if (status == XR_LIR_OK) status = lir_fail_facts(m, d);
    if (status == XR_LIR_OK) {
        m->callable_facts = pending;
        for (uint32_t f=0;f<m->function_count;++f) {
            XR_CHECK(!m->functions[f].block_multiplicity,"finished block facts publish once into their actual function");
            m->functions[f].block_multiplicity=multiplicity[f].may_repeat;
            m->functions[f].block_cleanup_rank=multiplicity[f].sink_first;
            m->functions[f].block_multiplicity_count=m->functions[f].block_count;
            multiplicity[f]=(XrLirBlockConstructionFacts){0};
        }
    }
    else xr_lir_callable_facts_destroy(pending);
    for (uint32_t f=0;f<m->function_count;++f) xr_free(multiplicity[f].may_repeat);
    xr_free(multiplicity);
    return status;
}
