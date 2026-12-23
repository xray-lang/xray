/*
 * xray - Lightweight typed scripting with native concurrency
 * https://www.xray-lang.org
 * Copyright (c) 2026 Xinglei Xu <xingleixu@gmail.com>
 * Licensed under the MIT License
 *
 * xlir_lower_string_length.inc.c - Checked String byte views and cached byte lengths
 */
static bool lower_byte_length_zero(const XrXirInstruction *op) {
    return op->op == XR_XIR_CONST_INT && op->type == XR_XIR_I64 && !op->immediate;
}

/* The root, its two bounds, the view and what follows, which only owners that
 * end stand between. */
typedef struct LowerByteView { uint32_t at[5]; } LowerByteView;

static bool lower_byte_view_shape(const Lower *c, const XrXirFunction *f, uint32_t at, uint32_t end, LowerByteView *shape) {
    const XrXirInstruction *root = &f->instructions[at];
    if (!xr_xir_op_makes_cell(root->op) && root->op != XR_XIR_CELL_READ) return false;
    for (uint32_t n = 0; n < 5; at = xr_xir_next_operation(f, at + 1), ++n) {
        if (at >= end) return false;
        shape->at[n] = at;
    }
    const XrXirInstruction *view = &f->instructions[shape->at[3]];
    uint32_t value = f->parameter_count + shape->at[0];
    if (view->op != XR_XIR_VIEW_NEW || view->immediate != 1 || view->args[1] != 3 ||
        !lower_byte_length_zero(&f->instructions[shape->at[1]]) ||
        !lower_byte_length_zero(&f->instructions[shape->at[2]])) return false;
    const XrXirTypeNode *slice = xr_xir_type_node(c->source->types, view->type);
    if (!slice || slice->kind != XR_XIR_TYPE_SLICE || slice->element != XR_XIR_U8) return false;
    const uint32_t *operands = f->operands + view->args[0];
    if (operands[1] != f->parameter_count + shape->at[1] || operands[2] != f->parameter_count + shape->at[2]) return false;
    if (xr_xir_op_makes_cell(root->op))
        return operands[0] == value && lower_module_cell(c, c->function, value) == UINT32_MAX &&
            xr_xir_cell_element(c->source->types, root->type) == XR_XIR_STRING;
    return root->op == XR_XIR_CELL_READ && root->type == XR_XIR_STRING && operands[0] == root->args[0];
}

/* The values an XIR instruction reads: args[first], args[first + step], ...
 * below count. A PHI reads every second entry of its incoming pairs. */
typedef struct LowerXirReads {
    const uint32_t *args;
    uint32_t count, first, step;
} LowerXirReads;

static LowerXirReads lower_xir_reads(const Lower *c, const XrXirFunction *f, const XrXirInstruction *op) {
    static const uint8_t arity[] = {0,
#define XR_XIR_OP(name, stages, rule, operands, edges, terminal) operands,
#include "../xir/xxir_ops.def"
#undef XR_XIR_OP
    };
    bool group = xr_xir_op_uses_operand_table(op->op);
    LowerXirReads reads = {.args = group ? f->operands + op->args[0] : op->args,
        .count = group ? op->args[1] : arity[op->op], .first = op->op == XR_XIR_PHI ? 1u : 0u};
    reads.step = reads.first + 1;
    if (op->op == XR_XIR_RETURN) reads.count = f->result != XR_XIR_UNIT;
    if (xr_xir_op_makes_cell(op->op) || op->op == XR_XIR_CELL_READ || op->op == XR_XIR_CELL_WRITE ||
        op->op == XR_XIR_CELL_LOCAL_WRITE) {
        XrXirType type = xr_xir_op_makes_cell(op->op) ? op->type : xr_xir_operand_type(f, reads.args[0]);
        reads.count = xr_xir_cell_payload_operands(c->source->types, type, op->op);
    } else if (op->op == XR_XIR_NULLABLE_SOME && xr_xir_nullable_is_unit(c->source->types, op->type)) {
        reads.count = 0;
    } else if (op->op == XR_XIR_SLOT_INIT || op->op == XR_XIR_SLOT_STORE) {
        const XrXirDeclarations *d = c->source->declarations;
        reads.count = xr_xir_slot_payload_operands(d->slots, d->slot_count, op);
    }
    return reads;
}

