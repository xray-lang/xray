/*
 * xray - Lightweight typed scripting with native concurrency
 * https://www.xray-lang.org
 * Copyright (c) 2026 Xinglei Xu <xingleixu@gmail.com>
 * Licensed under the MIT License
 *
 * xxir_effect_components.inc.c - Close effect equations in import order
 */

/* Counts live one slot past the corresponding start offset. */
static void effect_check_module_ranges(EffectCheckedRoots *roots) {
    for (uint32_t m = 0; m < roots->modules; ++m)
        roots->module_offsets[m + 1] += roots->module_offsets[m];
}

/* Capture import order while declarations are still available. */
static XrXirStatus effect_check_module_order(EffectCheckBuild *build) {
    EffectCheckedRoots *roots = build->roots;
    effect_check_module_ranges(roots);
    if (roots->modules == 1) return XR_XIR_OK;
    roots->module_order = xir_compile_alloc(build->memory,
        (size_t)roots->modules * sizeof(*roots->module_order), &build->status);
    if (!roots->module_order) return build->status;
    return xr_xir_compile_declarations_order(build->memory, build->module->declarations, roots->module_order);
}

/* Linking appends specializations to their declarations' modules. A table
 * already grouped by module uses the ranges directly, even after linking. */
static XrXirStatus effect_check_module_functions(EffectCheckBuild *build, bool grouped) {
    EffectCheckedRoots *roots = build->roots;
    uint32_t *offsets = roots->module_offsets;
    if (roots->modules == 1) {
        offsets[1] = roots->functions;
        return XR_XIR_OK;
    }
    uint32_t previous = offsets[roots->modules];
    if (previous > roots->functions) return XR_XIR_BAD_STRUCTURE;
    if (previous == roots->functions && (grouped || roots->module_functions)) return XR_XIR_OK;
    uint32_t *functions = NULL;
    if (!grouped) {
        functions = xir_compile_calloc(build->memory, roots->functions, sizeof(*functions), &build->status);
        if (!functions) return build->status;
    }
    if (previous < roots->functions) {
        /* Recover the existing counts and add only the new instances. */
        for (uint32_t m = roots->modules; m > 0; --m) offsets[m] -= offsets[m - 1];
        for (uint32_t f = previous; f < roots->functions; ++f)
            ++offsets[roots->function[f].module + 1];
        effect_check_module_ranges(roots);
    }
    if (grouped) return XR_XIR_OK;
    for (uint32_t f = 0; f < roots->functions; ++f) {
        uint32_t module = roots->function[f].module;
        functions[offsets[module]++] = f;
    }
    for (uint32_t m = roots->modules; m > 0; --m)
        offsets[m] = offsets[m - 1];
    offsets[0] = 0;
    xr_compile_resources_free(roots->module_functions);
    roots->module_functions = functions;
    return XR_XIR_OK;
}

/* Process a whole output at once. The newest consumer of each input then
 * covers all repeated uses, even on retry after a partial schedule. */
static bool effect_check_schedule_input(EffectCheckBuild *build, uint32_t source, uint32_t output) {
    EffectCheckedRoots *roots = build->roots;
    if (source >= roots->nodes) {
        build->status = XR_XIR_BAD_STRUCTURE;
        return false;
    }
    uint32_t last = roots->node[source].consumers;
    return (last != UINT32_MAX && roots->dependency[last].target == output) ||
        effect_check_dependency(build, source, output);
}

/* Linking fixes the call lists before the first close. Calls of the same
 * target can supply different arguments. Keep every site in source order
 * for substitution and witnesses, sharing only its scheduling edges. */
static XrXirStatus effect_check_schedule_calls(EffectCheckBuild *build, uint32_t output) {
    EffectCheckedRoots *roots = build->roots;
    uint32_t function = roots->node[output].function;
    if (function >= roots->functions) return XR_XIR_BAD_STRUCTURE;
    const EffectCheckFunction *caller = &roots->function[function];
    uint32_t count = 0;
    for (uint32_t c = roots->node[output].calls; c != UINT32_MAX; c = roots->call[c].next) {
        if (!effect_check_poll(build)) return build->status;
        if (c >= roots->calls) return XR_XIR_BAD_STRUCTURE;
        const EffectCheckCall *call = &roots->call[c];
        if (call->target >= roots->nodes || call->output != output || call->next <= c ||
            call->protected_callback > roots->functions || call->first > roots->arguments ||
            call->count > roots->arguments - call->first) return XR_XIR_BAD_STRUCTURE;
        if (call->protected_callback &&
            !effect_check_schedule_input(build, roots->function[call->protected_callback - 1].root, output))
            return build->status;
        for (uint32_t p = 0; p < call->count; ++p) {
            if (!effect_check_poll(build)) return build->status;
            uint32_t actual = roots->argument[call->first + p];
            if (actual >= roots->nodes || roots->node[actual].function != function ||
                actual < caller->first || actual - caller->first >= caller->values ||
                caller->contents >= roots->nodes || actual - caller->first >= roots->nodes - caller->contents)
                return XR_XIR_BAD_STRUCTURE;
            if (!effect_check_schedule_input(build, actual, output) ||
                !effect_check_schedule_input(build, effect_check_actual_contents(roots, actual), output))
                return build->status;
        }
        if (!effect_check_schedule_input(build, call->target, output)) return build->status;
        ++count;
    }
    XR_DCHECK(count <= roots->calls - roots->scheduled_calls, "A call belongs to exactly one output");
    roots->scheduled_outputs = output + 1;
    roots->scheduled_calls += count;
    return XR_XIR_OK;
}

