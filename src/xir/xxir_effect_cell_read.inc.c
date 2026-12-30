/*
 * xray - Lightweight typed scripting with native concurrency
 * https://www.xray-lang.org
 * Copyright (c) 2026 Xinglei Xu <xingleixu@gmail.com>
 * Licensed under the MIT License
 *
 * xxir_effect_cell_read.inc.c - The functions a read of a Cell can yield
 *
 * KEY CONCEPT:
 *   The equations join every function that a Cell ever holds. A cleanup reads
 *   the variables it shares with its function at one exit, and calls only what
 *   they hold there. A read whose reaching functions are all known therefore
 *   suspends as these do, and as what a closure that captured the variable
 *   leaves there. Any other read keeps the join.
 */
typedef struct EffectCellRead {
    EffectCheckBuild *build;
    uint32_t node, first; /* FIRST is the oldest alias this walk has added. */
    bool complete;
} EffectCellRead;

static XrXirStatus effect_cell_read_origin(void *opaque, const XirExecutionSite *site) {
    EffectCellRead *read = opaque;
    EffectCheckedRoots *roots = read->build->roots;
    if (site->kind != XIR_EXECUTION_CALL || site->protocol != 1 || site->index >= roots->calls)
        return XR_XIR_BAD_STRUCTURE;
    EffectCheckCall reference = roots->call[site->index];
    if (roots->node[reference.output].function != roots->node[read->node].function ||
        (reference.count && site->capture_environment != XIR_EXECUTION_CURRENT_ENVIRONMENT)) {
        read->complete = false;
        return XR_XIR_OK;
    }
    for (uint32_t a = roots->node[read->node].aliases; a != UINT32_MAX && a >= read->first; a = roots->alias[a].next)
        if (roots->alias[a].source == reference.output) return XR_XIR_OK;
    if (!effect_check_suspend_alias(read->build, read->node, reference.output, UINT32_MAX)) return read->build->status;
    EffectCheckAlias *alias = &roots->alias[roots->node[read->node].aliases];
    /* It says how the read suspends and names no new origin: a function that
     * is weakened later on its way into the Cell is then reached through that. */
    alias->suspension = alias->callable_origin = false;
    return XR_XIR_OK;
}

/* The writes to VARIABLE that reach the read are known. A closure that captured
 * the variable may be stored, and then a call that does not name it can run it
 * after those writes. The read stands for what such a closure leaves there too. */
static XrXirStatus effect_cell_read_variable(void *opaque, uint32_t variable) {
    EffectCellRead *read = opaque;
    const EffectCheckedRoots *roots = read->build->roots;
    if (roots->node[variable].function != roots->node[read->node].function) {
        read->complete = false;
        return XR_XIR_OK;
    }
    for (uint32_t w = roots->node[variable].captured_writes; w != UINT32_MAX; w = roots->captured_write[w].next)
        if (!effect_check_add_captured_write(read->build, read->node, roots->captured_write[w]))
            return read->build->status;
    return XR_XIR_OK;
}

/* Joins are taken again from what the bodies themselves do and from what
 * their parameters stand for. */
static void effect_suspend_reset(EffectCheckedRoots *roots) {
    for (uint32_t f = 0; f < roots->functions; ++f) {
        EffectCheckFunction row = roots->function[f];
        for (uint32_t id = row.first; id <= row.last; ++id) {
            EffectCheckNode *node = &roots->node[id];
            uint64_t *suspension = effect_check_suspend_bits(roots,id);
            memset(suspension, 0, (size_t)effect_suspend_words(row.parameters) * sizeof(*suspension));
            suspension[0] = node->suspend_seed;
            uint32_t bit = node->suspend_parameter_seed;
            if (bit) suspension[bit/64] |= UINT64_C(1) << (bit%64);
            for (uint32_t b = 0; b < 2; ++b) {
                bool seed = !!(node->suspend_seed & (1u << b));
                node->suspend_reason[b] = seed ? id : UINT32_MAX;
                node->suspend_call[b] = node->suspend_parameter[b] = UINT32_MAX;
                node->suspend_instruction[b] = node->suspend_order[b] = seed ? node->suspend_seed_instruction[b] : UINT32_MAX;
                node->suspend_distance[b] = seed ? 0 : UINT32_MAX;
            }
        }
        for (uint32_t p = 0; p < row.parameters; ++p) {
            uint32_t bit = roots->node[row.first+p].suspend_parameter_seed;
            if (bit) effect_check_suspend_bits(roots,row.root)[bit/64] |= UINT64_C(1) << (bit%64);
        }
    }
}

static XrXirStatus effect_cell_reads_project(EffectCheckBuild *build) {
    EffectCheckedRoots *roots = build->roots;
    if (!roots->storage) return XR_XIR_OK;
    bool projected = false;
    for (uint32_t f = 0; f < roots->functions; ++f) {
        EffectCheckFunction row = roots->function[f];
        const XrXirFunction *body = &build->module->functions[row.declaration];
        for (uint32_t i = 0; i < body->instruction_count; ++i) {
            if (!effect_check_poll(build)) return build->status;
            XrXirOp op = body->instructions[i].op;
            uint32_t value = row.parameters + i, remainder = 0;
            if ((op != XR_XIR_PLACE_TAKE && !xr_xir_op_reads_binding(body, &body->instructions[i])) ||
                !xr_xir_type_is_callable(effect_check_types_read(build), roots->node[row.first + value].type)) continue;
            EffectCellRead read = {build, row.first + value, roots->aliases, true};
            bool complete = false;
            XrXirStatus status = execution_visit_origins(roots, f, value, XIR_EXECUTION_CURRENT_ENVIRONMENT,
                effect_cell_read_origin, &read, &complete, &remainder,
                (ExecutionOriginRequest){.kind = EXECUTION_ORIGINS_EFFECTS, .variable = effect_cell_read_variable});
            if (status != XR_XIR_OK) return status;
            if (!complete || !read.complete) continue;
            for (uint32_t a = roots->node[read.node].aliases; a != UINT32_MAX; a = roots->alias[a].next)
                roots->alias[a].suspension = a >= read.first;
            projected = true;
        }
    }
    if (projected) effect_suspend_reset(roots);
    return XR_XIR_OK;
}
