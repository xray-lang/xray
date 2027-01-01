/*
 * xray - Lightweight typed scripting with native concurrency
 * https://www.xray-lang.org
 * Copyright (c) 2026 Xinglei Xu <xingleixu@gmail.com>
 * Licensed under the MIT License
 *
 * xxir_escape_placement.inc.c - Closure lifetimes that publications require
 */
static int closure_placement_compare(const void *left, const void *right) {
    return xir_closure_placement_compare(left, right);
}

static XrXirLifetime closure_lifetime_join(XrXirLifetime a, XrXirLifetime b) {
    if (a == XR_XIR_LIFETIME_LONG || b == XR_XIR_LIFETIME_LONG) return XR_XIR_LIFETIME_LONG;
    return a == XR_XIR_LIFETIME_UNRESOLVED || b == XR_XIR_LIFETIME_UNRESOLVED ? XR_XIR_LIFETIME_UNRESOLVED : XR_XIR_LIFETIME_ACTIVATION;
}

/* How long the value of CHECK is kept. */
static XrXirLifetime closure_check_lifetime(XirRestrictionSolver *solver, XirRestrictionCheck check) {
    XirEscape *owner = &solver->builder->graph;
    if (check.exposure == UINT32_MAX) return XR_XIR_LIFETIME_LONG;
    uint32_t index = restriction_node(solver, owner->uses[check.use].function, check.exposure, true);
    if (owner->status != XR_XIR_OK) return XR_XIR_LIFETIME_UNRESOLVED;
    XirRestrictionNode exposure = solver->nodes[index];
    return exposure.constant ? XR_XIR_LIFETIME_LONG :
        exposure.incomplete || exposure.count ? XR_XIR_LIFETIME_UNRESOLVED : XR_XIR_LIFETIME_ACTIVATION;
}

/* Marks in KEPT what VALUE of FUNCTION got from outside: a captured function,
 * or what a captured variable held. */
static bool closure_keep(XirRestrictionSolver *solver, uint8_t *kept, uint32_t function, uint32_t value) {
    uint32_t index = restriction_node(solver, function, value, false);
    if (solver->builder->graph.status != XR_XIR_OK) return false;
    XirRestrictionNode node = solver->nodes[index];
    bool changed = false;
    for (uint32_t p = 0; p < node.count; ++p) {
        uint8_t *input = &kept[solver->offsets[function] + node.inputs[p]];
        changed |= !*input;
        *input = 1;
    }
    return changed;
}

static bool closure_publication_lifetimes(XirRestrictionSolver *solver, XrXirLifetime *points, uint8_t *kept, bool *any) {
    XirEscape *owner = &solver->builder->graph;
    for (uint32_t n = 0; n < solver->check_count && escape_poll(owner); ++n) {
        XirRestrictionCheck check = solver->checks[n];
        XirEscapeUse use = owner->uses[check.use];
        if (use.kind != XIR_ESCAPE_FUNCTION_VALUE) continue;
        if (check.observation == UINT32_MAX) { owner->status = XR_XIR_BAD_STRUCTURE; return false; }
        XrXirLifetime lifetime = closure_check_lifetime(solver, check);
        if (owner->status != XR_XIR_OK) return false;
        points[check.observation] = closure_lifetime_join(points[check.observation], lifetime);
        if (lifetime != XR_XIR_LIFETIME_ACTIVATION)
            *any |= closure_keep(solver, kept, use.function, solver->point_values[check.observation]);
    }
    return owner->status == XR_XIR_OK;
}

/* A closure can give away a function that it captured. The closure behind that
 * one then lasts longer than the call that made it, although nothing in the
 * function that made it says so. Marks these closures, and what they captured
 * themselves. */
