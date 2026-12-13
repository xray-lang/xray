/*
 * xray - Lightweight typed scripting with native concurrency
 * https://www.xray-lang.org
 * Copyright (c) 2026 Xinglei Xu <xingleixu@gmail.com>
 * Licensed under the MIT License
 *
 * xlir_c_recursive_range.inc.c - Fresh recursion under a closed scalar range
 */

enum { C_RECURSIVE_RANGE_BLOCKS = 16, C_RANGE_BASE = 1, C_RANGE_RECURSIVE = 2 };

typedef struct LirCRecursiveRange {
    uint32_t base_guard, countdown, trigger, blocks;
    uint64_t upper, max_step;
} LirCRecursiveRange;

static uint32_t c_range_parameter(const XrLirFunctionData *f, uint32_t id) {
    for (uint32_t p = 0; p < f->parameter_count; ++p)
        if (f->parameters[p] == id) return p;
    return UINT32_MAX;
}

static const XrLirInstructionView *c_range_test(const XrLirFunctionData *f, uint32_t block,
    XrLirPredicate predicate) {
    const XrLirBlockData *body = &f->blocks[block - 1];
    if (!body->instruction_count) return NULL;
    const XrLirInstructionView *end = &body->instructions[body->instruction_count - 1].view;
    if (end->op != XR_LIR_CONDBR) return NULL;
    const XrLirInstructionView *test = xr_lir_internal_value_definition(f, end->operands[0]);
    return test && test->op == XR_LIR_ICMP && test->predicate == predicate ? test : NULL;
}

static bool c_range_recursive_call(const XrLirFunctionData *f, uint32_t id,
    const XrLirInstructionView *v, LirCRecursiveRange *range) {
    if (v->callee != id || v->operand_count != f->parameter_count) return false;
    for (uint32_t p = 0; p < f->parameter_count; ++p)
        if (p != range->countdown && v->operands[p] != f->parameters[p]) return false;
    const XrLirInstructionView *sub = xr_lir_internal_value_definition(f, v->operands[range->countdown]);
    if (!sub || sub->op != XR_LIR_SUB || sub->type != XR_LIR_I64 ||
        sub->operands[0] != f->parameters[range->countdown]) return false;
    const XrLirInstructionView *step = xr_lir_internal_value_definition(f, sub->operands[1]);
    if (!step || step->op != XR_LIR_CONST || step->type != XR_LIR_I64 ||
        !step->bits || step->bits > range->upper) return false;
    if (step->bits > range->max_step) range->max_step = step->bits;
    return true;
}

/* From an initial countdown at or above upper, positive steps no greater
 * than upper can reach a base case only in [upper - max_step, upper).
 * The equal-trigger branch is unreachable when the unchanged trigger lies
 * outside that interval. Check the remaining graph for every effect, not
 * just suspension, before emitting it as ordinary C recursion. */
