/*
 * xray - Lightweight typed scripting with native concurrency
 * https://www.xray-lang.org
 *
 * Copyright (c) 2026 Xinglei Xu <xingleixu@gmail.com>
 * Licensed under the MIT License
 *
 * xxir_storage_environment_changes.inc.c - Where a function changes its environment
 *
 * KEY CONCEPT:
 *   A function value brings along the variables that it captured and the
 *   functions in them. Such a variable gets another function in three ways. The
 *   running function writes a variable that came from outside, it runs a function
 *   that may do so, or it resumes a generator. A task cannot capture a variable,
 *   and what an object, an array or a module variable holds was checked to be
 *   storable, so nothing else counts. A function that captured nothing brings
 *   nothing along, wherever it is written. At a point that no change reaches, a
 *   captured name brings along no more than the caller bound at the entry.
 */
enum {
    STORAGE_ENVIRONMENT_CHANGED = 1, /* Some path to the instruction made a change. */
    STORAGE_ENVIRONMENT_CHANGES = 2  /* The instruction may make one itself. */
};

/* What a run may do to the variables that came with the functions it knows. */
typedef enum StorageRunEffect {
    STORAGE_RUN_KEEPS = 0,
    STORAGE_RUN_PASSED = 1, /* It runs a function that its caller passes. */
    STORAGE_RUN_WRITES = 2, /* It puts a function into such a variable. */
    STORAGE_RUN_BRINGS = 4, /* The function that it puts there captured variables. */
    STORAGE_RUN_CHANGES = STORAGE_RUN_WRITES | STORAGE_RUN_BRINGS,
    STORAGE_RUN_PENDING = 8, /* Linking has not yet found all that it runs. */
    STORAGE_RUN_EFFECTS = 4  /* How many of them there are. */
} StorageRunEffect;

/* A changed function wakes the sites that may run it. The binding index
 * already links ordinary calls. EDGES adds instances and function values. */
typedef struct StorageRunIndex {
    XirStorageFlow *flow;
    uint8_t *effects, *linked;
    uint32_t *heads, *queue;
    StorageEnvironmentEdge *edges;
    uint32_t edge_count, edge_capacity, queued;
} StorageRunIndex;

/* Follows a function value to every function that it can be. */
typedef struct StorageRunWalk {
    StorageEnvironmentProof proof;
    StorageRunIndex *index;
    unsigned effect;
    uint32_t site; /* The call site to link with each function, or UINT32_MAX. */
    bool variable;
} StorageRunWalk;

static bool storage_cell_environment_index(XirStorageFlow *flow);
static bool storage_cell_environment_expand(StorageEnvironmentProof *proof,
                                            StorageEnvironmentNode node);

static void storage_environment_proof_clear(StorageEnvironmentProof *proof) {
    xr_compile_resources_free(proof->nodes);
    xr_compile_resources_free(proof->edges);
    xr_compile_resources_free(proof->index);
    xr_compile_resources_free(proof->queue);
}

/* Whether the function VALUE and all that it holds captured nothing but numbers
 * and text. */
static bool storage_captures_nothing(XirStorageFlow *flow, uint32_t function, uint32_t value) {
    StorageEnvironmentProof proof = {.flow = flow, .current = UINT32_MAX, .closed_values = true};
    storage_environment_push(
        &proof,
        (StorageEnvironmentNode) {.reference = {function, value, XIR_EXECUTION_CURRENT_ENVIRONMENT},
                                  .target = UINT32_MAX,
                                  .kind = STORAGE_ENVIRONMENT_VALUE});
    for (uint32_t n = 0; n < proof.count && !proof.remainder && storage_step(flow); ++n) {
        proof.current = n;
        if (!storage_environment_expand(&proof, n))
            break;
    }
    bool closed = flow->status == XR_XIR_OK && !proof.remainder &&
                  storage_environment_acyclic(&proof) && !proof.remainder;
    storage_environment_proof_clear(&proof);
    return closed;
}

