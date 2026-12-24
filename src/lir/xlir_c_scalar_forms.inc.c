/*
 * xray - Lightweight typed scripting with native concurrency
 * https://www.xray-lang.org
 * Copyright (c) 2026 Xinglei Xu <xingleixu@gmail.com>
 * Licensed under the MIT License
 *
 * xlir_c_scalar_forms.inc.c - Integer values that need no C local of their own
 *
 * KEY CONCEPT:
 *   A block parameter that every entering edge passes one value, apart from
 *   itself, always equals that value: the value's definition dominates the
 *   block, so every path from it to a use of the parameter passes the block,
 *   where the two agree. Such a parameter gets no local and its uses name
 *   the value, so a loop counter reaches an inner loop, that loop's body and
 *   its exit without being copied, and C compilers see one induction
 *   variable per loop. A comparison that only the branch right after it
 *   reads is written as that branch's test, so a loop exits on the
 *   comparison itself rather than on a stored bool. Both are limited to
 *   integers that live in plain locals, whose edges are ordinary copies.
 */
static const char *const c_predicates[] = {NULL, "==", "!=", "<", "<=", ">", ">="};

/* An integer value that lives in a plain local, outside every home. */
static bool c_plain_integer(LirC *c, uint32_t id) {
    XrLirType type = c_value_type(c, id);
    if (type < XR_LIR_I1 || type > XR_LIR_U64 || c_landing(c, id)) return false;
    if (!c->homes) return true;
    const XrLirValueHome *home = &c->homes->values[id];
    return !home->type && !home->owner_count && !home->field_owner && !home->view_workspace && !home->literal_borrow &&
        (!c->homes->bindings || c->homes->bindings[id].kind == XR_LIR_HOME_BINDING_NONE);
}
static bool c_aliased(const LirC *c, uint32_t id) {
    return c->aliases && id <= c->view.value_count && c->aliases[id];
}
static bool c_fused(const LirC *c, uint32_t id) {
    return c->fused && id <= c->view.value_count && c->fused[id];
}
static uint32_t c_alias_root(const uint32_t *aliases, uint32_t id) {
    while (aliases[id]) id = aliases[id];
    return id;
}
/* Whether an integer comparison names one value twice, whose result is then
 * known. C compilers refuse to compare a variable with itself. */
static bool c_compares_itself(const LirC *c, const XrLirInstructionView *compare) {
    const uint32_t *aliases = c->aliases;
    const uint32_t left = compare->operands[0], right = compare->operands[1];
    return (aliases && aliases[left] ? aliases[left] : left) == (aliases && aliases[right] ? aliases[right] : right);
}
static const char *c_itself(const XrLirInstructionView *compare) {
    return compare->predicate == XR_LIR_EQ || compare->predicate == XR_LIR_LE || compare->predicate == XR_LIR_GE ? "1" : "0";
}
static void c_comparison(LirC *c, const XrLirInstructionView *compare) {
    if (c_compares_itself(c, compare)) {
        c_text(c, c_itself(compare));
        return;
    }
    c_value(c, compare->operands[0]);
    c_format(c, " %s ", c_predicates[compare->predicate]);
    c_value(c, compare->operands[1]);
}
/* An edge that moves an owner runs as one runtime transaction, which
 * publishes the scalar parameters of its target itself. */
static void c_scalar_forms_owned_entries(LirC *c, uint8_t *never) {
    for (size_t e = 0; c->homes && e < c->homes->edge_count && c_request_poll(c); ++e) {
        const XrLirHomeEdge *edge = &c->homes->edges[e];
        bool owned = false;
        for (size_t a = 0; a < edge->count; ++a) {
            const XrLirHomeTransfer *transfer = &c->homes->transfers[edge->first + a];
            owned |= c->homes->values[transfer->target].owner_count != 0 || transfer->target_workspace != 0;
        }
        if (!owned) continue;
        XrLirBlockView target;
        xr_lir_block_view(c->request->module, (XrLirBlock){c->request->module, c->function.id, edge->target_block},
            &target);
        for (uint32_t p = 0; p < target.parameter_count; ++p) never[target.parameters[p]] = 1;
    }
}
typedef struct LirCScalarScan {
    uint32_t *block;    /* block parameter -> its block */
    uint32_t *only;     /* block parameter -> the one value passed so far, UINT32_MAX for several */
    uint32_t *uses;     /* value -> operand and edge argument count */
    uint8_t *never;     /* block parameter that keeps its own local */
} LirCScalarScan;
/* One pass over every edge: record what each candidate receives, and on the
 * first pass count uses and rule out parameters edges cannot simply copy. */