static bool c_recursive_range(const XrLirFunctionData *f, uint32_t id, LirCRecursiveRange *range) {
    if (f->block_count > C_RECURSIVE_RANGE_BLOCKS || !c_small_callable_body(f)) return false;
    const XrLirInstructionView *entry = c_range_test(f, f->entry, XR_LIR_LT);
    if (!entry) return false;
    range->countdown = c_range_parameter(f, entry->operands[0]);
    const XrLirInstructionView *upper = xr_lir_internal_value_definition(f, entry->operands[1]);
    if (range->countdown == UINT32_MAX || !upper || upper->op != XR_LIR_CONST ||
        upper->type != XR_LIR_I64 || !upper->bits || upper->bits > INT64_MAX) return false;
    range->upper = upper->bits;

    const XrLirBlockData *start = &f->blocks[f->entry - 1];
    range->base_guard = c_compact_leaf_edge(&start->instructions[start->instruction_count - 1].view, f->entry, 0);
    if (!range->base_guard) return false;
    const XrLirInstructionView *equal = c_range_test(f, range->base_guard, XR_LIR_EQ);
    if (!equal) return false;
    uint32_t countdown = f->parameters[range->countdown];
    uint32_t other = equal->operands[0] == countdown ? equal->operands[1] :
        equal->operands[1] == countdown ? equal->operands[0] : 0;
    range->trigger = c_range_parameter(f, other);
    if (range->trigger == UINT32_MAX || range->trigger == range->countdown) return false;

    uint8_t paths[C_RECURSIVE_RANGE_BLOCKS] = {0};
    paths[f->entry - 1] = C_RANGE_BASE | C_RANGE_RECURSIVE;
    for (uint32_t block = f->entry; block <= f->block_count; ++block) {
        uint8_t path = paths[block - 1];
        if (!path) continue;
        range->blocks |= UINT32_C(1) << (block - 1);
        const XrLirBlockData *body = &f->blocks[block - 1];
        if (body->parameter_count || body->cleanup || !body->instruction_count) return false;
        if (block == range->base_guard && path != C_RANGE_BASE) return false;
        for (uint32_t i = 0; i + 1 < body->instruction_count; ++i) {
            const XrLirInstructionView *v = &body->instructions[i].view;
            if (c_compact_scalar(v)) continue;
            /* The recursive call immediately before this check was proved
             * to stay in the closed range. No other failure point qualifies. */
            if (v->op == XR_LIR_FAIL_STATUS && i && i + 2 == body->instruction_count &&
                body->instructions[i - 1].view.op == XR_LIR_CALL &&
                body->instructions[i + 1].view.op == XR_LIR_FAIL_BR) continue;
            if (path != C_RANGE_RECURSIVE || v->op != XR_LIR_CALL ||
                !c_range_recursive_call(f, id, v, range)) return false;
        }
        const XrLirInstructionView *end = &body->instructions[body->instruction_count - 1].view;
        if (end->op == XR_LIR_RET) continue;
        bool checked = end->op == XR_LIR_FAIL_BR;
        if (checked) {
            if (body->instruction_count < 3 ||
                body->instructions[body->instruction_count - 2].view.op != XR_LIR_FAIL_STATUS) return false;
        } else if (end->op != XR_LIR_BR && end->op != XR_LIR_CONDBR) return false;
        uint32_t edges = checked ? 1 : end->edge_count;
        for (uint32_t e = block == range->base_guard ? 1 : 0; e < edges; ++e) {
            uint32_t target = c_compact_leaf_edge(end, block, e);
            if (!target) return false;
            uint8_t incoming = block == f->entry ? (e ? C_RANGE_RECURSIVE : C_RANGE_BASE) : path;
            paths[target - 1] = (uint8_t)(paths[target - 1] | incoming);
        }
    }
    return range->max_step != 0;
}

static void c_range_call(LirC *c, uint32_t id, const XrLirInstructionView *v) {
    c_format(c, "    int64_t v%" PRIu32 " = xrl_recursive_range%" PRIu32 "(", v->result, id);
    for (uint32_t p = 0; p < v->operand_count; ++p) {
        if (p) c_text(c, ", ");
        c_compact_leaf_value(c, v->operands[p]);
    }
    c_format(c, "); (void)v%" PRIu32 ";\n", v->result);
}

static void c_range_body(LirC *c, const XrLirFunctionData *f, uint32_t id, LirCRecursiveRange range) {
    c_format(c, "    goto bb%" PRIu32 ";\n", f->entry);
    for (uint32_t block = f->entry; block <= f->block_count && c_request_poll(c); ++block) {
        if (!(range.blocks & (UINT32_C(1) << (block - 1)))) continue;
        const XrLirBlockData *body = &f->blocks[block - 1];
        c_format(c, "bb%" PRIu32 ": ;\n", block);
        for (uint32_t i = 0; i + 1 < body->instruction_count; ++i) {
            const XrLirInstructionView *v = &body->instructions[i].view;
            if (v->op == XR_LIR_CALL) c_range_call(c, id, v);
            else if (v->op != XR_LIR_FAIL_STATUS) c_compact_leaf_scalar(c, v, 4);
        }
        const XrLirInstructionView *end = &body->instructions[body->instruction_count - 1].view;
        if (end->op == XR_LIR_RET) {
            c_text(c, "    return ");
            c_compact_leaf_value(c, end->operands[0]);
            c_text(c, ";\n");
        } else if (block == range.base_guard || end->op == XR_LIR_BR || end->op == XR_LIR_FAIL_BR)
            c_format(c, "    goto bb%" PRIu32 ";\n", end->edges[block == range.base_guard].target);
        else {
            c_text(c, "    if (");
            c_compact_leaf_value(c, end->operands[0]);
            c_format(c, ") goto bb%" PRIu32 ";\n    goto bb%" PRIu32 ";\n",
                end->edges[0].target, end->edges[1].target);
        }
    }
    c_text(c, "}\n");
}