static unsigned storage_write_effect(XirStorageFlow *flow, uint32_t function,
                                     StorageOperation operation) {
    uint32_t handle = operation.destination;
    if (handle == UINT32_MAX || !storage_is_handle(flow, function, handle) ||
        xir_type_written_storable(flow->module->types, storage_payload(flow, function, handle)))
        return STORAGE_RUN_KEEPS;
    StorageAddress address;
    if (!storage_address(flow, function, handle, &address))
        return STORAGE_RUN_CHANGES;
    const StorageFunction *row = &flow->rows[function];
    bool outside = false;
    for (uint32_t a = 0; a < address.count; ++a)
        outside |= row->address_values[address.first + a] < row->body->parameter_count;
    if (!outside)
        return STORAGE_RUN_KEEPS;
    return storage_write(operation.op) && operation.source != UINT32_MAX &&
                   storage_captures_nothing(flow, function, operation.source)
               ? STORAGE_RUN_WRITES
               : STORAGE_RUN_CHANGES;
}

static bool storage_run_edge(StorageRunIndex *index, uint32_t function, uint32_t site) {
    if (!index->heads) {
        XirStorageFlow *flow = index->flow;
        uint32_t functions = flow->view.function_count;
        index->heads = xir_compile_calloc(&flow->memory, functions, sizeof(*index->heads),
                                         &flow->status);
        if (!index->heads)
            return false;
        for (uint32_t f = 0; f < functions && storage_step(flow); ++f)
            index->heads[f] = UINT32_MAX;
    }
    if (!storage_reserve(index->flow, (void **) &index->edges, index->edge_count,
                         &index->edge_capacity, sizeof(*index->edges)))
        return false;
    index->edges[index->edge_count] =
        (StorageEnvironmentEdge) {.dependent = site, .next = index->heads[function]};
    index->heads[function] = index->edge_count++;
    return true;
}

static XrXirStatus storage_run_origin(void *context, const XirExecutionSite *origin) {
    StorageRunWalk *walk = context;
    StorageRunIndex *index = walk->index;
    StorageEnvironmentNode node = {
        .reference = {origin->receiver_function, origin->index, XIR_EXECUTION_CURRENT_ENVIRONMENT},
        .target = origin->caller_instance,
        .kind = STORAGE_ENVIRONMENT_HIDDEN};
    switch (origin->kind) {
        case XIR_EXECUTION_CALL:
            if (origin->protocol != 1 || origin->declaration >= index->flow->view.function_count)
                return XR_XIR_BAD_STRUCTURE;
            /* What this function passes on in turn is not followed. */
            walk->effect |= index->effects[origin->declaration] & STORAGE_RUN_PASSED
                                ? STORAGE_RUN_CHANGES
                                : index->effects[origin->declaration];
            if (walk->site != UINT32_MAX)
                storage_run_edge(index, origin->declaration, walk->site);
            return index->flow->status;
        case XIR_EXECUTION_FORMAL:
            walk->proof.remainder |= XIR_EXECUTION_REMAINDER_PARAMETER;
            return XR_XIR_OK;
        case XIR_EXECUTION_CONTENTS_INPUT:
            walk->variable = true;
            node.kind = STORAGE_ENVIRONMENT_CELL;
            break;
        case XIR_EXECUTION_CAPTURE_INPUT:
            break;
        default:
            walk->effect |= STORAGE_RUN_CHANGES;
            return XR_XIR_OK;
    }
    storage_environment_push(&walk->proof, node);
    return index->flow->status;
}

static void storage_run_captured(StorageRunWalk *walk, StorageEnvironmentNode node) {
    XirStorageFlow *flow = walk->index->flow;
    bool bound = false;
    uint32_t head =
        node.target < flow->target_head_count ? flow->target_heads[node.target] : UINT32_MAX;
    for (uint32_t s = head; s != UINT32_MAX && storage_step(flow);
         s = flow->sites[s].binding_next) {
        XirExecutionSite site = flow->sites[s].site;
        XirExecutionArgument actual = {0};
        if (site.declaration != node.reference.function ||
            node.reference.value >= site.argument_count)
            continue;
        bound = true;
        XrXirStatus status =
            xir_execution_argument(flow->execution, &site, node.reference.value, &actual);
        if (status == XR_XIR_UNRESOLVED) {
            walk->effect |= STORAGE_RUN_PENDING;
            continue;
        }
        if (status != XR_XIR_OK) {
            flow->status = status;
            return;
        }
        if (actual.cell) {
            walk->effect |= STORAGE_RUN_CHANGES;
            continue;
        }
        storage_environment_push(
            &walk->proof, (StorageEnvironmentNode) {
                              .reference = {actual.function, actual.value, actual.environment},
                              .target = UINT32_MAX,
                              .kind = STORAGE_ENVIRONMENT_VALUE});
    }
    if (!bound)
        walk->effect |= STORAGE_RUN_PENDING;
}

