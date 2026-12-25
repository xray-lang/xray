/*
 * xray - Lightweight typed scripting with native concurrency
 * https://www.xray-lang.org
 *
 * Copyright (c) 2026 Xinglei Xu <xingleixu@gmail.com>
 * Licensed under the MIT License
 *
 * xxir_storage_environment.inc.c - Bounded symbolic environment transport
 *
 * KEY CONCEPT:
 *   Callable origins come from the execution owner. A hidden callable can
 *   transport explicit environment inputs after every known binding has a
 *   closed dependency. An unbound ordinary callable formal is a caller-held
 *   loan contract, not an empty environment. A captured Cell adds its identity
 *   and nothing else while its contents lend nothing. Cells of other contents
 *   and unresolved recursive dependencies stay opaque.
 */

typedef enum StorageEnvironmentKind {
    STORAGE_ENVIRONMENT_VALUE, STORAGE_ENVIRONMENT_CONTRACT, STORAGE_ENVIRONMENT_HIDDEN,
    STORAGE_ENVIRONMENT_CELL
} StorageEnvironmentKind;

typedef struct StorageEnvironmentNode {
    XirStorageReference reference;
    uint32_t target, head, pending, remainder;
    StorageEnvironmentKind kind;
} StorageEnvironmentNode;

typedef struct StorageEnvironmentEdge { uint32_t dependent, next; } StorageEnvironmentEdge;

typedef struct StorageEnvironmentProof {
    XirStorageFlow *flow;
    StorageEnvironmentNode *nodes;
    StorageEnvironmentEdge *edges;
    uint32_t *index, *queue;
    uint32_t count, capacity, index_capacity, edge_count, edge_capacity;
    uint32_t queue_count, queue_capacity, current, remainder;
    bool closed_values, restriction_contract;
} StorageEnvironmentProof;

static uint32_t storage_environment_hash(StorageEnvironmentNode node) {
    uint32_t fields[] = {node.reference.function, node.reference.value, node.reference.environment,
        node.target, (uint32_t)node.kind};
    return xr_hash_bytes(fields, sizeof(fields));
}

static bool storage_environment_index(StorageEnvironmentProof *proof) {
    XirStorageFlow *flow = proof->flow;
    uint64_t next = proof->index_capacity ? (uint64_t)proof->index_capacity * 2 : 16;
    if (next > UINT32_MAX) { flow->status = XR_XIR_OVERFLOW; return false; }
    uint32_t capacity = (uint32_t)next;
    uint32_t *index = xir_compile_calloc(&flow->memory, capacity, sizeof(*index), &flow->status);
    if (!index) return false;
    for (uint32_t n = 0; n < proof->count && storage_step(flow); ++n) {
        uint32_t slot = storage_environment_hash(proof->nodes[n]) & (capacity - 1);
        while (index[slot] && storage_step(flow)) slot = (slot + 1) & (capacity - 1);
        index[slot] = n + 1;
    }
    if (flow->status != XR_XIR_OK) { xr_compile_resources_free(index); return false; }
    xr_compile_resources_free(proof->index); proof->index = index; proof->index_capacity = capacity;
    return true;
}