/* The live Tarjan stack contains every active search frame and sometimes
 * more members waiting for their component root. Keep these two stacks in
 * separate columns. Popping a component turns its member column into the
 * work queue, which cannot grow beyond the component's original size. */
typedef struct EffectCheckFrame {
    uint32_t member;
    uint32_t node, dependency, low;
} EffectCheckFrame;

typedef struct EffectCheckSearch {
    EffectCheckFrame *frames;
    uint32_t capacity, depth, stacked, components, visited;
} EffectCheckSearch;

static bool effect_check_evaluate_node(EffectCheckBuild *build, uint32_t node, bool initial) {
    bool changed = effect_check_evaluate(build->roots, node);
    changed |= effect_module_evaluate(build, node, initial);
    if (build->status == XR_XIR_OK) changed |= effect_callback_loans_evaluate(build, node);
    return changed;
}

static XrXirStatus effect_check_component(EffectCheckBuild *build, EffectCheckFrame *queue,
    uint32_t count, uint32_t component) {
    EffectCheckedRoots *roots = build->roots;
    uint32_t front = 0, back = 0, pending = count;
    for (uint32_t m = 0; m < count; ++m) {
        if (!effect_check_poll(build)) return build->status;
        roots->node[queue[m].member].component = component;
    }
    /* The queue starts full. Retries follow all original members, so each
     * node contributes its fixed module seeds before the first wrap. */
    bool initial = true;
    while (pending) {
        if (!effect_check_poll(build)) return build->status;
        uint32_t node = queue[front].member;
        front = front + 1 == count ? 0 : front + 1;
        --pending;
        roots->node[node].queued = false;
        bool changed = effect_check_evaluate_node(build, node, initial);
        if (!front) initial = false;
        if (build->status != XR_XIR_OK) return build->status;
        if (!changed) continue;
        for (uint32_t e = roots->node[node].consumers; e != UINT32_MAX; e = roots->dependency[e].next_source) {
            if (!effect_check_poll(build)) return build->status;
            uint32_t target = roots->dependency[e].target;
            /* Live ancestors are still queued. Their stack positions can
             * equal this component number, but they never enter its queue. */
            if (roots->node[target].queued || roots->node[target].component != component) continue;
            XR_DCHECK(pending < count, "Each member has at most one pending equation");
            queue[back].member = target;
            back = back + 1 == count ? 0 : back + 1;
            ++pending;
            roots->node[target].queued = true;
        }
    }
    return XR_XIR_OK;
}

static bool effect_check_discover(EffectCheckBuild *build, EffectCheckSearch *search, uint32_t node) {
    EffectCheckedRoots *roots = build->roots;
    /* In import order, many equations depend only on closed components.
     * They cannot feed back into themselves and need no frame or retries.
     * Pending ancestors have a discovery number but are still queued. */
    uint32_t edge = roots->node[node].dependencies;
    while (edge != UINT32_MAX) {
        if (!effect_check_poll(build)) return false;
        const EffectCheckNode *source = &roots->node[roots->dependency[edge].source];
        if (source->component == UINT32_MAX || source->queued) break;
        edge = roots->dependency[edge].next_target;
    }
    if (edge == UINT32_MAX) {
        if (!effect_check_poll(build)) return false;
        roots->node[node].component = search->components++;
        ++search->visited;
        effect_check_evaluate_node(build, node, true);
        return build->status == XR_XIR_OK;
    }
    XR_DCHECK(search->depth <= search->stacked, "Every active frame has a pending member");
    if (search->stacked == search->capacity) {
        uint64_t next = search->capacity ? (uint64_t)search->capacity * 2 : 32;
        if (next > roots->nodes) next = roots->nodes;
        if (next <= search->capacity || next > SIZE_MAX / sizeof(*search->frames)) {
            build->status = XR_XIR_OVERFLOW;
            return false;
        }
        EffectCheckFrame *frames = xir_compile_alloc(build->memory, (size_t)next * sizeof(*frames), &build->status);
        if (!frames) return false;
        if (search->stacked) {
            build->status = xir_receive_copy(build->control, frames, search->frames,
                (size_t)search->stacked * sizeof(*frames));
            if (build->status != XR_XIR_OK) {
                xr_compile_resources_free(frames);
                return false;
            }
        }
        xr_compile_resources_free(search->frames);
        search->frames = frames;
        search->capacity = (uint32_t)next;
    }
    /* Pending nodes use their live stack position as discovery order.
     * It remains stable until closure assigns the final component number. */
    roots->node[node].component = search->stacked;
    roots->node[node].queued = true;
    EffectCheckFrame *frame = &search->frames[search->depth++];
    frame->node = node;
    frame->dependency = edge;
    frame->low = search->stacked;
    search->frames[search->stacked++].member = node;
    ++search->visited;
    return true;
}

