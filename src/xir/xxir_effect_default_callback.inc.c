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