static bool storage_environment_push(StorageEnvironmentProof *proof, StorageEnvironmentNode node) {
    XirStorageFlow *flow = proof->flow;
    if (!proof->index_capacity || proof->count >= proof->index_capacity / 2)
        if (!storage_environment_index(proof)) return false;
    uint32_t slot = storage_environment_hash(node) & (proof->index_capacity - 1), index = UINT32_MAX;
    while (proof->index[slot] && storage_step(flow)) {
        StorageEnvironmentNode found = proof->nodes[proof->index[slot] - 1];
        if (found.kind == node.kind && found.target == node.target &&
            found.reference.function == node.reference.function && found.reference.value == node.reference.value &&
            found.reference.environment == node.reference.environment) { index = proof->index[slot] - 1; break; }
        slot = (slot + 1) & (proof->index_capacity - 1);
    }
    if (flow->status != XR_XIR_OK) return false;
    if (index == UINT32_MAX) {
        if (!storage_reserve(flow, (void **)&proof->nodes, proof->count, &proof->capacity, sizeof(*proof->nodes))) return false;
        index = proof->count++;
        node.head = UINT32_MAX; node.pending = 0;
        proof->nodes[index] = node; proof->index[slot] = index + 1;
    }
    if (proof->current == UINT32_MAX) return true;
    if (proof->nodes[proof->current].pending == UINT32_MAX) { flow->status = XR_XIR_OVERFLOW; return false; }
    if (!storage_reserve(flow, (void **)&proof->edges, proof->edge_count,
        &proof->edge_capacity, sizeof(*proof->edges))) return false;
    uint32_t edge = proof->edge_count++;
    proof->edges[edge] = (StorageEnvironmentEdge){proof->current, proof->nodes[index].head};
    proof->nodes[index].head = edge;
    ++proof->nodes[proof->current].pending;
    return true;
}

/* Values of these types hold neither a callable nor a borrow. */
static bool storage_environment_free(XrXirType type) {
    return type == XR_XIR_UNIT || type == XR_XIR_BOOL || type == XR_XIR_RUNE || type == XR_XIR_STRING ||
        xr_xir_type_is_number(type);
}

/* Whether a value of TYPE lends nothing. The type rules keep views out of
 * collections, declared types and channels, and a function that one of them
 * holds met the contract of a stored value when it was put there. */
static bool storage_environment_owned(const XrXirTypes *types, XrXirType type) {
    if (storage_environment_free(type) || type == XR_XIR_JSON_VALUE) return true;
    const XrXirTypeNode *node = xr_xir_type_node(types, type);
    if (!node || node->parameter_span) return false;
    switch (node->kind) {
    case XR_XIR_TYPE_ARRAY: case XR_XIR_TYPE_FIXED_ARRAY: case XR_XIR_TYPE_MAP: case XR_XIR_TYPE_SET:
    case XR_XIR_TYPE_NOMINAL: case XR_XIR_TYPE_DATA_UNION: case XR_XIR_TYPE_ATOMIC:
    case XR_XIR_TYPE_SENDER: case XR_XIR_TYPE_RECEIVER: return true;
    case XR_XIR_TYPE_NULLABLE: return storage_environment_owned(types, node->element);
    case XR_XIR_TYPE_TUPLE:
        for (uint32_t p = 0; p < node->parameter_count; ++p)
            if (!storage_environment_owned(types, node->parameters[p].type)) return false;
        return true;
    default: return false;
    }
}

