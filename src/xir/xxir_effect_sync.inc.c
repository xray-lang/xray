/*
 * xray - Lightweight typed scripting with native concurrency
 * https://www.xray-lang.org
 * Copyright (c) 2026 Xinglei Xu <xingleixu@gmail.com>
 * Licensed under the MIT License
 *
 * xxir_effect_sync.inc.c - What must never wait
 *
 * KEY CONCEPT:
 *   A written `fn` type, a promise, a method that is overridden and an
 *   interface each say that a call does not wait. The closed formulas are
 *   compared with them here. If only a parameter stands in the way, the
 *   parameter must never wait either, and each caller has to keep to that.
 *   The promise to take no memory spreads the same way, over formulas of its
 *   own. It includes the one not to wait, because a wait takes memory.
 */

struct EffectMemory;
struct EffectSyncScan;
static const uint64_t *effect_memory_row(struct EffectMemory *memory, uint32_t node);
static uint64_t *effect_memory_required(struct EffectMemory *memory, uint32_t f);
static void effect_memory_scan(struct EffectSyncScan *scan);

/* What one place asks of a function value, and of the calls around it. */
typedef struct EffectSyncScan {
    EffectCheckBuild *build;
    struct EffectMemory *memory; /* NULL if the formulas are those of waits. */
    uint32_t function;
    uint64_t *formula; /* STRIDE words of the function */
    uint32_t cause;    /* the value or function whose own wait is in FORMULA */
    /* The search for the first place that asks for the bit WANTED. */
    uint32_t wanted;
    XirSyncFailure *found;
    bool changed, broken;
} EffectSyncScan;

static void effect_sync_begin(EffectSyncScan *scan) {
    memset(scan->formula, 0, (size_t)scan->build->roots->function[scan->function].stride * sizeof(*scan->formula));
    scan->cause = UINT32_MAX;
}

static void effect_sync_wait(EffectSyncScan *scan, uint32_t cause) {
    if (!(scan->formula[0] & EFFECT_SUSPENDS)) scan->cause = cause;
    scan->formula[0] |= EFFECT_SUSPENDS;
}

/* Adds what a value of the function itself may do. */
static void effect_sync_value(EffectSyncScan *scan, uint32_t node) {
    const EffectCheckedRoots *roots = scan->build->roots;
    const uint64_t *bits = scan->memory ? effect_memory_row(scan->memory, node) : effect_check_suspend_bits(roots, node);
    if (!bits) return;
    if (bits[0] & EFFECT_SUSPENDS) effect_sync_wait(scan, node);
    for (uint32_t w = 0; w < effect_suspend_words(roots->function[scan->function].parameters); ++w)
        scan->formula[w] |= bits[w];
}

/* Adds what VALUE of the callee may do with the arguments of CALL. */
static void effect_sync_call(EffectSyncScan *scan, const EffectCheckCall *call, uint32_t value) {
    const EffectCheckedRoots *roots = scan->build->roots;
    EffectSuspendContract contract = effect_suspend_contract(roots, value);
    if (contract.bits[0] & EFFECT_SUSPENDS) effect_sync_wait(scan, value);
    for (uint32_t w = 0; w < effect_suspend_words(contract.parameters); ++w) {
        uint64_t terms = effect_suspend_word(contract, w);
        while (terms) {
            EffectSuspendInput input = effect_suspend_take(contract, w, &terms);
            if (input.parameter < call->count) effect_sync_value(scan, effect_suspend_actual(roots, call, input));
            else if (call->protocol == 1 && effect_suspend_later(roots, call, input.parameter) == EFFECT_WAIT_DECLARED)
                effect_sync_wait(scan, UINT32_MAX);
        }
    }
}

