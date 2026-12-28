/*
 * xray - Lightweight typed scripting with native concurrency
 * https://www.xray-lang.org
 * Copyright (c) 2026 Xinglei Xu <xingleixu@gmail.com>
 * Licensed under the MIT License
 *
 * xxir_effect_components.inc.c - Close effect equations in import order
 */

/* A specialization belongs to its declaration's module but is appended
 * during linking. Rebuild the ranges only when new functions appeared.
 * The declaration order and ranges outlive the producer and its bodies. */
static XrXirStatus effect_check_module_functions(EffectCheckBuild *build) {
    EffectCheckedRoots *roots = build->roots;
    uint32_t *offsets = roots->module_offsets;
    if (offsets[roots->modules] == roots->functions) return XR_XIR_OK;
    uint32_t *functions = xir_compile_calloc(build->memory, roots->functions, sizeof(*functions), &build->status);
    if (!functions) return build->status;
    xr_compile_resources_free(roots->module_functions);
    roots->module_functions = functions;
    memset(offsets, 0, ((size_t)roots->modules + 1) * sizeof(*offsets));
    for (uint32_t f = 0; f < roots->functions; ++f) {
        if (!effect_check_poll(build)) return build->status;
        uint32_t module = roots->function[f].module;
        if (module >= roots->modules) return XR_XIR_BAD_STRUCTURE;
        ++offsets[module];
    }
    uint32_t total = 0;
    for (uint32_t m = 0; m < roots->modules; ++m) {
        uint32_t count = offsets[m];
        offsets[m] = total;
        total += count;
    }
    for (uint32_t f = 0; f < roots->functions; ++f) {
        uint32_t module = roots->function[f].module;
        functions[offsets[module]++] = f;
    }
    for (uint32_t m = roots->modules; m > 0; --m)
        offsets[m] = offsets[m - 1];
    offsets[0] = 0;
    return XR_XIR_OK;
}

static XrXirStatus effect_check_component(EffectCheckBuild *build, const uint32_t *members,
    uint32_t count, uint32_t component, uint32_t *queue) {
    EffectCheckedRoots *roots = build->roots;
    uint32_t front = 0, back = 0, pending = count;
    for (uint32_t m = 0; m < count; ++m) {
        uint32_t node = members[m];
        roots->node[node].component = component;
        roots->node[node].queued = true;
        queue[m] = node;
    }
    while (pending) {
        if (!effect_check_poll(build)) return build->status;
        uint32_t node = queue[front];
        front = front + 1 == count ? 0 : front + 1;
        --pending;
        roots->node[node].queued = false;
        bool changed = effect_check_evaluate(roots, node);
        changed |= effect_module_evaluate(build, node);
        if (build->status != XR_XIR_OK) return build->status;
        changed |= effect_callback_loans_evaluate(build,node);
        if (build->status != XR_XIR_OK) return build->status;
        if (!changed) continue;
        for (uint32_t e = roots->node[node].consumers; e != UINT32_MAX; e = roots->dependency[e].next_source) {
            uint32_t target = roots->dependency[e].target;
            if (roots->node[target].component != component || roots->node[target].queued) continue;
            XR_DCHECK(pending < count, "Each member has at most one pending equation");
            queue[back] = target;
            back = back + 1 == count ? 0 : back + 1;
            ++pending;
            roots->node[target].queued = true;
        }
    }
    return XR_XIR_OK;
}

typedef struct EffectCheckFrame {
    uint32_t node, dependency, parent;
} EffectCheckFrame;

typedef struct EffectCheckSearch {
    uint32_t *index, *low, *stack, *queue;
    EffectCheckFrame *frames;
    uint32_t next, components;
} EffectCheckSearch;

/* An imported summary is normally already closed. A refined argument or
 * captured binding can introduce a reverse dependency in the equation
 * graph. Follow that edge too, so a cycle always has one work queue. */