static void c_scalar_forms_scan(LirC *c, LirCScalarScan *scan, bool first) {
    for (uint32_t b = 0; b < c->view.block_count && c_request_poll(c); ++b) {
        XrLirBlock block;
        XrLirBlockView view;
        xr_lir_block_at(c->request->module, c->function, b, &block);
        xr_lir_block_view(c->request->module, block, &view);
        for (uint32_t i = 0; first && i < view.instruction_count; ++i) {
            XrLirInstructionView v;
            xr_lir_instruction_view(c->request->module, block, i, &v);
            for (uint32_t a = 0; a < v.operand_count; ++a)
                if (v.operands[a] <= c->view.value_count) ++scan->uses[v.operands[a]];
        }
        if (!view.instruction_count) continue;
        XrLirInstructionView term;
        xr_lir_instruction_view(c->request->module, block, view.instruction_count - 1, &term);
        for (uint32_t e = 0; e < term.edge_count; ++e) {
            XrLirBlockView target;
            xr_lir_block_view(c->request->module, (XrLirBlock){c->request->module, c->function.id, term.edges[e].target},
                &target);
            uint32_t offset = xr_lir_edge_parameter_offset(&term, e);
            XR_DCHECK(target.parameter_count == term.edges[e].argument_count + offset, "validated edge matches its target");
            for (uint32_t p = 0; first && p < offset && p < target.parameter_count; ++p) scan->never[target.parameters[p]] = 1;
            for (uint32_t a = 0; a < term.edges[e].argument_count; ++a) {
                uint32_t parameter = target.parameters[a + offset], argument = term.edges[e].arguments[a];
                if (first) {
                    if (argument <= c->view.value_count) ++scan->uses[argument];
                    if (xr_lir_home_stationary_edge(c->homes, argument, parameter)) scan->never[parameter] = 1;
                    continue;
                }
                if (scan->never[parameter] || c->aliases[parameter]) continue;
                uint32_t root = c_alias_root(c->aliases, argument);
                if (root == parameter) continue;
                if (!scan->only[parameter]) scan->only[parameter] = root;
                else if (scan->only[parameter] != root) scan->only[parameter] = UINT32_MAX;
            }
        }
    }
}
/* Alias every block parameter that receives one value until none is left,
 * then mark the comparisons that become their branch's test. */