/* FORMULA must be empty at the place that FAILURE names. */
static void effect_sync_require(EffectSyncScan *scan, XirSyncFailure failure) {
    const EffectCheckFunction *row = &scan->build->roots->function[scan->function];
    uint64_t *requires = scan->memory ? effect_memory_required(scan->memory, scan->function) : row->requires;
    if (!requires) return;
    if (scan->formula[0] & EFFECT_SUSPENDS) scan->broken = true;
    if (scan->found && effect_suspend_has(scan->formula, scan->wanted) &&
        (scan->found->kind == XIR_SYNC_KEPT || failure.instruction < scan->found->instruction)) {
        failure.function = row->declaration;
        failure.cause = scan->cause;
        *scan->found = failure;
    }
    for (uint32_t w = 0; w < row->stride; ++w) {
        uint64_t terms = scan->formula[w] & ~(w ? 0 : EFFECT_SUSPENDS) & ~requires[w];
        scan->changed |= terms != 0;
        requires[w] |= terms;
    }
}

/* A value whose type says that a call never waits. */
static void effect_sync_typed(EffectSyncScan *scan, uint32_t node) {
    const EffectCheckedRoots *roots = scan->build->roots;
    const EffectCheckNode *row = &roots->node[node];
    const EffectCheckFunction *function = &roots->function[scan->function];
    if (row->wait != EFFECT_WAIT_NEVER) return;
    effect_sync_begin(scan);
    uint32_t callee = UINT32_MAX;
    for (uint32_t a = row->aliases; a != UINT32_MAX; a = roots->alias[a].next)
        if (roots->alias[a].suspension) effect_sync_value(scan, roots->alias[a].source);
    for (uint32_t c = row->calls; c != UINT32_MAX; c = roots->call[c].next) {
        const EffectCheckCall *call = &roots->call[c];
        if (call->fixed_effects || call->declared || call->protocol != 1) continue;
        effect_sync_call(scan, call, call->target);
        callee = roots->function[roots->node[call->target].function].declaration;
    }
    for (uint32_t w = row->captured_writes; w != UINT32_MAX; w = roots->captured_write[w].next)
        effect_sync_call(scan, &roots->call[roots->captured_write[w].call], roots->captured_write[w].source);
    uint32_t value = node < function->contents ? node - function->first : node - function->contents;
    effect_sync_require(scan, (XirSyncFailure){.kind = XIR_SYNC_VALUE, .callee = callee, .parameter = UINT32_MAX,
        .instruction = node < function->result_contents && value >= function->parameters ?
            value - function->parameters : UINT32_MAX});
}

/* The arguments of CALL whose parameters must never wait. */
static void effect_sync_arguments(EffectSyncScan *scan, const EffectCheckCall *call) {
    const EffectCheckedRoots *roots = scan->build->roots;
    const EffectCheckFunction *callee = &roots->function[roots->node[call->target].function];
    if (call->target != callee->root || call->fixed_effects || call->declared) return;
    for (uint32_t term = 0; term < 2 * callee->parameters; ++term) {
        EffectSuspendInput input = {term, term % callee->parameters, term >= callee->parameters};
        const bool required = effect_suspend_has(callee->requires, effect_suspend_bit(term));
        if (!required && roots->node[effect_suspend_formal(callee, input)].wait != EFFECT_WAIT_NEVER) continue;
        effect_sync_begin(scan);
        if (input.parameter < call->count) effect_sync_value(scan, effect_suspend_actual(roots, call, input));
        else if (required && call->protocol == 1 &&
            effect_suspend_later(roots, call, input.parameter) == EFFECT_WAIT_DECLARED) effect_sync_wait(scan, UINT32_MAX);
        else continue;
        effect_sync_require(scan, (XirSyncFailure){.kind = XIR_SYNC_ARGUMENT, .callee = callee->declaration,
            .parameter = input.parameter, .contents = input.contents, .instruction = call->instruction});
    }
}

/* A call through a function value or an interface method knows its parameters
 * from a type alone. */