/* The effect of running the function VALUE in the frame that REFERENCE names. */
static unsigned storage_value_effect(StorageRunIndex *index, XirStorageReference reference,
                                     uint32_t site) {
    XirStorageFlow *flow = index->flow;
    if (reference.value == UINT32_MAX ||
        reference.environment == XIR_EXECUTION_UNKNOWN_ENVIRONMENT ||
        !storage_cell_environment_index(flow))
        return STORAGE_RUN_CHANGES;
    StorageRunWalk walk = {
        .proof = {.flow = flow, .current = UINT32_MAX}, .index = index, .site = site};
    storage_environment_push(&walk.proof,
                             (StorageEnvironmentNode) {.reference = reference,
                                                       .target = UINT32_MAX,
                                                       .kind = STORAGE_ENVIRONMENT_VALUE});
    /* A site is linked once, so its first walk has to see every function. */
    for (uint32_t n = 0; n < walk.proof.count && storage_step(flow); ++n) {
        StorageEnvironmentNode node = walk.proof.nodes[n];
        if (node.kind == STORAGE_ENVIRONMENT_CELL)
            storage_cell_environment_expand(&walk.proof, node);
        else if (node.kind == STORAGE_ENVIRONMENT_HIDDEN)
            storage_run_captured(&walk, node);
        else {
            bool complete = false;
            uint32_t remainder = 0;
            XrXirStatus status = xir_execution_visit_value_callees_in(
                flow->execution, &node.reference, storage_run_origin, &walk, &complete, &remainder);
            if (status != XR_XIR_OK)
                flow->status = status;
            walk.proof.remainder |= remainder;
            if (!complete && !remainder)
                walk.effect |= STORAGE_RUN_PENDING;
        }
    }
    storage_environment_proof_clear(&walk.proof);
    if (flow->status != XR_XIR_OK)
        return STORAGE_RUN_CHANGES;
    uint32_t remainder = walk.proof.remainder;
    if (remainder & XIR_EXECUTION_REMAINDER_STORAGE)
        walk.effect |= STORAGE_RUN_PENDING;
    remainder &= ~(uint32_t) XIR_EXECUTION_REMAINDER_STORAGE;
    /* Callers check what they pass, but they do not see what a variable holds. */
    if (remainder)
        walk.effect |= walk.variable || remainder != XIR_EXECUTION_REMAINDER_PARAMETER
                           ? STORAGE_RUN_CHANGES
                           : STORAGE_RUN_PASSED;
    return walk.effect;
}

/* The effect of the functions that a call hands to a callee which runs them. */
static unsigned storage_passed_effect(StorageRunIndex *index, const XirExecutionSite *site,
                                      uint32_t link) {
    XirStorageFlow *flow = index->flow;
    const XrXirTypes *types = xir_execution_types(flow->execution);
    unsigned effect = STORAGE_RUN_KEEPS;
    for (uint32_t p = 0; p < site->argument_count && storage_step(flow); ++p) {
        XirExecutionArgument actual = {0};
        XrXirStatus status = xir_execution_argument(flow->execution, site, p, &actual);
        if (status != XR_XIR_OK && status != XR_XIR_UNRESOLVED)
            flow->status = status;
        if (status != XR_XIR_OK) {
            effect |= STORAGE_RUN_PENDING;
            continue;
        }
        if (xir_type_lends_nothing(types, actual.cell ? actual.payload : actual.type))
            continue;
        if (!actual.cell && storage_function_type(flow, actual.type))
            effect |= storage_value_effect(
                index, (XirStorageReference) {actual.function, actual.value, actual.environment},
                link);
        else if (site->native_callable)
            effect |= STORAGE_RUN_CHANGES;
    }
    return effect;
}