static void effect_check_visit(EffectCheckBuild *build, EffectCheckSearch *search, uint32_t start) {
    EffectCheckedRoots *roots = build->roots;
    uint32_t *index = search->index, *low = search->low, *stack = search->stack;
    EffectCheckFrame *frames = search->frames;
    uint32_t depth = 1, stacked = 1;
    frames[0] = (EffectCheckFrame){start, roots->node[start].dependencies, UINT32_MAX};
    index[start] = low[start] = ++search->next;
    stack[0] = start;
    while (depth && effect_check_poll(build)) {
        EffectCheckFrame *frame = &frames[depth - 1];
        uint32_t node = frame->node;
        if (frame->dependency != UINT32_MAX) {
            const EffectCheckDependency *edge = &roots->dependency[frame->dependency];
            frame->dependency = edge->next_target;
            uint32_t target = edge->source;
            if (roots->node[target].component != UINT32_MAX) continue;
            if (!index[target]) {
                index[target] = low[target] = ++search->next;
                stack[stacked++] = target;
                frames[depth++] = (EffectCheckFrame){target, roots->node[target].dependencies, node};
            } else if (index[target] < low[node]) {
                low[node] = index[target];
            }
            continue;
        }
        uint32_t parent = frame->parent;
        --depth;
        if (index[node] == low[node]) {
            uint32_t end = stacked;
            do {
                XR_DCHECK(stacked, "A live component contains its root");
                --stacked;
            } while (stack[stacked] != node);
            build->status = effect_check_component(build, stack + stacked, end - stacked,
                search->components++, search->queue);
        }
        if (parent != UINT32_MAX && low[node] < low[parent]) low[parent] = low[node];
    }
}

static void effect_check_module_close(EffectCheckBuild *build, EffectCheckSearch *search, uint32_t module) {
    EffectCheckedRoots *roots = build->roots;
    for (uint32_t i = roots->module_offsets[module]; i < roots->module_offsets[module + 1]; ++i) {
        const EffectCheckFunction *function = &roots->function[roots->module_functions[i]];
        for (uint32_t n = function->first; n <= function->last; ++n) {
            if (search->index[n]) continue;
            effect_check_visit(build, search, n);
            if (build->status != XR_XIR_OK) return;
        }
    }
}

static XrXirStatus effect_check_close(EffectCheckBuild *build) {
    EffectCheckedRoots *roots = build->roots;
    if (!effect_callback_loans_schedule(build)) return build->status;
    build->status = effect_check_module_functions(build);
    if (build->status != XR_XIR_OK) return build->status;
    uint32_t count = roots->nodes;
    uint64_t frames_bytes = (uint64_t)count * sizeof(EffectCheckFrame);
    if (frames_bytes > SIZE_MAX) return XR_XIR_OVERFLOW;
    EffectCheckSearch search = {0};
    search.index = xir_compile_calloc(build->memory, count, sizeof(*search.index), &build->status);
    search.low = xir_compile_calloc(build->memory, count, sizeof(*search.low), &build->status);
    search.stack = xir_compile_alloc(build->memory, (size_t)count * sizeof(*search.stack), &build->status);
    search.queue = xir_compile_alloc(build->memory, (size_t)count * sizeof(*search.queue), &build->status);
    search.frames = xir_compile_alloc(build->memory, (size_t)frames_bytes, &build->status);
    if (!search.index || !search.low || !search.stack || !search.queue || !search.frames) goto done;
    effect_module_reset(roots);
    /* Every close schedules the current dependency graph, including edges
     * appended by argument refinement. Previous SCC membership is retired. */
    for (uint32_t n = 0; n < count; ++n) {
        roots->node[n].component = UINT32_MAX;
        roots->node[n].package_dispatch = roots->node[n].package_dispatch_seed;
    }
    for (uint32_t i = 0; i < roots->modules && build->status == XR_XIR_OK; ++i)
        effect_check_module_close(build, &search, roots->module_order ? roots->module_order[i] : 0);
done:
    xr_compile_resources_free(search.index);
    xr_compile_resources_free(search.low);
    xr_compile_resources_free(search.stack);
    xr_compile_resources_free(search.queue);
    xr_compile_resources_free(search.frames);
    return build->status;
}