static XrXirStatus storage_environment_visit(void *opaque, const XirExecutionSite *site) {
    StorageEnvironmentProof *proof = opaque;
    XirStorageFlow *flow = proof->flow;
    if (site->kind == XIR_EXECUTION_STORABLE) {
        if (!proof->restriction_contract) proof->remainder |= XIR_EXECUTION_REMAINDER_OPAQUE;
        return XR_XIR_OK;
    }
    if (site->kind == XIR_EXECUTION_FORMAL || site->kind == XIR_EXECUTION_CAPTURE_INPUT) {
        if (proof->closed_values && site->kind == XIR_EXECUTION_FORMAL) {
            proof->remainder |= XIR_EXECUTION_REMAINDER_PARAMETER;
            return XR_XIR_OK;
        }
        XirExecutionArgument formal = {0}; XirExecutionParameter parameter = {0};
        XrXirStatus status = xir_execution_argument(flow->execution, site, 0, &formal);
        if (status == XR_XIR_OK) status = xir_execution_parameter(flow->execution, site, 0, &parameter);
        if (status != XR_XIR_OK) return status;
        /* Escape permission is independent of environment completeness. The
         * corresponding footprint input still carries the invocation loan. */
        if (proof->restriction_contract && !parameter.hidden && parameter.escaping && !parameter.cell)
            return XR_XIR_OK;
        if (parameter.cell || parameter.generic_storage ||
            xr_xir_type_is_c_callable(xir_execution_types(flow->execution), parameter.type)) {
            proof->remainder |= XIR_EXECUTION_REMAINDER_OPAQUE;
            return XR_XIR_OK;
        }
        return storage_environment_push(proof, (StorageEnvironmentNode){
            .reference={formal.function, formal.value, formal.environment}, .target=site->caller_instance,
            .kind=parameter.hidden ? STORAGE_ENVIRONMENT_HIDDEN : STORAGE_ENVIRONMENT_CONTRACT}) ? XR_XIR_OK : flow->status;
    }
    if (site->kind != XIR_EXECUTION_CALL || site->protocol != 1) return XR_XIR_BAD_STRUCTURE;
    for (uint32_t p = 0; p < site->argument_count && storage_step(flow); ++p) {
        XirExecutionArgument actual = {0};
        XrXirStatus status = xir_execution_argument(flow->execution, site, p, &actual);
        if (status == XR_XIR_UNRESOLVED) { proof->remainder |= XIR_EXECUTION_REMAINDER_STORAGE; continue; }
        if (status != XR_XIR_OK) return status;
        const XrXirTypes *types = xir_execution_types(flow->execution);
        if (actual.cell) {
            /* Every application binds the footprint of the hidden callable to
             * the Cells that its environment holds in the calling frame, so
             * the identity of a Cell needs no proof here. */
            if (!proof->restriction_contract || (!site->storable_environment &&
                !storage_environment_owned(types, xr_xir_cell_element(types, actual.type))))
                proof->remainder |= XIR_EXECUTION_REMAINDER_OPAQUE;
            continue;
        }
        if (xr_xir_type_is_c_callable(types, actual.type)) continue;
        if (!xr_xir_type_is_callable(types, actual.type)) {
            /* A closed value has no environment at all, and a composite can
             * hold functions. The restriction asks only what is lent. Views and
             * unsubstituted binders require the general loan summary. */
            if (proof->restriction_contract ? !storage_environment_owned(types, actual.type) :
                !storage_environment_free(actual.type)) proof->remainder |= XIR_EXECUTION_REMAINDER_OPAQUE;
            continue;
        }
        if (!storage_environment_push(proof, (StorageEnvironmentNode){
            .reference={actual.function, actual.value, actual.environment}, .target=UINT32_MAX,
            .kind=STORAGE_ENVIRONMENT_VALUE})) return flow->status;
    }
    return flow->status;
}