static unsigned storage_site_effect(StorageRunIndex *index, uint32_t s) {
    XirStorageFlow *flow = index->flow;
    XirExecutionSite site = flow->sites[s].site;
    bool known = !site.native_callable && flow->sites[s].applications[0] != UINT32_MAX;
    unsigned effect = known ? index->effects[site.declaration] : STORAGE_RUN_PASSED;
    if (!(effect & STORAGE_RUN_PASSED))
        return effect;
    /* Only the work queue discovers dependencies. Reads of the finished
     * summary must not allocate a linking table or record more edges. */
    if (index->queue && !index->linked) {
        index->linked = xir_compile_calloc(&flow->memory, flow->site_count, 1, &flow->status);
        if (!index->linked)
            return STORAGE_RUN_CHANGES;
    }
    uint32_t link = index->linked && !index->linked[s] ? s : UINT32_MAX;
    if (link != UINT32_MAX)
        index->linked[s] = 1;
    if (known || site.native_callable)
        return (effect & ~(unsigned) STORAGE_RUN_PASSED) |
               storage_passed_effect(index, &site, link);
    XrXirOp op = flow->rows[site.function].operations[site.instruction].op;
    if (op != XR_XIR_CALL_INDIRECT && op != XR_XIR_INVOKE_INDIRECT)
        return STORAGE_RUN_CHANGES;
    return storage_value_effect(index,
                                (XirStorageReference) {site.receiver_function, site.receiver_value,
                                                       XIR_EXECUTION_CURRENT_ENVIRONMENT},
                                link);
}

static unsigned storage_instruction_effect(StorageRunIndex *index, uint32_t function,
                                           uint32_t instruction) {
    XirStorageFlow *flow = index->flow;
    const StorageFunction *row = &flow->rows[function];
    StorageOperation operation = row->operations[instruction];
    if (storage_unmodeled_resume(operation.op))
        return STORAGE_RUN_CHANGES;
    if (!storage_execution(operation.op) || storage_function_exit(operation.op))
        return storage_write_effect(flow, function, operation);
    uint32_t head = row->site_heads[instruction];
    unsigned effect = head == UINT32_MAX ? STORAGE_RUN_PENDING : STORAGE_RUN_KEEPS;
    for (uint32_t s = head; s != UINT32_MAX && storage_step(flow); s = flow->sites[s].next)
        effect |= storage_site_effect(index, s);
    return effect;
}

static void storage_run_raise(StorageRunIndex *index, uint32_t function, unsigned effect) {
    if (!(effect & ~(unsigned) index->effects[function]))
        return;
    index->effects[function] |= (uint8_t) effect;
    index->queue[index->queued++] = function;
}

static bool storage_calls_from(const XirExecutionSite *site) {
    return !storage_environment_site(site) && site->kind != XIR_EXECUTION_CALLBACK_ENTRY &&
           site->kind != XIR_EXECUTION_PASSED_RUN;
}

/* Value origins were linked last, so visit them first. Then merge instance
 * calls and ordinary bindings in decreasing site order. Evaluating a site
 * can grow EDGES, so advance by index before following the arguments. */
static void storage_run_callers(StorageRunIndex *index, uint32_t function, uint32_t instances) {
    XirStorageFlow *flow = index->flow;
    uint32_t edge = index->heads ? index->heads[function] : UINT32_MAX;
    uint32_t binding =
        function < flow->target_head_count ? flow->target_heads[function] : UINT32_MAX;
    while ((edge != UINT32_MAX || binding != UINT32_MAX) && storage_step(flow)) {
        uint32_t s;
        if (edge != UINT32_MAX && (edge >= instances || binding == UINT32_MAX ||
                                   index->edges[edge].dependent > binding)) {
            s = index->edges[edge].dependent;
            edge = index->edges[edge].next;
        } else {
            s = binding;
            binding = flow->sites[s].binding_next;
            const XirExecutionSite *site = &flow->sites[s].site;
            if (site->declaration != function || !storage_calls_from(site))
                continue;
        }
        storage_run_raise(index, flow->sites[s].site.function, storage_site_effect(index, s));
    }
}

static void storage_run_index_fill(StorageRunIndex *index) {
    XirStorageFlow *flow = index->flow;
    uint32_t functions = flow->view.function_count;
    for (uint32_t s = 0; s < flow->site_count && storage_step(flow); ++s)
        if (flow->sites[s].active && flow->sites[s].applications[0] != UINT32_MAX &&
            flow->sites[s].site.target != flow->sites[s].site.declaration &&
            storage_calls_from(&flow->sites[s].site) &&
            !storage_run_edge(index, flow->sites[s].site.declaration, s))
            return;
    uint32_t instances = index->edge_count;
    for (uint32_t f = 0; f < functions && storage_step(flow); ++f)
        for (uint32_t i = 0; i < flow->rows[f].body->instruction_count && storage_step(flow); ++i)
            storage_run_raise(index, f, storage_instruction_effect(index, f, i));
    for (uint32_t q = 0; q < index->queued && storage_step(flow); ++q)
        storage_run_callers(index, index->queue[q], instances);
}