static bool closure_kept_captures(XirRestrictionSolver *solver, uint8_t *kept) {
    XirEscape *owner = &solver->builder->graph;
    const XirStorageFlowView *view = &solver->view;
    for (bool changed = true; changed;) {
        changed = false;
        for (uint32_t b = 0; b < view->binding_count && escape_poll(owner); ++b) {
            XirStorageBinding binding = view->bindings[b];
            XirEscapeFunction formal = owner->functions[binding.formal_function];
            if (!kept[solver->offsets[binding.formal_function] + binding.formal_value] ||
                (binding.formal_value >= formal.captures && binding.formal_value < formal.physical_values)) continue;
            changed |= closure_keep(solver, kept, binding.actual_function, binding.actual_value);
            const XrXirFunction *body = &owner->module->functions[binding.actual_function];
            uint32_t value = binding.actual_value;
            if (value >= owner->functions[binding.actual_function].physical_values) continue;
            while (value >= body->parameter_count && escape_same_value(owner, &body->instructions[value - body->parameter_count]))
                value = body->instructions[value - body->parameter_count].args[0];
            kept[solver->offsets[binding.actual_function] + value] = 1;
        }
    }
    return owner->status == XR_XIR_OK;
}

static bool closure_placements_publish(XirRestrictionSolver *solver, XrXirEscapeFacts *facts) {
    XirEscape *owner = &solver->builder->graph;
    if (!owner->constructor_count && !solver->placement_count) return true;
    uint64_t count = (uint64_t)owner->constructor_count + solver->placement_count;
    if (count > UINT32_MAX || count * sizeof(XirClosurePlacement) > SIZE_MAX) {
        owner->status = XR_XIR_OVERFLOW;
        return false;
    }
    XirClosurePlacement *rows = xir_compile_calloc(owner->memory, (size_t)count, sizeof(*rows), &owner->status);
    XrXirLifetime *points = xir_compile_calloc(owner->memory, solver->builder->observation_count,
        sizeof(*points), &owner->status);
    uint8_t *kept = xir_compile_calloc(owner->memory, solver->offsets[solver->view.function_count],
        sizeof(*kept), &owner->status);
    bool any = false;
    facts->view.placements = rows;
    if (owner->status != XR_XIR_OK || !closure_publication_lifetimes(solver, points, kept, &any) ||
        (any && !closure_kept_captures(solver, kept))) {
        xr_compile_resources_free(points); xr_compile_resources_free(kept);
        return false;
    }
    uint32_t cursor = 0;
    for (uint32_t n = 0; n < owner->constructor_count; ++n) {
        XirEscapeConstructor constructor = owner->constructors[n];
        rows[cursor++] = (XirClosurePlacement){constructor.function, constructor.value,
            XIR_EXECUTION_CURRENT_ENVIRONMENT, 1u, 0,
            kept[solver->offsets[constructor.function] + constructor.value] ? XR_XIR_LIFETIME_LONG : XR_XIR_LIFETIME_ACTIVATION,
            UINT32_MAX, constructor.function, UINT32_MAX};
    }
    for (uint32_t n = 0; n < solver->placement_count; ++n) {
        XirClosureOccurrence occurrence = solver->placements[n];
        XirClosurePlacement row = occurrence.placement;
        row.lifetime = closure_lifetime_join(row.lifetime, points[occurrence.observation]);
        rows[cursor++] = row;
    }
    xr_compile_resources_free(points); xr_compile_resources_free(kept);
    qsort(rows, cursor, sizeof(*rows), closure_placement_compare);
    uint32_t used = 0;
    for (uint32_t n = 0; n < cursor && escape_poll(owner); ++n) {
        XirClosurePlacement row = rows[n];
        if (used && !closure_placement_compare(&rows[used - 1], &row)) {
            XirClosurePlacement *previous = &rows[used - 1];
            previous->ages |= row.ages;
            previous->remainder |= row.remainder;
            previous->lifetime = closure_lifetime_join(previous->lifetime, row.lifetime);
        } else rows[used++] = row;
    }
    facts->view.placement_count = used;
    return owner->status == XR_XIR_OK;
}