static bool storage_environment_expand(StorageEnvironmentProof *proof, uint32_t index) {
    XirStorageFlow *flow = proof->flow;
    StorageEnvironmentNode node = proof->nodes[index];
    if (node.kind == STORAGE_ENVIRONMENT_VALUE) {
        bool complete = false; uint32_t remainder = 0;
        XrXirStatus status = proof->restriction_contract ?
            xir_execution_visit_value_footprint_in(flow->execution, &node.reference,
                storage_environment_visit, proof, &complete, &remainder) :
            xir_execution_visit_value_environment_inputs_in(flow->execution, &node.reference,
                storage_environment_visit, proof, &complete, &remainder);
        if (status != XR_XIR_OK) { flow->status = status; return false; }
        if (proof->restriction_contract && (remainder & XIR_EXECUTION_REMAINDER_STORABLE_ENVIRONMENT)) {
            remainder &= ~XIR_EXECUTION_REMAINDER_STORABLE_ENVIRONMENT;
            complete = !remainder;
        }
        proof->remainder |= remainder;
        if (!complete && !remainder) proof->remainder |= XIR_EXECUTION_REMAINDER_STORAGE;
        return true;
    }
    bool bound = false;
    uint32_t head = node.target < flow->target_head_count ? flow->target_heads[node.target] : UINT32_MAX;
    for (uint32_t s = head; s != UINT32_MAX && storage_step(flow); s = flow->sites[s].binding_next) {
        XirExecutionSite site = flow->sites[s].site;
        if (site.declaration != node.reference.function || node.reference.value >= site.argument_count) continue;
        bound = true;
        XirExecutionArgument actual = {0};
        XrXirStatus status = xir_execution_argument(flow->execution, &site, node.reference.value, &actual);
        if (status == XR_XIR_UNRESOLVED) { proof->remainder |= XIR_EXECUTION_REMAINDER_STORAGE; continue; }
        if (status != XR_XIR_OK) { flow->status = status; return false; }
        if (actual.cell) { proof->remainder |= XIR_EXECUTION_REMAINDER_OPAQUE; continue; }
        if (!xr_xir_type_is_callable(xir_execution_types(flow->execution), actual.type) ||
            xr_xir_type_is_c_callable(xir_execution_types(flow->execution), actual.type)) {
            proof->remainder |= XIR_EXECUTION_REMAINDER_OPAQUE; continue;
        }
        if (!storage_environment_push(proof, (StorageEnvironmentNode){
            .reference={actual.function, actual.value, actual.environment}, .target=UINT32_MAX,
            .kind=STORAGE_ENVIRONMENT_VALUE})) return false;
    }
    /* A definition is checked even when it has no callers. Its ordinary
     * callable formal retains a symbolic environment leaf, substituted by
     * the actual current footprint at each application. Hidden formals have
     * no declaration contract and still require a real capture binding. */
    if (!bound && (proof->closed_values || node.kind != STORAGE_ENVIRONMENT_CONTRACT))
        proof->remainder |= XIR_EXECUTION_REMAINDER_PARAMETER;
    return flow->status == XR_XIR_OK;
}

static bool storage_environment_acyclic(StorageEnvironmentProof *proof) {
    XirStorageFlow *flow = proof->flow;
    uint32_t expected = proof->count;
    for (uint32_t n = 0; n < proof->count && storage_step(flow); ++n) {
        if (proof->closed_values && proof->nodes[n].kind == STORAGE_ENVIRONMENT_CELL) {
            --expected;
            continue;
        }
        if (proof->nodes[n].pending) continue;
        if (!storage_reserve(flow, (void **)&proof->queue, proof->queue_count,
            &proof->queue_capacity, sizeof(*proof->queue))) return false;
        proof->queue[proof->queue_count++] = n;
    }
    for (uint32_t n = 0; n < proof->queue_count && storage_step(flow); ++n) {
        uint32_t source = proof->queue[n];
        for (uint32_t e = proof->nodes[source].head; e != UINT32_MAX && storage_step(flow); e = proof->edges[e].next) {
            uint32_t target = proof->edges[e].dependent;
            if (proof->closed_values && proof->nodes[target].kind == STORAGE_ENVIRONMENT_CELL) continue;
            if (--proof->nodes[target].pending) continue;
            if (!storage_reserve(flow, (void **)&proof->queue, proof->queue_count,
                &proof->queue_capacity, sizeof(*proof->queue))) return false;
            proof->queue[proof->queue_count++] = target;
        }
    }
    if (proof->queue_count != expected) proof->remainder |= XIR_EXECUTION_REMAINDER_PARAMETER;
    return flow->status == XR_XIR_OK;
}

static XrXirStatus storage_hidden_restriction(XirStorageFlow *flow, const XirExecutionSite *site) {
    StorageEnvironmentProof proof = {.flow=flow, .current=UINT32_MAX, .restriction_contract=true};
    XrXirStatus status = storage_environment_visit(&proof, site);
    for (uint32_t n = 0; status == XR_XIR_OK && !proof.remainder && n < proof.count; ++n) {
        proof.current = n;
        if (!storage_environment_expand(&proof, n)) status = flow->status;
    }
    if (status == XR_XIR_OK && !proof.remainder && !storage_environment_acyclic(&proof)) status = flow->status;
    if (status == XR_XIR_OK && proof.remainder) status = storage_reference_pending(flow, proof.remainder);
    xr_compile_resources_free(proof.nodes); xr_compile_resources_free(proof.edges);
    xr_compile_resources_free(proof.index); xr_compile_resources_free(proof.queue);
    return status;
}

