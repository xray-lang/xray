/*
 * xray - Lightweight typed scripting with native concurrency
 * Copyright (c) 2026 Xinglei Xu <xingleixu@gmail.com>
 * Licensed under the MIT License
 *
 * Parallel lanes execute the same closed callback on independent workers.
 */
static bool xir_parallel_for_each(const XrXirModule *module, const XrXirInstruction *call) {
    static const char authority[] = "stdlib-module-v1:module=8:parallel:path=20:parallel/parallel.xr";
    static const char name[] = "forEach";
    if ((call->op != XR_XIR_CALL && call->op != XR_XIR_INVOKE && call->op != XR_XIR_FUNCTION_REF) ||
        call->immediate < 0 || (uint64_t)call->immediate >= module->function_count) return false;
    const uint32_t function = (uint32_t)call->immediate;
    const XrXirFunction *body = &module->functions[function];
    if (!body->name || body->name_length != sizeof(name) - 1 || memcmp(body->name, name, sizeof(name) - 1))
        return false;
    const XrXirFunctionIdentity *identity = &module->declarations->functions[function];
    if (!identity->exported || identity->nominal_owner || identity->capture_owner ||
        identity->module >= module->declarations->module_count) return false;
    const XrXirSourceModule *owner = &module->declarations->modules[identity->module];
    return !owner->lexical_scope && owner->name && owner->name_length == sizeof(authority) - 1 &&
        !memcmp(owner->name, authority, sizeof(authority) - 1);
}

static const XrXirInstruction *xir_parallel_reference(const XrXirFunction *f, uint32_t value) {
    while (value >= f->parameter_count && value - f->parameter_count < f->instruction_count) {
        const XrXirInstruction *producer = &f->instructions[value - f->parameter_count];
        if (producer->op == XR_XIR_FUNCTION_REF) return producer;
        if ((producer->op != XR_XIR_COPY && producer->op != XR_XIR_FUNCTION_WEAKEN &&
            producer->op != XR_XIR_OWNED_RETAIN) || producer->args[0] >= value) break;
        value = producer->args[0];
    }
    return NULL;
}

static XrXirStatus xir_parallel_callback(const XrXirCompileContext *remaining,
    const XrXirModule *module, const XrXirEffects *effects, uint32_t function,
    const XrXirInstruction *call, XrXirDiagnosticReason *reason) {
    const XrXirFunction *caller = &module->functions[function];
    uint32_t first, count;
    if (!xr_xir_direct_argument_range(call, &first, &count) || count != 3 ||
        first > caller->operand_count || count > caller->operand_count - first)
        return XR_XIR_BAD_STRUCTURE;
    uint32_t operand = caller->operands[first + 1];
    const XrXirInstruction *reference = xir_parallel_reference(caller, operand);
    if (!reference || reference->immediate < 0 || (uint64_t)reference->immediate >= module->function_count)
        return XR_XIR_BAD_TYPE;
    if (reference->args[0] > caller->operand_count || reference->args[1] > caller->operand_count - reference->args[0])
        return XR_XIR_BAD_STRUCTURE;
    const XrXirTypeNode *signature = xr_xir_callable_signature(module->types, xr_xir_operand_type(caller, operand));
    const uint32_t callee = (uint32_t)reference->immediate;
    XrXirEffectFacts body = xir_effects_declaration_read(remaining, effects, callee, NULL);
    *reason = XR_XIR_DIAGNOSTIC_PARALLEL_EFFECT;
    if (body.status != XR_XIR_OK) return body.status;
    if (!signature || !(signature->flags & XR_XIR_CALLABLE_NO_SUSPEND) || signature->element != XR_XIR_NEVER ||
        (signature->flags & (XR_XIR_CALLABLE_REST | XR_XIR_CALLABLE_C_ABI)) ||
        body.control.suspend != XR_XIR_EFFECT_NONE || body.control.throws != XR_XIR_EFFECT_NONE ||
        xr_xir_effects_task_creation(effects, callee) != XR_XIR_EFFECT_NONE ||
        body.root.requires_root || body.root.requires_pinned || body.root.unresolved) return XR_XIR_BAD_TYPE;
    *reason = XR_XIR_DIAGNOSTIC_PARALLEL_CAPTURE;
    XrXirProofContext context = {module, {XR_XIR_CONTEXT_FUNCTION, function, 0}};
    for (uint32_t p = 0; p < reference->args[1]; ++p) {
        XrXirType capture = xr_xir_operand_type(caller, caller->operands[reference->args[0] + p]);
        if (xr_xir_type_is_cell(module->types, capture)) return XR_XIR_BAD_TYPE;
        XrXirStatus status = xr_xir_compile_type_markers_prove(remaining, &context, capture, XR_XIR_CONSTRAINT_SENDABLE);
        if (status != XR_XIR_OK) return status;
    }
    return XR_XIR_OK;
}