/* Imported summaries normally close before their users. A refined argument
 * or captured binding can add a reverse edge. Follow it so a real cycle
 * always has a single work queue, even across an import boundary. */
static void effect_check_visit(EffectCheckBuild *build, EffectCheckSearch *search, uint32_t start) {
    EffectCheckedRoots *roots = build->roots;
    if (!effect_check_discover(build, search, start)) return;
    while (search->depth && effect_check_poll(build)) {
        EffectCheckFrame *frame = &search->frames[search->depth - 1];
        if (frame->dependency != UINT32_MAX) {
            const EffectCheckDependency *edge = &roots->dependency[frame->dependency];
            frame->dependency = edge->next_target;
            const EffectCheckNode *source = &roots->node[edge->source];
            if (source->component == UINT32_MAX) {
                if (!effect_check_discover(build, search, edge->source)) return;
            } else if (source->queued && source->component < frame->low) {
                frame->low = source->component;
            }
            continue;
        }
        --search->depth;
        uint32_t low = frame->low;
        if (roots->node[frame->node].component == low) {
            uint32_t count = search->stacked - low;
            search->stacked = low;
            build->status = effect_check_component(build, search->frames + low, count, search->components++);
        }
        if (search->depth && low < search->frames[search->depth - 1].low)
            search->frames[search->depth - 1].low = low;
    }
}

static XrXirStatus effect_check_module_close(EffectCheckBuild *build, EffectCheckSearch *search, uint32_t module) {
    EffectCheckedRoots *roots = build->roots;
    if (module >= roots->modules || roots->module_offsets[module + 1] > roots->functions)
        return XR_XIR_BAD_STRUCTURE;
    for (uint32_t i = roots->module_offsets[module]; i < roots->module_offsets[module + 1]; ++i) {
        uint32_t f = roots->module_functions ? roots->module_functions[i] : i;
        if (f >= roots->functions || roots->function[f].module != module) return XR_XIR_BAD_STRUCTURE;
        const EffectCheckFunction *function = &roots->function[f];
        for (uint32_t n = function->first; n <= function->last; ++n) {
            if (roots->node[n].component != UINT32_MAX) continue;
            effect_check_visit(build, search, n);
            if (build->status != XR_XIR_OK) return build->status;
        }
    }
    return XR_XIR_OK;
}

/* Relocation can replace all node ranges. It remaps existing edges too,
 * so the output cursor is relevant only while first scheduling calls. */
static XrXirStatus effect_check_prepare_components(EffectCheckBuild *build) {
    EffectCheckedRoots *roots = build->roots;
    uint32_t next = 0;
    bool grouped = true;
    for (uint32_t f = 0; f < roots->functions; ++f) {
        const EffectCheckFunction *row = &roots->function[f];
        if (row->module >= roots->modules || row->first != next || row->last < next || row->last >= roots->nodes)
            return XR_XIR_BAD_STRUCTURE;
        if (f && row->module < roots->function[f - 1].module) grouped = false;
        for (; next <= row->last; ++next) {
            if (!effect_check_poll(build)) return build->status;
            EffectCheckNode *node = &roots->node[next];
            if (node->function != f) return XR_XIR_BAD_STRUCTURE;
            if (roots->scheduled_calls < roots->calls && next >= roots->scheduled_outputs && node->calls != UINT32_MAX) {
                XrXirStatus status = effect_check_schedule_calls(build, next);
                if (status != XR_XIR_OK) return status;
            }
            node->component = UINT32_MAX;
            node->queued = false;
            node->package_dispatch = node->package_dispatch_seed;
        }
    }
    if (next != roots->nodes || roots->scheduled_calls != roots->calls) return XR_XIR_BAD_STRUCTURE;
    return effect_check_module_functions(build, grouped);
}

static XrXirStatus effect_check_close(EffectCheckBuild *build) {
    EffectCheckedRoots *roots = build->roots;
    if (!effect_callback_loans_schedule(build)) return build->status;
    build->status = effect_check_prepare_components(build);
    if (build->status != XR_XIR_OK) return build->status;
    effect_module_reset(roots);
    EffectCheckSearch search = {0};
    for (uint32_t i = 0; i < roots->modules && build->status == XR_XIR_OK; ++i)
        build->status = effect_check_module_close(build, &search, roots->module_order ? roots->module_order[i] : 0);
    xr_compile_resources_free(search.frames);
    if (build->status == XR_XIR_OK && search.visited != roots->nodes) return XR_XIR_BAD_STRUCTURE;
    return build->status;
}