static void effect_sync_pending(EffectSyncScan *scan, const EffectCheckPending *pending) {
    const EffectCheckedRoots *roots = scan->build->roots;
    const XrXirTypes *types = effect_check_types_read(scan->build);
    const bool method = pending->kind == EFFECT_CHECK_REQUIREMENT;
    if (!method && pending->kind != EFFECT_CHECK_HIGHER_ORDER) return;
    const XrXirTypeNode *signature = xr_xir_callable_signature(types, !method ? pending->receiver_type :
        types->interfaces->declarations[pending->selector].methods[pending->member].signature);
    for (uint32_t a = method; signature && a < pending->argument_count && a - method < signature->parameter_count; ++a) {
        const XrXirType type = signature->parameters[a - method].type;
        if (!xr_xir_type_is_callable(types, type) || effect_type_wait(types, type) != EFFECT_WAIT_NEVER) continue;
        effect_sync_begin(scan);
        effect_sync_value(scan, roots->argument[pending->argument_first + a]);
        effect_sync_require(scan, (XirSyncFailure){.kind = XIR_SYNC_ARGUMENT, .callee = UINT32_MAX,
            .parameter = a - method, .instruction = pending->instruction});
    }
}

static bool effect_sync_promised(const EffectCheckBuild *build, uint32_t declaration, uint32_t promise) {
    const XrXirDeclarations *declarations = build->module->declarations;
    return declarations && declarations->functions && (declarations->functions[declaration].promises & promise);
}

static void effect_sync_scan(EffectSyncScan *scan) {
    const EffectCheckedRoots *roots = scan->build->roots;
    const EffectCheckFunction *row = &roots->function[scan->function];
    if (scan->memory) { effect_memory_scan(scan); return; }
    if (effect_sync_promised(scan->build, row->declaration, XR_XIR_FUNCTION_NO_SUSPEND | XR_XIR_FUNCTION_NO_ALLOC)) {
        effect_sync_begin(scan);
        effect_sync_value(scan, row->root);
        effect_sync_require(scan, (XirSyncFailure){.kind = XIR_SYNC_PROMISE, .callee = UINT32_MAX,
            .parameter = UINT32_MAX, .instruction = UINT32_MAX});
    }
    for (uint32_t n = row->first; n <= row->last && effect_check_poll(scan->build); ++n) {
        effect_sync_typed(scan, n);
        for (uint32_t c = roots->node[n].calls; c != UINT32_MAX; c = roots->call[c].next)
            effect_sync_arguments(scan, &roots->call[c]);
    }
    for (uint32_t p = 0; p < row->pending_count; ++p)
        effect_sync_pending(scan, &roots->pending[row->pending_first + p]);
}

/* What METHOD may do that a call of BASE does not allow for. DECLARED says that
 * the declaration of the base allows a wait. */
static void effect_sync_override(EffectSyncScan *scan, uint32_t method, uint32_t base, XirSyncFailure *failure) {
    const EffectCheckedRoots *roots = scan->build->roots;
    const EffectCheckFunction *own = &roots->function[method], *from = &roots->function[base];
    const uint64_t *does = effect_check_suspend_bits(roots, own->root), *allows = effect_check_suspend_bits(roots, from->root);
    const bool waits = (allows[0] & EFFECT_SUSPENDS) || effect_sync_promised(scan->build, base, XR_XIR_FUNCTION_SUSPENDS);
    *failure = (XirSyncFailure){.kind = XIR_SYNC_OVERRIDE, .function = method, .callee = base,
        .parameter = UINT32_MAX, .instruction = UINT32_MAX, .cause = own->root};
    if (!waits && (does[0] & EFFECT_SUSPENDS)) return;
    /* An override of METHOD may wait although METHOD itself does not. */
    failure->cause = UINT32_MAX;
    if (!waits && effect_sync_promised(scan->build, method, XR_XIR_FUNCTION_SUSPENDS)) return;
    for (uint32_t p = 0; p < own->parameters && p < from->parameters; ++p) {
        const uint32_t bit = effect_suspend_bit(p);
        failure->parameter = p;
        if (!waits && effect_suspend_has(does, bit) && !effect_suspend_has(allows, bit)) return;
        failure->kind = XIR_SYNC_OVERRIDE_PARAMETER;
        if (effect_suspend_has(own->requires, bit) && !effect_suspend_has(from->requires, bit)) return;
        failure->kind = XIR_SYNC_OVERRIDE;
    }
    failure->kind = XIR_SYNC_KEPT;
}

