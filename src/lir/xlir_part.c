/*
 * xray - Lightweight typed scripting with native concurrency
 * https://www.xray-lang.org
 * Copyright (c) 2026 Xinglei Xu <xingleixu@gmail.com>
 * Licensed under the MIT License
 *
 * xlir_part.c - Reads of a part of a value where the part lies
 *
 * KEY CONCEPT:
 *   Lowering reads the element of an Array or the field of a struct as a value
 *   of its own. When its block then only takes that value apart, nobody needs
 *   the copy: a PART stands for the value where it lies, and the copy and its
 *   release disappear. The projection asks two things. Every operation from
 *   the read to the last look at the part must be quiet, which means that it
 *   changes no value that something else can reach. And the value around the
 *   part must stay alive that long, so a release in between moves behind the
 *   last look. A reader of a part can be a part itself, so a path of any
 *   length copies nothing but what its end reads.
 *   A second reference to a value of its own needs no place: a value never
 *   changes while something owns it, so whoever takes the second one apart
 *   reads the first.
 */
#include "xlir_part.h"
#include "xlir_array.h"
#include "xlir_internal.h"
#include "xlir_rebuild_internal.h"
#include "base/xchecks.h"
#include "base/xmalloc.h"
#include <string.h>

/* Two words are copied at least as fast as they are read through an address. */
enum { PART_COPIED_BYTES = 16 };

static bool part_inline(const XrLirModule *m, XrLirType type) {
    XrLirTypeView shape;
    return type >= XR_LIR_TYPE_COUNT && xr_lir_type_view(m, type, &shape) == XR_LIR_OK &&
        (shape.kind == XR_LIR_TYPE_FIXED_ARRAY || shape.kind == XR_LIR_TYPE_SUM || xr_lir_inline_aggregate_type(m, type));
}
XR_FUNC bool xr_lir_part_type(const XrLirModule *m, XrLirType type) {
    XrLirTypeLayout layout;
    return part_inline(m, type) && (xr_lir_block_owner_type(m, type) || xr_lir_type_layout(m, type, &layout) != XR_LIR_OK ||
        !layout.size || layout.size > PART_COPIED_BYTES);
}

/* Whether every value that another one can reach is the same after V. */
static bool part_quiet(const XrLirModule *m, const XrLirInstructionView *v) {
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
    case XR_LIR_STRING_DROP: case XR_LIR_ARRAY_DROP: case XR_LIR_MAP_DROP: case XR_LIR_VALUE_DROP:
        return true;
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
            if (!part_quiet(m, v))
                return xr_lir_internal_error(d, "a part is read by what could change its value", function, block, i + 1,
                    &v->source);
        }
        for (uint32_t e = 0; e < v->edge_count; ++e)
            for (uint32_t a = 0; a < v->edges[e].argument_count; ++a)
                if (lent[v->edges[e].arguments[a] - 1])
                    return xr_lir_internal_error(d, "a part cannot cross an edge", function, block, i + 1, &v->source);
        if (!part_quiet(m, v)) ++*stretch;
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

enum { PART_KEEP, PART_LEND, PART_SHARE, PART_OMIT };
enum { PART_WHOLE = 1, PART_PLAIN_DROP = 2, PART_PINNED = 4 };
/* What the scan of one block knows about a value. Positions count from one. */
typedef struct {
    uint32_t reads;   // looks and the release found in the block
    uint32_t last;    // the last use, through what was lent from it as well
    uint32_t retired; // where the block gives the value or a field of it up
    uint32_t until;   // the look that its release has to follow
    uint8_t flags;
} PartValue;
typedef struct {
    const XrLirModule *input;
    const XrLirFunctionData *f;
    size_t *first;    // flat offset of the instructions of each one-based block
    uint8_t *role;    // flat instruction -> PART_*
    uint32_t *noise;  // flat instruction -> operations from it to the end that are not quiet
    uint32_t *release, *next; // flat instruction -> the moved releases behind it, as a list
    uint32_t *uses;   // value -> operands and edge arguments that name it
    PartValue *values;
} Parts;

