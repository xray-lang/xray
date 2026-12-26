/*
 * xray - Lightweight typed scripting with native concurrency
 * https://www.xray-lang.org
 * Copyright (c) 2026 Xinglei Xu <xingleixu@gmail.com>
 * Licensed under the MIT License
 *
 * xlir_part_reads.c - Reading a part of a value where the part lies
 *
 * KEY CONCEPT:
 *   Lowering reads the element of an Array or the field of a struct as a value
 *   of its own. When its block then only takes that value apart, nobody needs
 *   the copy: a PART stands for the value where it lies, and the copy and its
 *   release disappear. The projection asks two things. Every operation from
 *   the read to the last look at the part must be quiet, and the value around
 *   the part must stay alive that long, so a release in between moves behind
 *   the last look. A reader of a part can be a part itself, so a path of any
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
/* A second reference to a value that never changes while the first one lives. */
static bool part_shares(const XrLirModule *m, const XrLirInstructionView *v) {
    return v->op == XR_LIR_VALUE_RETAIN && !xr_lir_internal_separates(v) && xr_lir_internal_part_inline(m, v->type);
}
/* Whether anything in F could be read where it lies. Most functions have
 * nothing of the kind, and then neither the scan nor a new module is made. */
static bool part_wanted(const XrLirModule *m, const XrLirFunctionData *f) {
    XrLirInstructionView part;
    for (uint32_t b = 0; b < f->block_count; ++b)
        for (uint32_t i = 0; i < f->blocks[b].instruction_count; ++i) {
            const XrLirInstructionView *v = &f->blocks[b].instructions[i].view;
            if (part_shares(m, v) || part_of(m, f, v, &part)) return true;
        }
    return false;
}
static uint8_t part_role(const Parts *c, uint32_t block, uint32_t i, const XrLirInstructionView *v) {
    XrLirInstructionView part;
    const bool share = part_shares(c->input, v);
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
            !xr_lir_internal_part_quiet(c->input, c->f, v);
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