/* The same for a method that stands for SIGNATURE, a method of an interface. */
static void effect_sync_implementation(EffectSyncScan *scan, uint32_t method, const XrXirTypeNode *signature,
    XirSyncFailure *failure) {
    const EffectCheckedRoots *roots = scan->build->roots;
    const XrXirTypes *types = effect_check_types_read(scan->build);
    const EffectCheckFunction *own = &roots->function[method];
    const uint64_t *does = effect_check_suspend_bits(roots, own->root);
    const bool waits = (signature->flags & XR_XIR_CALLABLE_SUSPENDS) != 0;
    *failure = (XirSyncFailure){.kind = XIR_SYNC_IMPLEMENTATION, .function = method, .callee = UINT32_MAX,
        .parameter = UINT32_MAX, .instruction = UINT32_MAX, .cause = own->root};
    if (!waits && (does[0] & EFFECT_SUSPENDS)) return;
    for (uint32_t p = 0; p < signature->parameter_count && p + 1 < own->parameters; ++p) {
        const uint32_t bit = effect_suspend_bit(p + 1);
        if (!xr_xir_type_is_callable(types, signature->parameters[p].type) ||
            effect_type_wait(types, signature->parameters[p].type) != EFFECT_WAIT_DECLARED) continue;
        failure->parameter = p + 1;
        failure->cause = UINT32_MAX;
        if (!waits && effect_suspend_has(does, bit)) return;
        failure->kind = XIR_SYNC_IMPLEMENTATION_PARAMETER;
        if (effect_suspend_has(own->requires, bit)) return;
        failure->kind = XIR_SYNC_IMPLEMENTATION;
    }
    failure->kind = XIR_SYNC_KEPT;
}

/* A method keeps to what the declarations that it stands for say of a call. */
static bool effect_sync_methods(EffectSyncScan *scan, XirSyncFailure *failure) {
    EffectCheckBuild *build = scan->build;
    const XrXirModule *module = build->module;
    const XrXirDeclarations *declarations = module->declarations;
    if (!declarations || !declarations->functions) return true;
    XirClassMethodIndex *index = &build->class_methods;
    for (uint32_t f = 0; failure->kind == XIR_SYNC_KEPT && f < build->roots->templates && effect_check_poll(build); ++f) {
        if (!(declarations->functions[f].promises & XR_XIR_FUNCTION_OVERRIDE)) continue;
        uint32_t base = UINT32_MAX;
        build->status = xir_compile_class_method_index_prepare(build->memory, module, index, build->control);
        if (build->status == XR_XIR_OK)
            build->status = xir_compile_class_method_overridden(module, index, f, &base, build->control);
        if (build->status == XR_XIR_OK && base != UINT32_MAX) effect_sync_override(scan, f, base, failure);
    }
    const XrXirImplementationTable *table = declarations->implementations;
    for (uint32_t r = 0; table && failure->kind == XIR_SYNC_KEPT && r < table->count && effect_check_poll(build); ++r) {
        const XrXirImplementation *record = &table->records[r];
        for (uint32_t b = 0; failure->kind == XIR_SYNC_KEPT && b < record->binding_count; ++b) {
            const XrXirImplementationBinding *binding = &record->bindings[b];
            const XrXirInterfaceDeclaration *interface = &module->types->interfaces->declarations[binding->requirement.declaration];
            const XrXirTypeNode *signature = xr_xir_callable_signature(module->types, interface->methods[binding->member].signature);
            if (!signature || binding->function >= build->roots->templates) { build->status = XR_XIR_BAD_STRUCTURE; break; }
            effect_sync_implementation(scan, binding->function, signature, failure);
            failure->interface = binding->requirement.declaration;
            failure->member = binding->member;
        }
    }
    return build->status == XR_XIR_OK;
}