static void part_end(void *context) {
    Parts *c = context;
    xr_free(c->first); xr_free(c->role); xr_free(c->noise); xr_free(c->release); xr_free(c->next);
    xr_free(c->uses); xr_free(c->values);
    *c = (Parts){0};
}
static const XrLirInstructionView *part_at(const Parts *c, uint32_t block, uint32_t ordinal) {
    return &c->f->blocks[block - 1].instructions[ordinal].view;
}
static bool part_release(XrLirOp op) {
    return op == XR_LIR_STRING_DROP || op == XR_LIR_ARRAY_DROP || op == XR_LIR_MAP_DROP || op == XR_LIR_VALUE_DROP;
}
/* The PART that can stand for what V reads, unless V makes a value or reads
 * one that has no place. */
static bool part_of(const XrLirModule *m, const XrLirFunctionData *f, const XrLirInstructionView *v,
    XrLirInstructionView *part) {
    if (!v->result || !v->operand_count || !xr_lir_part_type(m, v->type)) return false;
    *part = *v;
    part->op = XR_LIR_PART;
    part->bits = 0;
    part->intrinsic = 0;
    switch (v->op) {
    case XR_LIR_RECORD_FIELD: case XR_LIR_CLASS_FIELD: case XR_LIR_SUM_GET: part->bits = v->bits + 1; break;
    case XR_LIR_NULLABLE_UNWRAP: case XR_LIR_CELL_READ: case XR_LIR_STATE_READ: break;
    case XR_LIR_CALL_INTRINSIC: {
        const XrLirArrayIntrinsic *array = xr_lir_internal_array_intrinsic(m, v->intrinsic);
        if (!array || array->operation != XR_LIR_ARRAY_OP_GET) return false;
        break;
    }
    default: return false;
    }
    return xr_lir_internal_part(m, f, part) == v->type;
}
/* Whether anything in F could be read where it lies. Most functions have
 * nothing of the kind, and then neither the scan nor a new module is made. */
static bool part_wanted(const XrLirModule *m, const XrLirFunctionData *f) {
    XrLirInstructionView part;
    for (uint32_t b = 0; b < f->block_count; ++b)
        for (uint32_t i = 0; i < f->blocks[b].instruction_count; ++i) {
            const XrLirInstructionView *v = &f->blocks[b].instructions[i].view;
            if ((v->op == XR_LIR_VALUE_RETAIN && part_inline(m, v->type)) || part_of(m, f, v, &part)) return true;
        }
    return false;
}
static uint8_t part_role(const Parts *c, uint32_t block, uint32_t i, const XrLirInstructionView *v) {
    XrLirInstructionView part;
    const bool share = v->op == XR_LIR_VALUE_RETAIN && part_inline(c->input, v->type);
    if (!share && !part_of(c->input, c->f, v, &part)) return PART_KEEP;
    const PartValue *read = &c->values[v->result], *whole = &c->values[v->operands[0]];
    const uint32_t end = read->last > i + 1 ? read->last : i + 1;
    if ((read->flags & PART_WHOLE) || read->reads != c->uses[v->result] || (whole->flags & PART_PINNED)) return PART_KEEP;
    if (whole->retired && whole->retired <= end && !(whole->flags & PART_PLAIN_DROP)) return PART_KEEP;
    if (share) return PART_SHARE;
    /* The last look counts too: a call that gets what was read out of the part
     * could change the value that the part lies in. */
    const uint32_t *noise = &c->noise[c->first[block]], count = c->f->blocks[block - 1].instruction_count;
    return end <= i + 1 || noise[i + 1] == (end < count ? noise[end] : 0) ? PART_LEND : PART_KEEP;
}
/* What was read out of VALUE is looked at up to END. */
static void part_extend(PartValue *value, uint32_t end) {
    if (value->last < end) value->last = end;
    if (value->retired && value->retired <= end && value->until < end) value->until = end;
}
/* Backwards, so that every look at a value is known where it is read. False
 * asks for another scan, because a value that lends turned out to end first. */
