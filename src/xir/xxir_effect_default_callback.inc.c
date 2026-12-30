/*
 * xray - Lightweight typed scripting with native concurrency
 * https://www.xray-lang.org
 * Copyright (c) 2026 Xinglei Xu <xingleixu@gmail.com>
 * Licensed under the MIT License
 *
 * xxir_effect_default_callback.inc.c - Default and supplied callback arguments
 *
 * KEY CONCEPT:
 *   A default helper returns the exact formal type. Its selected argument
 *   depends on the sources of that return, not the formal's upper bound.
 */

/* Specialization replaces a default operation by a direct call. Recover its
 * purpose from the source relation and the checked declaration mapping. */
static XrXirStatus effect_check_default_callbacks(EffectCheckBuild *build) {
    const XrXirModule *source = build->module;
    const XrXirProvenance *closed = xir_effect_evidence_is_closed(source) ? source->provenance : NULL;
    if (closed) {
        if (!closed->source || !closed->origins || closed->count != source->function_count)
            return XR_XIR_BAD_STRUCTURE;
        source = &closed->source->module;
    }
    if (!source->defaults || !source->defaults->count) return XR_XIR_OK;
    if (!source->functions || !source->function_count || !source->defaults->records) return XR_XIR_BAD_STRUCTURE;
    bool *helpers = NULL;
    for (uint32_t d = 0; d < source->defaults->count && effect_check_poll(build); ++d) {
        const XrXirDefaultBinding *binding = &source->defaults->records[d];
        if (binding->owner_kind != XR_XIR_DEFAULT_PARAMETER || binding->function >= source->function_count ||
            binding->owner >= source->function_count) continue;
        const XrXirFunction *owner = &source->functions[binding->owner];
        if (binding->ordinal >= owner->parameter_count || !owner->parameters ||
            !xr_xir_type_is_callable(source->types, owner->parameters[binding->ordinal]) ||
            xr_xir_type_is_c_callable(source->types, owner->parameters[binding->ordinal]) ||
            xr_xir_function_parameter_escaping(owner, binding->ordinal)) continue;
        if (!closed) {
            build->roots->function[binding->function].default_callback = true;
            continue;
        }
        if (!helpers) {
            helpers = xir_compile_calloc(build->memory, source->function_count, sizeof(*helpers), &build->status);
            if (!helpers) return build->status;
        }
        helpers[binding->function] = true;
    }
    if (!helpers) return build->status;
    for (uint32_t f = 0; f < closed->count && effect_check_poll(build); ++f) {
        uint32_t origin = closed->origins[f].function;
        if (origin >= source->function_count) {
            build->status = XR_XIR_BAD_STRUCTURE;
            break;
        }
        build->roots->function[f].default_callback = helpers[origin];
    }
    xr_compile_resources_free(helpers);
    return build->status;
}

/* A successful projection of a default invoke still carries that default's
 * result. The error edge has no callable value. */
static bool effect_check_default_result(const EffectCheckBuild *build, const XrXirFunction *body,
    const XrXirInstruction *op) {
    if (op->op == XR_XIR_INVOKE_RESULT) {
        if ((uint64_t)op->immediate >= body->instruction_count) return false;
        op = &body->instructions[op->immediate];
    }
    if (op->op == XR_XIR_CALL_DEFAULT || op->op == XR_XIR_INVOKE_DEFAULT) return true;
    return (op->op == XR_XIR_CALL || op->op == XR_XIR_INVOKE) &&
        (uint64_t)op->immediate < build->roots->templates &&
        build->roots->function[op->immediate].default_callback && xir_effect_evidence_is_closed(build->module);
}

static const XrXirModule *effect_check_callback_origin(const XrXirModule *module, uint32_t *function) {
    if (xir_effect_evidence_is_closed(module)) {
        const XrXirProvenance *closed = module->provenance;
        if (!closed->source || !closed->origins || *function >= closed->count) return NULL;
        *function = closed->origins[*function].function;
        module = &closed->source->module;
    }
    return module->functions && *function < module->function_count ? module : NULL;
}

/* Specializing T as a callable preserves the original ROOT term. An
 * explicitly declared escaping callable still supplies its fixed bound. */
static bool effect_check_substituted_parameter(const XrXirModule *module, uint32_t function, uint32_t parameter) {
    if (!xir_effect_evidence_is_closed(module)) return false;
    module = effect_check_callback_origin(module, &function);
    if (!module) return false;
    const XrXirFunction *original = &module->functions[function];
    return parameter < original->parameter_count && original->parameters &&
        xr_xir_type_is_parameter(original->parameters[parameter]);
}

/* The source record marks the copy made for an argument, including each
 * arm of an argument expression. A plain copy of a fixed value is not one. */
