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

static uint32_t closure_use_observation(XirRestrictionSolver *solver, XirEscapeUse use) {
    const XrXirEscapeBuilder *builder = solver->builder;
    XirEscapeObservation key = {use.function, use.instruction, use.value, use.point};
    uint32_t first = 0, end = builder->observation_count;
    while (first < end) {
        uint32_t middle = first + (end - first) / 2;
        int order = restriction_observation_compare(&builder->observations[middle], &key);
        if (order < 0) first = middle + 1;
        else end = middle;
    }
    return first < builder->observation_count &&
        !restriction_observation_compare(&builder->observations[first], &key) ? first : UINT32_MAX;
}

static bool closure_publication_lifetimes(XirRestrictionSolver *solver, XrXirLifetime *points) {
    XirEscape *owner = &solver->builder->graph;
    for (uint32_t n = 0; n < solver->check_count && escape_poll(owner); ++n) {
        XirRestrictionCheck check = solver->checks[n];
        XirEscapeUse use = owner->uses[check.use];
        if (use.kind != XIR_ESCAPE_FUNCTION_VALUE) continue;
        uint32_t observation = closure_use_observation(solver, use);
        if (observation == UINT32_MAX) { owner->status = XR_XIR_BAD_STRUCTURE; return false; }
        XrXirLifetime lifetime = XR_XIR_LIFETIME_LONG;
        if (check.exposure != UINT32_MAX) {
            uint32_t index = restriction_node(solver, use.function, check.exposure, true);
            if (owner->status != XR_XIR_OK) return false;
            XirRestrictionNode exposure = solver->nodes[index];
            lifetime = exposure.constant ? XR_XIR_LIFETIME_LONG :
                exposure.incomplete || exposure.count ? XR_XIR_LIFETIME_UNRESOLVED : XR_XIR_LIFETIME_ACTIVATION;
        }
        points[observation] = closure_lifetime_join(points[observation], lifetime);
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
    facts->view.placements = rows;
    if (owner->status != XR_XIR_OK) { xr_compile_resources_free(points); return false; }
    if (!closure_publication_lifetimes(solver, points)) { xr_compile_resources_free(points); return false; }
    uint32_t cursor = 0;
    for (uint32_t n = 0; n < owner->constructor_count; ++n) {
        XirEscapeConstructor constructor = owner->constructors[n];
        rows[cursor++] = (XirClosurePlacement){constructor.function, constructor.value,
            XIR_EXECUTION_CURRENT_ENVIRONMENT, 1u, 0, XR_XIR_LIFETIME_ACTIVATION,
            UINT32_MAX, constructor.function, UINT32_MAX};
    }
    for (uint32_t n = 0; n < solver->placement_count; ++n) {
        XirClosureOccurrence occurrence = solver->placements[n];
        XirClosurePlacement row = occurrence.placement;
        row.lifetime = closure_lifetime_join(row.lifetime, points[occurrence.observation]);
        rows[cursor++] = row;
    }
    xr_compile_resources_free(points);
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