static void lower_byte_length_uses(const Lower *c, const XrXirFunction *f, LowerByteLength *plan) {
    for (uint32_t i = 0; i < f->instruction_count; ++i) {
        const XrXirInstruction *op = &f->instructions[i];
        /* Cleanup entries retire owners. They never consume a readable view. */
        if (op->op == XR_XIR_VIEW_CLEANUP || op->op == XR_XIR_RELEASE) continue;
        LowerXirReads reads = lower_xir_reads(c, f, op);
        for (uint32_t p = reads.first; p < reads.count; p += reads.step) {
            uint32_t value = reads.args[p];
            if (value >= f->parameter_count && value - f->parameter_count < f->instruction_count) {
                LowerByteLength *used = &plan[value - f->parameter_count];
                if (used->uses < 2) ++used->uses;
            }
        }
    }
}

/* The direct form reads RECEIVER at ANCHOR. A release that stood between the
 * root and the view waits for it. */
static void lower_byte_length_receiver(const XrXirFunction *f, LowerByteLength *plan, const LowerByteView *shape,
    uint32_t anchor, uint32_t receiver) {
    for (uint32_t i = shape->at[0]; i < anchor; ++i)
        if (f->instructions[i].op == XR_XIR_RELEASE && f->instructions[i].args[0] == receiver) {
            plan[i].omit = true;
            plan[anchor].release = i + 1;
        }
}

static bool lower_byte_lengths(Lower *c, const XrXirFunction *f) {
    LowerByteLength *plan = NULL;
    for (uint32_t b = 0; b < f->block_count; ++b) {
        const XrXirBlock *block = &f->blocks[b];
        for (uint32_t at = block->first; at < block->first + block->count; ++at) {
            LowerByteView shape;
            if (!lower_byte_view_shape(c, f, at, block->first + block->count, &shape)) continue;
            const XrXirInstruction *root = &f->instructions[at], *next = &f->instructions[shape.at[4]];
            uint32_t view = shape.at[3];
            bool temporary = xr_xir_op_makes_cell(root->op);
            bool length = next->op == XR_XIR_VIEW_LEN && next->args[0] == f->parameter_count + view;
            if (!length && (!temporary || !b)) continue;
            if (!plan) {
                if (!c->byte_lengths) c->byte_lengths = lower_alloc(c, c->source->function_count,
                    sizeof(*c->byte_lengths));
                if (!c->byte_lengths) return false;
                plan = lower_alloc(c, f->instruction_count, sizeof(*plan));
                if (!plan) return false;
                c->byte_lengths[c->function] = plan;
                lower_byte_length_uses(c, f, plan);
            }
            if (temporary && plan[at].uses != 1) continue;
            bool first = plan[shape.at[1]].uses == 1, second = plan[shape.at[2]].uses == 1;
            if (!length || plan[view].uses != 1) {
                if (temporary && b) {
                    /* This Cell is only the checked view's synthetic root.
                     * The immutable String can supply the same keeper inside
                     * the block without creating a frame-owned Cell. */
                    plan[at].omit = true;
                    plan[shape.at[1]].omit = first;
                    plan[shape.at[2]].omit = second;
                    plan[view].receiver = root->args[0] + 1; /* Zero means no direct receiver. */
                    plan[view].ends = root->op == XR_XIR_CELL_NEW_TAKE;
                    lower_byte_length_receiver(f, plan, &shape, view, root->args[0]);
                }
                continue;
            }
            /* The temporary's input is alive at the original CELL_NEW use.
             * An existing binding keeps the real CELL_READ snapshot instead. */
            uint32_t anchor = temporary ? at : view;
            plan[anchor].consumer = shape.at[4] + 1;
            plan[anchor].receiver = temporary ? root->args[0] : f->parameter_count + at;
            plan[anchor].ends = root->op == XR_XIR_CELL_NEW_TAKE;
            plan[shape.at[1]].omit = first;
            plan[shape.at[2]].omit = second;
            plan[view].omit = temporary;
            plan[shape.at[4]].omit = true;
            lower_byte_length_receiver(f, plan, &shape, anchor, plan[anchor].receiver);
        }
    }
    return true;
}

static const LowerByteLength *lower_byte_length_plan(const Lower *c) {
    return c->byte_lengths ? c->byte_lengths[c->function] : NULL;
}

/* Whether VALUE is the Cell under a view that reads the String itself. */
static bool lower_byte_length_elided_root(const LowerByteLength *plan, const XrXirFunction *f, uint32_t value) {
    if (!plan || value < f->parameter_count) return false;
    uint32_t at = value - f->parameter_count;
    return at < f->instruction_count && xr_xir_op_makes_cell(f->instructions[at].op) &&
        (plan[at].omit || plan[at].consumer);
}

static bool lower_byte_length_elided_view(const LowerByteLength *plan, const XrXirFunction *f, uint32_t value) {
    if (!plan || value < f->parameter_count) return false;
    uint32_t at = value - f->parameter_count;
    return at < f->instruction_count && f->instructions[at].op == XR_XIR_VIEW_NEW &&
        (plan[at].omit || plan[at].consumer);
}