static bool effect_check_argument_copy(const XrXirModule *module, uint32_t function, uint32_t instruction) {
    module = effect_check_callback_origin(module, &function);
    if (!module) return false;
    const XrXirProvenance *evidence = module->provenance;
    if (!evidence || evidence->kind != XR_XIR_EVIDENCE_TEMPLATE || !evidence->contracts ||
        function >= evidence->contract_count) return false;
    const XrXirFunctionEffectContract *contract = &evidence->contracts[function];
    if (!contract->values || contract->value_count > module->functions[function].instruction_count) return false;
    uint32_t first = 0, last = contract->value_count;
    while (first < last) {
        uint32_t mid = first + (last - first) / 2;
        if (contract->values[mid].instruction < instruction) first = mid + 1;
        else last = mid;
    }
    return first < contract->value_count && contract->values[first].instruction == instruction &&
        contract->values[first].mode == XR_XIR_EFFECT_VALUE_CALL_BIND;
}

/* A conditional argument joins a private copy of each arm. Widening the
 * error set for that join cannot add a suspension. Keep the physical edge
 * for all other facts, and retain the input copy's own storage boundary. */
static bool effect_check_join_suspension(EffectCheckBuild *build, uint32_t function,
    uint32_t target, uint32_t source) {
    const EffectCheckFunction row = build->roots->function[function];
    if (row.default_callback || source < row.parameters || source >= row.values) return true;
    const XrXirFunction *body = &build->module->functions[function];
    const XrXirInstruction *arm = &body->instructions[source - row.parameters];
    if (arm->op != XR_XIR_FUNCTION_WEAKEN || arm->args[0] < row.parameters || arm->args[0] >= row.values)
        return true;
    const XrXirInstruction *input = &body->instructions[arm->args[0] - row.parameters];
    if ((input->op != XR_XIR_COPY && input->op != XR_XIR_OWNED_RETAIN) ||
        xr_xir_callable_error(build->module->types, input->type) ==
        xr_xir_callable_error(build->module->types, arm->type) ||
        !effect_check_argument_copy(build->module, function, arm->args[0] - row.parameters)) return true;
    EffectCheckedRoots *roots = build->roots;
    roots->alias[roots->node[target].aliases].suspension = false;
    if (!effect_check_suspend_alias(build, target, row.first + arm->args[0], UINT32_MAX)) return false;
    EffectCheckAlias *edge = &roots->alias[roots->node[target].aliases];
    edge->callable_origin = false;
    edge->module_transfer = 0;
    return true;
}

/* The physical value and its weakening keep their ordinary equations.
 * Substitute only the helper result's ROOT inputs. A conversion can change
 * between COPY and FUNCTION_WEAKEN during refinement. Both transport the
 * actual callback here, as does every input of a join. Calls, storage and
 * other expressions retain their own effect equations and opaque bounds.
 * The one-based work list also marks visited values, including loop joins. */
static bool effect_check_default_return(EffectCheckBuild *build, uint32_t function) {
    EffectCheckedRoots *roots = build->roots;
    const EffectCheckFunction row = roots->function[function];
    const XrXirFunction *body = &build->module->functions[function];
    if (roots->node[row.result].aliases == UINT32_MAX) return true;
    uint32_t *next = xir_compile_calloc(build->memory, row.values + 1, sizeof(*next), &build->status);
    if (!next) return false;
    uint32_t pending = row.values + 1;
    next[row.values] = UINT32_MAX;
    while (pending != UINT32_MAX && effect_check_poll(build)) {
        uint32_t slot = pending - 1;
        pending = next[slot];
        uint32_t node = slot == row.values ? row.result : row.first + slot;
        if (node != row.result) {
            XrXirOp op = slot < row.parameters ? XR_XIR_INVALID : body->instructions[slot - row.parameters].op;
            if (op != XR_XIR_COPY && op != XR_XIR_OWNED_RETAIN && op != XR_XIR_FUNCTION_WEAKEN && op != XR_XIR_PHI) {
                if (!effect_check_alias(build, row.result, node)) break;
                EffectCheckAlias *edge = &roots->alias[roots->node[row.result].aliases];
                edge->suspension = edge->callable_origin = false;
                edge->module_transfer = 0;
                continue;
            }
        }
        for (uint32_t a = roots->node[node].aliases; a != UINT32_MAX; a = roots->alias[a].next) {
            if (!effect_check_poll(build)) break;
            EffectCheckAlias *edge = &roots->alias[a];
            uint32_t value = edge->source - row.first;
            if (value >= row.values) {
                build->status = XR_XIR_BAD_STRUCTURE;
                break;
            }
            if (node == row.result) edge->root = false;
            if (next[value]) continue;
            next[value] = pending;
            pending = value + 1;
        }
    }
    xr_compile_resources_free(next);
    return build->status == XR_XIR_OK;
}