/* Finds the first place in FUNCTION that asks for the bit WANTED. */
static void effect_sync_find(EffectSyncScan *scan, uint32_t function, uint32_t wanted, XirSyncFailure *failure) {
    scan->function = function;
    scan->wanted = wanted;
    scan->found = failure;
    effect_sync_scan(scan);
    scan->found = NULL;
}

enum { EFFECT_SYNC_QUEUED = 1, EFFECT_SYNC_BROKEN = 2 };
/* The functions that a scan has still to look at. */
typedef struct EffectSyncQueue {
    uint32_t *functions, head, waiting;
    uint8_t *state; /* For each function. */
} EffectSyncQueue;

static bool effect_sync_queue_new(EffectSyncScan *scan, EffectSyncQueue *queue) {
    EffectCheckBuild *build = scan->build;
    const EffectCheckedRoots *roots = build->roots;
    uint32_t stride = 1;
    for (uint32_t f = 0; f < roots->functions; ++f)
        if (roots->function[f].stride > stride) stride = roots->function[f].stride;
    scan->formula = xir_compile_calloc(build->memory, stride, sizeof(*scan->formula), &build->status);
    if (scan->formula)
        queue->functions = xir_compile_alloc(build->memory, (size_t)roots->functions * sizeof(*queue->functions), &build->status);
    if (queue->functions) queue->state = xir_compile_calloc(build->memory, roots->functions, sizeof(*queue->state), &build->status);
    return build->status == XR_XIR_OK;
}

static void effect_sync_queue_free(EffectSyncScan *scan, EffectSyncQueue *queue) {
    xr_compile_resources_free(scan->formula);
    xr_compile_resources_free(queue->state);
    xr_compile_resources_free(queue->functions);
}

static void effect_sync_queue_add(const EffectSyncScan *scan, EffectSyncQueue *queue, uint32_t f) {
    if (queue->state[f] & EFFECT_SYNC_QUEUED) return;
    queue->state[f] |= EFFECT_SYNC_QUEUED;
    queue->functions[(uint32_t)(((uint64_t)queue->head + queue->waiting++) % scan->build->roots->functions)] = f;
}

/* Until no function asks anything new of its callers. */
static void effect_sync_settle(EffectSyncScan *scan, EffectSyncQueue *queue) {
    const EffectCheckedRoots *roots = scan->build->roots;
    while (queue->waiting && effect_check_poll(scan->build)) {
        const uint32_t f = scan->function = queue->functions[queue->head];
        queue->head = queue->head + 1 == roots->functions ? 0 : queue->head + 1;
        --queue->waiting;
        queue->state[f] &= (uint8_t)~EFFECT_SYNC_QUEUED;
        scan->changed = scan->broken = false;
        effect_sync_scan(scan);
        if (scan->broken) queue->state[f] |= EFFECT_SYNC_BROKEN;
        if (!scan->changed) continue;
        for (uint32_t d = roots->node[roots->function[f].root].consumers; d != UINT32_MAX; d = roots->dependency[d].next_source)
            effect_sync_queue_add(scan, queue, roots->node[roots->dependency[d].target].function);
    }
}

/* Names the first broken place. If a callee is what asks for a callback that
 * never waits, the place inside of it that says so belongs to the report. */
