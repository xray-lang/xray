/*
 * xray - Lightweight typed scripting with native concurrency
 * https://www.xray-lang.org
 * Copyright (c) 2026 Xinglei Xu <xingleixu@gmail.com>
 * Licensed under the MIT License
 *
 * xxir_requirement_verify.inc.c - Definition-bound abstract method calls
 *
 * KEY CONCEPT:
 *   A requirement reference consumes declared facts, never a method name search.
 */
/* Private specializations retain the declaration's source call permission.
 * This only replaces export visibility; complete provenance checking still
 * proves every substitution, operand and effect binding before publication. */
static XrXirStatus instance_call_visibility(const XrXirModule *module,
    uint32_t caller, uint32_t instruction, uint32_t target, bool *authorized) {
    *authorized = false;

    if (!xir_effect_evidence_is_closed(module)) return XR_XIR_OK;
    const XrXirProvenance *p = module->provenance;
    if (!p->source || !p->origins || p->count != module->function_count ||
        caller >= p->count || target >= p->count) return XR_XIR_BAD_STRUCTURE;
    const XrXirModule *source = &p->source->module;

    if (source->stage != XR_XIR_CHECKED || source->linkage_kind != XR_XIR_PROGRAM ||
        (source->provenance && source->provenance->kind != XR_XIR_EVIDENCE_TEMPLATE) ||
        !source->functions || !source->function_count ||
        p->origins[caller].function >= source->function_count ||
        p->origins[target].function >= source->function_count) return XR_XIR_BAD_STRUCTURE;
    uint32_t from_id = p->origins[caller].function;
    uint32_t to_id = p->origins[target].function;
    const XrXirFunction *from = &source->functions[from_id];
    const XrXirFunction *actual = &module->functions[caller];

    if (!from->instructions || !actual->instructions ||
        instruction >= from->instruction_count || instruction >= actual->instruction_count)
        return XR_XIR_BAD_STRUCTURE;
    const XrXirInstruction *original = &from->instructions[instruction];
    const XrXirInstruction *edge = &actual->instructions[instruction];
    if (edge->op != XR_XIR_CALL && edge->op != XR_XIR_INVOKE &&
        edge->op != XR_XIR_FUNCTION_REF) return XR_XIR_OK;
    if (original->op != edge->op || original->immediate != to_id || edge->immediate != target)
        return XR_XIR_BAD_STRUCTURE;
    const XrXirDeclarations *before = source->declarations;
    const XrXirDeclarations *after = module->declarations;

    if (!before || !after || !before->functions || !after->functions ||
        !before->modules || !after->modules || !before->module_count ||
        before->module_count != after->module_count) return XR_XIR_BAD_STRUCTURE;
    const XrXirFunctionIdentity *origin_caller = &before->functions[from_id];
    const XrXirFunctionIdentity *origin_target = &before->functions[to_id];
    uint32_t caller_module = origin_caller->module, target_module = origin_target->module;
    if (caller_module >= before->module_count || target_module >= before->module_count ||
        after->functions[caller].module != caller_module ||
        after->functions[target].module != target_module ||
        !origin_target->exported || to_id == before->modules[target_module].initializer ||
        (origin_target->member_access && origin_caller->nominal_owner != origin_target->nominal_owner))
        return XR_XIR_BAD_STRUCTURE;
    const XrXirSourceModule *owner = &before->modules[caller_module];

    if (!!owner->dependencies != !!owner->dependency_count ||
        owner->dependency_count > before->module_count) return XR_XIR_BAD_STRUCTURE;
    bool imported = caller_module == target_module;
    for (uint32_t i = 0; i < owner->dependency_count; ++i) {

        if (owner->dependencies[i] >= before->module_count) return XR_XIR_BAD_STRUCTURE;
        if (owner->dependencies[i] == target_module) imported = true;
    }
    if (!imported) return XR_XIR_BAD_STRUCTURE;
    *authorized = true;
    return XR_XIR_OK;
}