/* A callee can run a closure that this call hands it. The function that owns
 * the captured Cell stands still at the call, so the age that a passed
 * callable has there holds for as long as the callee runs. */
static XrXirStatus storage_passed_capture_age(XirStorageFlow *flow, const XirExecutionSite *entry,
                                              uint32_t occurrence, uint32_t allocation,
                                              uint32_t *ages) {
    const XrXirTypes *types = xir_execution_types(flow->execution);
    uint32_t reached = 0;
    for (uint32_t s = flow->rows[entry->function].site_heads[entry->instruction];
         s != UINT32_MAX && storage_step(flow); s = flow->sites[s].next) {
        XirExecutionSite call = flow->sites[s].site;
        for (uint32_t p = 0; p < call.argument_count && storage_step(flow); ++p) {
            XirExecutionArgument passed = {0};
            XrXirStatus status = xir_execution_argument(flow->execution, &call, p, &passed);
            if (status != XR_XIR_OK) return status;
            if (passed.cell || !xr_xir_type_is_callable(types, passed.type)) continue;
            XirStorageValuePoint point = {entry->function, entry->instruction,
                {passed.function, passed.value, passed.environment}, XIR_STORAGE_BEFORE};
            uint32_t found = 0;
            status = storage_occurrence_reach(flow, &point, occurrence, allocation, &found);
            if (status != XR_XIR_OK) return status;
            reached |= found;
        }
    }
    if (flow->status == XR_XIR_OK && !reached) return storage_reference_pending(flow, XIR_EXECUTION_REMAINDER_OPAQUE);
    *ages = reached;
    return flow->status;
}

static XrXirStatus storage_call_capture_age(XirStorageFlow *flow, const XirExecutionSite *site,
                                            XirExecutionArgument actual, uint32_t *ages) {
    uint32_t allocation = 0;
    uint32_t parameters = flow->rows[actual.function].body->parameter_count;
    if (!storage_repeated_cell(flow, actual.function, actual.value, &allocation)) {
        *ages = 1;
        return flow->status;
    }
    /* A direct call passes the captured Cell itself, as it is at the call. */
    if (site->receiver_function == UINT32_MAX && actual.function == site->function &&
        actual.environment == XIR_EXECUTION_CURRENT_ENVIRONMENT) {
        *ages = 1;
        return storage_temporal_handle(flow, actual.function, site->instruction, XIR_STORAGE_BEFORE,
                                       actual.value) ? XR_XIR_OK : flow->status;
    }
    if (site->reference == UINT32_MAX || actual.function != site->function ||
        actual.environment != XIR_EXECUTION_CURRENT_ENVIRONMENT ||
        site->capture_environment != XIR_EXECUTION_CURRENT_ENVIRONMENT)
        return storage_reference_pending(flow, XIR_EXECUTION_REMAINDER_OPAQUE);
    XirExecutionSite capture = {0};
    XrXirStatus status =
        xir_execution_site(flow->execution, XIR_EXECUTION_CALL, site->reference, &capture);
    if (status != XR_XIR_OK)
        return status;
    if (capture.function != site->function || capture.instruction == UINT32_MAX)
        return storage_reference_pending(flow, XIR_EXECUTION_REMAINDER_OPAQUE);
    if (site->kind == XIR_EXECUTION_CALLBACK_ENTRY && site->entry_context != XIR_EXECUTION_CURRENT_ENVIRONMENT)
        return storage_passed_capture_age(flow, site, parameters + capture.instruction, allocation, ages);
    if (site->receiver_function != site->function)
        return storage_reference_pending(flow, XIR_EXECUTION_REMAINDER_OPAQUE);
    XirStorageValuePoint point = {
        site->function,
        site->instruction,
        {site->receiver_function, site->receiver_value, site->environment},
        XIR_STORAGE_BEFORE};
    return storage_occurrence_ages(flow, &point, parameters + capture.instruction, allocation,
                                   ages);
}