static void effect_sync_failed(EffectSyncScan *scan, const EffectSyncQueue *queue) {
    EffectCheckedRoots *roots = scan->build->roots;
    XirSyncFailure *failure = &roots->sync_failure;
    *failure = (XirSyncFailure){.kind = XIR_SYNC_KEPT};
    for (uint32_t f = 0; scan->build->status == XR_XIR_OK && failure->kind == XIR_SYNC_KEPT && f < roots->functions; ++f)
        if (queue->state[f] & EFFECT_SYNC_BROKEN) effect_sync_find(scan, f, 0, failure);
    if (scan->build->status != XR_XIR_OK || failure->kind != XIR_SYNC_ARGUMENT || failure->callee >= roots->templates) return;
    failure->origin = UINT32_MAX;
    XirSyncFailure origin = {.kind = XIR_SYNC_KEPT};
    const EffectCheckFunction *callee = &roots->function[failure->callee];
    const uint64_t *requires = scan->memory ? effect_memory_required(scan->memory, failure->callee) : callee->requires;
    const uint32_t bit = effect_suspend_bit(failure->parameter + (failure->contents ? callee->parameters : 0));
    if (!requires || !effect_suspend_has(requires, bit)) return;
    effect_sync_find(scan, failure->callee, bit, &origin);
    failure->origin = origin.instruction;
}

/* The values that reach a place that never waits, back to the functions that
 * they are. A closure among them captures nothing that waits, and a parameter
 * among them gets nothing that does. The formulas have proved both by now, so
 * no place is refused here. The bodies learn which of their calls return at
 * once. */
typedef struct EffectSyncReach {
    EffectCheckBuild *build;
    uint32_t *queue, waiting;
    uint8_t *reached;
} EffectSyncReach;

static void effect_sync_reach(EffectSyncReach *reach, uint32_t node) {
    if (reach->reached[node]) return;
    reach->reached[node] = true;
    reach->queue[reach->waiting++] = node;
}

/* A formal: the function keeps to it, and each caller supplies such a value. */
static void effect_sync_reach_formal(EffectSyncReach *reach, uint32_t node, EffectSuspendInput input) {
    const EffectCheckedRoots *roots = reach->build->roots;
    EffectCheckFunction *function = &reach->build->roots->function[roots->node[node].function];
    const uint32_t bit = effect_suspend_bit(input.term);
    if (roots->node[node].wait == EFFECT_WAIT_OPEN) function->requires[bit / 64] |= UINT64_C(1) << (bit % 64);
    for (uint32_t d = roots->node[function->root].consumers; d != UINT32_MAX; d = roots->dependency[d].next_source)
        for (uint32_t c = roots->node[roots->dependency[d].target].calls; c != UINT32_MAX; c = roots->call[c].next) {
            const EffectCheckCall *call = &roots->call[c];
            if (call->target == function->root && !call->fixed_effects && !call->declared && input.parameter < call->count)
                effect_sync_reach(reach, effect_suspend_actual(roots, call, input));
        }
}

/* The same edges as in the formula of the value. */
static void effect_sync_reach_sources(EffectSyncReach *reach, uint32_t node) {
    const EffectCheckedRoots *roots = reach->build->roots;
    const EffectCheckNode *row = &roots->node[node];
    const EffectCheckFunction *function = &roots->function[row->function];
    if (node >= function->first && node - function->first < function->parameters) {
        const uint32_t p = node - function->first;
        effect_sync_reach_formal(reach, node, (EffectSuspendInput){p, p, false});
    } else if (node >= function->contents && node - function->contents < function->parameters) {
        const uint32_t p = node - function->contents;
        effect_sync_reach_formal(reach, node, (EffectSuspendInput){function->parameters + p, p, true});
    }
    for (uint32_t a = row->aliases; a != UINT32_MAX; a = roots->alias[a].next)
        if (roots->alias[a].suspension) effect_sync_reach(reach, roots->alias[a].source);
    for (uint32_t c = row->calls; c != UINT32_MAX; c = roots->call[c].next) {
        const EffectCheckCall *call = &roots->call[c];
        const EffectCheckFunction *made = &roots->function[roots->node[call->target].function];
        if (call->fixed_effects || call->declared) continue;
        if (call->target == made->result && call->default_result) effect_sync_reach(reach, call->target);
        if (call->target != made->root || call->protocol != 1) continue;
        /* A captured function that the closure never calls may still wait. */
        for (uint32_t term = 0; term < 2 * made->parameters; ++term) {
            const EffectSuspendInput input = {term, term % made->parameters, term >= made->parameters};
            if (input.parameter < call->count && effect_suspend_has(effect_check_suspend_bits(roots, made->root), effect_suspend_bit(term)))
                effect_sync_reach(reach, effect_suspend_formal(made, input));
        }
    }
    for (uint32_t w = row->captured_writes; w != UINT32_MAX; w = roots->captured_write[w].next)
        effect_sync_reach(reach, roots->captured_write[w].source);
}

