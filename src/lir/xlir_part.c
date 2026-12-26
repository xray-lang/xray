/*
 * xray - Lightweight typed scripting with native concurrency
 * https://www.xray-lang.org
 * Copyright (c) 2026 Xinglei Xu <xingleixu@gmail.com>
 * Licensed under the MIT License
 *
 * xlir_part.c - What a part of a value is, and which operations may read one
 *
 * KEY CONCEPT:
 *   A part names a value where it lies and owns nothing. Every operation from
 *   the one that names it to the last look at it must be quiet, which means
 *   that it changes no value that something else can reach.
 */
#include "xlir_part.h"
#include "xlir_array.h"
#include "xlir_internal.h"
#include "base/xchecks.h"
#include "base/xmalloc.h"
#include <string.h>

/* Two words are copied at least as fast as they are read through an address. */
enum { PART_COPIED_BYTES = 16 };

XR_FUNC bool xr_lir_internal_part_inline(const XrLirModule *m, XrLirType type) {
    XrLirTypeView shape;
    return type >= XR_LIR_TYPE_COUNT && xr_lir_type_view(m, type, &shape) == XR_LIR_OK &&
        (shape.kind == XR_LIR_TYPE_FIXED_ARRAY || shape.kind == XR_LIR_TYPE_SUM || xr_lir_inline_aggregate_type(m, type));
}
XR_FUNC bool xr_lir_part_type(const XrLirModule *m, XrLirType type) {
    XrLirTypeLayout layout;
    return xr_lir_internal_part_inline(m, type) && (xr_lir_block_owner_type(m, type) || xr_lir_type_layout(m, type, &layout) != XR_LIR_OK ||
        !layout.size || layout.size > PART_COPIED_BYTES);
}

/* Whether every value that another one can reach is the same after V. */
XR_FUNC bool xr_lir_internal_part_quiet(const XrLirModule *m, const XrLirFunctionData *f, const XrLirInstructionView *v) {
    if (v->edge_count) return false;
    switch (v->op) {
    case XR_LIR_CONST: case XR_LIR_STRING_LITERAL:
    case XR_LIR_ADD: case XR_LIR_SUB: case XR_LIR_MUL: case XR_LIR_NEG: case XR_LIR_DIV: case XR_LIR_REM:
    case XR_LIR_FADD: case XR_LIR_FSUB: case XR_LIR_FMUL: case XR_LIR_FDIV: case XR_LIR_FNEG:
    case XR_LIR_BIT_AND: case XR_LIR_BIT_OR: case XR_LIR_BIT_XOR: case XR_LIR_SHL: case XR_LIR_SHR:
    case XR_LIR_ICMP: case XR_LIR_FCMP: case XR_LIR_INTCAST: case XR_LIR_ITOF: case XR_LIR_FCAST: case XR_LIR_FTOI:
    case XR_LIR_RUNE_IS: case XR_LIR_RUNE_ORDINAL: case XR_LIR_RUNE_FROM_I64:
    case XR_LIR_PART: case XR_LIR_RECORD_NEW: case XR_LIR_RECORD_FIELD: case XR_LIR_CLASS_FIELD:
    case XR_LIR_FIXED_ARRAY_GET: case XR_LIR_SUM_TAG: case XR_LIR_SUM_GET:
    case XR_LIR_NULLABLE_NONE: case XR_LIR_NULLABLE_SOME: case XR_LIR_NULLABLE_IS_SOME: case XR_LIR_NULLABLE_UNWRAP:
    case XR_LIR_CELL_READ: case XR_LIR_ARRAY_REF_READ: case XR_LIR_MAP_REF_READ:
    case XR_LIR_STATE_REFERENCE: case XR_LIR_STATE_READ:
    case XR_LIR_STRING_LEN: case XR_LIR_STRING_BYTE_LEN: case XR_LIR_STRING_EQUAL: case XR_LIR_STRING_ORDER:
    case XR_LIR_STRING_RETAIN: case XR_LIR_ARRAY_RETAIN: case XR_LIR_MAP_RETAIN: case XR_LIR_VALUE_RETAIN:
    case XR_LIR_STRING_DROP: case XR_LIR_MAP_DROP:
        return true;
    case XR_LIR_ARRAY_DROP: case XR_LIR_VALUE_DROP: {
        const XrLirValueData *owner = &f->values[v->operands[0] - 1];
        return !xr_lir_internal_type_closes(m, owner->type, owner->array_element);
    }
    case XR_LIR_CALL_INTRINSIC: {
        const XrLirArrayIntrinsic *array = xr_lir_internal_array_intrinsic(m, v->intrinsic);
        return array && (array->operation == XR_LIR_ARRAY_OP_GET || array->operation == XR_LIR_ARRAY_OP_LEN);
    }
    default: return false;
    }
}