static bool storage_index_run_effects(XirStorageFlow *flow) {
    if (flow->run_effects_round == flow->link_round)
        return true;
    size_t functions = flow->view.function_count;
    StorageRunIndex index = {.flow = flow};
    index.effects = xir_compile_calloc(&flow->memory, functions, 1, &flow->status);
    index.queue = xir_compile_calloc(&flow->memory, functions * STORAGE_RUN_EFFECTS,
                                     sizeof(*index.queue), &flow->status);
    if (flow->status == XR_XIR_OK)
        storage_run_index_fill(&index);
    xr_compile_resources_free(index.linked);
    xr_compile_resources_free(index.heads);
    xr_compile_resources_free(index.queue);
    xr_compile_resources_free(index.edges);
    if (flow->status != XR_XIR_OK) {
        xr_compile_resources_free(index.effects);
        return false;
    }
    xr_compile_resources_free(flow->run_effects);
    flow->run_effects = index.effects;
    flow->run_effects_round = flow->link_round;
    return true;
}

/* Marks the instructions that a change can reach. One pass is enough unless an
 * edge leads backwards, and then the pass repeats until it adds nothing. */
static bool storage_index_environment_points(XirStorageFlow *flow, uint32_t function) {
    StorageFunction *row = &flow->rows[function];
    if (row->environment_round == flow->link_round)
        return true;
    if (!storage_index_run_effects(flow))
        return false;
    uint32_t count = row->body->instruction_count;
    if (!row->environment_points)
        row->environment_points = xir_compile_calloc(
            &flow->memory, count, sizeof(*row->environment_points), &flow->status);
    StorageRunIndex index = {.flow = flow, .effects = flow->run_effects};
    for (uint32_t i = 0; i < count && storage_step(flow); ++i)
        row->environment_points[i] =
            storage_instruction_effect(&index, function, i) & ~(unsigned) STORAGE_RUN_WRITES
                ? STORAGE_ENVIRONMENT_CHANGES
                : 0;
    for (bool again = true; again && storage_step(flow);) {
        bool added = false, backwards = false;
        for (uint32_t i = 0; i < count && storage_step(flow); ++i) {
            if (row->environment_points[i] & STORAGE_ENVIRONMENT_CHANGED)
                continue;
            bool changed = false;
            for (uint32_t e = row->predecessors[i]; e != UINT32_MAX && storage_step(flow);
                 e = row->edges[e].next) {
                changed |= row->environment_points[row->edges[e].source] != 0;
                backwards |= row->edges[e].source >= i;
            }
            if (!changed)
                continue;
            row->environment_points[i] |= STORAGE_ENVIRONMENT_CHANGED;
            added = true;
        }
        again = added && backwards;
    }
    if (flow->status != XR_XIR_OK)
        return false;
    row->environment_round = flow->link_round;
    return true;
}

static bool storage_entry_environment(XirStorageFlow *flow, const XirStorageValuePoint *point) {
    if (!storage_index_environment_points(flow, point->function))
        return false;
    const StorageFunction *row = &flow->rows[point->function];
    uint8_t before = row->environment_points[point->instruction];
    StorageOperation operation = row->operations[point->instruction];
    /* A variable that now holds the value itself adds nothing to the value. */
    if (point->point == XIR_STORAGE_BEFORE ||
        (storage_write(operation.op) && point->reference.value == operation.source &&
         point->reference.function == point->function &&
         point->reference.environment == XIR_EXECUTION_CURRENT_ENVIRONMENT))
        return !(before & STORAGE_ENVIRONMENT_CHANGED);
    return !before;
}

/* Whether the call SITE may put a function into a variable that came with the
 * functions it knows. What is still to be found counts only if no round finds
 * more. Otherwise a call in a loop would wait for its own result. */
static bool storage_call_writes_functions(XirStorageFlow *flow, uint32_t site) {
    if (!storage_index_run_effects(flow))
        return false;
    StorageRunIndex index = {.flow = flow, .effects = flow->run_effects};
    unsigned effect = storage_site_effect(&index, site);
    if (effect == STORAGE_RUN_PENDING && !flow->calls_settled && !flow->sealing) {
        flow->calls_waiting = true;
        return false;
    }
    return effect != STORAGE_RUN_KEEPS;
}