XR_FUNC XrXirStatus xir_json_record_call_authorized(const XrXirModule *module, uint32_t caller,
    uint32_t instruction, uint32_t target, bool *authorized) {
    *authorized = false;
    if (!xir_effect_evidence_is_closed(module)) return XR_XIR_OK;
    const XrXirProvenance *evidence = module->provenance;
    if (!evidence->source || !evidence->origins || evidence->count != module->function_count ||
        caller >= evidence->count || target >= evidence->count)
        return XR_XIR_BAD_STRUCTURE;
    const XrXirModule *source = &evidence->source->module;
    if (!source->functions) return XR_XIR_BAD_STRUCTURE;
    const XrXirOrigin *origin = &evidence->origins[caller];
    if (origin->function >= source->function_count) return XR_XIR_BAD_STRUCTURE;
    const XrXirFunction *original = &source->functions[origin->function];
    if (!original->instructions || instruction >= original->instruction_count ||
        !module->functions[caller].instructions || instruction >= module->functions[caller].instruction_count)
        return XR_XIR_BAD_STRUCTURE;
    const XrXirInstruction *selector = &original->instructions[instruction];
    if (xr_xir_op_json_materialized_decode(selector->op) || selector->op == XR_XIR_JSON_PARSE_WITH_REST) {
        const XrXirInstruction *call = &module->functions[caller].instructions[instruction];
        const XrXirOrigin *callee = &evidence->origins[target];
        bool rest = selector->op == XR_XIR_JSON_PARSE_WITH_REST;
        XrXirType parameter = rest ? xir_json_with_rest_payload(source->types, selector->type) :
            xr_xir_nullable_element(source->types, selector->type);
        XrXirType payload = rest ? xir_json_with_rest_payload(module->types, call->type) :
            xr_xir_nullable_element(module->types, call->type);
        if (source->stage != XR_XIR_CHECKED || source->linkage_kind != XR_XIR_PROGRAM || !origin->arguments ||
            !xr_xir_type_is_parameter(parameter) ||
            (uint32_t)parameter - XR_XIR_TYPE_PARAMETER_BASE >= origin->argument_count ||
            payload != origin->arguments[parameter - XR_XIR_TYPE_PARAMETER_BASE] ||
            call->op != XR_XIR_CALL || call->immediate != target || call->args[0] != selector->args[0] ||
            selector->args[1] != 2 || call->args[1] != 2 || callee->argument_count) return XR_XIR_BAD_STRUCTURE;
        uint32_t reader;
        XrXirStatus status = rest ? xir_json_rest_dispatch(source, module->types, evidence->source->construction,
            origin->function, call->type, &reader, NULL) : xir_json_materialized_dispatch(source, module->types,
            evidence->source->construction, origin->function, selector->op, call->type, &reader, NULL);
        if (status != XR_XIR_OK) return status;
        if (callee->function != reader) return XR_XIR_BAD_STRUCTURE;
        *authorized = true;
        return XR_XIR_OK;
    }
    if (selector->op != XR_XIR_INVOKE_JSON_PARSE) return XR_XIR_OK;
    if (selector->args[1] == 1) return XR_XIR_OK;
    if (source->stage != XR_XIR_CHECKED || source->linkage_kind != XR_XIR_PROGRAM)
        return XR_XIR_BAD_STRUCTURE;
    if (!origin->arguments || origin->argument_count != 1) return XR_XIR_BAD_STRUCTURE;
    uint32_t reader, arguments;
    XrXirStatus status = xir_json_codec_dispatch(source, module->types, evidence->source->construction,
        origin->function, instruction, origin->arguments[0], &reader, &arguments);
    if (status != XR_XIR_OK || arguments != 2) return status;
    const XrXirInstruction *call = &module->functions[caller].instructions[instruction];
    const XrXirOrigin *callee = &evidence->origins[target];
    if (call->op != XR_XIR_INVOKE || call->immediate != target || call->type != origin->arguments[0] ||
        call->args[0] != selector->args[0] || call->args[1] != arguments ||
        call->targets[0] != selector->targets[0] || call->targets[1] != selector->targets[1] ||
        callee->function != reader || callee->argument_count) return XR_XIR_BAD_STRUCTURE;
    *authorized = true;
    return XR_XIR_OK;
}

/* A requirement, or a function chosen by type, stands for a body that its
 * caller does not name, so the caller need not see that body. */
static bool requirement_origin(const XrXirModule *module, uint32_t function, uint32_t instruction) {
    const XrXirProvenance *p = module->provenance;
    if (!xir_effect_evidence_is_closed(module) || !p->source || !p->origins || p->count != module->function_count || function >= p->count)
        return false;
    const XrXirModule *source = &p->source->module;
    uint32_t origin = p->origins[function].function;
    if (!source->functions || origin >= source->function_count) return false;
    const XrXirFunction *from = &source->functions[origin];
    if (!from->instructions || instruction >= from->instruction_count) return false;
    const XrXirInstruction *op = &from->instructions[instruction];
    return op->op == XR_XIR_CALL_REQUIREMENT || ((op->op == XR_XIR_CALL || op->op == XR_XIR_INVOKE ||
        op->op == XR_XIR_FUNCTION_REF) && op->immediate >= 0 && op->immediate <= UINT32_MAX &&
        xir_type_selection_applies(source->declarations, (uint32_t)op->immediate));
}