static bool c_scalar_forms(LirC *c) {
    xr_compile_resources_free(c->aliases); c->aliases = NULL;
    xr_compile_resources_free(c->fused); c->fused = NULL;
    size_t count = (size_t)c->view.value_count + 1;
    void *aliases = NULL, *fused = NULL, *block = NULL, *only = NULL, *uses = NULL, *never = NULL;
    if (!c_resource(c, xr_compile_resources_calloc(c->request->resources, count, sizeof(uint32_t), &aliases)) ||
        !c_resource(c, xr_compile_resources_calloc(c->request->resources, count, 1, &fused)) ||
        !c_resource(c, xr_compile_resources_calloc(c->request->resources, count, sizeof(uint32_t), &block)) ||
        !c_resource(c, xr_compile_resources_calloc(c->request->resources, count, sizeof(uint32_t), &only)) ||
        !c_resource(c, xr_compile_resources_calloc(c->request->resources, count, sizeof(uint32_t), &uses)) ||
        !c_resource(c, xr_compile_resources_calloc(c->request->resources, count, 1, &never))) {
        xr_compile_resources_free(aliases); xr_compile_resources_free(fused); xr_compile_resources_free(block);
        xr_compile_resources_free(only); xr_compile_resources_free(uses); xr_compile_resources_free(never);
        return false;
    }
    c->aliases = aliases;
    c->fused = fused;
    LirCScalarScan scan = {block, only, uses, never};
    /* Only block parameters held in plain integer locals may go. */
    memset(scan.never, 1, count);
    for (uint32_t b = 0; b < c->view.block_count && c_request_poll(c); ++b) {
        XrLirBlock at;
        XrLirBlockView view;
        xr_lir_block_at(c->request->module, c->function, b, &at);
        xr_lir_block_view(c->request->module, at, &view);
        for (uint32_t p = 0; p < view.parameter_count; ++p) {
            scan.block[view.parameters[p]] = at.id;
            scan.never[view.parameters[p]] = at.id == c->view.entry || !c_plain_integer(c, view.parameters[p]);
        }
    }
    /* A formal receives its value from the call, which no edge shows. */
    for (uint32_t p = 0; p < c->view.parameter_count; ++p) scan.never[c->view.parameters[p]] = 1;
    c_scalar_forms_owned_entries(c, scan.never);
    c_scalar_forms_scan(c, &scan, true);
    for (bool changed = true; changed && c->status == XR_LIR_C_OK;) {
        changed = false;
        memset(scan.only, 0, count * sizeof(uint32_t));
        c_scalar_forms_scan(c, &scan, false);
        for (uint32_t id = 1; id < count; ++id) {
            uint32_t root = scan.only[id];
            if (scan.never[id] || c->aliases[id] || !root || root == UINT32_MAX) continue;
            /* A parameter of the same block cannot reach it on an entering
             * edge, so such a block is unreachable; keep it as it is. */
            if (scan.block[root] == scan.block[id] || !c_plain_integer(c, root) ||
                c_value_type(c, root) != c_value_type(c, id)) continue;
            c->aliases[id] = root;
            changed = true;
        }
    }
    for (uint32_t id = 1; id < count; ++id)
        if (c->aliases[id]) c->aliases[id] = c_alias_root(c->aliases, c->aliases[id]);
    for (uint32_t b = 0; b < c->view.block_count && c_request_poll(c); ++b) {
        XrLirBlock at;
        XrLirBlockView view;
        xr_lir_block_at(c->request->module, c->function, b, &at);
        xr_lir_block_view(c->request->module, at, &view);
        if (view.instruction_count < 2) continue;
        XrLirInstructionView compare, branch;
        xr_lir_instruction_view(c->request->module, at, view.instruction_count - 2, &compare);
        xr_lir_instruction_view(c->request->module, at, view.instruction_count - 1, &branch);
        if (branch.op != XR_LIR_CONDBR || compare.op != XR_LIR_ICMP || branch.operands[0] != compare.result ||
            scan.uses[compare.result] != 1 || c_compares_itself(c, &compare) || !c_plain_integer(c, compare.result) ||
            !c_plain_integer(c, compare.operands[0]) || !c_plain_integer(c, compare.operands[1])) continue;
        XR_DCHECK(compare.predicate >= XR_LIR_EQ &&
            (size_t)compare.predicate < sizeof(c_predicates) / sizeof(c_predicates[0]) && c_predicates[compare.predicate],
            "an integer comparison has a C operator");
        c->fused[compare.result] = 1;
    }
    xr_compile_resources_free(block); xr_compile_resources_free(only);
    xr_compile_resources_free(uses); xr_compile_resources_free(never);
    return c->status == XR_LIR_C_OK;
}
/* The test of a branch on a bool: the comparison itself when the branch is
 * its only reader. */
static void c_condition(LirC *c, uint32_t id, bool negate) {
    if (negate) c_text(c, "!");
    if (!c_fused(c, id)) {
        c_value(c, id);
        return;
    }
    const XrLirInstructionView *compare =
        xr_lir_internal_value_definition(&c->request->module->functions[c->function.id - 1], id);
    XR_CHECK(compare && compare->op == XR_LIR_ICMP, "a branch test names its comparison");
    if (negate) c_text(c, "(");
    c_comparison(c, compare);
    if (negate) c_text(c, ")");
}
/* An integer constant written as itself, reconstructed here so the host
 * optimizer sees no shared scratch dependency. */
static void c_integer_literal(LirC *c, XrLirType type, uint64_t bits) {
    if (type == XR_LIR_I1) {
        c_format(c, "%u", (unsigned) bits);
        return;
    }
    uint64_t mask = c_mask(type);
    bits &= mask;
    if (type <= XR_LIR_I64 && bits > (mask >> 1))
        c_format(c, "(%s)(-INT64_C(1) - INT64_C(%" PRIu64 "))", c_type(c, type), (~bits) & mask);
    else
        c_format(c, "(%s)UINT64_C(%" PRIu64 ")", c_type(c, type), bits);
}
/* Write the value as a literal when a constant defines it. */
static bool c_integer_constant(LirC *c, uint32_t id) {
    if (c_aliased(c, id)) id = c->aliases[id];
    const XrLirInstructionView *definition =
        xr_lir_internal_value_definition(&c->request->module->functions[c->function.id - 1], id);
    if (!definition || definition->op != XR_LIR_CONST || definition->type < XR_LIR_I1 ||
        definition->type > XR_LIR_U64) return false;
    c_integer_literal(c, definition->type, definition->bits);
    return true;
}