XR_FUNC XrLirType xr_lir_internal_part(const XrLirModule *m, const XrLirFunctionData *f,
    const XrLirInstructionView *v) {
    if (!v->operand_count || v->operand_count > 2) return XR_LIR_TYPE_INVALID;
    const XrLirValueData *whole = &f->values[v->operands[0] - 1];
    if (v->operand_count == 2)
        return !v->bits && whole->type == XR_LIR_ARRAY && !whole->held &&
            f->values[v->operands[1] - 1].type == XR_LIR_I64 && xr_lir_inline_array_ordinal(m, whole->array_element) ?
                xr_lir_array_item_type(m, whole->array_element) : XR_LIR_TYPE_INVALID;
    if (v->bits) {
        const XrLirRecordField *fields = NULL;
        const XrLirSumVariant *variants = NULL;
        uint32_t count = 0, variant_count = 0;
        const XrLirType host = xr_lir_field_host(m, whole->type);
        const bool found = xr_lir_aggregate_fields(m, host ? host : whole->type, &fields, &count) == XR_LIR_OK ||
            xr_lir_sum_variants(m, whole->type, &fields, &count, &variants, &variant_count);
        return found && v->bits <= count ? fields[v->bits - 1].type : XR_LIR_TYPE_INVALID;
    }
    if (whole->type == XR_LIR_STATE_REF) return whole->state_reference.payload;
    const XrLirType lent = xr_lir_inline_ref_payload(m, whole->type);
    XrLirTypeView shape;
    /* Only an inline aggregate has a place inside it to name. A bare nullable
     * keeps its payload where its value is. */
    return lent ? lent : xr_lir_inline_aggregate_type(m, whole->type) &&
        xr_lir_type_view(m, whole->type, &shape) == XR_LIR_OK && shape.kind == XR_LIR_TYPE_NULLABLE ?
        shape.element : XR_LIR_TYPE_INVALID;
}

/* LENT keeps, for a part and for what an operation reads out of one without a
 * copy, the stretch of quiet operations that it belongs to. */
static XrLirStatus part_verify_block(const XrLirModule *m, const XrLirFunctionData *f, uint32_t function,
    uint32_t block, uint32_t *lent, uint32_t *stretch, XrLirDiagnostic *d) {
    const XrLirBlockData *body = &f->blocks[block - 1];
    ++*stretch;
    for (uint32_t i = 0; i < body->instruction_count; ++i) {
        const XrLirInstructionView *v = &body->instructions[i].view;
        for (uint32_t a = 0; a < v->operand_count; ++a) {
            const uint32_t id = v->operands[a];
            if (!lent[id - 1]) continue;
            const XrLirInstructionView *source = xr_lir_internal_value_definition(f, id);
            if (source->op == XR_LIR_PART && (a || !xr_lir_part_reader(v->op)))
                return xr_lir_internal_error(d, "a part is used as a value of its own", function, block, i + 1, &v->source);
            if (lent[id - 1] != *stretch)
                return xr_lir_internal_error(d, "a part is read after its value could change", function, block, i + 1,
                    &v->source);
            if (!xr_lir_internal_part_quiet(m, f, v))
                return xr_lir_internal_error(d, "a part is read by what could change its value", function, block, i + 1,
                    &v->source);
        }
        for (uint32_t e = 0; e < v->edge_count; ++e)
            for (uint32_t a = 0; a < v->edges[e].argument_count; ++a)
                if (lent[v->edges[e].arguments[a] - 1])
                    return xr_lir_internal_error(d, "a part cannot cross an edge", function, block, i + 1, &v->source);
        if (!xr_lir_internal_part_quiet(m, f, v)) ++*stretch;
        if (v->result && xr_lir_internal_lends(m, v) && (v->op == XR_LIR_PART || lent[v->operands[0] - 1]))
            lent[v->result - 1] = *stretch;
    }
    return XR_LIR_OK;
}
XR_FUNC XrLirStatus xr_lir_internal_parts_verify(const XrLirModule *m, const XrLirFunctionData *f, uint32_t function,
    XrLirDiagnostic *d) {
    bool any = false;
    for (uint32_t b = 0; b < f->block_count && !any; ++b)
        for (uint32_t i = 0; i < f->blocks[b].instruction_count && !any; ++i)
            any = f->blocks[b].instructions[i].view.op == XR_LIR_PART;
    if (!any) return XR_LIR_OK;
    uint32_t *lent = xr_calloc(f->value_count, sizeof(*lent)), stretch = 0;
    if (!lent) return XR_LIR_OUT_OF_MEMORY;
    XrLirStatus status = XR_LIR_OK;
    for (uint32_t b = 1; b <= f->block_count && status == XR_LIR_OK; ++b)
        status = part_verify_block(m, f, function, b, lent, &stretch, d);
    xr_free(lent);
    return status;
}