static bool part_scan(Parts *c, uint32_t block) {
    const XrLirBlockData *body = &c->f->blocks[block - 1];
    const size_t first = c->first[block];
    for (uint32_t i = body->instruction_count; i-- > 0;) {
        const XrLirInstructionView *v = part_at(c, block, i);
        c->noise[first + i] = (i + 1 < body->instruction_count ? c->noise[first + i + 1] : 0) +
            !part_quiet(c->input, v);
        const bool part = (c->role[first + i] = part_role(c, block, i, v)) != PART_KEEP;
        if (part || (v->result && xr_lir_internal_lends(c->input, v))) {
            const PartValue *read = &c->values[v->result];
            PartValue *whole = &c->values[v->operands[0]];
            const uint32_t end = read->last > i + 1 ? read->last : i + 1;
            if (!part && whole->retired && whole->retired <= end && !(whole->flags & PART_PLAIN_DROP)) {
                c->values[v->result].flags |= PART_PINNED;
                return false;
            }
            if (part && read->retired) c->role[first + read->retired - 1] = PART_OMIT;
            part_extend(whole, end);
        }
        for (uint32_t a = 0; a < v->operand_count; ++a) {
            PartValue *value = &c->values[v->operands[a]];
            if (xr_lir_internal_operand_retires(c->input, c->f, v, a)) {
                value->retired = i + 1;
                if (!part_release(v->op)) { value->flags |= PART_WHOLE; continue; }
                value->flags |= PART_PLAIN_DROP;
                ++value->reads;
                continue;
            }
            if (value->last < i + 1) value->last = i + 1;
            if (!a && (part || xr_lir_part_reader(v->op))) {
                ++value->reads;
                continue;
            }
            value->flags |= PART_WHOLE;
            /* What is left after a field was taken is good for its release only. */
            if (v->op == XR_LIR_SUM_TAKE) {
                value->retired = i + 1;
                value->flags &= (uint8_t)~PART_PLAIN_DROP;
            }
        }
    }
    return true;
}
/* A release that something lent outlives runs behind the last look at that. */
static void part_moves(Parts *c, uint32_t block) {
    const size_t first = c->first[block];
    for (uint32_t i = c->f->blocks[block - 1].instruction_count; i-- > 0;) {
        const XrLirInstructionView *v = part_at(c, block, i);
        if (!part_release(v->op) || c->role[first + i] == PART_OMIT) continue;
        const uint32_t until = c->values[v->operands[0]].until;
        if (!until) continue;
        XR_DCHECK(until > i, "a release moves behind the last look at what was lent");
        c->role[first + i] = PART_OMIT;
        c->next[first + i] = c->release[first + until - 1];
        c->release[first + until - 1] = i + 1;
    }
}
static void part_forget(Parts *c, uint32_t block, uint8_t keep) {
    for (uint32_t i = 0; i < c->f->blocks[block - 1].instruction_count; ++i) {
        const XrLirInstructionView *v = part_at(c, block, i);
        c->values[v->result] = (PartValue){.flags = c->values[v->result].flags & keep};
        for (uint32_t a = 0; a < v->operand_count; ++a)
            c->values[v->operands[a]] = (PartValue){.flags = c->values[v->operands[a]].flags & keep};
    }
}
static void *part_storage(size_t count, size_t size) {
    return count && count <= SIZE_MAX / size ? xr_calloc(count, size) : NULL;
}
static XrLirStatus part_begin(void *context, const XrLirModule *input, XrLirFunction function) {
    Parts *c = context;
    const XrLirFunctionData *f = &input->functions[function.id - 1];
    *c = (Parts){.input = input, .f = f};
    if (!part_wanted(input, f)) return XR_LIR_OK;
    const size_t values = (size_t)f->value_count + 1;
    c->first = part_storage((size_t)f->block_count + 1, sizeof(*c->first));
    size_t count = 0;
    for (uint32_t b = 1; c->first && b <= f->block_count; ++b) {
        c->first[b] = count;
        count += f->blocks[b - 1].instruction_count;
    }
    c->role = part_storage(count, sizeof(*c->role));
    c->noise = part_storage(count, sizeof(*c->noise));
    c->release = part_storage(count, sizeof(*c->release));
    c->next = part_storage(count, sizeof(*c->next));
    c->uses = part_storage(values, sizeof(*c->uses));
    c->values = part_storage(values, sizeof(*c->values));
    if (!c->first || !c->role || !c->noise || !c->release || !c->next || !c->uses || !c->values) return XR_LIR_OUT_OF_MEMORY;
    for (uint32_t b = 1; b <= f->block_count; ++b)
        for (uint32_t i = 0; i < f->blocks[b - 1].instruction_count; ++i) {
            const XrLirInstructionView *v = part_at(c, b, i);
            for (uint32_t a = 0; a < v->operand_count; ++a) ++c->uses[v->operands[a]];
            for (uint32_t e = 0; e < v->edge_count; ++e)
                for (uint32_t a = 0; a < v->edges[e].argument_count; ++a) ++c->uses[v->edges[e].arguments[a]];
        }
    for (uint32_t b = 1; b <= f->block_count; ++b) {
        while (!part_scan(c, b)) part_forget(c, b, PART_PINNED);
        part_moves(c, b);
        part_forget(c, b, 0);
    }
    return XR_LIR_OK;
}
static bool part_keep(void *context, uint32_t block) {
    (void)context; (void)block;
    return true;
}
static void part_project(void *context, uint32_t block, uint32_t ordinal, XrLirInstructionView *v) {
    const Parts *c = context;
    if (!c->role) return;
    const uint8_t role = c->role[c->first[block] + ordinal];
    if (role == PART_OMIT) {
        v->op = XR_LIR_OP_INVALID;
        v->operand_count = 0;
    } else if (role == PART_SHARE) {
        v->op = XR_LIR_OP_INVALID;
    } else if (role == PART_LEND) {
        XrLirInstructionView part;
        const bool found = part_of(c->input, c->f, part_at(c, block, ordinal), &part);
        XR_CHECK(found, "a lent value keeps its place");
        v->op = part.op;
        v->bits = part.bits;
        v->intrinsic = part.intrinsic;
    }
}
static XrLirStatus part_around(void *context, XrLirCopyEmitter *emitter, uint32_t block, uint32_t ordinal, bool after) {
    const Parts *c = context;
    if (!after || !c->release) return XR_LIR_OK;
    XrLirStatus status = XR_LIR_OK;
    for (uint32_t at = c->release[c->first[block] + ordinal]; at && status == XR_LIR_OK;
        at = c->next[c->first[block] + at - 1]) {
        const XrLirInstructionView *v = part_at(c, block, at - 1);
        status = xr_lir_copy_emit(emitter, v->op, XR_LIR_UNIT, v->bits, v->operands, 1, 0);
    }
    return status;
}
XR_FUNC XrLirStatus xr_lir_part_reads(const XrLirModule *input, XrLirModule **output) {
    if (!output || *output || !xr_lir_module_is_readable(input)) return XR_LIR_INVALID_ARGUMENT;
    bool wanted = false;
    for (uint32_t f = 0; f < input->function_count && !wanted; ++f)
        wanted = part_wanted(input, &input->functions[f]);
    if (!wanted) return XR_LIR_OK;
    Parts c = {0};
    const XrLirCopyPlan plan = {.context = &c, .begin = part_begin, .keep_block = part_keep, .instruction = part_project,
        .end = part_end, .around = part_around};
    return xr_lir_internal_copy(input, output, &plan);
}