static void effect_sync_reaches(EffectCheckBuild *build) {
    EffectCheckedRoots *roots = build->roots;
    EffectSyncReach reach = {.build = build};
    reach.queue = xir_compile_alloc(build->memory, (size_t)roots->nodes * sizeof(*reach.queue), &build->status);
    if (reach.queue) reach.reached = xir_compile_calloc(build->memory, roots->nodes, sizeof(*reach.reached), &build->status);
    for (uint32_t n = 0; reach.reached && n < roots->nodes; ++n)
        if (roots->node[n].wait == EFFECT_WAIT_NEVER) effect_sync_reach(&reach, n);
    for (uint32_t f = 0; reach.reached && f < roots->functions; ++f) {
        const EffectCheckFunction *row = &roots->function[f];
        for (uint32_t term = 0; term < 2 * row->parameters; ++term) {
            const EffectSuspendInput input = {term, term % row->parameters, term >= row->parameters};
            if (effect_suspend_has(row->requires, effect_suspend_bit(term)))
                effect_sync_reach(&reach, effect_suspend_formal(row, input));
        }
    }
    while (reach.reached && reach.waiting && effect_check_poll(build))
        effect_sync_reach_sources(&reach, reach.queue[--reach.waiting]);
    xr_compile_resources_free(reach.reached);
    xr_compile_resources_free(reach.queue);
}

/* Runs once, after the formulas have closed. */
static XrXirStatus effect_sync_close(EffectCheckBuild *build) {
    EffectCheckedRoots *roots = build->roots;
    for (uint32_t f = 0; f < roots->functions; ++f) {
        EffectCheckFunction *row = &roots->function[f];
        xr_compile_resources_free(row->requires);
        row->requires = xir_compile_calloc(build->memory, row->stride, sizeof(*row->requires), &build->status);
        if (!row->requires) return build->status;
    }
    EffectSyncScan scan = {.build = build};
    EffectSyncQueue queue = {0};
    if (effect_sync_queue_new(&scan, &queue)) {
        for (uint32_t f = 0; f < roots->functions; ++f) effect_sync_queue_add(&scan, &queue, f);
        effect_sync_settle(&scan, &queue);
        effect_sync_failed(&scan, &queue);
    }
    if (build->status == XR_XIR_OK) effect_sync_methods(&scan, &roots->sync_failure);
    if (build->status == XR_XIR_OK && roots->sync_failure.kind == XIR_SYNC_KEPT) effect_sync_reaches(build);
#if XR_XIR_PARANOID
    /* Each place kept to all of that before its functions learned of it. */
    for (uint32_t f = 0; build->status == XR_XIR_OK && roots->sync_failure.kind == XIR_SYNC_KEPT && f < roots->functions; ++f) {
        scan.function = f;
        scan.changed = scan.broken = false;
        effect_sync_scan(&scan);
        XR_CHECK(!scan.changed && !scan.broken, "a value that never waits asks nothing new of its sources");
    }
#endif
    /* Every caller keeps to it, so a call of such a parameter does not wait. */
    for (uint32_t f = 0; build->status == XR_XIR_OK && f < roots->functions && effect_check_poll(build); ++f) {
        const EffectCheckFunction *row = &roots->function[f];
        for (uint32_t n = row->first; n <= row->last; ++n)
            for (uint32_t w = 0; w < row->stride; ++w) effect_check_suspend_bits(roots, n)[w] &= ~row->requires[w];
    }
    effect_sync_queue_free(&scan, &queue);
    return build->status;
}