static XrXirStatus requirement_application(const XrXirModule *module, uint32_t caller,
    const XrXirInstruction *op, XrXirInterfaceApplication *application) {
    const XrXirInterfaceTable *table = module->types ? module->types->interfaces : NULL;
    if (!table || !table->declarations || op->targets[0] >= table->count || op->immediate)
        return XR_XIR_BAD_STRUCTURE;
    const XrXirInterfaceDeclaration *declaration = &table->declarations[op->targets[0]];
    if (op->targets[1] >= declaration->method_count) return XR_XIR_BAD_STRUCTURE;
    const XrXirInterfaceMethod *method = &declaration->methods[op->targets[1]];
    if (declaration->parameter_count > 65536 || method->own_parameter_count > 65536 - declaration->parameter_count)
        return XR_XIR_BAD_STRUCTURE;
    uint32_t total = declaration->parameter_count + method->own_parameter_count;
    const XrXirGeneric *generic = module->generics ? &module->generics[caller] : NULL;
    uint32_t count = generic ? generic->argument_count : 0;
    if (op->type_arguments[0] > count || op->type_arguments[1] > count - op->type_arguments[0] ||
        op->type_arguments[1] != total ||
        (!op->type_arguments[1] && op->type_arguments[0])) return XR_XIR_BAD_STRUCTURE;
    *application = (XrXirInterfaceApplication) {op->targets[0],
        declaration->parameter_count ? generic->arguments + op->type_arguments[0] : NULL, declaration->parameter_count};
    return XR_XIR_OK;
}

static XrXirStatus requirement_shape(const XrXirFunction *function,
    const XrXirInstruction *op, const XrXirModule *module, XrXirCompileContext *remaining) {
    uint32_t caller = (uint32_t)(function - module->functions);
    XrXirInterfaceApplication application = {0};
    XrXirStatus status = requirement_application(module, caller, op, &application);
    if (status != XR_XIR_OK) return status;
    const XrXirInterfaceMethod *method = &module->types->interfaces->declarations[application.declaration].methods[op->targets[1]];
    const XrXirTypeNode *signature = xr_xir_callable_signature(module->types, method->signature);
    if (!signature || method->receiver || signature->parameter_count == UINT32_MAX ||
        op->args[1] != signature->parameter_count + 1 || !op->args[1]) return XR_XIR_BAD_TYPE;
    uint64_t values = (uint64_t)function->parameter_count + function->instruction_count;
    for (uint32_t a = 0; a < op->args[1]; ++a)
        if (function->operands[op->args[0] + a] >= values) return XR_XIR_BAD_VALUE;
    XrXirType subject = xr_xir_operand_type(function, function->operands[op->args[0]]);
    XrXirProofContext context = {module, {XR_XIR_CONTEXT_FUNCTION, caller, 0}};
    status = xr_xir_compile_interface_prove(remaining, &context, module, subject, application);
    if (status != XR_XIR_OK) return status;
    uint32_t total = op->type_arguments[1];
    const XrXirType *arguments = total ? module->generics[caller].arguments + op->type_arguments[0] : NULL;
    for (uint32_t a = 0; a < method->own_parameter_count && status == XR_XIR_OK; ++a) {
        XrXirConstraintUse use = {module,
            {XR_XIR_CONTEXT_INTERFACE_METHOD, application.declaration, op->targets[1]},
            application.argument_count + a, arguments, total};
        status = xr_xir_compile_constraints_prove(remaining, &context, &use);
    }
    if (status == XR_XIR_OK) status = xr_xir_compile_type_substitution_matches(remaining, module->types, arguments, total, signature->result, op->type);
    for (uint32_t a = 0; a < signature->parameter_count && status == XR_XIR_OK; ++a) {
        if (signature->parameters[a].mode == XR_PARAM_REF) return XR_XIR_BAD_TYPE;
        XrXirType actual = xr_xir_operand_type(function, function->operands[op->args[0] + a + 1]);
        status = xr_xir_compile_type_substitution_matches(remaining, module->types, arguments, total, signature->parameters[a].type, actual);
        if (status==XR_XIR_BAD_TYPE)
            status=xir_effect_call_binding_candidate(remaining,module,caller,
                (uint32_t)(op-function->instructions),a+1);
    }
    return status;
}
